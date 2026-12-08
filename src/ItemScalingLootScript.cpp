/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#include "ItemScalingLootScript.h"
#include "Creature.h"
#include "GameObject.h"
#include "Item.h"
#include "ItemScalingBaseline.h"
#include "ItemScalingConfig.h"
#include "ItemScalingFormula.h"
#include "ItemScalingRegistry.h"
#include "ItemScalingLive.h"
#include "ItemScalingSafety.h"
#include "ItemScalingTarget.h"
#include "Log.h"
#include "LootMgr.h"
#include "Maps/Map.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptObjects.h"
#include "WorldSession.h"
#include <algorithm>
#include <mutex>
#include <unordered_set>

static bool IsBotPlayer(Player const* player)
{
    if (!player)
    {
        return false;
    }
    WorldSession const* session = player->GetSession();
    if (!session)
    {
        return true;
    }
    return session->IsHeadless();
}

static bool IsValidDropSource(Creature const* creature)
{
    if (!creature)
    {
        return false;
    }
    if (creature->GetCreatureType() == CREATURE_TYPE_CRITTER || creature->IsTotem() || creature->IsPet())
    {
        return false;
    }
    if (CreatureInfo const* cInfo = creature->GetCreatureInfo())
    {
        if (cInfo->type == CREATURE_TYPE_CRITTER)
        {
            return false;
        }
    }
    return true;
}

static uint8 GetHighestEligibleRealPlayerLevel(Map const* map)
{
    if (!map)
    {
        return 0;
    }

    uint8 highestRealNonGM = 0;
    uint8 highestRealGM = 0;
    uint8 highestBot = 0;

    for (auto const& ref : map->GetPlayers())
    {
        Player* player = ref.getSource();
        if (!player || !player->IsInWorld())
        {
            continue;
        }

        bool isBot = IsBotPlayer(player);
        bool isGM = player->IsGameMaster();
        uint8 lvl = player->GetLevel();

        if (isBot)
        {
            if (lvl > highestBot)
            {
                highestBot = lvl;
            }
        }
        else if (isGM)
        {
            if (lvl > highestRealGM)
            {
                highestRealGM = lvl;
            }
        }
        else
        {
            if (lvl > highestRealNonGM)
            {
                highestRealNonGM = lvl;
            }
        }
    }

    if (sItemScalingConfig->RealPlayersOnly)
    {
        if (highestRealNonGM > 0 && highestRealGM > 0 && sItemScalingConfig->IncludeGameMasters)
        {
            return std::max(highestRealNonGM, highestRealGM);
        }
        if (highestRealNonGM > 0)
        {
            return highestRealNonGM;
        }
        if (highestRealGM > 0 && sItemScalingConfig->IncludeGameMasters)
        {
            return highestRealGM;
        }
        // Fallback to highest bot level for all-bot dungeon runs when no eligible human player is present.
        return highestBot;
    }

    uint8 best = std::max(highestRealNonGM, highestBot);
    if (sItemScalingConfig->IncludeGameMasters)
    {
        best = std::max(best, highestRealGM);
    }
    return best;
}

static bool IsEligibleInstanceMap(Map const* map)
{
    if (!map || !map->IsDungeon())
    {
        return false;
    }

    if (map->IsBattleGround())
    {
        return false;
    }

    if (sItemScalingConfig->IsMapExcluded(map->GetId()))
    {
        return false;
    }

    if (map->IsRaid())
    {
        if (!sItemScalingConfig->ScaleRaids)
        {
            return false;
        }

        DungeonMap const* dMap = reinterpret_cast<DungeonMap const*>(map);
        uint32 maxPlayers = dMap ? dMap->GetMaxPlayers() : 0;
        if (maxPlayers > 0)
        {
            if (maxPlayers <= 10 && !sItemScalingConfig->ScaleRaid10M)
            {
                return false;
            }
            if (maxPlayers == 15 && !sItemScalingConfig->ScaleRaid15M)
            {
                return false;
            }
            if (maxPlayers == 20 && !sItemScalingConfig->ScaleRaid20M)
            {
                return false;
            }
            if (maxPlayers > 20 && maxPlayers <= 25 && !sItemScalingConfig->ScaleRaid25M)
            {
                return false;
            }
            if (maxPlayers > 25 && !sItemScalingConfig->ScaleRaid40M)
            {
                return false;
            }
        }
    }
    else
    {
        if (!sItemScalingConfig->ScaleDungeons)
        {
            return false;
        }
    }

    return true;
}

Player* ItemScalingLootScript::GetEligibleOwner(Map const* map)
{
    if (!map)
    {
        return nullptr;
    }

    Player* realNonGMOwner = nullptr;
    Player* realGMOwner = nullptr;
    Player* botOwner = nullptr;

    for (auto const& ref : map->GetPlayers())
    {
        Player* player = ref.getSource();
        if (!player || !player->IsInWorld())
        {
            continue;
        }

        bool isBot = IsBotPlayer(player);
        bool isGM = player->IsGameMaster();

        if (isBot)
        {
            if (!botOwner || botOwner->GetLevel() < player->GetLevel())
            {
                botOwner = player;
            }
        }
        else if (isGM)
        {
            if (!realGMOwner || realGMOwner->GetLevel() < player->GetLevel())
            {
                realGMOwner = player;
            }
        }
        else
        {
            if (!realNonGMOwner || realNonGMOwner->GetLevel() < player->GetLevel())
            {
                realNonGMOwner = player;
            }
        }
    }

    if (sItemScalingConfig->RealPlayersOnly)
    {
        if (realNonGMOwner && realGMOwner && sItemScalingConfig->IncludeGameMasters)
        {
            return realGMOwner->GetLevel() > realNonGMOwner->GetLevel() ? realGMOwner : realNonGMOwner;
        }
        if (realNonGMOwner)
        {
            return realNonGMOwner;
        }
        if (realGMOwner && sItemScalingConfig->IncludeGameMasters)
        {
            return realGMOwner;
        }
        return botOwner;
    }

    Player* best = realNonGMOwner;
    if (botOwner && (!best || botOwner->GetLevel() > best->GetLevel()))
    {
        best = botOwner;
    }
    if (realGMOwner && sItemScalingConfig->IncludeGameMasters && (!best || realGMOwner->GetLevel() > best->GetLevel()))
    {
        best = realGMOwner;
    }
    return best;
}

static uint8 ResolveEffectiveCreatureLevel(
    Map const* map,
    uint8 playerLevel,
    Creature const* creature,
    CreatureInfo const* cInfo)
{
    if (creature)
    {
        uint8 liveLevel = creature->GetLevel();
        if (cInfo)
        {
            if (liveLevel != cInfo->level_max && liveLevel > 0)
            {
                return liveLevel;
            }
        }
        else if (liveLevel > 0)
        {
            return liveLevel;
        }
    }

    uint8 bossOffset = 0;
    if (map)
    {
        bool isRaidBoss = false;
        bool isDungeonBoss = false;

        if (creature)
        {
            isRaidBoss = map->IsRaid() && (creature->IsWorldBoss() || (cInfo && (cInfo->rank >= CREATURE_ELITE_WORLDBOSS || (cInfo->flags_extra & CREATURE_FLAG_EXTRA_INSTANCE_BIND))));
            isDungeonBoss = map->IsDungeon() && (creature->IsWorldBoss() || (cInfo && cInfo->rank >= CREATURE_ELITE_ELITE));
        }
        else if (cInfo)
        {
            isRaidBoss = map->IsRaid() && (cInfo->rank >= CREATURE_ELITE_WORLDBOSS ||
                         (cInfo->flags_extra & CREATURE_FLAG_EXTRA_INSTANCE_BIND));
            isDungeonBoss = map->IsDungeon() && (cInfo->rank >= CREATURE_ELITE_ELITE ||
                            (cInfo->flags_extra & CREATURE_FLAG_EXTRA_INSTANCE_BIND));
        }

        if (isRaidBoss)
        {
            uint32 raidCeil = sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.Raids", 3);
            bossOffset = static_cast<uint8>(raidCeil > 0 ? raidCeil : 3);
        }
        else if (isDungeonBoss)
        {
            uint32 dungCeil = sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.Dungeons", 2);
            bossOffset = static_cast<uint8>(dungCeil > 0 ? dungCeil : 2);
        }
    }

    if (creature)
    {
        uint8 liveLevel = creature->GetLevel();
        if (cInfo && cInfo->level_max >= playerLevel)
        {
            return liveLevel;
        }
    }

    return playerLevel + bossOffset;
}

bool ItemScalingLootScript::ResolveTargetLevels(
    Map const* map,
    Player const* lootOwner,
    CreatureInfo const* sourceOverride,
    Creature const* creature,
    uint8& outRequestedTarget,
    uint8& outBracketedTarget,
    uint8& outHighestRealPlayerLevel,
    bool prewarm,
    ItemScalingTarget::Input* outTargetInput)
{
    if (!sItemScalingConfig->Enable || !map || !lootOwner)
    {
        return false;
    }

    if (!IsEligibleInstanceMap(map))
    {
        return false;
    }

    uint8 highestRealPlayerLevel = GetHighestEligibleRealPlayerLevel(map);
    if (highestRealPlayerLevel == 0)
    {
        return false;
    }

    if (highestRealPlayerLevel < sItemScalingConfig->MinLevel ||
        highestRealPlayerLevel > sItemScalingConfig->MaxLevel)
    {
        return false;
    }

    uint8 cMin = 0;
    uint8 cSrc = 0;
    uint8 cMax = 0;
    CreatureInfo const* cInfo = nullptr;

    if (creature)
    {
        if (!IsValidDropSource(creature))
        {
            return false;
        }

        cInfo = creature->GetCreatureInfo();
        if (cInfo)
        {
            cMin = cInfo->level_min > 0 ? cInfo->level_min : 1;
            cSrc = cInfo->level_max > 0 ? cInfo->level_max : cMin;
        }
    }

    if (sourceOverride)
    {
        cInfo = sourceOverride;
        cMin = sourceOverride->level_min > 0 ? sourceOverride->level_min : 1;
        cSrc = sourceOverride->level_max > 0 ? sourceOverride->level_max : cMin;
    }

    if (cSrc == 0)
    {
        cSrc = (creature ? creature->GetLevel() : (map->IsRaid() ? 60 : 20));
        cMin = cSrc;
    }
    if (cMax == 0 || cMax < cSrc)
    {
        cMax = cSrc;
    }

    uint8 baseFloor = sItemScalingConfig->GetDynamicFloor(map);
    uint8 baseCeiling = sItemScalingConfig->GetDynamicCeiling(map);

    int8 floorDelta = 0;
    int8 ceilingDelta = 0;

    if (!prewarm)
    {
        if (sItemScalingConfig->FloorVarianceEnable)
        {
            floorDelta = ItemScalingConfig::RollVarianceDelta(
                sItemScalingConfig->GetDynamicFloorVarianceWeights(map));
        }

        if (sItemScalingConfig->CeilingVarianceEnable)
        {
            ceilingDelta = ItemScalingConfig::RollVarianceDelta(
                sItemScalingConfig->GetDynamicCeilingVarianceWeights(map));
        }
    }

    uint8 effectiveFloor = static_cast<uint8>(std::clamp<int32>(
        static_cast<int32>(baseFloor) + floorDelta, 0, 80));
    uint8 effectiveCeiling = static_cast<uint8>(std::clamp<int32>(
        static_cast<int32>(baseCeiling) + ceilingDelta, 0, 80));

    ItemScalingTarget::Input targetInput;
    targetInput.playerLevel = highestRealPlayerLevel;
    targetInput.creatureMinLevel = cMin;
    targetInput.creatureSourceLevel = cSrc;
    targetInput.instanceMaxLevel = cMax;
    targetInput.observedCreatureLevel = ResolveEffectiveCreatureLevel(map, highestRealPlayerLevel, creature, cInfo);
    targetInput.floor = effectiveFloor;
    targetInput.ceiling = effectiveCeiling;
    targetInput.minLevel = sItemScalingConfig->MinLevel;
    targetInput.maxLevel = sItemScalingConfig->MaxLevel;
    targetInput.dynamic = (sItemScalingConfig->Method == SCALING_METHOD_DYNAMIC);
    targetInput.hasCreature = (creature != nullptr || sourceOverride != nullptr);
    targetInput.realPlayersOnly = sItemScalingConfig->RealPlayersOnly;

    outRequestedTarget = ItemScalingTarget::Resolve(targetInput);
    outBracketedTarget = ItemScalingSafety::Bracket(outRequestedTarget, sItemScalingConfig->MinLevel,
        sItemScalingConfig->MaxLevel, sItemScalingConfig->BracketStep);
    outHighestRealPlayerLevel = highestRealPlayerLevel;

    if (outTargetInput)
    {
        *outTargetInput = targetInput;
    }

    return true;
}

void ItemScalingLootScript::PrepareLoot(Loot* loot, Player* lootOwner, Creature const* creature,
    CreatureInfo const* sourceOverride, bool prewarm)
{
    if (!sItemScalingConfig->Enable || !loot || !lootOwner)
    {
        return;
    }

    Map* map = lootOwner->GetMap();
    if (!IsEligibleInstanceMap(map))
    {
        return;
    }

    if (!prewarm)
    {
        for (auto const& itm : loot->items)
        {
            if (sItemScalingRegistry->IsSynthetic(itm.itemid))
            {
                return;
            }
        }
        sItemScalingLive->BeginLoot(*loot, *lootOwner);
    }

    uint8 requestedTarget = 0;
    uint8 lTarget = 0;
    uint8 highestRealPlayerLevel = 0;
    ItemScalingTarget::Input baseTargetInput;
    if (!ResolveTargetLevels(map, lootOwner, sourceOverride, creature, requestedTarget, lTarget, highestRealPlayerLevel, prewarm, &baseTargetInput))
    {
        return;
    }

    if (sItemScalingConfig->Debug && !prewarm)
    {
        char const* rawMapName = map->GetMapName();
        std::string mapName = rawMapName ? rawMapName : "Dungeon";
        sLog.outString("[ItemScaling] Map %u ('%s') - Player %s (H: %u) - Mode: %s -> Target Level: %u (Requested: %u)",
            map->GetId(), mapName.c_str(), lootOwner->GetName(), highestRealPlayerLevel,
            sItemScalingConfig->Method == SCALING_METHOD_DYNAMIC ? "dynamic" : "fixed",
            lTarget, requestedTarget);
    }

    for (std::size_t i = 0; i < loot->items.size(); ++i)
    {
        LootItem& item = loot->items[i];
        if (item.needs_quest)
        {
            continue;
        }

        if (sItemScalingRegistry->IsSynthetic(item.itemid) || sItemScalingLive->IsReserved(item.itemid))
        {
            continue;
        }

        ItemPrototype const* baseProto = sObjectMgr.GetItemPrototype(item.itemid);
        if (!baseProto || !ItemScalingFormula::IsScalableEquipment(baseProto))
        {
            continue;
        }

        if (baseProto->StartQuest != 0 || baseProto->ScriptId != 0)
        {
            continue;
        }

        if (!sItemScalingConfig->ScaleUniqueItems &&
            (baseProto->MaxCount != 0 || (baseProto->Flags & ITEM_FLAG_UNIQUE_EQUIPPED)))
        {
            continue;
        }

        if (!sItemScalingConfig->IsQualityEnabled(baseProto->Quality))
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Skipped item %u '%s' (Quality %u not enabled)",
                    baseProto->ItemId, baseProto->Name1.c_str(), baseProto->Quality);
            }
            continue;
        }

        if (sItemScalingConfig->IsItemExcluded(baseProto->ItemId))
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Skipped item %u '%s' (Item ID explicitly excluded)",
                    baseProto->ItemId, baseProto->Name1.c_str());
            }
            continue;
        }

        uint8 effectiveRequested = requestedTarget;
        uint8 effectiveTarget = lTarget;

        if (sItemScalingConfig->VarianceScope == 1 && !prewarm &&
            (sItemScalingConfig->FloorVarianceEnable || sItemScalingConfig->CeilingVarianceEnable))
        {
            uint8 bFloor = sItemScalingConfig->GetDynamicFloor(map);
            uint8 bCeil = sItemScalingConfig->GetDynamicCeiling(map);
            int8 fDelta = sItemScalingConfig->FloorVarianceEnable
                ? ItemScalingConfig::RollVarianceDelta(sItemScalingConfig->GetDynamicFloorVarianceWeights(map))
                : 0;
            int8 cDelta = sItemScalingConfig->CeilingVarianceEnable
                ? ItemScalingConfig::RollVarianceDelta(sItemScalingConfig->GetDynamicCeilingVarianceWeights(map))
                : 0;

            ItemScalingTarget::Input itemInput = baseTargetInput;
            itemInput.floor = static_cast<uint8>(std::clamp<int32>(static_cast<int32>(bFloor) + fDelta, 0, 80));
            itemInput.ceiling = static_cast<uint8>(std::clamp<int32>(static_cast<int32>(bCeil) + cDelta, 0, 80));

            effectiveRequested = ItemScalingTarget::Resolve(itemInput);
            effectiveTarget = ItemScalingSafety::Bracket(effectiveRequested, sItemScalingConfig->MinLevel,
                sItemScalingConfig->MaxLevel, sItemScalingConfig->BracketStep);
        }

        uint8 origRefLevel = ItemScalingFormula::GetNativeReferenceLevel(baseProto);

        if (sItemScalingConfig->PreserveNativeLoot &&
            ItemScalingFormula::IsNativeTargetMatch(baseProto, effectiveRequested, effectiveTarget, highestRealPlayerLevel))
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Preserved native item %u '%s' (Native level %u matches target %u/bracket %u/player %u)",
                    baseProto->ItemId, baseProto->Name1.c_str(), origRefLevel, effectiveRequested, effectiveTarget, highestRealPlayerLevel);
            }
            continue;
        }

        if (!sItemScalingConfig->ScaleDown && effectiveTarget < origRefLevel)
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Skipped item %u '%s' (ScaleDown disabled: lTarget %u < origRef %u)",
                    baseProto->ItemId, baseProto->Name1.c_str(), effectiveTarget, origRefLevel);
            }
            continue;
        }
        if (!sItemScalingConfig->ScaleUp && effectiveTarget > origRefLevel)
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Skipped item %u '%s' (ScaleUp disabled: lTarget %u > origRef %u)",
                    baseProto->ItemId, baseProto->Name1.c_str(), effectiveTarget, origRefLevel);
            }
            continue;
        }

        uint16 targetIlvl = sItemScalingBaseline->CalculateTargetItemLevel(baseProto, effectiveTarget, origRefLevel);
        if (targetIlvl == 0 || (targetIlvl == baseProto->ItemLevel && effectiveTarget == origRefLevel))
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Item %u '%s' baseline ilvl %u matches target %u (No stat delta)",
                    baseProto->ItemId, baseProto->Name1.c_str(), baseProto->ItemLevel, targetIlvl);
            }
            continue;
        }

        bool const hasRandomProps = (baseProto->RandomProperty != 0);
        if (hasRandomProps && sItemScalingConfig->RandomSuffixMode == RandomSuffixScalingMode::Skip)
        {
            continue;
        }

        int32 randomPropId = 0;
        if (hasRandomProps && sItemScalingConfig->RandomSuffixMode == RandomSuffixScalingMode::Bake)
        {
            randomPropId = item.randomPropertyId;
            if (randomPropId == 0)
            {
                if (prewarm)
                {
                    continue;
                }
                randomPropId = Item::GenerateItemRandomPropertyId(baseProto->ItemId);
            }
            if (randomPropId == 0 || !ItemScalingFormula::CanBakeRandomProperty(*baseProto, randomPropId))
            {
                if (sItemScalingConfig->Debug && !prewarm)
                {
                    sLog.outString("[ItemScaling] Skipped item %u '%s' (Random suffix %d cannot be baked)",
                        baseProto->ItemId, baseProto->Name1.c_str(), randomPropId);
                }
                continue;
            }
        }

        if (sItemScalingConfig->Debug && !prewarm)
        {
            sLog.outString("[ItemScaling] Scaling item %u '%s' (Native Lv %u, Ilvl %u) -> Target Level %u (Ilvl %u)",
                baseProto->ItemId, baseProto->Name1.c_str(), origRefLevel, baseProto->ItemLevel, effectiveTarget, targetIlvl);
        }

        uint32 variantEntry = sItemScalingRegistry->FindOrRequestVariant(
            baseProto,
            effectiveTarget,
            targetIlvl,
            sItemScalingConfig->FormulaVersion,
            highestRealPlayerLevel,
            randomPropId
        );

        if (variantEntry != 0 && variantEntry != item.itemid)
        {
            if (sItemScalingConfig->Debug && !prewarm)
            {
                sLog.outString("[ItemScaling] Scaled loot item %u -> variant %u for '%s'",
                    item.itemid, variantEntry, baseProto->Name1.c_str());
            }
            item.itemid = variantEntry;
            if (randomPropId != 0)
            {
                item.randomPropertyId = 0;
            }
        }
    }
}

namespace
{
    struct ActiveLootGenerationContext
    {
        Loot const* loot{nullptr};
        LootStore const* store{nullptr};
        Player const* lootOwner{nullptr};
        WorldObject const* looted{nullptr};
        bool levelsResolved{false};
        bool eligible{false};
        uint8 requestedTarget{0};
        uint8 bracketedTarget{0};
        uint8 highestRealPlayerLevel{0};
        ItemScalingTarget::Input baseTargetInput{};
    };

    thread_local ActiveLootGenerationContext tActiveLootContext;
}

void ItemScalingLootScript::ScaleLootStoreItem(LootStoreItem& storeItem, Loot& loot, LootStore const* store,
    Player const* lootOwnerOverride, WorldObject const* lootedOverride)
{
    if (!sItemScalingConfig->Enable || storeItem.needs_quest || storeItem.mincountOrRef <= 0 || storeItem.itemid == 0)
    {
        return;
    }

    if (sItemScalingRegistry->IsSynthetic(storeItem.itemid) || sItemScalingLive->IsReserved(storeItem.itemid))
    {
        return;
    }

    WorldObject const* target = lootedOverride ? lootedOverride : loot.GetLootTarget();

    if (store != nullptr)
    {
        bool const isCreatureLoot = (store == &LootTemplates_Creature);
        bool const isGameObjectLoot = (store == &LootTemplates_Gameobject);
        bool const isItemContainerLoot = (store == &LootTemplates_Item);

        if (!isCreatureLoot && !isGameObjectLoot && !isItemContainerLoot)
        {
            return;
        }
        if ((isGameObjectLoot || isItemContainerLoot) && !sItemScalingConfig->ScaleChests)
        {
            return;
        }
    }
    else
    {
        if (!target)
        {
            return;
        }
        if (target->GetTypeId() == TYPEID_GAMEOBJECT)
        {
            if (!sItemScalingConfig->ScaleChests)
            {
                return;
            }
        }
        else if (target->GetTypeId() != TYPEID_UNIT)
        {
            return;
        }
    }

    if (target && target->GetTypeId() == TYPEID_GAMEOBJECT)
    {
        GameObject const* go = static_cast<GameObject const*>(target);
        if (go->GetGoType() != GAMEOBJECT_TYPE_CHEST)
        {
            return;
        }
    }

    Creature const* creature = (target && target->GetTypeId() == TYPEID_UNIT)
        ? static_cast<Creature const*>(target) : nullptr;

    Map const* map = target ? target->FindMap() : (lootOwnerOverride ? lootOwnerOverride->FindMap() : nullptr);
    if (!IsEligibleInstanceMap(map))
    {
        return;
    }

    Player const* owner = lootOwnerOverride ? lootOwnerOverride : GetEligibleOwner(map);
    if (!owner)
    {
        return;
    }

    ItemPrototype const* baseProto = sObjectMgr.GetItemPrototype(storeItem.itemid);
    if (!baseProto || !ItemScalingFormula::IsScalableEquipment(baseProto))
    {
        return;
    }

    if (baseProto->StartQuest != 0 || baseProto->ScriptId != 0)
    {
        return;
    }

    if (!sItemScalingConfig->ScaleUniqueItems &&
        (baseProto->MaxCount != 0 || (baseProto->Flags & ITEM_FLAG_UNIQUE_EQUIPPED)))
    {
        return;
    }

    if (!sItemScalingConfig->IsQualityEnabled(baseProto->Quality))
    {
        if (sItemScalingConfig->Debug)
        {
            sLog.outString("[ItemScaling] Skipped item %u '%s' (Quality %u not enabled)",
                baseProto->ItemId, baseProto->Name1.c_str(), baseProto->Quality);
        }
        return;
    }

    if (sItemScalingConfig->IsItemExcluded(baseProto->ItemId))
    {
        if (sItemScalingConfig->Debug)
        {
            sLog.outString("[ItemScaling] Skipped item %u '%s' (Item ID explicitly excluded)",
                baseProto->ItemId, baseProto->Name1.c_str());
        }
        return;
    }

    uint8 requestedTarget = 0;
    uint8 lTarget = 0;
    uint8 highestRealPlayerLevel = 0;
    ItemScalingTarget::Input baseTargetInput{};

    bool const useCachedContext = (tActiveLootContext.loot == &loot);
    if (useCachedContext)
    {
        if (!tActiveLootContext.levelsResolved)
        {
            tActiveLootContext.levelsResolved = true;
            tActiveLootContext.eligible = ResolveTargetLevels(
                map, owner, nullptr, creature,
                tActiveLootContext.requestedTarget,
                tActiveLootContext.bracketedTarget,
                tActiveLootContext.highestRealPlayerLevel,
                false,
                &tActiveLootContext.baseTargetInput);
        }
        if (!tActiveLootContext.eligible)
        {
            return;
        }
        requestedTarget = tActiveLootContext.requestedTarget;
        lTarget = tActiveLootContext.bracketedTarget;
        highestRealPlayerLevel = tActiveLootContext.highestRealPlayerLevel;
        baseTargetInput = tActiveLootContext.baseTargetInput;
    }
    else
    {
        if (!ResolveTargetLevels(map, owner, nullptr, creature, requestedTarget, lTarget, highestRealPlayerLevel, false, &baseTargetInput))
        {
            return;
        }
    }

    uint8 effectiveRequested = requestedTarget;
    uint8 effectiveTarget = lTarget;

    if (sItemScalingConfig->VarianceScope == 1 &&
        (sItemScalingConfig->FloorVarianceEnable || sItemScalingConfig->CeilingVarianceEnable))
    {
        uint8 bFloor = sItemScalingConfig->GetDynamicFloor(map);
        uint8 bCeil = sItemScalingConfig->GetDynamicCeiling(map);
        int8 fDelta = sItemScalingConfig->FloorVarianceEnable
            ? ItemScalingConfig::RollVarianceDelta(sItemScalingConfig->GetDynamicFloorVarianceWeights(map))
            : 0;
        int8 cDelta = sItemScalingConfig->CeilingVarianceEnable
            ? ItemScalingConfig::RollVarianceDelta(sItemScalingConfig->GetDynamicCeilingVarianceWeights(map))
            : 0;

        ItemScalingTarget::Input itemInput = baseTargetInput;
        itemInput.floor = static_cast<uint8>(std::clamp<int32>(static_cast<int32>(bFloor) + fDelta, 0, 80));
        itemInput.ceiling = static_cast<uint8>(std::clamp<int32>(static_cast<int32>(bCeil) + cDelta, 0, 80));

        effectiveRequested = ItemScalingTarget::Resolve(itemInput);
        effectiveTarget = ItemScalingSafety::Bracket(effectiveRequested, sItemScalingConfig->MinLevel,
            sItemScalingConfig->MaxLevel, sItemScalingConfig->BracketStep);
    }

    uint8 origRefLevel = ItemScalingFormula::GetNativeReferenceLevel(baseProto);

    if (sItemScalingConfig->PreserveNativeLoot &&
        ItemScalingFormula::IsNativeTargetMatch(baseProto, effectiveRequested, effectiveTarget, highestRealPlayerLevel))
    {
        if (sItemScalingConfig->Debug)
        {
            sLog.outString("[ItemScaling] Preserved native item %u '%s' (Native level %u matches target %u/bracket %u/player %u)",
                baseProto->ItemId, baseProto->Name1.c_str(), origRefLevel, effectiveRequested, effectiveTarget, highestRealPlayerLevel);
        }
        return;
    }

    if (!sItemScalingConfig->ScaleDown && effectiveTarget < origRefLevel)
    {
        return;
    }
    if (!sItemScalingConfig->ScaleUp && effectiveTarget > origRefLevel)
    {
        return;
    }

    uint16 targetIlvl = sItemScalingBaseline->CalculateTargetItemLevel(baseProto, effectiveTarget, origRefLevel);
    if (targetIlvl == 0 || (targetIlvl == baseProto->ItemLevel && effectiveTarget == origRefLevel))
    {
        return;
    }

    bool const hasRandomProps = (baseProto->RandomProperty != 0);
    if (hasRandomProps && sItemScalingConfig->RandomSuffixMode == RandomSuffixScalingMode::Skip)
    {
        return;
    }

    int32 randomPropId = 0;
    if (hasRandomProps && sItemScalingConfig->RandomSuffixMode == RandomSuffixScalingMode::Bake)
    {
        randomPropId = Item::GenerateItemRandomPropertyId(baseProto->ItemId);
        if (randomPropId == 0 || !ItemScalingFormula::CanBakeRandomProperty(*baseProto, randomPropId))
        {
            return;
        }
    }

    uint32 variantEntry = sItemScalingRegistry->FindOrRequestVariant(
        baseProto,
        effectiveTarget,
        targetIlvl,
        sItemScalingConfig->FormulaVersion,
        highestRealPlayerLevel,
        randomPropId
    );

    if (variantEntry != 0 && variantEntry != storeItem.itemid)
    {
        if (sItemScalingConfig->Debug)
        {
            sLog.outString("[ItemScaling] Intercepted loot item %u '%s' -> variant %u (Target Lv %u, Ilvl %u)",
                storeItem.itemid, baseProto->Name1.c_str(), variantEntry, effectiveTarget, targetIlvl);
        }
        storeItem.itemid = variantEntry;
    }
}

namespace
{
    struct CreatureDeathKey
    {
        uint32 mapId{0};
        uint32 instanceId{0};
        uint64 rawGuid{0};
        Loot const* lootPtr{nullptr};

        bool operator==(CreatureDeathKey const& other) const
        {
            return mapId == other.mapId &&
                   instanceId == other.instanceId &&
                   rawGuid == other.rawGuid &&
                   lootPtr == other.lootPtr;
        }
    };

    struct CreatureDeathKeyHash
    {
        std::size_t operator()(CreatureDeathKey const& k) const noexcept
        {
            std::size_t h = std::hash<uint32>{}(k.mapId);
            auto combine = [&h](std::size_t val)
            {
                h ^= val + 0x9e3779b9 + (h << 6) + (h >> 2);
            };
            combine(std::hash<uint32>{}(k.instanceId));
            combine(std::hash<uint64>{}(k.rawGuid));
            combine(std::hash<Loot const*>{}(k.lootPtr));
            return h;
        }
    };

    std::mutex sPreparedCreatureDeathsMutex;
    std::unordered_set<CreatureDeathKey, CreatureDeathKeyHash> sPreparedCreatureDeaths;

    CreatureDeathKey MakeCreatureDeathKey(Map const* map, Creature const* creature)
    {
        return CreatureDeathKey{
            map->GetId(),
            map->GetInstanceId(),
            creature->GetObjectGuid().GetRawValue(),
            &creature->loot
        };
    }

    class ItemScalingUniversalLootScript : public LootScript
    {
    public:
        ItemScalingUniversalLootScript() : LootScript("ItemScalingUniversalLootScript") {}

        bool OnBeforeLootGenerated(Loot& loot, uint32 /*lootId*/, LootTemplate const& /*lootTemplate*/,
            LootStore const& lootStore, Player const* lootOwner, bool /*personal*/, bool /*noEmptyError*/,
            WorldObject const* looted) override
        {
            tActiveLootContext = ActiveLootGenerationContext{};
            tActiveLootContext.loot = &loot;
            tActiveLootContext.store = &lootStore;
            tActiveLootContext.lootOwner = lootOwner;
            tActiveLootContext.looted = looted;

            if (lootOwner)
            {
                sItemScalingLive->BeginLoot(loot, *lootOwner);
            }

            return false; // Let core run normal template processing; each item is intercepted in OnBeforeLootItemAdded.
        }

        void OnBeforeLootItemAdded(LootStoreItem& storeItem, Loot& loot) override
        {
            if (tActiveLootContext.loot == &loot)
            {
                ItemScalingLootScript::ScaleLootStoreItem(
                    storeItem, loot,
                    tActiveLootContext.store,
                    tActiveLootContext.lootOwner,
                    tActiveLootContext.looted);
            }
            else
            {
                ItemScalingLootScript::ScaleLootStoreItem(storeItem, loot);
            }
        }
    };

    class ItemScalingUnitScript : public UnitScript
    {
    public:
        ItemScalingUnitScript() : UnitScript("ItemScalingUnitScript", {UNITHOOK_ON_UNIT_DEATH}) {}

        void OnUnitDeath(Unit* unit, Unit* killer) override
        {
            if (!unit || unit->GetTypeId() != TYPEID_UNIT)
            {
                return;
            }

            Creature* creature = static_cast<Creature*>(unit);
            if (!creature->IsInWorld())
            {
                return;
            }

            Map* map = creature->GetMap();
            if (!map || !map->IsDungeon() || map->IsBattleGround())
            {
                return;
            }

            // Erase any entry recorded during OnCreatureKill for this death so
            // subsequent respawns of the same creature are never skipped.
            bool alreadyPrepared = false;
            {
                CreatureDeathKey key = MakeCreatureDeathKey(map, creature);
                std::lock_guard<std::mutex> lock(sPreparedCreatureDeathsMutex);
                alreadyPrepared = (sPreparedCreatureDeaths.erase(key) > 0);
            }

            if (alreadyPrepared || creature->loot.empty())
            {
                return;
            }

            Player* owner = nullptr;
            if (killer)
            {
                owner = killer->GetCharmerOrOwnerPlayerOrPlayerItself();
            }
            if (!owner && creature->GetLootRecipient())
            {
                owner = creature->GetLootRecipient();
            }
            if (!owner)
            {
                owner = ItemScalingLootScript::GetEligibleOwner(map);
            }

            if (owner)
            {
                ItemScalingLootScript::PrepareLoot(&creature->loot, owner, creature);
            }
        }
    };

    class ItemScalingSessionScript : public WorldSessionScript
    {
    public:
        explicit ItemScalingSessionScript(WorldSession* session) : m_session(session) {}

        void OnLoot(ObjectGuid /*guid*/, LootType /*lootType*/) override
        {
            // Chest loot is already scaled once during Loot::FillLoot via ItemScalingUniversalLootScript::OnBeforeLootItemAdded.
            // Re-evaluating on OnLoot would re-roll variance when a second player reopens the same chest.
        }

    private:
        WorldSession* m_session;
    };

    class ItemScalingPlayerScript : public PlayerScript
    {
    public:
        ItemScalingPlayerScript() : PlayerScript("ItemScalingPlayerScript", {
            PLAYERHOOK_ON_CREATURE_KILL,
            PLAYERHOOK_ON_LOGIN,
            PLAYERHOOK_ON_LOGOUT
        }) {}

        void OnCreatureKill(Player* killer, Creature* killed) override
        {
            if (!killer || !killed || killed->loot.empty())
            {
                return;
            }

            Map* map = killer->GetMap();
            if (!map || !map->IsDungeon() || map->IsBattleGround())
            {
                return;
            }

            // RewardGroupAtKill fires OnCreatureKill once per group member while
            // the creature is still ALIVE (before SetDeathState(JUST_DIED) and
            // OnUnitDeath in Unit::DealDamage). Deduplicate across those
            // callbacks; OnUnitDeath clears the key at the end of the death.
            if (killed->GetDeathState() == ALIVE)
            {
                CreatureDeathKey key = MakeCreatureDeathKey(map, killed);
                std::lock_guard<std::mutex> lock(sPreparedCreatureDeathsMutex);
                if (!sPreparedCreatureDeaths.insert(key).second)
                {
                    return;
                }
            }

            ItemScalingLootScript::PrepareLoot(&killed->loot, killer, killed);
        }

        void OnLogin(Player* player) override
        {
            if (player && player->GetSession())
            {
                if (!player->GetSession()->GetScriptByName("ItemScalingSessionScript"))
                {
                    player->GetSession()->AddScript("ItemScalingSessionScript", new ItemScalingSessionScript(player->GetSession()));
                }
            }
        }

        void OnLogout(Player* player) override
        {
            if (player && player->GetSession())
            {
                WorldSessionScript* script = player->GetSession()->GetScriptByName("ItemScalingSessionScript");
                if (script)
                {
                    player->GetSession()->scripts.erase("ItemScalingSessionScript");
                    delete script;
                }
            }
        }
    };
}

void AddItemScalingLootScripts()
{
    new ItemScalingUniversalLootScript();
    new ItemScalingUnitScript();
    new ItemScalingPlayerScript();
}
