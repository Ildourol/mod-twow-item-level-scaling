/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#include "ItemScalingCommands.h"
#include "ItemScalingBaseline.h"
#include "ItemScalingCommon.h"
#include "ItemScalingConfig.h"
#include "ItemScalingFormula.h"
#include "ItemScalingEquipSpell.h"
#include "ItemScalingRegistry.h"
#include "ItemScalingLive.h"
#include "Chat/Chat.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptObjects.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

static char const* GetStatName(uint32 statType)
{
    switch (statType)
    {
        case ITEM_MOD_MANA: return "Mana";
        case ITEM_MOD_HEALTH: return "Health";
        case ITEM_MOD_AGILITY: return "Agility";
        case ITEM_MOD_STRENGTH: return "Strength";
        case ITEM_MOD_INTELLECT: return "Intellect";
        case ITEM_MOD_SPIRIT: return "Spirit";
        case ITEM_MOD_STAMINA: return "Stamina";
        default: return nullptr;
    }
}

static float GetWeaponDps(ItemPrototype const& item)
{
    if (item.Delay == 0)
        return 0.0f;

    float damagePerSwing = 0.0f;
    for (auto const& damage : item.Damage)
        damagePerSwing += (damage.DamageMin + damage.DamageMax) / 2.0f;

    return damagePerSwing / (item.Delay / 1000.0f);
}

static char const* GetPolicyName(RequiredLevelPolicy policy)
{
    switch (policy)
    {
        case REQ_POLICY_TARGET: return "target";
        case REQ_POLICY_PLAYER: return "player";
        case REQ_POLICY_TARGET_CAPPED_PLAYER: return "target-capped-player";
        default: return "unknown";
    }
}

static bool ParseItemAndLevelArgs(std::string const& rest, uint32& outItemId, uint32& outTargetLvl)
{
    if (rest.empty())
        return false;

    uint32 itemId = 0;
    uint32 targetLvl = outTargetLvl;
    auto linkPos = rest.find("|Hitem:");
    if (linkPos != std::string::npos)
    {
        size_t idStart = linkPos + 7;
        size_t idEnd = rest.find(':', idStart);
        if (idEnd != std::string::npos)
        {
            itemId = static_cast<uint32>(strtoul(rest.substr(idStart, idEnd - idStart).c_str(), nullptr, 10));
        }
        auto linkClose = rest.find("|h|r", linkPos);
        if (linkClose != std::string::npos)
        {
            std::string rem = rest.substr(linkClose + 4);
            char* end = nullptr;
            uint32 lvl = strtoul(rem.c_str(), &end, 10);
            if (lvl > 0)
            {
                targetLvl = lvl;
            }
        }
    }
    else
    {
        char const* start = rest.c_str();
        char* end = nullptr;
        itemId = strtoul(start, &end, 10);
        if (end && *end)
        {
            uint32 const lvl = strtoul(end, nullptr, 10);
            if (lvl > 0)
                targetLvl = lvl;
        }
    }

    outItemId = itemId;
    outTargetLvl = targetLvl ? std::clamp<uint32>(targetLvl, 1, 80) : 0;
    return outItemId > 0;
}

namespace
{
    class ItemScalingCommandScript final : public AllCommandScript
    {
    public:
        ItemScalingCommandScript() : AllCommandScript("ItemScalingCommandScript") {}

        bool CanExecuteCommand(ChatHandler* handler, char const* command, char const* args) override
        {
            if (!command)
            {
                return true;
            }

            if (std::strcmp(command, "itemscaling") != 0 && std::strcmp(command, "mils") != 0)
            {
                return true;
            }

            if (handler && handler->GetSession() && handler->GetSession()->GetSecurity() < SEC_MODERATOR)
            {
                handler->SendSysMessage("You do not have permission to use this command.");
                return false;
            }

            std::string subcmd;
            std::string rest;
            if (args && *args)
            {
                std::string argStr(args);
                auto spacePos = argStr.find(' ');
                if (spacePos != std::string::npos)
                {
                    subcmd = argStr.substr(0, spacePos);
                    rest = argStr.substr(spacePos + 1);
                }
                else
                {
                    subcmd = argStr;
                }
            }

            if (subcmd.empty() || subcmd == "status")
            {
                HandleStatus(handler);
                return false;
            }

            if (subcmd == "reload")
            {
                if (handler)
                {
                    handler->SendSysMessage("[ItemScaling] Use .reload config to reload operational settings. Live, allocation, and formula settings require a worldserver restart.");
                }
                return false;
            }

            if (subcmd == "preview")
            {
                HandlePreview(handler, rest);
                return false;
            }

            if (subcmd == "generate" || subcmd == "create" || subcmd == "test")
            {
                HandleGenerate(handler, rest);
                return false;
            }

            if (handler)
            {
                handler->SendSysMessage("|cff3399ff[ItemScaling] Commands:|r");
                handler->SendSysMessage("  .itemscaling status");
                handler->SendSysMessage("  .itemscaling preview <itemId> [targetLevel]");
                handler->SendSysMessage("  .itemscaling generate <itemId> [targetLevel]");
                handler->SendSysMessage("  .itemscaling reload");
            }
            return false;
        }

    private:
        void HandleStatus(ChatHandler* handler)
        {
            if (!handler)
            {
                return;
            }

            handler->SendSysMessage("|cff3399ff=== [Turtle WoW Item Level Scaling Status] ===|r");
            handler->PSendSysMessage("Module State: %s", sItemScalingConfig->Enable ? "|cff00ff00ENABLED|r" : "|cffff0000DISABLED|r");
            handler->PSendSysMessage("Scaling Method: %s", sItemScalingConfig->Method == SCALING_METHOD_DYNAMIC ? "Dynamic" : "Fixed");
            handler->PSendSysMessage("AutoBalance Synergy: %s", sItemScalingConfig->UseAutoBalanceSettings ? "|cff00ff00ACTIVE (Adopting AutoBalance Settings)|r" : "|cffff8000INACTIVE (Standalone Config)|r");
            handler->PSendSysMessage("Dynamic Dungeons: Floor -%u, Ceiling +%u", sItemScalingConfig->DynamicFloorDungeons, sItemScalingConfig->DynamicCeilingDungeons);
            handler->PSendSysMessage("Dynamic Heroic Dungeons: Floor -%u, Ceiling +%u", sItemScalingConfig->DynamicFloorHeroicDungeons, sItemScalingConfig->DynamicCeilingHeroicDungeons);
            handler->PSendSysMessage("Dynamic Heroic Dungeons: TBC [-%u, +%u], Wrath [-%u, +%u]",
                sItemScalingConfig->DynamicFloorHeroicDungeonsTBC, sItemScalingConfig->DynamicCeilingHeroicDungeonsTBC,
                sItemScalingConfig->DynamicFloorHeroicDungeonsWrath, sItemScalingConfig->DynamicCeilingHeroicDungeonsWrath);
            handler->PSendSysMessage("Dynamic Raids (Default): Floor -%u, Ceiling +%u", sItemScalingConfig->DynamicFloorRaids, sItemScalingConfig->DynamicCeilingRaids);
            handler->PSendSysMessage("Dynamic Raids (10M / 15M / 20M / 25M / 40M): 10M [-%u, +%u], 15M [-%u, +%u], 20M [-%u, +%u], 25M [-%u, +%u], 40M [-%u, +%u]",
                sItemScalingConfig->DynamicFloorRaid10M, sItemScalingConfig->DynamicCeilingRaid10M,
                sItemScalingConfig->DynamicFloorRaid15M, sItemScalingConfig->DynamicCeilingRaid15M,
                sItemScalingConfig->DynamicFloorRaid20M, sItemScalingConfig->DynamicCeilingRaid20M,
                sItemScalingConfig->DynamicFloorRaid25M, sItemScalingConfig->DynamicCeilingRaid25M,
                sItemScalingConfig->DynamicFloorRaid40M, sItemScalingConfig->DynamicCeilingRaid40M);
            handler->PSendSysMessage("Dynamic Heroic Raids: Default [-%u, +%u], 10M [-%u, +%u], 25M [-%u, +%u]",
                sItemScalingConfig->DynamicFloorHeroicRaids, sItemScalingConfig->DynamicCeilingHeroicRaids,
                sItemScalingConfig->DynamicFloorRaid10MHeroic, sItemScalingConfig->DynamicCeilingRaid10MHeroic,
                sItemScalingConfig->DynamicFloorRaid25MHeroic, sItemScalingConfig->DynamicCeilingRaid25MHeroic);
            handler->PSendSysMessage("Per-Instance Overrides: %u configured", static_cast<uint32>(sItemScalingConfig->DynamicOverrides.size()));
            handler->PSendSysMessage("Scale Chests & GameObjects: %s", sItemScalingConfig->ScaleChests ? "|cff00ff00ENABLED|r" : "|cffff0000DISABLED|r");
            handler->PSendSysMessage("Preserve Native Loot: %s", sItemScalingConfig->PreserveNativeLoot ? "|cff00ff00ENABLED|r" : "|cffff0000DISABLED|r");
            handler->PSendSysMessage("Directional Scaling: ScaleUp=%s, ScaleDown=%s",
                sItemScalingConfig->ScaleUp ? "Yes" : "No", sItemScalingConfig->ScaleDown ? "Yes" : "No");
            handler->PSendSysMessage("RealPlayersOnly: %s, IncludeGameMasters: %s",
                sItemScalingConfig->RealPlayersOnly ? "Yes" : "No", sItemScalingConfig->IncludeGameMasters ? "Yes" : "No");
            handler->PSendSysMessage("RequiredLevel Policy: %s", GetPolicyName(sItemScalingConfig->ReqLevelPolicy));
            handler->PSendSysMessage("RandomSuffix Mode: %u (0=Skip, 1=Bake)", static_cast<uint32>(sItemScalingConfig->RandomSuffixMode));
            handler->PSendSysMessage("Formula Version: %u, Generator Revision: %u", sItemScalingConfig->FormulaVersion, sItemScalingConfig->GetGeneratorRevision());
            handler->PSendSysMessage("Database Synchronized: %s", sItemScalingRegistry->IsDbSynchronized() ? "|cff00ff00YES|r" : "|cffff0000NO|r");
            handler->PSendSysMessage("Registry Initialized: %s", sItemScalingRegistry->IsInitialized() ? "|cff00ff00YES|r" : "|cffff0000NO|r");
            handler->PSendSysMessage("In-Memory Scaled Variants: |cff00ff00%u|r", static_cast<uint32>(sItemScalingRegistry->GetIndexedVariantCount()));
            handler->PSendSysMessage("Allocated Synthetic Entries: |cff00ff00%u|r", static_cast<uint32>(sItemScalingRegistry->GetSyntheticEntryCount()));

            auto live = sItemScalingLive->GetDiagnostics();
            handler->PSendSysMessage("Live.Enable=%u | Live publication: %s | GenerationMode=%u (1=Entry and Drop, 2=Drop)",
                static_cast<uint32>(sItemScalingConfig->LiveEnable), live.enabled ? "Active" : "Inactive", live.generationMode);
            handler->PSendSysMessage("Live.ReservedSlots=%u | Available slots: %u",
                sItemScalingConfig->LiveReservedSlots, static_cast<uint32>(live.available));
            handler->PSendSysMessage("Live variants: Queued=%u Pending=%u Durable=%u Ready=%u Failures=%u",
                static_cast<uint32>(live.queued), static_cast<uint32>(live.pending),
                static_cast<uint32>(live.durable), static_cast<uint32>(live.ready), static_cast<uint32>(live.failures));
            handler->PSendSysMessage("Registry variants: Staged=%u Queued=%u Durable=%u",
                static_cast<uint32>(sItemScalingRegistry->GetStagedVariantCount()),
                static_cast<uint32>(sItemScalingRegistry->GetQueuedVariantCount()),
                static_cast<uint32>(sItemScalingRegistry->GetDurableVariantCount()));
            handler->SendSysMessage("|cffaaaaaaUsage: .itemscaling preview <itemId> [targetLevel]|r");
        }

        void HandlePreview(ChatHandler* handler, std::string const& rest)
        {
            if (!handler)
                return;

            uint32 itemId = 0;
            uint32 requestedLevel = 0;
            if (!ParseItemAndLevelArgs(rest, itemId, requestedLevel))
            {
                handler->SendSysMessage("Usage: .itemscaling preview <itemId|itemLink> [targetLevel]");
                return;
            }

            VariantKey sourceKey;
            bool const suppliedVariant = sItemScalingRegistry->GetVariantKey(itemId, sourceKey);
            bool const useSuppliedVariant = suppliedVariant && requestedLevel == 0;
            uint32 const baseEntry = suppliedVariant ? sourceKey.baseEntry : itemId;
            uint8 const targetLevel = static_cast<uint8>(requestedLevel ? requestedLevel :
                (suppliedVariant ? sourceKey.targetEffectiveLevel : 60));
            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(baseEntry);
            if (!proto)
            {
                handler->PSendSysMessage("|cffff0000Item %u not found.|r", baseEntry);
                return;
            }

            auto const* config = sItemScalingConfig;
            handler->PSendSysMessage("|cff3399ff[ItemScaling Preview]|r Item %u '%s' (Quality %u, Type %u/%u)",
                baseEntry, proto->Name1.c_str(), proto->Quality, proto->Class, proto->SubClass);
            if (!config->Enable)
                handler->SendSysMessage("|cffff8000[Policy]|r Item scaling is disabled.");
            if (!config->IsQualityEnabled(proto->Quality))
                handler->PSendSysMessage("|cffff8000[Policy]|r Quality %u is disabled for scaling.", proto->Quality);
            if (config->IsItemExcluded(baseEntry))
                handler->SendSysMessage("|cffff8000[Policy]|r This item is excluded by configuration.");
            if (proto->Bonding == BIND_ACCOUNT)
                handler->SendSysMessage("|cffff8000[Policy]|r Turtle account-bound items are preserved natively.");
            if (!useSuppliedVariant &&
                ((proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR) ||
                 proto->InventoryType == INVTYPE_NON_EQUIP ||
                 proto->InventoryType == INVTYPE_BAG ||
                 proto->InventoryType == INVTYPE_QUIVER ||
                 proto->InventoryType == INVTYPE_AMMO ||
                 proto->InventoryType == INVTYPE_RELIC ||
                 proto->InventoryType == INVTYPE_TABARD))
            {
                handler->PSendSysMessage("|cffff8000[Ineligible]|r Item does not meet scaling requirements (InventoryType %u).", proto->InventoryType);
                return;
            }

            if (!config->ScaleUniqueItems && (proto->MaxCount != 0 || (proto->Flags & ITEM_FLAG_UNIQUE_EQUIPPED)))
                handler->SendSysMessage("|cffff8000[Policy]|r Unique or limited-count items are preserved natively.");
            if (proto->StartQuest != 0 || proto->ScriptId != 0)
                handler->SendSysMessage("|cffff8000[Policy]|r Quest-starting or scripted items are preserved natively.");

            uint8 const nativeLevel = ItemScalingFormula::GetNativeReferenceLevel(proto);
            if (config->PreserveNativeLoot && ItemScalingFormula::IsNativeTargetMatch(proto, targetLevel, targetLevel))
                handler->PSendSysMessage("|cffff8000[Policy]|r Native level %u matches the target and the original item is preserved.", nativeLevel);
            if (!config->ScaleDown && targetLevel < nativeLevel)
                handler->SendSysMessage("|cffff8000[Policy]|r ScaleDown is disabled for loot.");
            if (!config->ScaleUp && targetLevel > nativeLevel)
                handler->SendSysMessage("|cffff8000[Policy]|r ScaleUp is disabled for loot.");
            if (targetLevel < config->MinLevel || targetLevel > config->MaxLevel)
                handler->SendSysMessage("|cffff8000[Policy]|r This target is outside the configured loot scaling level range.");

            int32 const randomPropertyId = suppliedVariant ? sourceKey.randomPropertyId : 0;
            if (proto->RandomProperty && config->RandomSuffixMode == RandomSuffixScalingMode::Skip)
                handler->SendSysMessage("|cffff8000[Policy]|r Items with random properties are preserved natively in Skip mode.");
            else if (proto->RandomProperty && randomPropertyId == 0)
                handler->SendSysMessage("|cffff8000[Preview]|r Showing base stats. Each rolled suffix has its own variant.");

            uint16 const targetIlvl = useSuppliedVariant ? sourceKey.targetItemLevel :
                sItemScalingBaseline->CalculateTargetItemLevel(proto, targetLevel, nativeLevel);
            if (targetIlvl == 0)
            {
                handler->PSendSysMessage("|cffff0000[ItemScaling]|r Could not calculate an item level for target %u.", targetLevel);
                return;
            }

            uint32 existingEntry = itemId;
            if (!useSuppliedVariant)
            {
                existingEntry = sItemScalingRegistry->FindExistingVariant(proto, targetLevel, targetIlvl,
                    config->FormulaVersion, targetLevel, randomPropertyId);
            }

            ItemPrototype const* loadedProto = existingEntry ? sObjectMgr.GetItemPrototype(existingEntry) : nullptr;
            if (!loadedProto && randomPropertyId != 0 && !ItemScalingFormula::CanBakeRandomProperty(*proto, randomPropertyId))
            {
                handler->PSendSysMessage("|cffff8000[Preview]|r Random property %d cannot be baked for this item.", randomPropertyId);
                return;
            }

            ItemPrototype projected{};
            if (!loadedProto)
                projected = ItemScalingFormula::CreateScaledTemplate(proto, 0, targetLevel, targetIlvl, config->FormulaVersion,
                    targetLevel, randomPropertyId);
            ItemPrototype const& scaled = loadedProto ? *loadedProto : projected;

            handler->PSendSysMessage("Target Level: %u (Native %u) | Item Level: %u -> %u | Required Level: %u -> %u",
                targetLevel, nativeLevel, proto->ItemLevel, scaled.ItemLevel, proto->RequiredLevel, scaled.RequiredLevel);
            if (loadedProto)
            {
                handler->PSendSysMessage("Synthetic Variant: |cff00ff00Loaded (ID %u)|r", existingEntry);
                WorldSession* session = handler->GetSession();
                if (session && !session->IsHeadless() && session->GetPlayer() && session->GetPlayer()->IsInWorld())
                {
                    WorldPacket query(CMSG_ITEM_QUERY_SINGLE, sizeof(uint32) + sizeof(uint64));
                    query << existingEntry << uint64(0);
                    session->HandleItemQuerySingleOpcode(query);
                }
            }
            else
            {
                handler->SendSysMessage(sItemScalingLive->GetDiagnostics().enabled
                    ? "Synthetic Variant: |cffffd100No loaded match. Preview only.|r"
                    : "Synthetic Variant: |cffffd100No loaded match. Live publication is inactive.|r");
            }

            if (proto->Armor != 0 || scaled.Armor != 0)
                handler->PSendSysMessage("  Armor: %d -> %d", proto->Armor, scaled.Armor);
            if (proto->Block != 0 || scaled.Block != 0)
                handler->PSendSysMessage("  Block Value: %u -> %u", proto->Block, scaled.Block);

            if (proto->Class == ITEM_CLASS_WEAPON && proto->Delay > 0)
            {
                handler->PSendSysMessage("  Weapon Speed: %.2fs | Damage: %.0f-%.0f -> %.0f-%.0f | DPS: %.1f -> %.1f",
                    proto->Delay / 1000.0f, proto->Damage[0].DamageMin, proto->Damage[0].DamageMax,
                    scaled.Damage[0].DamageMin, scaled.Damage[0].DamageMax, GetWeaponDps(*proto), GetWeaponDps(scaled));
            }

            std::map<uint32, std::pair<int64, int64>> stats;
            for (auto const& stat : proto->ItemStat)
                if (stat.ItemStatValue != 0)
                    stats[stat.ItemStatType].first += stat.ItemStatValue;
            for (auto const& stat : scaled.ItemStat)
                if (stat.ItemStatValue != 0)
                    stats[stat.ItemStatType].second += stat.ItemStatValue;

            for (auto const& [type, values] : stats)
            {
                auto const [baseValue, scaledValue] = values;
                if (char const* name = GetStatName(type))
                    handler->PSendSysMessage("  %s: %lld -> %lld", name, static_cast<long long>(baseValue), static_cast<long long>(scaledValue));
                else
                    handler->PSendSysMessage("  Stat %u: %lld -> %lld", type, static_cast<long long>(baseValue), static_cast<long long>(scaledValue));
            }

            auto showResistance = [&](char const* school, int32 original, int32 updated)
            {
                if (original != updated)
                    handler->PSendSysMessage("  %s Resistance: %d -> %d", school, original, updated);
            };
            showResistance("Holy", proto->HolyRes, scaled.HolyRes);
            showResistance("Fire", proto->FireRes, scaled.FireRes);
            showResistance("Nature", proto->NatureRes, scaled.NatureRes);
            showResistance("Frost", proto->FrostRes, scaled.FrostRes);
            showResistance("Shadow", proto->ShadowRes, scaled.ShadowRes);
            showResistance("Arcane", proto->ArcaneRes, scaled.ArcaneRes);

            for (uint32 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            {
                uint32 const original = proto->Spells[i].SpellId;
                uint32 const updated = scaled.Spells[i].SpellId;
                bool const origEquip = (original != 0 && proto->Spells[i].SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP);
                bool const updEquip = (updated != 0 && scaled.Spells[i].SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP);
                if (!origEquip && !updEquip)
                    continue;

                EquipSpellFamily const origFamily = ItemScalingEquipSpell::GetSpellFamily(original);
                EquipSpellFamily const updFamily = ItemScalingEquipSpell::GetSpellFamily(updated);
                if (origFamily == EQUIP_SPELL_FAMILY_NONE && updFamily == EQUIP_SPELL_FAMILY_NONE)
                    continue;

                char const* family = ItemScalingEquipSpell::GetFamilyName(updFamily != EQUIP_SPELL_FAMILY_NONE ? updFamily : origFamily);
                int32 const originalValue = ItemScalingEquipSpell::GetEquipSpellBaseValue(original);
                int32 const updatedValue = ItemScalingEquipSpell::GetEquipSpellBaseValue(updated);
                handler->PSendSysMessage("  Equip Spell [%s]: %d (Spell %u) -> %d (Spell %u)",
                    family, originalValue, original, updatedValue, updated);
            }
        }

        void HandleGenerate(ChatHandler* handler, std::string const& rest)
        {
            if (!handler)
            {
                return;
            }

            uint32 itemId = 0;
            uint32 targetLvl = 60;
            if (!ParseItemAndLevelArgs(rest, itemId, targetLvl))
            {
                handler->SendSysMessage("Usage: .itemscaling generate <itemId|itemLink> [targetLevel]");
                return;
            }

            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(itemId);
            if (!proto)
            {
                handler->PSendSysMessage("|cffff0000Item %u not found.|r", itemId);
                return;
            }

            if (sItemScalingRegistry->IsSynthetic(itemId))
            {
                handler->PSendSysMessage("|cffff8000Item %u is already a synthetic scaled variant.|r", itemId);
                return;
            }

            if (!ItemScalingFormula::IsScalableEquipment(proto))
            {
                handler->PSendSysMessage("|cffff8000Item %u '%s' is not scalable equipment.|r", itemId, proto->Name1.c_str());
                return;
            }

            if (proto->StartQuest != 0 || proto->ScriptId != 0)
            {
                handler->PSendSysMessage("|cffff8000Item %u '%s' is a quest-starting or scripted item and is preserved natively.|r", itemId, proto->Name1.c_str());
                return;
            }

            uint8 origRef = ItemScalingFormula::GetNativeReferenceLevel(proto);
            if (sItemScalingConfig->PreserveNativeLoot &&
                ItemScalingFormula::IsNativeTargetMatch(proto, static_cast<uint8>(targetLvl), static_cast<uint8>(targetLvl), static_cast<uint8>(targetLvl)))
            {
                handler->PSendSysMessage("|cffff8000Item %u '%s' (Native Lv %u) already matches target level %u and is preserved natively.|r",
                    itemId, proto->Name1.c_str(), origRef, targetLvl);
                return;
            }

            uint16 targetIlvl = sItemScalingBaseline->CalculateTargetItemLevel(proto, static_cast<uint8>(targetLvl), origRef);
            if (targetIlvl == 0)
            {
                handler->PSendSysMessage("|cffff0000[ItemScaling]|r Could not calculate an item level for target %u.", targetLvl);
                return;
            }

            int32 randomPropId = 0;
            if (proto->RandomProperty != 0)
            {
                if (sItemScalingConfig->RandomSuffixMode == RandomSuffixScalingMode::Skip)
                {
                    handler->PSendSysMessage("|cffff8000Item %u '%s' has random properties and RandomSuffix.Mode is Skip.|r",
                        itemId, proto->Name1.c_str());
                    return;
                }
                randomPropId = Item::GenerateItemRandomPropertyId(proto->ItemId);
                if (randomPropId == 0 || !ItemScalingFormula::CanBakeRandomProperty(*proto, randomPropId))
                {
                    handler->PSendSysMessage("|cffff8000Item %u '%s' rolled random property %d which cannot be baked.|r",
                        itemId, proto->Name1.c_str(), randomPropId);
                    return;
                }
            }

            uint32 stagedEntry = 0;
            bool alreadyCommitted = false;
            uint32 variantEntry = sItemScalingRegistry->FindOrRequestVariant(
                proto,
                static_cast<uint8>(targetLvl),
                targetIlvl,
                sItemScalingConfig->FormulaVersion,
                static_cast<uint8>(targetLvl),
                randomPropId,
                &stagedEntry,
                &alreadyCommitted
            );

            if (variantEntry != 0)
            {
                handler->PSendSysMessage("|cff00ff00[ItemScaling] Loaded variant %u for '%s' (Base %u) -> Target Lv %u (Ilvl %u)|r",
                    variantEntry, proto->Name1.c_str(), proto->ItemId, targetLvl, targetIlvl);
                WorldSession* session = handler->GetSession();
                if (session && session->GetPlayer() && session->GetPlayer()->IsInWorld())
                {
                    if (!session->IsHeadless())
                    {
                        WorldPacket query(CMSG_ITEM_QUERY_SINGLE, sizeof(uint32) + sizeof(uint64));
                        query << variantEntry << uint64(0);
                        session->HandleItemQuerySingleOpcode(query);
                    }
                    Item* added = session->GetPlayer()->AddItem(variantEntry, 1);
                    if (!added)
                    {
                        handler->SendSysMessage("|cffff8000[ItemScaling] Warning: Could not add item to bags (inventory full).|r");
                    }
                }
            }
            else if (stagedEntry != 0)
            {
                if (alreadyCommitted)
                {
                    handler->PSendSysMessage("[ItemScaling] Variant %u is already durably saved in the database. Restart the worldserver to load it.", stagedEntry);
                }
                else
                {
                    handler->PSendSysMessage("[ItemScaling] Variant request %u queued for persistence. It becomes available after persistence and a worldserver restart.", stagedEntry);
                }
            }
            else
            {
                handler->PSendSysMessage("|cffff0000[ItemScaling] Failed to generate variant for '%s' (Base %u) at target level %u|r",
                    proto->Name1.c_str(), proto->ItemId, targetLvl);
            }
        }
    };
}

void AddItemScalingCommandScripts()
{
    new ItemScalingCommandScript();
}
