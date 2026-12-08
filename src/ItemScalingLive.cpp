/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#include "ItemScalingLive.h"
#include "ItemScalingBaseline.h"
#include "ItemScalingConfig.h"
#include "ItemScalingFormula.h"
#include "ItemScalingIdentity.h"
#include "ItemScalingLootScript.h"
#include "ItemScalingRegistry.h"
#include "ItemScalingSafety.h"
#include "ItemScalingSnapshot.h"
#include "Chat/Chat.h"
#include "Creature.h"
#include "GameObject.h"
#include "Group.h"
#include "Log.h"
#include "LootMgr.h"
#include "Maps/Map.h"
#include "Maps/MapManager.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Protocol/Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "ScriptObjects.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "Database/DatabaseEnv.h"
#include "Database/QueryResult.h"
#include "Database/DBCStores.h"
#include "Database/SQLStorages.h"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <functional>
#include <locale>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    char const* const SlotTable = "mod_item_level_scaling_slot";
    char const* const SnapshotTable = "mod_item_level_scaling_staged_item";
    char const* const MappingTable = "mod_item_level_scaling_staged_variant";
    char const* const PlaceholderName = "ItemScaling reserved";

    struct SourceKey
    {
        uint32 map{0};
        uint32 instance{0};
        ObjectGuid guid;

        bool operator<(SourceKey const& other) const
        {
            return std::tie(map, instance, guid) < std::tie(other.map, other.instance, other.guid);
        }
    };

    SourceKey MakeSourceKey(Player const& owner, ObjectGuid guid)
    {
        return {owner.GetMapId(), owner.GetInstanceId(), guid};
    }

    std::string BuildStagedMappingSql(ItemPrototype const& item, ItemScalingIdentity const& identity,
        VariantKey const& key, bool preserveNonZeroStats)
    {
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << "INSERT INTO " << MappingTable
            << " (variant_entry,base_entry,target_effective_level,target_item_level,formula_version,"
            << "generator_revision,required_level,random_property_id,base_class,base_subclass,"
            << "base_sound_override_subclass,base_material,base_displayid,base_inventory_type,base_sheath,"
            << "preserve_nonzero_stats) VALUES ("
            << item.ItemId << ','
            << key.baseEntry << ','
            << uint32(key.targetEffectiveLevel) << ','
            << uint32(key.targetItemLevel) << ','
            << uint32(key.formulaVersion) << ','
            << uint32(key.generatorRevision) << ','
            << uint32(key.requiredLevel) << ','
            << key.randomPropertyId << ','
            << identity.itemClass << ','
            << identity.subClass << ','
            << -1 << ','
            << identity.material << ','
            << identity.displayId << ','
            << identity.inventoryType << ','
            << identity.sheath << ','
            << uint32(preserveNonZeroStats ? 1 : 0) << ')';
        return oss.str();
    }

    bool IsPlaceholderPrototype(ItemPrototype const* proto)
    {
        if (!proto)
        {
            return false;
        }
        if (proto->Name1 != PlaceholderName || proto->Class != ITEM_CLASS_JUNK || proto->SubClass != 0 ||
            proto->InventoryType != 0 || proto->ItemLevel != 0 || proto->RequiredLevel != 0 ||
            proto->RandomProperty != 0)
        {
            return false;
        }
        for (uint32 i = 0; i < MAX_ITEM_PROTO_STATS; ++i)
        {
            if (proto->ItemStat[i].ItemStatValue != 0)
            {
                return false;
            }
        }
        return true;
    }

    // Read complete 130-column Turtle WoW item_template rows from staging so promoted entries
    // can be hydrated in-place into ObjectMgr's pre-loaded ItemPrototype map on the same boot.
    bool LoadStagedItemsFromDB(std::vector<ItemPrototype>& outItems)
    {
        outItems.clear();
        QueryResult* result = WorldDatabase.Query(
            "SELECT `entry`, `class`, `subclass`, `name`, `description`, `display_id`, `quality`, `flags`, "
            "`buy_count`, `buy_price`, `sell_price`, `inventory_type`, `allowable_class`, `allowable_race`, "
            "`item_level`, `required_level`, `required_skill`, `required_skill_rank`, `required_spell`, "
            "`required_honor_rank`, `required_city_rank`, `required_reputation_faction`, `required_reputation_rank`, "
            "`max_count`, `stackable`, `container_slots`, "
            "`stat_type1`, `stat_value1`, `stat_type2`, `stat_value2`, `stat_type3`, `stat_value3`, "
            "`stat_type4`, `stat_value4`, `stat_type5`, `stat_value5`, `stat_type6`, `stat_value6`, "
            "`stat_type7`, `stat_value7`, `stat_type8`, `stat_value8`, `stat_type9`, `stat_value9`, "
            "`stat_type10`, `stat_value10`, "
            "`delay`, `range_mod`, `ammo_type`, "
            "`dmg_min1`, `dmg_max1`, `dmg_type1`, `dmg_min2`, `dmg_max2`, `dmg_type2`, "
            "`dmg_min3`, `dmg_max3`, `dmg_type3`, `dmg_min4`, `dmg_max4`, `dmg_type4`, "
            "`dmg_min5`, `dmg_max5`, `dmg_type5`, "
            "`block`, `armor`, `holy_res`, `fire_res`, `nature_res`, `frost_res`, `shadow_res`, `arcane_res`, "
            "`spellid_1`, `spelltrigger_1`, `spellcharges_1`, `spellppmrate_1`, `spellcooldown_1`, `spellcategory_1`, `spellcategorycooldown_1`, "
            "`spellid_2`, `spelltrigger_2`, `spellcharges_2`, `spellppmrate_2`, `spellcooldown_2`, `spellcategory_2`, `spellcategorycooldown_2`, "
            "`spellid_3`, `spelltrigger_3`, `spellcharges_3`, `spellppmrate_3`, `spellcooldown_3`, `spellcategory_3`, `spellcategorycooldown_3`, "
            "`spellid_4`, `spelltrigger_4`, `spellcharges_4`, `spellppmrate_4`, `spellcooldown_4`, `spellcategory_4`, `spellcategorycooldown_4`, "
            "`spellid_5`, `spelltrigger_5`, `spellcharges_5`, `spellppmrate_5`, `spellcooldown_5`, `spellcategory_5`, `spellcategorycooldown_5`, "
            "`bonding`, `page_text`, `page_language`, `page_material`, `start_quest`, `lock_id`, `material`, `sheath`, "
            "`random_property`, `set_id`, `max_durability`, `area_bound`, `map_bound`, `duration`, `bag_family`, "
            "`disenchant_id`, `food_type`, `min_money_loot`, `max_money_loot`, `wrapped_gift`, `extra_flags`, "
            "`other_team_entry`, `script_name` "
            "FROM `mod_item_level_scaling_staged_item`");
        if (!result)
        {
            return false;
        }

        outItems.reserve(static_cast<std::size_t>(result->GetRowCount()));
        do
        {
            Field* fields = result->Fetch();
            ItemPrototype item{};
            item.ItemId = fields[0].GetUInt32();
            item.Class = fields[1].GetUInt8();
            item.SubClass = fields[2].GetUInt8();
            item.Name1 = fields[3].GetCppString();
            item.Description = fields[4].GetCppString();
            item.DisplayInfoID = fields[5].GetUInt32();
            item.Quality = fields[6].GetUInt8();
            item.Flags = fields[7].GetUInt32();
            item.BuyCount = fields[8].GetUInt8();
            item.BuyPrice = fields[9].GetUInt32();
            item.SellPrice = fields[10].GetUInt32();
            item.InventoryType = fields[11].GetUInt8();
            item.AllowableClass = fields[12].GetInt32();
            item.AllowableRace = fields[13].GetInt32();
            item.ItemLevel = fields[14].GetUInt8();
            item.RequiredLevel = fields[15].GetUInt8();
            item.RequiredSkill = fields[16].GetUInt16();
            item.RequiredSkillRank = fields[17].GetUInt16();
            item.RequiredSpell = fields[18].GetUInt32();
            item.RequiredHonorRank = fields[19].GetUInt32();
            item.RequiredCityRank = fields[20].GetUInt32();
            item.RequiredReputationFaction = fields[21].GetUInt16();
            item.RequiredReputationRank = fields[22].GetUInt16();
            item.MaxCount = fields[23].GetUInt16();
            item.Stackable = fields[24].GetUInt16();
            item.ContainerSlots = fields[25].GetUInt8();
            for (int i = 0; i < MAX_ITEM_PROTO_STATS; ++i)
            {
                item.ItemStat[i].ItemStatType = fields[26 + i * 2].GetUInt8();
                item.ItemStat[i].ItemStatValue = fields[27 + i * 2].GetInt16();
            }
            item.Delay = fields[46].GetUInt16();
            item.RangedModRange = fields[47].GetFloat();
            item.AmmoType = fields[48].GetUInt8();
            for (int i = 0; i < MAX_ITEM_PROTO_DAMAGES; ++i)
            {
                item.Damage[i].DamageMin = fields[49 + i * 3].GetFloat();
                item.Damage[i].DamageMax = fields[50 + i * 3].GetFloat();
                item.Damage[i].DamageType = fields[51 + i * 3].GetUInt8();
            }
            item.Block = fields[64].GetUInt32();
            item.Armor = fields[65].GetInt32();
            item.HolyRes = fields[66].GetInt16();
            item.FireRes = fields[67].GetInt16();
            item.NatureRes = fields[68].GetInt16();
            item.FrostRes = fields[69].GetInt16();
            item.ShadowRes = fields[70].GetInt16();
            item.ArcaneRes = fields[71].GetInt16();
            for (int i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            {
                item.Spells[i].SpellId = fields[72 + i * 7].GetUInt32();
                item.Spells[i].SpellTrigger = fields[73 + i * 7].GetUInt8();
                item.Spells[i].SpellCharges = fields[74 + i * 7].GetInt16();
                item.Spells[i].SpellPPMRate = fields[75 + i * 7].GetFloat();
                item.Spells[i].SpellCooldown = fields[76 + i * 7].GetInt32();
                item.Spells[i].SpellCategory = fields[77 + i * 7].GetUInt16();
                item.Spells[i].SpellCategoryCooldown = fields[78 + i * 7].GetInt32();
            }
            item.Bonding = fields[107].GetUInt8();
            item.PageText = fields[108].GetUInt32();
            item.LanguageID = fields[109].GetUInt8();
            item.PageMaterial = fields[110].GetUInt8();
            item.StartQuest = fields[111].GetUInt32();
            item.LockID = fields[112].GetUInt32();
            item.Material = fields[113].GetInt16();
            item.Sheath = fields[114].GetUInt8();
            item.RandomProperty = fields[115].GetUInt32();
            item.ItemSet = fields[116].GetUInt32();
            item.MaxDurability = fields[117].GetUInt32();
            item.Area = fields[118].GetUInt32();
            item.Map = fields[119].GetInt16();
            item.Duration = fields[120].GetUInt32();
            item.BagFamily = fields[121].GetInt32();
            item.DisenchantID = fields[122].GetUInt32();
            item.FoodType = fields[123].GetUInt8();
            item.MinMoneyLoot = fields[124].GetUInt32();
            item.MaxMoneyLoot = fields[125].GetUInt32();
            item.WrappedGift = fields[126].GetUInt32();
            item.ExtraFlags = fields[127].GetUInt8();
            item.OtherTeamEntry = fields[128].GetUInt32();
            item.ScriptId = sScriptMgr.GetScriptId(fields[129].GetString());
            item.Discovered = true;
            outItems.push_back(std::move(item));
        } while (result->NextRow());

        delete result;
        return true;
    }

    ItemPrototype MakePlaceholderPrototype(uint32 entry)
    {
        ItemPrototype placeholder{};
        placeholder.ItemId = entry;
        placeholder.Class = ITEM_CLASS_JUNK;
        placeholder.SubClass = 0;
        placeholder.Name1 = PlaceholderName;
        placeholder.BuyCount = 1;
        placeholder.Stackable = 1;
        placeholder.AllowableClass = 0xFFFFFFFFu;
        placeholder.AllowableRace = 0xFFFFFFFFu;
        placeholder.InventoryType = 0;
        placeholder.ItemLevel = 0;
        placeholder.RequiredLevel = 0;
        placeholder.RandomProperty = 0;
        return placeholder;
    }
}

struct ItemScalingLive::Impl
{
    enum class StageState : uint8
    {
        Queued = 0,
        InFlight = 1,
        Durable = 2,
        Failed = 3
    };

    struct StageTask
    {
        VariantKey key{};
        ItemPrototype scaled{};
        ItemScalingIdentity baseIdentity{};
        bool preserveNonZeroStats{true};
    };

    struct PendingItem
    {
        std::size_t index{0};
        uint32 original{0};
        uint32 count{0};
        int32 property{0};
        VariantKey key{};
    };

    struct PendingLoot
    {
        uint64 generation{0};
        uint64 started{0};
        ObjectGuid owner;
        std::vector<PendingItem> items;
        std::map<ObjectGuid, LootType> openers;
        bool preparedChest{false};
    };

    struct CatalogueSource
    {
        uint32 entry{0};
        bool chest{false};
        std::vector<uint32> items;
    };

    struct Visit
    {
        uint8 level{0};
        uint32 revision{0};
        std::size_t sourceIndex{0};
        std::size_t itemIndex{0};
        std::size_t rollIndex{0};
        uint8 announcedLevel{0};
    };

    mutable std::mutex mutex;
    bool enabled{false};
    bool shuttingDown{false};
    uint64 now{0};
    uint64 generation{0};
    std::size_t failures{0};
    std::size_t inFlightCount{0};
    std::size_t durableCount{0};
    uint64 capacityWarnCount{0};

    std::deque<uint32> slots;
    std::unordered_set<uint32> owned;
    std::unordered_set<uint32> reserved;

    std::unordered_map<VariantKey, uint32, VariantKeyHash> publishedKeyToEntry;
    std::unordered_map<uint32, VariantKey> publishedKeys;
    std::unordered_map<uint32, ItemPrototype> publishedProtos;
    std::unordered_map<VariantKey, StageState, VariantKeyHash> liveStates;
    std::unordered_set<VariantKey, VariantKeyHash> failedKeys;
    std::deque<StageTask> stageQueue;

    std::map<SourceKey, PendingLoot> sources;
    std::map<std::pair<uint32, uint32>, Visit> visits;
    std::map<std::pair<ObjectGuid, uint32>, uint64> queries;
    std::unordered_map<uint32, std::vector<CatalogueSource>> catalogue;
    std::unordered_map<uint32, std::vector<int32>> enchantments;

    bool LoadCatalogue();
    void Prewarm(uint32 budget, std::map<std::pair<uint32, uint32>, Visit>& activeVisits);
};

ItemScalingLive* ItemScalingLive::instance()
{
    static ItemScalingLive instance;
    return &instance;
}

ItemScalingLive::ItemScalingLive() : _impl(std::make_unique<Impl>()) {}
ItemScalingLive::~ItemScalingLive() = default;

bool ItemScalingLive::RecoverStagedTemplates()
{
    WorldDatabase.DirectExecute(
        "CREATE TABLE IF NOT EXISTS `mod_item_level_scaling_slot` ("
        "  `entry` INT UNSIGNED NOT NULL,"
        "  `assigned` TINYINT UNSIGNED NOT NULL DEFAULT 0,"
        "  PRIMARY KEY (`entry`),"
        "  KEY `idx_assigned` (`assigned`)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");

    WorldDatabase.DirectExecute("CREATE TABLE IF NOT EXISTS `mod_item_level_scaling_staged_item` LIKE `item_template`");
    WorldDatabase.DirectExecute("CREATE TABLE IF NOT EXISTS `mod_item_level_scaling_staged_variant` LIKE `scaled_item_variant`");

    // Ensure staging and slot tables use InnoDB even if item_template was previously MyISAM.
    QueryResult* tableEngines = WorldDatabase.Query(
        "SELECT TABLE_NAME, ENGINE FROM information_schema.TABLES WHERE TABLE_SCHEMA=DATABASE() "
        "AND TABLE_NAME IN ('mod_item_level_scaling_slot','mod_item_level_scaling_staged_item','mod_item_level_scaling_staged_variant')");
    if (tableEngines)
    {
        std::vector<std::string> nonInno;
        do
        {
            Field* f = tableEngines->Fetch();
            if (f[1].GetCppString() != "InnoDB")
            {
                nonInno.push_back(f[0].GetCppString());
            }
        } while (tableEngines->NextRow());
        delete tableEngines;

        for (std::string const& tbl : nonInno)
        {
            if (tbl == SnapshotTable)
            {
                WorldDatabase.DirectExecute("ALTER TABLE `mod_item_level_scaling_staged_item` ENGINE=InnoDB ROW_FORMAT=DYNAMIC");
            }
            else
            {
                std::string alterSql = "ALTER TABLE `" + tbl + "` ENGINE=InnoDB";
                WorldDatabase.DirectExecute(alterSql.c_str());
            }
        }
    }

    QueryResult* engines = WorldDatabase.Query(
        "SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA=DATABASE() AND ENGINE='InnoDB' "
        "AND TABLE_NAME IN ('item_template','scaled_item_variant','mod_item_level_scaling_slot',"
        "'mod_item_level_scaling_staged_item','mod_item_level_scaling_staged_variant')");
    if (!engines)
    {
        sLog.outError("[ItemScaling] Could not verify InnoDB engine for live staging tables.");
        return false;
    }
    uint32 innoCount = engines->Fetch()[0].GetUInt32();
    delete engines;
    if (innoCount != 5)
    {
        sLog.outError("[ItemScaling] Live staging requires all 5 item scaling tables to use InnoDB (found %u/5).", innoCount);
        return false;
    }

    // SELECT * promotion requires identical column order, types, and nullability.
    QueryResult* columns = WorldDatabase.Query(
        "SELECT TABLE_NAME,COLUMN_NAME,COLUMN_TYPE,IS_NULLABLE FROM information_schema.COLUMNS "
        "WHERE TABLE_SCHEMA=DATABASE() AND TABLE_NAME IN ('item_template','scaled_item_variant',"
        "'mod_item_level_scaling_staged_item','mod_item_level_scaling_staged_variant') "
        "ORDER BY TABLE_NAME,ORDINAL_POSITION");
    if (!columns)
    {
        sLog.outError("[ItemScaling] Could not inspect staging table schemas.");
        return false;
    }

    std::map<std::string, std::vector<std::tuple<std::string, std::string, std::string>>> schemas;
    do
    {
        Field* column = columns->Fetch();
        schemas[column[0].GetCppString()].emplace_back(
            column[1].GetCppString(),
            column[2].GetCppString(),
            column[3].GetCppString());
    } while (columns->NextRow());
    delete columns;

    if (schemas["item_template"] != schemas[SnapshotTable] ||
        schemas["scaled_item_variant"] != schemas[MappingTable])
    {
        sLog.outError("[ItemScaling] Staging table schema mismatch against item_template or scaled_item_variant.");
        return false;
    }

    // Verify complete ownership and payload parity before modifying any placeholder row.
    QueryResult* counts = WorldDatabase.Query(
        "SELECT (SELECT COUNT(*) FROM mod_item_level_scaling_staged_item),"
        "(SELECT COUNT(*) FROM mod_item_level_scaling_staged_variant),"
        "(SELECT COUNT(*) FROM mod_item_level_scaling_staged_item s "
        "JOIN mod_item_level_scaling_staged_variant v ON v.variant_entry=s.entry "
        "JOIN mod_item_level_scaling_slot p ON p.entry=s.entry AND p.assigned=1 "
        "JOIN item_template i ON i.entry=s.entry AND i.name='ItemScaling reserved' "
        "WHERE s.item_level=LEAST(v.target_item_level, 255) AND s.required_level=v.required_level "
        "AND s.class=v.base_class AND s.subclass=v.base_subclass "
        "AND s.material=v.base_material AND s.display_id=v.base_displayid "
        "AND s.inventory_type=v.base_inventory_type AND s.sheath=v.base_sheath)");
    if (!counts)
    {
        sLog.outError("[ItemScaling] Could not verify live staging payload counts.");
        return false;
    }

    Field* countFields = counts->Fetch();
    uint64 stagedItems = countFields[0].GetUInt64();
    uint64 stagedVariants = countFields[1].GetUInt64();
    uint64 validPairs = countFields[2].GetUInt64();
    delete counts;

    if (stagedItems != stagedVariants || stagedItems != validPairs)
    {
        sLog.outError("[ItemScaling] Inconsistent live staging tables (items=%llu, variants=%llu, validPairs=%llu).",
            static_cast<unsigned long long>(stagedItems),
            static_cast<unsigned long long>(stagedVariants),
            static_cast<unsigned long long>(validPairs));
        return false;
    }

    if (stagedItems > 0)
    {
        std::vector<ItemPrototype> promotedItems;
        if (!LoadStagedItemsFromDB(promotedItems) || promotedItems.size() != stagedItems)
        {
            sLog.outError("[ItemScaling] Could not read staged item snapshots before promotion.");
            return false;
        }

        if (!WorldDatabase.BeginTransaction())
        {
            sLog.outError("[ItemScaling] Could not begin transaction for live snapshot promotion.");
            return false;
        }

        bool ok =
            WorldDatabase.Execute(
                "DELETE i FROM item_template i JOIN mod_item_level_scaling_slot p ON p.entry=i.entry "
                "JOIN mod_item_level_scaling_staged_item s ON s.entry=i.entry "
                "WHERE p.assigned=1 AND i.name='ItemScaling reserved'") &&
            WorldDatabase.Execute("INSERT INTO item_template SELECT * FROM mod_item_level_scaling_staged_item") &&
            WorldDatabase.Execute("INSERT INTO scaled_item_variant SELECT * FROM mod_item_level_scaling_staged_variant") &&
            WorldDatabase.Execute(
                "DELETE p FROM mod_item_level_scaling_slot p "
                "JOIN mod_item_level_scaling_staged_variant v ON v.variant_entry=p.entry") &&
            WorldDatabase.Execute("DELETE FROM mod_item_level_scaling_staged_item") &&
            WorldDatabase.Execute("DELETE FROM mod_item_level_scaling_staged_variant");

        if (!ok || !WorldDatabase.CommitTransactionDirect())
        {
            WorldDatabase.RollbackTransaction();
            sLog.outError("[ItemScaling] Atomic promotion transaction for live snapshots failed.");
            return false;
        }

        QueryResult* remaining = WorldDatabase.Query(
            "SELECT (SELECT COUNT(*) FROM mod_item_level_scaling_staged_item)+"
            "(SELECT COUNT(*) FROM mod_item_level_scaling_staged_variant)");
        if (!remaining)
        {
            return false;
        }
        uint64 left = remaining->Fetch()[0].GetUInt64();
        delete remaining;
        if (left != 0)
        {
            sLog.outError("[ItemScaling] Live staging tables were not cleared after promotion (%llu rows left).",
                static_cast<unsigned long long>(left));
            return false;
        }

        // Hydrate promoted snapshots into ObjectMgr's already-loaded placeholder slots in RAM
        // so Registry::Initialize() indexes them immediately on this boot.
        uint32 hydrated = 0;
        for (auto const& promoted : promotedItems)
        {
            if (ItemPrototype const* existing = sObjectMgr.GetItemPrototype(promoted.ItemId))
            {
                *const_cast<ItemPrototype*>(existing) = promoted;
                existing->Discovered = true;
                ++hydrated;
            }
        }

        sLog.outString("[ItemScaling] Promoted %llu live snapshots with their original IDs (%u hydrated in-place in memory).",
            static_cast<unsigned long long>(stagedItems), hydrated);
    }

    QueryResult* abandoned = WorldDatabase.Query("SELECT COUNT(*) FROM mod_item_level_scaling_slot WHERE assigned<>0");
    if (!abandoned)
    {
        return false;
    }
    uint64 abandonedCount = abandoned->Fetch()[0].GetUInt64();
    delete abandoned;

    if (abandonedCount != 0)
    {
        sLog.outError("[ItemScaling] Found %llu abandoned assigned slot rows without staged payloads.",
            static_cast<unsigned long long>(abandonedCount));
        return false;
    }

    return true;
}

bool ItemScalingLive::ReserveSlots()
{
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->slots.clear();
        _impl->owned.clear();
        _impl->reserved.clear();
    }

    QueryResult* existing = WorldDatabase.Query("SELECT entry FROM mod_item_level_scaling_slot WHERE assigned=0 ORDER BY entry");
    if (existing)
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        do
        {
            uint32 entry = existing->Fetch()[0].GetUInt32();
            _impl->slots.push_back(entry);
            _impl->owned.insert(entry);
            _impl->reserved.insert(entry);
        } while (existing->NextRow());
        delete existing;
    }

    std::size_t currentCount = 0;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        currentCount = _impl->slots.size();
    }

    QueryResult* ownedCheck = WorldDatabase.Query(
        "SELECT COUNT(*) FROM mod_item_level_scaling_slot p JOIN item_template i ON i.entry=p.entry "
        "WHERE p.assigned=0 AND i.name='ItemScaling reserved' AND i.class=15 AND i.subclass=0 "
        "AND i.inventory_type=0 AND i.item_level=0 AND i.required_level=0 AND i.random_property=0 "
        "AND NOT EXISTS (SELECT 1 FROM scaled_item_variant v WHERE v.variant_entry=p.entry)");
    if (!ownedCheck)
    {
        sLog.outError("[ItemScaling] Could not verify reserved slot ownership.");
        return false;
    }
    uint64 validOwned = ownedCheck->Fetch()[0].GetUInt64();
    delete ownedCheck;

    if (validOwned != currentCount)
    {
        sLog.outError("[ItemScaling] Reserved slot ownership mismatch (slots=%u, valid placeholders=%llu).",
            static_cast<uint32>(currentCount), static_cast<unsigned long long>(validOwned));
        return false;
    }

    if (!sItemScalingConfig->LiveEnable || !sItemScalingConfig->Enable)
    {
        return true;
    }

    QueryResult* high = WorldDatabase.Query(
        "SELECT GREATEST((SELECT COALESCE(MAX(entry),0) FROM item_template),"
        "(SELECT COALESCE(MAX(entry),0) FROM mod_item_level_scaling_slot)),"
        "(SELECT COALESCE(MAX(variant_entry),0) FROM scaled_item_variant)");
    if (!high)
    {
        return false;
    }

    uint64 highest = high->Fetch()[0].GetUInt64();
    uint64 highestVariant = high->Fetch()[1].GetUInt64();
    delete high;

    uint64 next = ItemScalingSafety::AllocationStart(highest, highestVariant,
        sItemScalingConfig->AutoSyntheticEntry, sItemScalingConfig->SyntheticEntryStart,
        sItemScalingConfig->SyntheticEntryAutoOffset);

    uint32 newlyReserved = 0;
    uint32 const targetSlots = sItemScalingConfig->LiveReservedSlots;

    while (currentCount < targetSlots)
    {
        if (next > sItemScalingConfig->SyntheticEntryMaximum)
        {
            sLog.outError("[ItemScaling] SyntheticEntryMaximum (%u) reached while reserving live slots (%u/%u allocated).",
                sItemScalingConfig->SyntheticEntryMaximum, static_cast<uint32>(currentCount), targetSlots);
            break;
        }

        if (!WorldDatabase.BeginTransaction())
        {
            sLog.outError("[ItemScaling] Could not begin transaction while reserving live slots.");
            return false;
        }

        std::vector<uint32> added;
        added.reserve(250);
        bool batchOk = true;

        for (uint32 i = 0; i < 250 && currentCount + added.size() < targetSlots &&
            next <= sItemScalingConfig->SyntheticEntryMaximum; ++i)
        {
            uint32 slotEntry = static_cast<uint32>(next++);
            ItemPrototype placeholder = MakePlaceholderPrototype(slotEntry);
            std::string insertItemSql = ItemScalingSnapshot::Insert(placeholder, "item_template");
            if (!WorldDatabase.Execute(insertItemSql.c_str()) ||
                !WorldDatabase.PExecute("INSERT INTO %s (entry, assigned) VALUES (%u, 0)", SlotTable, slotEntry))
            {
                batchOk = false;
                break;
            }
            added.push_back(slotEntry);
        }

        if (!batchOk || !WorldDatabase.CommitTransactionDirect())
        {
            WorldDatabase.RollbackTransaction();
            sLog.outError("[ItemScaling] Failed to commit live slot reservation batch.");
            return false;
        }

        QueryResult* verify = WorldDatabase.Query(
            "SELECT COUNT(*) FROM mod_item_level_scaling_slot p JOIN item_template i ON i.entry=p.entry "
            "WHERE p.assigned=0 AND i.name='ItemScaling reserved'");
        if (!verify)
        {
            return false;
        }
        uint64 verifiedCount = verify->Fetch()[0].GetUInt64();
        delete verify;

        if (verifiedCount != currentCount + added.size())
        {
            sLog.outError("[ItemScaling] Reserved slot verification failed after batch insert (expected=%u, actual=%llu).",
                static_cast<uint32>(currentCount + added.size()), static_cast<unsigned long long>(verifiedCount));
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(_impl->mutex);
            for (uint32 entry : added)
            {
                _impl->slots.push_back(entry);
                _impl->owned.insert(entry);
                _impl->reserved.insert(entry);
            }
            currentCount = _impl->slots.size();
        }
        newlyReserved += static_cast<uint32>(added.size());
    }

    sLog.outString("[ItemScaling] %u reserved live template slots present in SQL (%u newly allocated this boot).",
        static_cast<uint32>(currentCount), newlyReserved);
    return true;
}

void ItemScalingLive::IncludeOwnedEntries(std::unordered_set<uint32>& entries) const
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    entries.insert(_impl->owned.begin(), _impl->owned.end());
}

void ItemScalingLive::Initialize()
{
    std::deque<uint32> preloadedSlots;
    uint32 unloadedCount = 0;
    uint32 invalidCount = 0;

    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        for (uint32 entry : _impl->slots)
        {
            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
            if (!proto)
            {
                // Newly inserted into SQL during this startup after ObjectMgr::LoadItemPrototypes();
                // will join the live RAM pool automatically on the next worldserver restart.
                ++unloadedCount;
                continue;
            }

            if (!IsPlaceholderPrototype(proto))
            {
                ++invalidCount;
                sLog.outError("[ItemScaling] Reserved live slot %u failed placeholder validation; withholding slot.", entry);
                continue;
            }

            preloadedSlots.push_back(entry);
        }

        _impl->slots.swap(preloadedSlots);
        _impl->enabled = sItemScalingConfig->LiveEnable && sItemScalingRegistry->IsInitialized() && !_impl->slots.empty();
    }

    if (_impl->enabled && sItemScalingConfig->LiveGenerationMode == 1)
    {
        _impl->LoadCatalogue();
    }

    std::size_t readyCount = 0;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        readyCount = _impl->slots.size();
    }

    if (readyCount > 0)
    {
        sLog.outString("[ItemScaling] Live publication ACTIVE: %u pre-loaded RAM slots ready (Mode %u: %s).",
            static_cast<uint32>(readyCount),
            static_cast<uint32>(sItemScalingConfig->LiveGenerationMode),
            sItemScalingConfig->LiveGenerationMode == 1 ? "Dungeon Entry Prewarm" : "On-Demand");
        if (unloadedCount > 0)
        {
            sLog.outString("[ItemScaling] Notice: %u newly reserved SQL slots will join the live RAM pool after the next restart.",
                unloadedCount);
        }
    }
    else if (unloadedCount > 0)
    {
        sLog.outString("[ItemScaling] Notice: %u reserved live slots were newly allocated in SQL. Restart the worldserver once so ObjectMgr loads them into RAM; falling back to cold persistence for this run.",
            unloadedCount);
    }
    else if (sItemScalingConfig->LiveEnable)
    {
        sLog.outError("[ItemScaling] Live publication inactive: 0 valid pre-loaded slots available (%u invalid).", invalidCount);
    }
}

uint32 ItemScalingLive::Find(VariantKey const& key) const
{
    uint32 entry = 0;
    ItemPrototype cachedProto{};
    bool hasCached = false;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        auto it = _impl->publishedKeyToEntry.find(key);
        if (it == _impl->publishedKeyToEntry.end())
        {
            return 0;
        }
        entry = it->second;
        auto protoIt = _impl->publishedProtos.find(entry);
        if (protoIt != _impl->publishedProtos.end())
        {
            cachedProto = protoIt->second;
            hasCached = true;
        }
    }

    // If an admin ran `.reload item_template`, ObjectMgr reloaded placeholders from SQL.
    // Re-hydrate the live slot in-place so issued and new drops never revert to placeholder.
    if (hasCached)
    {
        if (ItemPrototype const* liveProto = sObjectMgr.GetItemPrototype(entry))
        {
            if (IsPlaceholderPrototype(liveProto))
            {
                *const_cast<ItemPrototype*>(liveProto) = cachedProto;
                liveProto->Discovered = true;
            }
        }
    }
    return entry;
}

uint32 ItemScalingLive::FindOrRequest(ItemPrototype const& base, VariantKey const& key, uint8 playerLevel)
{
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        if (!_impl->enabled || _impl->shuttingDown || !sItemScalingConfig->Enable || _impl->owned.count(base.ItemId))
        {
            return 0;
        }

        auto existing = _impl->publishedKeyToEntry.find(key);
        if (existing != _impl->publishedKeyToEntry.end())
        {
            return existing->second;
        }

        if (_impl->failedKeys.count(key))
        {
            return 0;
        }

        if (_impl->slots.empty() ||
            (_impl->stageQueue.size() + _impl->inFlightCount) >= sItemScalingConfig->LiveMaxPendingVariants)
        {
            ++_impl->failures;
            ++_impl->capacityWarnCount;
            if (_impl->capacityWarnCount == 1 || _impl->capacityWarnCount % 100 == 0)
            {
                sLog.outString("[ItemScaling] Live capacity exhausted (%u free slots, %u queued, %u in-flight); falling back.",
                    static_cast<uint32>(_impl->slots.size()),
                    static_cast<uint32>(_impl->stageQueue.size()),
                    static_cast<uint32>(_impl->inFlightCount));
            }
            return 0;
        }
    }

    if (sItemScalingConfig->PreserveNativeLoot &&
        ItemScalingFormula::IsNativeTargetMatch(&base, key.targetEffectiveLevel, key.targetEffectiveLevel, playerLevel))
    {
        return 0;
    }

    if (!ItemScalingIdentity::CanCapture(base))
    {
        return 0;
    }

    // Build and validate scaled template before consuming a reserved RAM slot.
    ItemPrototype scaledProto = ItemScalingFormula::CreateScaledTemplate(
        &base, 0, key.targetEffectiveLevel, key.targetItemLevel,
        key.formulaVersion, playerLevel, key.randomPropertyId);
    scaledProto.RequiredLevel = key.requiredLevel;
    scaledProto.Discovered = true;

    if (!ItemScalingFormula::IsValidBakedTemplate(base, scaledProto, key.randomPropertyId) ||
        scaledProto.Name1.size() > 255 || scaledProto.ScriptId != 0)
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->failedKeys.insert(key);
        ++_impl->failures;
        sLog.outError("[ItemScaling] Rejected live variant for base item %u: invalid baked template or metadata.",
            key.baseEntry);
        return 0;
    }

    uint32 slotEntry = 0;
    ItemScalingIdentity const baseIdentity = ItemScalingIdentity::Capture(base);
    bool const preserveNonZero = sItemScalingConfig->PreserveNonZeroStats;

    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        if (!_impl->enabled || _impl->shuttingDown)
        {
            return 0;
        }

        // Re-check in case another map thread published the exact same VariantKey concurrently.
        auto existing = _impl->publishedKeyToEntry.find(key);
        if (existing != _impl->publishedKeyToEntry.end())
        {
            return existing->second;
        }

        ItemPrototype const* targetProto = nullptr;
        while (!_impl->slots.empty())
        {
            uint32 candidate = _impl->slots.front();
            _impl->slots.pop_front();

            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(candidate);
            if (IsPlaceholderPrototype(proto))
            {
                slotEntry = candidate;
                targetProto = proto;
                break;
            }

            _impl->reserved.erase(candidate);
            ++_impl->failures;
            sLog.outError("[ItemScaling] Reserved live slot %u mutated unexpectedly before publication; skipping.", candidate);
        }

        if (slotEntry == 0 || !targetProto)
        {
            ++_impl->failures;
            return 0;
        }

        scaledProto.ItemId = slotEntry;

        // Publish synchronously in-place into the pre-allocated ObjectMgr entry.
        *const_cast<ItemPrototype*>(targetProto) = scaledProto;
        targetProto->Discovered = true;

        _impl->reserved.erase(slotEntry);
        _impl->publishedKeyToEntry.emplace(key, slotEntry);
        _impl->publishedKeys.emplace(slotEntry, key);
        _impl->publishedProtos.emplace(slotEntry, scaledProto);
        _impl->liveStates.emplace(key, Impl::StageState::Queued);
        _impl->stageQueue.push_back(Impl::StageTask{key, std::move(scaledProto), baseIdentity, preserveNonZero});
    }

    if (sItemScalingConfig->Debug)
    {
        sLog.outString("[ItemScaling] Live-published variant %u for '%s' (Base %u) -> Target Lv %u (Ilvl %u, ReqLv %u).",
            slotEntry, base.Name1.c_str(), base.ItemId,
            key.targetEffectiveLevel, key.targetItemLevel, key.requiredLevel);
    }

    return slotEntry;
}

bool ItemScalingLive::GetVariantKey(uint32 entry, VariantKey& outKey) const
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    auto it = _impl->publishedKeys.find(entry);
    if (it == _impl->publishedKeys.end())
    {
        return false;
    }
    outKey = it->second;
    return true;
}

bool ItemScalingLive::IsReserved(uint32 entry) const
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    return _impl->reserved.count(entry) != 0;
}

void ItemScalingLive::BeginLoot(Loot const& loot, Player const& owner)
{
    WorldObject const* target = loot.GetLootTarget();
    if (!target)
    {
        return;
    }
    ObjectGuid guid = target->GetObjectGuid();
    if (guid.IsEmpty())
    {
        return;
    }

    std::lock_guard<std::mutex> lock(_impl->mutex);
    _impl->sources.erase(MakeSourceKey(owner, guid));
}

void ItemScalingLive::TrackLoot(Loot const& loot, Player const& owner, std::size_t index, VariantKey const& key)
{
    WorldObject const* target = loot.GetLootTarget();
    if (!target || index >= loot.items.size())
    {
        return;
    }
    ObjectGuid guid = target->GetObjectGuid();
    if (guid.IsEmpty())
    {
        return;
    }

    std::lock_guard<std::mutex> lock(_impl->mutex);
    if (_impl->failedKeys.count(key))
    {
        return;
    }

    auto sourceKey = MakeSourceKey(owner, guid);
    if (!_impl->sources.count(sourceKey) && _impl->sources.size() >= sItemScalingConfig->LiveMaxPendingVariants)
    {
        ++_impl->failures;
        return;
    }

    auto [it, inserted] = _impl->sources.try_emplace(sourceKey);
    if (inserted)
    {
        it->second.generation = ++_impl->generation;
        it->second.started = _impl->now;
        it->second.owner = owner.GetObjectGuid();
    }

    auto const& item = loot.items[index];
    it->second.items.push_back({index, item.itemid, item.count, item.randomPropertyId, key});
}

void ItemScalingLive::CancelSource(uint32 map, uint32 instance, ObjectGuid source)
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    _impl->sources.erase({map, instance, source});
}

bool ItemScalingLive::DeferPacket(WorldSession* session, WorldPacket const& packet)
{
    if (!session || !session->GetPlayer())
    {
        return false;
    }

    Player* player = session->GetPlayer();

    if (packet.GetOpcode() == CMSG_ITEM_NAME_QUERY && packet.size() >= sizeof(uint32))
    {
        WorldPacket copy = packet;
        copy.rpos(0);
        uint32 entry = 0;
        copy >> entry;

        std::lock_guard<std::mutex> lock(_impl->mutex);
        return _impl->reserved.count(entry) != 0;
    }

    if (packet.GetOpcode() == CMSG_ITEM_QUERY_SINGLE && packet.size() >= sizeof(uint32))
    {
        WorldPacket copy = packet;
        copy.rpos(0);
        uint32 entry = 0;
        copy >> entry;

        std::lock_guard<std::mutex> lock(_impl->mutex);
        if (!_impl->reserved.count(entry))
        {
            return false;
        }
        if (_impl->queries.size() < sItemScalingConfig->LiveMaxPendingVariants)
        {
            _impl->queries.try_emplace(std::make_pair(player->GetObjectGuid(), entry), _impl->now);
        }
        return true;
    }

    if (packet.GetOpcode() != CMSG_LOOT || packet.size() < sizeof(uint64) || !player->IsInWorld())
    {
        return false;
    }

    WorldPacket copy = packet;
    copy.rpos(0);
    ObjectGuid guid;
    copy >> guid;

    std::lock_guard<std::mutex> lock(_impl->mutex);
    auto it = _impl->sources.find(MakeSourceKey(*player, guid));
    if (it == _impl->sources.end())
    {
        return false;
    }

    if (it->second.openers.size() < 40 || it->second.openers.count(player->GetObjectGuid()))
    {
        it->second.openers[player->GetObjectGuid()] = LOOT_CORPSE;
    }
    return true;
}

bool ItemScalingLive::PrepareChest(Player* player, GameObject* go)
{
    if (!player || !go || !player->IsInWorld() || !go->IsInWorld() || !_impl->enabled ||
        !sItemScalingConfig->Enable || !sItemScalingConfig->ScaleChests ||
        !go->GetMap() || !go->GetMap()->IsDungeon() || go->GetGoType() != GAMEOBJECT_TYPE_CHEST)
    {
        return false;
    }

    auto sourceKey = MakeSourceKey(*player, go->GetObjectGuid());
    std::lock_guard<std::mutex> lock(_impl->mutex);
    auto it = _impl->sources.find(sourceKey);
    if (it != _impl->sources.end() && it->second.preparedChest)
    {
        if (it->second.openers.size() < 40)
        {
            it->second.openers.try_emplace(player->GetObjectGuid(), LOOT_CORPSE);
        }
        return true;
    }

    // Native chest loot generation flows through Player::SendLoot -> Loot::FillLoot ->
    // LootScript::OnBeforeLootItemAdded, which scales items synchronously before group rolls.
    return false;
}

void ItemScalingLive::EnterMap(Map const& map, Player* player)
{
    if (!sItemScalingConfig->Enable || !map.IsDungeon() || map.IsBattleGround() ||
        sItemScalingConfig->IsMapExcluded(map.GetId()))
    {
        return;
    }

    auto key = std::make_pair(map.GetId(), map.GetInstanceId());
    uint8 highestLevel = 0;
    std::string highestPlayerName;
    Player* owner = ItemScalingLootScript::GetEligibleOwner(&map);
    if (owner)
    {
        highestLevel = owner->GetLevel();
        highestPlayerName = owner->GetName();
    }

    bool shouldAnnounceEntry = false;
    bool shouldAnnounceRecalc = false;

    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        auto [it, inserted] = _impl->visits.try_emplace(key, Impl::Visit{});
        auto& visit = it->second;

        if (highestLevel > 0)
        {
            if (visit.announcedLevel == 0)
            {
                visit.announcedLevel = highestLevel;
                visit.level = highestLevel;
                visit.revision = sItemScalingConfig->Revision;
                shouldAnnounceEntry = true;
            }
            else if (highestLevel != visit.announcedLevel)
            {
                bool increased = highestLevel > visit.announcedLevel;
                visit.announcedLevel = highestLevel;
                visit.level = highestLevel;
                visit.revision = sItemScalingConfig->Revision;
                visit.sourceIndex = 0;
                visit.itemIndex = 0;
                visit.rollIndex = 0;
                shouldAnnounceRecalc = increased;
            }
            else if (player && sItemScalingConfig->Announce)
            {
                shouldAnnounceEntry = true;
            }
        }
    }

    if (sItemScalingConfig->Announce && highestLevel > 0)
    {
        char const* rawMapName = map.GetMapName();
        std::string mapName = rawMapName ? rawMapName : "Instance";
        std::string categoryTag = sItemScalingConfig->GetInstanceCategoryDescription(&map);
        uint8 ceiling = sItemScalingConfig->GetDynamicCeiling(&map);
        uint8 floor = sItemScalingConfig->GetDynamicFloor(&map);

        char msg[256];
        if (shouldAnnounceRecalc)
        {
            snprintf(msg, sizeof(msg),
                "|cff00ccff[ItemScaling]|r Player Level Update in %s %s: Loot scaling recalculated to level %u (Highest Player: %s) [Ceiling: +%u, Floor: -%u].",
                mapName.c_str(), categoryTag.c_str(), highestLevel, highestPlayerName.c_str(), ceiling, floor);

            for (auto const& ref : map.GetPlayers())
            {
                if (Player* p = ref.getSource())
                {
                    if (p->IsInWorld() && p->GetSession() && !p->GetSession()->IsHeadless())
                    {
                        ChatHandler(p->GetSession()).SendSysMessage(msg);
                    }
                }
            }
        }
        else if (shouldAnnounceEntry && player && player->IsInWorld() && player->GetSession() && !player->GetSession()->IsHeadless())
        {
            snprintf(msg, sizeof(msg),
                "|cff00ccff[ItemScaling]|r Entering %s %s: Loot scaling active for level %u (Highest Player: %s) [Ceiling: +%u, Floor: -%u].",
                mapName.c_str(), categoryTag.c_str(), highestLevel, highestPlayerName.c_str(), ceiling, floor);

            ChatHandler(player->GetSession()).SendSysMessage(msg);
        }
    }
}

bool ItemScalingLive::Impl::LoadCatalogue()
{
    using Graph = std::unordered_map<uint32, std::vector<std::pair<uint32, int32>>>;
    Graph creatureLoot, chestLoot, references;
    auto load = [](char const* table, Graph& graph)
    {
        QueryResult* result = WorldDatabase.PQuery("SELECT entry, item, mincountOrRef FROM %s WHERE ChanceOrQuestChance >= 0", table);
        if (result)
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 entry = fields[0].GetUInt32();
                uint32 item = fields[1].GetUInt32();
                int32 mincountOrRef = fields[2].GetInt32();
                graph[entry].emplace_back(item, mincountOrRef);
            } while (result->NextRow());
            delete result;
        }
    };

    load("creature_loot_template", creatureLoot);
    load("gameobject_loot_template", chestLoot);
    load("reference_loot_template", references);

    auto flatten = [&](Graph const& graph, uint32 lootId)
    {
        std::set<uint32> items;
        std::set<uint32> seen;
        std::vector<std::pair<Graph const*, uint32>> stack{{&graph, lootId}};
        while (!stack.empty())
        {
            auto [current, id] = stack.back();
            stack.pop_back();
            auto it = current->find(id);
            if (it == current->end())
            {
                continue;
            }
            for (auto const& [itemId, refId] : it->second)
            {
                if (refId < 0)
                {
                    uint32 nested = static_cast<uint32>(-static_cast<int64>(refId));
                    if (seen.insert(nested).second)
                    {
                        stack.emplace_back(&references, nested);
                    }
                }
                else if (itemId != 0)
                {
                    items.insert(itemId);
                }
            }
        }
        return std::vector<uint32>(items.begin(), items.end());
    };

    catalogue.clear();

    std::string instanceMapFilter;
    for (auto itr = sMapStorage.begin<MapEntry>(); itr < sMapStorage.end<MapEntry>(); ++itr)
    {
        MapEntry const* mapEntry = *itr;
        if (mapEntry && mapEntry->IsDungeon() && !sItemScalingConfig->IsMapExcluded(mapEntry->id))
        {
            if (!instanceMapFilter.empty())
            {
                instanceMapFilter += ", ";
            }
            instanceMapFilter += std::to_string(mapEntry->id);
        }
    }

    if (!instanceMapFilter.empty())
    {
        std::string creatureQuery =
            "SELECT DISTINCT creature.map, creature_template.entry, creature_template.loot_id FROM creature_template "
            "JOIN creature ON creature.id = creature_template.entry "
            "WHERE creature.map IN (" + instanceMapFilter + ") AND creature_template.loot_id <> 0";

        QueryResult* creatures = WorldDatabase.Query(creatureQuery.c_str());
        if (creatures)
        {
            do
            {
                Field* fields = creatures->Fetch();
                uint32 map = fields[0].GetUInt32();
                uint32 entry = fields[1].GetUInt32();
                uint32 lootId = fields[2].GetUInt32();
                if (CreatureInfo const* info = sObjectMgr.GetCreatureTemplate(entry))
                {
                    if (info->type == CREATURE_TYPE_CRITTER)
                    {
                        continue;
                    }
                }
                auto items = flatten(creatureLoot, lootId);
                if (!items.empty())
                {
                    catalogue[map].push_back({entry, false, std::move(items)});
                }
            } while (creatures->NextRow());
            delete creatures;
        }

        std::string chestQuery =
            "SELECT DISTINCT gameobject.map, gameobject_template.entry, gameobject_template.data1 AS lootId FROM gameobject_template "
            "JOIN gameobject ON gameobject.id = gameobject_template.entry "
            "WHERE gameobject_template.type = 3 AND gameobject.map IN (" + instanceMapFilter + ") AND gameobject_template.data1 <> 0";

        QueryResult* chests = WorldDatabase.Query(chestQuery.c_str());
        if (chests)
        {
            do
            {
                Field* fields = chests->Fetch();
                uint32 map = fields[0].GetUInt32();
                uint32 entry = fields[1].GetUInt32();
                uint32 lootId = fields[2].GetUInt32();
                auto items = flatten(chestLoot, lootId);
                if (!items.empty())
                {
                    catalogue[map].push_back({entry, true, std::move(items)});
                }
            } while (chests->NextRow());
            delete chests;
        }
    }

    enchantments.clear();
    QueryResult* ench = WorldDatabase.Query("SELECT entry, ench FROM item_enchantment_template WHERE chance > 0");
    if (ench)
    {
        do
        {
            Field* fields = ench->Fetch();
            uint32 entry = fields[0].GetUInt32();
            int32 property = fields[1].GetInt32();
            enchantments[entry].push_back(property);
        } while (ench->NextRow());
        delete ench;
    }

    return true;
}

void ItemScalingLive::Impl::Prewarm(uint32 budget, std::map<std::pair<uint32, uint32>, Visit>& activeVisits)
{
    if (!enabled || !sItemScalingConfig->Enable || sItemScalingConfig->LiveGenerationMode != 1)
    {
        return;
    }

    for (auto it = activeVisits.begin(); it != activeVisits.end() && budget;)
    {
        Map* map = sMapMgr.FindMap(it->first.first, it->first.second);
        if (!map)
        {
            it = activeVisits.erase(it);
            continue;
        }

        Player* owner = ItemScalingLootScript::GetEligibleOwner(map);
        if (!owner)
        {
            ++it;
            continue;
        }

        uint8 level = owner->GetLevel();
        Visit& visit = it->second;
        if (visit.level != level || visit.revision != sItemScalingConfig->Revision)
        {
            visit = {level, sItemScalingConfig->Revision, 0, 0, 0, visit.announcedLevel};
        }

        auto catalogueIt = catalogue.find(map->GetId());
        if (catalogueIt != catalogue.end())
        {
            auto const& sourcesForMap = catalogueIt->second;
            while (visit.sourceIndex < sourcesForMap.size() && budget)
            {
                auto const& source = sourcesForMap[visit.sourceIndex];
                if (visit.itemIndex >= source.items.size())
                {
                    ++visit.sourceIndex;
                    visit.itemIndex = 0;
                    visit.rollIndex = 0;
                    continue;
                }

                uint32 entry = source.items[visit.itemIndex];
                ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
                if (!proto || !ItemScalingFormula::IsScalableEquipment(proto))
                {
                    ++visit.itemIndex;
                    visit.rollIndex = 0;
                    continue;
                }

                CreatureInfo const* sourceCreature = source.chest ? nullptr : sObjectMgr.GetCreatureTemplate(source.entry);

                if (sItemScalingConfig->PreserveNativeLoot)
                {
                    uint8 requestedTarget = 0;
                    uint8 bracketedTarget = 0;
                    uint8 highestPlayerLevel = 0;
                    if (ItemScalingLootScript::ResolveTargetLevels(map, owner, sourceCreature, nullptr, requestedTarget, bracketedTarget, highestPlayerLevel, true))
                    {
                        if (ItemScalingFormula::IsNativeTargetMatch(proto, requestedTarget, bracketedTarget, level))
                        {
                            ++visit.itemIndex;
                            visit.rollIndex = 0;
                            continue;
                        }
                    }
                }

                int32 property = 0;
                bool moreRolls = false;
                if (proto->RandomProperty && sItemScalingConfig->RandomSuffixMode == RandomSuffixScalingMode::Bake)
                {
                    uint32 pool = static_cast<uint32>(proto->RandomProperty);
                    auto rolls = enchantments.find(pool);
                    if (rolls != enchantments.end() && visit.rollIndex < rolls->second.size())
                    {
                        property = rolls->second[visit.rollIndex++];
                        moreRolls = (visit.rollIndex < rolls->second.size());
                    }
                }

                Loot preview(owner);
                LootItem item(entry, 1, property);
                preview.items.push_back(item);

                ItemScalingLootScript::PrepareLoot(&preview, owner, nullptr, sourceCreature, true);

                if (!moreRolls)
                {
                    ++visit.itemIndex;
                    visit.rollIndex = 0;
                }
                --budget;
            }
        }
        ++it;
    }
}

void ItemScalingLive::Update(uint32 diff)
{
    uint64 currentTime = 0;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->now += diff;
        currentTime = _impl->now;
    }

    // 1. Dispatch bounded async durable staging transactions for live-published variants.
    uint32 const batchLimit = sItemScalingConfig->LiveMaxPublishPerTick > 0
        ? sItemScalingConfig->LiveMaxPublishPerTick : 64;

    for (uint32 i = 0; i < batchLimit; ++i)
    {
        Impl::StageTask task;
        {
            std::lock_guard<std::mutex> lock(_impl->mutex);
            if (_impl->shuttingDown || _impl->stageQueue.empty())
            {
                break;
            }
            task = std::move(_impl->stageQueue.front());
            _impl->stageQueue.pop_front();
            _impl->liveStates[task.key] = Impl::StageState::InFlight;
            ++_impl->inFlightCount;
        }

        std::string itemSql = ItemScalingSnapshot::Insert(task.scaled, SnapshotTable);
        std::string mappingSql = BuildStagedMappingSql(task.scaled, task.baseIdentity, task.key, task.preserveNonZeroStats);

        auto markDispatchFailed = [&]()
        {
            std::lock_guard<std::mutex> lock(_impl->mutex);
            if (_impl->inFlightCount > 0)
            {
                --_impl->inFlightCount;
            }
            _impl->liveStates[task.key] = Impl::StageState::Failed;
            _impl->failedKeys.insert(task.key);
            _impl->publishedKeyToEntry.erase(task.key);
            _impl->publishedKeys.erase(task.scaled.ItemId);
            _impl->publishedProtos.erase(task.scaled.ItemId);
            ++_impl->failures;
        };

        // SerialId 2 serializes live staging transactions on one DB worker without colliding with cold persistence (serialId 1).
        if (!WorldDatabase.BeginTransaction(2))
        {
            markDispatchFailed();
            continue;
        }

        if (!WorldDatabase.Execute(itemSql.c_str()) ||
            !WorldDatabase.Execute(mappingSql.c_str()) ||
            !WorldDatabase.PExecute("UPDATE %s SET assigned=1 WHERE entry=%u AND assigned=0", SlotTable, task.scaled.ItemId))
        {
            WorldDatabase.RollbackTransaction();
            markDispatchFailed();
            continue;
        }

        // Callback executes on SqlDelayThread: touch ONLY mutex-guarded counters/state and logging.
        std::function<void(bool)> callback = [this, key = task.key, entry = task.scaled.ItemId, baseEntry = task.key.baseEntry](bool success)
        {
            {
                std::lock_guard<std::mutex> lock(_impl->mutex);
                if (_impl->inFlightCount > 0)
                {
                    --_impl->inFlightCount;
                }
                auto it = _impl->liveStates.find(key);
                if (it != _impl->liveStates.end())
                {
                    it->second = success ? Impl::StageState::Durable : Impl::StageState::Failed;
                }
                if (success)
                {
                    ++_impl->durableCount;
                }
                else
                {
                    _impl->failedKeys.insert(key);
                    _impl->publishedKeyToEntry.erase(key);
                    _impl->publishedKeys.erase(entry);
                    _impl->publishedProtos.erase(entry);
                    ++_impl->failures;
                }
            }

            if (!success)
            {
                sLog.outError("[ItemScaling] Async live staging transaction failed for variant %u (base %u).",
                    entry, baseEntry);
            }
        };

        if (!WorldDatabase.CommitTransaction(&callback))
        {
            WorldDatabase.RollbackTransaction();
            markDispatchFailed();
        }
    }

    // 2. Mode 1 prewarm + visit pruning for unloaded instances.
    if (_impl->enabled && sItemScalingConfig->LiveGenerationMode == 1 && batchLimit > 0)
    {
        std::map<std::pair<uint32, uint32>, Impl::Visit> visits;
        {
            std::lock_guard<std::mutex> lock(_impl->mutex);
            if (!_impl->visits.empty())
            {
                visits.swap(_impl->visits);
            }
        }
        if (!visits.empty())
        {
            _impl->Prewarm(batchLimit, visits);
            std::lock_guard<std::mutex> lock(_impl->mutex);
            for (auto const& [k, v] : visits)
            {
                _impl->visits.try_emplace(k, v);
            }
        }
    }
    else
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        for (auto it = _impl->visits.begin(); it != _impl->visits.end();)
        {
            if (!sMapMgr.FindMap(it->first.first, it->first.second))
            {
                it = _impl->visits.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    // 3. Process deferred item queries and deferred loot sources (if any).
    std::vector<std::pair<SourceKey, Impl::PendingLoot>> completedSources;
    std::vector<std::pair<ObjectGuid, uint32>> readyQueries;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        for (auto it = _impl->sources.begin(); it != _impl->sources.end();)
        {
            bool waiting = false;
            for (auto const& item : it->second.items)
            {
                if (!_impl->publishedKeyToEntry.count(item.key) && !_impl->failedKeys.count(item.key))
                {
                    waiting = true;
                    break;
                }
            }
            bool timedOut = (currentTime - it->second.started) >= sItemScalingConfig->LiveLootWaitTimeoutMs;
            if (waiting && !timedOut)
            {
                ++it;
                continue;
            }
            if (waiting)
            {
                ++_impl->failures;
            }
            completedSources.emplace_back(it->first, std::move(it->second));
            it = _impl->sources.erase(it);
        }

        for (auto it = _impl->queries.begin(); it != _impl->queries.end();)
        {
            if (!_impl->reserved.count(it->first.second))
            {
                readyQueries.push_back(it->first);
                it = _impl->queries.erase(it);
            }
            else if ((currentTime - it->second) >= sItemScalingConfig->LiveLootWaitTimeoutMs)
            {
                readyQueries.push_back(it->first);
                it = _impl->queries.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    for (auto& [source, pending] : completedSources)
    {
        Map* map = sMapMgr.FindMap(source.map, source.instance);
        if (!map)
        {
            continue;
        }
        Creature* creature = source.guid.IsCreature() ? map->GetCreature(source.guid) : nullptr;
        GameObject* go = source.guid.IsGameObject() ? map->GetGameObject(source.guid) : nullptr;
        if ((!creature || !creature->IsInWorld() || creature->IsAlive()) && (!go || !go->IsInWorld()))
        {
            continue;
        }

        Loot* loot = creature ? &creature->loot : &go->loot;
        bool intact = true;
        for (auto const& item : pending.items)
        {
            intact = intact && item.index < loot->items.size() && !loot->items[item.index].is_looted &&
                loot->items[item.index].itemid == item.original && loot->items[item.index].count == item.count &&
                loot->items[item.index].randomPropertyId == item.property;
        }
        if (!intact)
        {
            continue;
        }

        bool fallback = false;
        std::vector<uint32> publishedEntries;
        for (auto const& item : pending.items)
        {
            uint32 entry = Find(item.key);
            if (entry != 0)
            {
                loot->items[item.index].itemid = entry;
                if (item.key.randomPropertyId != 0)
                {
                    loot->items[item.index].randomPropertyId = 0;
                }
                publishedEntries.push_back(entry);
            }
            else
            {
                fallback = true;
            }
        }

        for (auto const& [guid, type] : pending.openers)
        {
            Player* player = ObjectAccessor::FindPlayer(guid);
            if (!player || !player->IsInWorld() || player->GetMap() != map || !player->GetSession())
            {
                continue;
            }
            if (fallback && !player->GetSession()->IsHeadless())
            {
                ChatHandler(player->GetSession()).SendSysMessage("Item scaling could not finish; original loot preserved.");
            }
            for (uint32 publishedEntry : publishedEntries)
            {
                WorldPacket queryPacket(CMSG_ITEM_QUERY_SINGLE, sizeof(uint32) + sizeof(uint64));
                queryPacket << publishedEntry << uint64(0);
                player->GetSession()->HandleItemQuerySingleOpcode(queryPacket);
            }
            if (go)
            {
                if (player->IsAlive() && go->IsAtInteractDistance(player))
                {
                    player->SendLoot(source.guid, type);
                }
            }
            else if (creature)
            {
                if (player->IsAlive() && creature->IsWithinDistInMap(player, INTERACTION_DISTANCE))
                {
                    player->SendLoot(source.guid, type);
                }
            }
        }
    }

    for (auto const& [guid, entry] : readyQueries)
    {
        if (Player* player = ObjectAccessor::FindPlayer(guid))
        {
            if (player->IsInWorld() && player->GetSession() && !IsReserved(entry))
            {
                WorldPacket packet(CMSG_ITEM_QUERY_SINGLE, sizeof(uint32) + sizeof(uint64));
                packet << entry << uint64(0);
                player->GetSession()->HandleItemQuerySingleOpcode(packet);
            }
        }
    }
}

void ItemScalingLive::OnShutdown()
{
    std::deque<Impl::StageTask> remaining;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->shuttingDown = true;
        remaining.swap(_impl->stageQueue);
    }

    if (remaining.empty())
    {
        return;
    }

    uint32 flushed = 0;
    uint32 failed = 0;

    for (auto const& task : remaining)
    {
        std::string itemSql = ItemScalingSnapshot::Insert(task.scaled, SnapshotTable);
        std::string mappingSql = BuildStagedMappingSql(task.scaled, task.baseIdentity, task.key, task.preserveNonZeroStats);

        bool ok = false;
        if (WorldDatabase.BeginTransaction())
        {
            ok = WorldDatabase.Execute(itemSql.c_str()) &&
                 WorldDatabase.Execute(mappingSql.c_str()) &&
                 WorldDatabase.PExecute("UPDATE %s SET assigned=1 WHERE entry=%u AND assigned=0", SlotTable, task.scaled.ItemId) &&
                 WorldDatabase.CommitTransactionDirect();
            if (!ok)
            {
                WorldDatabase.RollbackTransaction();
            }
        }

        std::lock_guard<std::mutex> lock(_impl->mutex);
        if (ok)
        {
            _impl->liveStates[task.key] = Impl::StageState::Durable;
            ++_impl->durableCount;
            ++flushed;
        }
        else
        {
            _impl->liveStates[task.key] = Impl::StageState::Failed;
            _impl->failedKeys.insert(task.key);
            _impl->publishedKeyToEntry.erase(task.key);
            _impl->publishedKeys.erase(task.scaled.ItemId);
            _impl->publishedProtos.erase(task.scaled.ItemId);
            ++_impl->failures;
            ++failed;
            sLog.outError("[ItemScaling] Shutdown flush failed for live-staged variant %u (base %u).",
                task.scaled.ItemId, task.key.baseEntry);
        }
    }

    sLog.outString("[ItemScaling] Shutdown live staging flush complete: %u durably committed, %u failed.",
        flushed, failed);
}

ItemScalingLive::Diagnostics ItemScalingLive::GetDiagnostics() const
{
    Diagnostics result;
    result.generationMode = sItemScalingConfig->LiveGenerationMode;

    std::lock_guard<std::mutex> lock(_impl->mutex);
    result.enabled = _impl->enabled;
    result.available = _impl->slots.size();
    result.queued = _impl->stageQueue.size();
    result.pending = _impl->inFlightCount;
    result.durable = _impl->durableCount;
    result.ready = _impl->publishedKeyToEntry.size();
    result.failures = _impl->failures;
    return result;
}

namespace
{
    thread_local WorldPacket const* localizedItemQuery = nullptr;

    bool LocalizeItemQuery(WorldSession* session, WorldPacket const& packet, uint32 entry)
    {
        if (!session)
        {
            return false;
        }

        VariantKey key{};
        if (!sItemScalingRegistry->GetVariantKey(entry, key))
        {
            return false;
        }

        int locIdx = session->GetSessionDbLocaleIndex();
        if (locIdx < 0)
        {
            return false; // enUS uses the primary English Name1 already serialized by the core.
        }

        ItemLocale const* source = sObjectMgr.GetItemLocale(key.baseEntry);
        if (!source || source->Name.size() <= static_cast<std::size_t>(locIdx) || source->Name[locIdx].empty())
        {
            return false;
        }

        std::string name = source->Name[locIdx];
        if (key.randomPropertyId > 0)
        {
            char const* suffix = nullptr;
            LocaleConstant dbcLocale = session->GetSessionDbcLocale();
            if (ItemRandomPropertiesEntry const* prop = sItemRandomPropertiesStore.LookupEntry(static_cast<uint32>(key.randomPropertyId)))
            {
                if (static_cast<std::size_t>(dbcLocale) < 8)
                {
                    suffix = prop->nameSuffix[dbcLocale];
                }
                if (!suffix || !*suffix)
                {
                    suffix = prop->nameSuffix[LOCALE_enUS];
                }
            }
            if (!suffix || !*suffix)
            {
                return false;
            }
            name += " ";
            name += suffix;
        }

        // Turtle WoW 1.12.1 SMSG_ITEM_QUERY_SINGLE_RESPONSE starts with ItemId, Class, SubClass
        // (3 x uint32 = 12 bytes), immediately followed by the null-terminated Name1 string.
        constexpr std::size_t nameOffset = 3 * sizeof(uint32);
        if (packet.size() <= nameOffset)
        {
            return false;
        }

        uint8 const* begin = packet.contents();
        uint8 const* end = begin + packet.size();
        uint8 const* nameEnd = std::find(begin + nameOffset, end, uint8(0));
        if (nameEnd == end)
        {
            return false;
        }

        WorldPacket localized(packet.GetOpcode(), packet.size() + name.size());
        localized.append(begin, nameOffset);
        localized << name;
        localized.append(nameEnd + 1, static_cast<std::size_t>(end - nameEnd - 1));

        struct ReplacementGuard
        {
            WorldPacket const*& slot;
            WorldPacket const* previous;
            ~ReplacementGuard() { slot = previous; }
        };
        ReplacementGuard guard{localizedItemQuery, localizedItemQuery};
        localizedItemQuery = &localized;
        session->SendPacket(&localized);
        return true;
    }

    class ItemScalingLiveServerScript : public ServerScript
    {
    public:
        ItemScalingLiveServerScript()
            : ServerScript("ItemScalingLiveServerScript",
                {SERVERHOOK_CAN_PACKET_RECEIVE, SERVERHOOK_CAN_PACKET_SEND}) {}

        bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
        {
            return !sItemScalingLive->DeferPacket(session, packet);
        }

        bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
        {
            if (&packet == localizedItemQuery)
            {
                return true;
            }
            if (packet.GetOpcode() != SMSG_ITEM_QUERY_SINGLE_RESPONSE || packet.size() < sizeof(uint32))
            {
                return true;
            }

            WorldPacket copy = packet;
            copy.rpos(0);
            uint32 entry = 0;
            copy >> entry;

            // Never let a client query cache an unpublished "ItemScaling reserved" placeholder slot.
            if (sItemScalingLive->IsReserved(entry & 0x7fffffffu))
            {
                return false;
            }

            if (entry & 0x80000000u)
            {
                return true;
            }

            return !LocalizeItemQuery(session, packet, entry);
        }
    };

    class ItemScalingLiveMapScript : public AllMapScript
    {
    public:
        ItemScalingLiveMapScript() : AllMapScript("ItemScalingLiveMapScript") {}

        void OnPlayerEnterAll(Map* map, Player* player) override
        {
            if (map)
            {
                sItemScalingLive->EnterMap(*map, player);
            }
        }

        void OnPlayerLeaveAll(Map* map, Player* /*player*/) override
        {
            if (map)
            {
                sItemScalingLive->EnterMap(*map, nullptr);
            }
        }
    };

    class ItemScalingLiveCreatureScript : public AllCreatureScript
    {
    public:
        ItemScalingLiveCreatureScript() : AllCreatureScript("ItemScalingLiveCreatureScript") {}

        void OnCreatureRemoveWorld(Creature* creature) override
        {
            if (creature)
            {
                sItemScalingLive->CancelSource(creature->GetMapId(), creature->GetInstanceId(), creature->GetObjectGuid());
            }
        }
    };

    class ItemScalingLiveGameObjectScript : public AllGameObjectScript
    {
    public:
        ItemScalingLiveGameObjectScript() : AllGameObjectScript("ItemScalingLiveGameObjectScript") {}

        bool CanGameObjectGossipHello(Player* player, GameObject* go) override
        {
            return sItemScalingLive->PrepareChest(player, go);
        }

        void OnGameObjectRemoveWorld(GameObject* go) override
        {
            if (go)
            {
                sItemScalingLive->CancelSource(go->GetMapId(), go->GetInstanceId(), go->GetObjectGuid());
            }
        }
    };

    class ItemScalingLivePlayerScript : public PlayerScript
    {
    public:
        ItemScalingLivePlayerScript()
            : PlayerScript("ItemScalingLivePlayerScript", {PLAYERHOOK_ON_LEVEL_CHANGED}) {}

        void OnLevelChanged(Player* player, uint8 /*oldLevel*/) override
        {
            if (!player || !player->IsInWorld())
            {
                return;
            }

            Map* map = player->GetMap();
            if (!map || !map->IsDungeon() || map->IsBattleGround() ||
                sItemScalingConfig->IsMapExcluded(map->GetId()))
            {
                return;
            }

            sItemScalingLive->EnterMap(*map, player);
        }
    };
}

void AddItemScalingLiveScripts()
{
    new ItemScalingLiveServerScript();
    new ItemScalingLiveMapScript();
    new ItemScalingLiveCreatureScript();
    new ItemScalingLiveGameObjectScript();
    new ItemScalingLivePlayerScript();
}
