/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#ifndef MOD_ITEM_SCALING_LIVE_H
#define MOD_ITEM_SCALING_LIVE_H

#include "ItemScalingCommon.h"
#include "ObjectGuid.h"
#include <cstddef>
#include <memory>
#include <unordered_set>

class Player;
class Map;
class GameObject;
class WorldSession;
class WorldPacket;
struct Loot;

class ItemScalingLive
{
public:
    static ItemScalingLive* instance();
    ItemScalingLive();
    ~ItemScalingLive();

    bool RecoverStagedTemplates(); // startup: promote durable live staging tables
    bool ReserveSlots();           // startup: pre-allocate placeholder template slots
    void Initialize();
    void Update(uint32 diff);
    void OnShutdown();
    void IncludeOwnedEntries(std::unordered_set<uint32>& entries) const;

    uint32 Find(VariantKey const& key) const;
    uint32 FindOrRequest(ItemPrototype const& base, VariantKey const& key, uint8 playerLevel);
    bool GetVariantKey(uint32 entry, VariantKey& outKey) const;
    bool IsReserved(uint32 entry) const;
    void BeginLoot(Loot const& loot, Player const& owner);
    void TrackLoot(Loot const& loot, Player const& owner, std::size_t index, VariantKey const& key);
    void EnterMap(Map const& map, Player* player = nullptr);
    void CancelSource(uint32 map, uint32 instance, ObjectGuid source);
    bool DeferPacket(WorldSession* session, WorldPacket const& packet);
    bool PrepareChest(Player* player, GameObject* go);

    struct Diagnostics
    {
        bool enabled{false};
        uint8 generationMode{2};
        std::size_t available{0};
        std::size_t queued{0};
        std::size_t pending{0};
        std::size_t durable{0};
        std::size_t ready{0};
        std::size_t failures{0};
    };
    Diagnostics GetDiagnostics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

#define sItemScalingLive ItemScalingLive::instance()
void AddItemScalingLiveScripts();

#endif // MOD_ITEM_SCALING_LIVE_H
