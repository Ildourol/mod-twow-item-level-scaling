/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#ifndef _ITEM_SCALING_REGISTRY_H
#define _ITEM_SCALING_REGISTRY_H

#include "ItemScalingCommon.h"
#include <atomic>
#include <cstddef>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

class ItemScalingRegistry
{
public:
    static ItemScalingRegistry* instance();

    // Generate durable rows before the core loads item_template.
    void OnLoadCustomDatabaseTable();

    // Validate and index core-loaded templates before gameplay can select variants.
    void Initialize();

    // Drain bounded cold persistence queue on the world thread.
    void ProcessPersistenceQueue();

    // Stop accepting new cold persistence requests during world shutdown.
    void OnShutdown();

    // Hits select loaded templates; misses may persist a variant for the next startup.
    [[nodiscard]] uint32 FindOrRequestVariant(ItemPrototype const* baseProto, uint8 targetEffectiveLevel,
        uint16 targetItemLevel, uint8 formulaVersion, uint8 highestRealPlayerLevel, int32 randomPropertyId = 0,
        uint32* stagedEntry = nullptr, bool* outAlreadyCommitted = nullptr);

    // Diagnostics and inspection without queuing database requests
    [[nodiscard]] size_t GetIndexedVariantCount() const;
    [[nodiscard]] size_t GetSyntheticEntryCount() const;
    [[nodiscard]] size_t GetStagedVariantCount() const;
    [[nodiscard]] size_t GetQueuedVariantCount() const;
    [[nodiscard]] size_t GetDurableVariantCount() const;
    [[nodiscard]] bool IsInitialized() const { return _initialized.load(std::memory_order_acquire); }
    [[nodiscard]] bool IsDbSynchronized() const { return _dbSynchronized; }
    [[nodiscard]] bool IsSynthetic(uint32 entry) const;
    [[nodiscard]] bool IsSyntheticEntry(uint32 entry) const { return IsSynthetic(entry); }
    [[nodiscard]] uint32 FindExistingVariant(ItemPrototype const* baseProto, uint8 targetEffectiveLevel,
        uint16 targetItemLevel, uint8 formulaVersion, uint8 highestRealPlayerLevel, int32 randomPropertyId = 0) const;
    [[nodiscard]] uint32 FindExistingVariantByKey(VariantKey const& key) const;
    [[nodiscard]] bool GetVariantKey(uint32 entry, VariantKey& outKey) const;

private:
    enum class PersistenceState : uint8
    {
        Queued = 0,
        InFlight = 1,
        Committed = 2
    };

    struct PersistenceRequest
    {
        ItemPrototype baseProto{};
        uint32 entry{0};
        uint8 highestRealPlayerLevel{0};
        PersistenceState state{PersistenceState::Queued};
    };

    void EnsureSchema();
    bool ValidateSchema();
    bool ResolveSyntheticEntryRange();
    uint32 EnqueueColdPersistence(ItemPrototype const* baseProto, VariantKey const& key, uint8 highestRealPlayerLevel,
        bool* outAlreadyCommitted = nullptr);
    void DrainPersistenceQueue(uint32 maxCount, bool allowDuringShutdown);

    mutable std::mutex _registryMutex;
    // Written only during startup, then published through _initialized.
    std::unordered_map<VariantKey, uint32, VariantKeyHash> _keyToEntry;
    std::unordered_map<uint32, VariantKey> _entryToKey;
    std::unordered_set<uint32> _syntheticEntries;
    std::unordered_map<VariantKey, PersistenceRequest, VariantKeyHash> _persistenceRequests;
    std::deque<VariantKey> _persistenceQueue;
    std::unordered_set<VariantKey, VariantKeyHash> _committedKeys;
    size_t _committedStagedCount{0};
    uint64 _capWarnCount{0};
    uint64 _nextSyntheticEntry{0};
    bool _familyCompatible{true};
    bool _dbSynchronized{false};
    std::atomic<bool> _initialized{false};
    std::atomic<bool> _shuttingDown{false};
};

#define sItemScalingRegistry ItemScalingRegistry::instance()

#endif // _ITEM_SCALING_REGISTRY_H
