/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#include "ItemScalingConfig.h"
#include "ItemScalingSafety.h"
#include "ItemScalingVariance.h"
#include "Log.h"
#include "Maps/Map.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <random>
#include <sstream>
#include <string_view>
#include <vector>

namespace
{
    // The upstream heirloom quality has no named constant in Turtle's client schema.
    constexpr uint32 HeirloomQuality = 7;

    std::string_view TrimView(std::string_view sv)
    {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
            sv.remove_prefix(1);
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
            sv.remove_suffix(1);
        return sv;
    }

    std::string ToLower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    bool ParseStrictUInt32(std::string_view sv, uint32& out)
    {
        sv = TrimView(sv);
        if (sv.empty())
            return false;

        for (unsigned char c : sv)
        {
            if (!std::isdigit(c))
                return false;
        }

        std::string buf(sv);
        errno = 0;
        char* end = nullptr;
        unsigned long long val = std::strtoull(buf.c_str(), &end, 10);
        if (errno != 0 || end != buf.c_str() + buf.size() || val > std::numeric_limits<uint32>::max())
            return false;

        out = static_cast<uint32>(val);
        return true;
    }

    bool ParseStrictInt32(std::string_view sv, int32& out)
    {
        sv = TrimView(sv);
        if (sv.empty())
            return false;

        std::string buf(sv);
        errno = 0;
        char* end = nullptr;
        long long val = std::strtoll(buf.c_str(), &end, 10);
        if (errno != 0 || end != buf.c_str() + buf.size() ||
            val < std::numeric_limits<int32>::min() || val > std::numeric_limits<int32>::max())
            return false;

        out = static_cast<int32>(val);
        return true;
    }

    uint8 ClampLevelOffset(int32 val)
    {
        return static_cast<uint8>(std::clamp<int32>(val, 0, 80));
    }

    uint8 ClampUInt8(int32 val, int32 minVal, int32 maxVal)
    {
        return static_cast<uint8>(std::clamp<int32>(val, minVal, maxVal));
    }

    uint32 ClampUInt32(int32 val, int32 minVal, int32 maxVal)
    {
        return static_cast<uint32>(std::clamp<int32>(val, minVal, maxVal));
    }

    std::vector<std::string_view> SplitWhitespace(std::string_view sv)
    {
        std::vector<std::string_view> tokens;
        std::size_t pos = 0;
        while (pos < sv.size())
        {
            while (pos < sv.size() && (sv[pos] == ' ' || sv[pos] == '\t' || sv[pos] == '\r' || sv[pos] == '\n'))
                ++pos;
            if (pos >= sv.size())
                break;
            std::size_t end = pos;
            while (end < sv.size() && sv[end] != ' ' && sv[end] != '\t' && sv[end] != '\r' && sv[end] != '\n')
                ++end;
            tokens.push_back(sv.substr(pos, end - pos));
            pos = end;
        }
        return tokens;
    }
}

ItemScalingConfig* ItemScalingConfig::instance()
{
    static ItemScalingConfig instance;
    return &instance;
}

static uint32 ResolveMapMaxPlayers(Map const* map)
{
    if (!map)
        return 5;

    if (map->IsDungeon())
    {
        DungeonMap const* dMap = reinterpret_cast<DungeonMap const*>(map);
        uint32 maxP = dMap->GetMaxPlayers();
        if (maxP > 0)
            return maxP;
    }

    return map->IsRaid() ? 40 : 5;
}

VarianceWeights ItemScalingConfig::ParseVarianceWeights(std::string const& configStr)
{
    return ItemScalingVariance::ParseWeights(configStr);
}

int8 ItemScalingConfig::RollVarianceDelta(VarianceWeights const& weights, float randomRoll)
{
    if (!weights.HasAny())
        return 0;

    if (randomRoll < 0.0f)
    {
        float total = weights.TotalWeight();
        float maxRoll = (total > 100.0f) ? total : 100.0f;
        static thread_local std::mt19937 gen(std::random_device{}());
        std::uniform_real_distribution<float> dist(0.0f, maxRoll);
        randomRoll = dist(gen);
    }

    return ItemScalingVariance::RollDelta(weights, randomRoll);
}

void ItemScalingConfig::ParseItemScalingDynamicOverrides(std::string const& configStr)
{
    if (configStr.empty())
        return;

    std::stringstream ss(configStr);
    std::string entry;
    while (std::getline(ss, entry, ','))
    {
        std::vector<std::string_view> tokens = SplitWhitespace(entry);
        if (tokens.empty())
            continue;

        uint32 mapId = 0;
        if (!ParseStrictUInt32(tokens[0], mapId))
            continue;

        int32 ceiling = -1;
        int32 floor = -1;

        if (tokens.size() >= 5)
        {
            ParseStrictInt32(tokens[3], ceiling);
            ParseStrictInt32(tokens[4], floor);
        }
        else if (tokens.size() >= 3)
        {
            ParseStrictInt32(tokens[1], ceiling);
            ParseStrictInt32(tokens[2], floor);
        }
        else if (tokens.size() == 2)
        {
            ParseStrictInt32(tokens[1], ceiling);
        }

        auto& overrideEntry = DynamicOverrides[mapId];
        if (ceiling != -1)
            overrideEntry.ceiling = std::clamp<int32>(ceiling, 0, 80);
        if (floor != -1)
            overrideEntry.floor = std::clamp<int32>(floor, 0, 80);
    }
}

void ItemScalingConfig::ParseAutoBalanceDynamicOverrides(std::string const& configStr)
{
    if (configStr.empty())
        return;

    std::stringstream ss(configStr);
    std::string entry;
    while (std::getline(ss, entry, ','))
    {
        std::vector<std::string_view> tokens = SplitWhitespace(entry);
        if (tokens.empty())
            continue;

        uint32 mapId = 0;
        if (!ParseStrictUInt32(tokens[0], mapId))
            continue;

        int32 ceiling = -1;
        int32 floor = -1;

        if (tokens.size() >= 5)
        {
            ParseStrictInt32(tokens[3], ceiling);
            ParseStrictInt32(tokens[4], floor);
        }
        else if (tokens.size() == 4)
        {
            ParseStrictInt32(tokens[3], ceiling);
        }
        else if (tokens.size() == 3)
        {
            ParseStrictInt32(tokens[1], ceiling);
            ParseStrictInt32(tokens[2], floor);
        }

        auto& overrideEntry = DynamicOverrides[mapId];
        if (ceiling != -1)
            overrideEntry.ceiling = std::clamp<int32>(ceiling, 0, 80);
        if (floor != -1)
            overrideEntry.floor = std::clamp<int32>(floor, 0, 80);
    }
}

void ItemScalingConfig::Load(bool reload)
{
    ++Revision;

    auto const randomSuffixMode = sConfig.GetIntDefault("ItemScaling.RandomSuffix.Mode", 1) == 1
        ? RandomSuffixScalingMode::Bake : RandomSuffixScalingMode::Skip;
    bool const preserveNonZeroStats = sConfig.GetBoolDefault("ItemScaling.PreserveNonZeroStats", true);
    bool const scaleEquipSpells = sConfig.GetBoolDefault("ItemScaling.ScaleEquipSpells", true);
    uint8 const formulaVersion = ClampUInt8(sConfig.GetIntDefault("ItemScaling.FormulaVersion", 1), 1, 255);

    bool const liveEnable = sConfig.GetBoolDefault("ItemScaling.Live.Enable", true);
    uint8 const liveGenerationMode = ClampUInt8(sConfig.GetIntDefault("ItemScaling.Live.GenerationMode", 2), 1, 2);
    uint32 const liveReservedSlots = ClampUInt32(sConfig.GetIntDefault("ItemScaling.Live.ReservedSlots", 4096), 1, 250000);
    uint32 const liveMaxPendingVariants = ClampUInt32(sConfig.GetIntDefault("ItemScaling.Live.MaxPendingVariants", 4096), 1, 250000);
    uint32 const liveMaxPublishPerTick = ClampUInt32(sConfig.GetIntDefault("ItemScaling.Live.MaxPublishPerTick", 64), 1, 256);
    uint32 const liveLootWaitTimeoutMs = ClampUInt32(sConfig.GetIntDefault("ItemScaling.Live.LootWaitTimeoutMs", 10000), 1000, 60000);

    if (reload)
    {
        if (formulaVersion != FormulaVersion || preserveNonZeroStats != PreserveNonZeroStats ||
            scaleEquipSpells != ScaleEquipSpells || randomSuffixMode != RandomSuffixMode)
        {
            sLog.outString("[ItemScaling] FormulaVersion, PreserveNonZeroStats, ScaleEquipSpells, and RandomSuffix.Mode require a restart.");
        }

        if (liveEnable != LiveEnable || liveGenerationMode != LiveGenerationMode ||
            liveReservedSlots != LiveReservedSlots || liveMaxPendingVariants != LiveMaxPendingVariants ||
            liveMaxPublishPerTick != LiveMaxPublishPerTick || liveLootWaitTimeoutMs != LiveLootWaitTimeoutMs)
        {
            sLog.outString("[ItemScaling] Live.* settings require a restart.");
        }
    }
    else
    {
        FormulaVersion = formulaVersion;
        PreserveNonZeroStats = preserveNonZeroStats;
        ScaleEquipSpells = scaleEquipSpells;
        RandomSuffixMode = randomSuffixMode;
        LiveEnable = liveEnable;
        LiveGenerationMode = liveGenerationMode;
        LiveReservedSlots = liveReservedSlots;
        LiveMaxPendingVariants = liveMaxPendingVariants;
        LiveMaxPublishPerTick = liveMaxPublishPerTick;
        LiveLootWaitTimeoutMs = liveLootWaitTimeoutMs;
    }

    Enable = sConfig.GetBoolDefault("ItemScaling.Enable", true);
    ScaleDungeons = sConfig.GetBoolDefault("ItemScaling.ScaleDungeons", true);
    ScaleRaids = sConfig.GetBoolDefault("ItemScaling.ScaleRaids", true);
    ScaleHeroics = sConfig.GetBoolDefault("ItemScaling.ScaleHeroics", true);

    ScaleHeroicDungeons = sConfig.GetBoolDefault("ItemScaling.Scale.HeroicDungeons", true);
    ScaleRaid10M = sConfig.GetBoolDefault("ItemScaling.Scale.Raid10M", true);
    ScaleRaid10MHeroic = sConfig.GetBoolDefault("ItemScaling.Scale.Raid10MHeroic", true);
    ScaleRaid15M = sConfig.GetBoolDefault("ItemScaling.Scale.Raid15M", true);
    ScaleRaid20M = sConfig.GetBoolDefault("ItemScaling.Scale.Raid20M", true);
    ScaleRaid25M = sConfig.GetBoolDefault("ItemScaling.Scale.Raid25M", true);
    ScaleRaid25MHeroic = sConfig.GetBoolDefault("ItemScaling.Scale.Raid25MHeroic", true);
    ScaleRaid40M = sConfig.GetBoolDefault("ItemScaling.Scale.Raid40M", true);

    ScaleChests = sConfig.GetBoolDefault("ItemScaling.ScaleChests", true);

    std::string methodStr = ToLower(sConfig.GetStringDefault("ItemScaling.LevelScaling.Method", "dynamic"));
    Method = (methodStr == "fixed") ? SCALING_METHOD_FIXED : SCALING_METHOD_DYNAMIC;

    int32 rawMinLevel = std::clamp<int32>(sConfig.GetIntDefault("ItemScaling.MinLevel", 1), 1, 80);
    int32 rawMaxLevel = std::clamp<int32>(sConfig.GetIntDefault("ItemScaling.MaxLevel", 60), 1, 80);
    auto const levels = ItemScalingSafety::LevelRange(static_cast<uint32>(rawMinLevel), static_cast<uint32>(rawMaxLevel));
    MinLevel = levels.first;
    MaxLevel = levels.second;

    RealPlayersOnly = sConfig.GetBoolDefault("ItemScaling.RealPlayersOnly", true);
    IncludeGameMasters = sConfig.GetBoolDefault("ItemScaling.IncludeGameMasters", true);
    ScaleUp = sConfig.GetBoolDefault("ItemScaling.ScaleUp", true);
    ScaleDown = sConfig.GetBoolDefault("ItemScaling.ScaleDown", true);
    ScaleExistingScalingItems = sConfig.GetBoolDefault("ItemScaling.ScaleExistingScalingItems", false);
    ScaleUniqueItems = sConfig.GetBoolDefault("ItemScaling.ScaleUniqueItems", true);

    ScalePoor = sConfig.GetBoolDefault("ItemScaling.ScalePoor", sConfig.GetBoolDefault("ItemScaling.Quality.Poor", true));
    ScaleNormal = sConfig.GetBoolDefault("ItemScaling.ScaleCommon", sConfig.GetBoolDefault("ItemScaling.Quality.Normal", true));
    ScaleUncommon = sConfig.GetBoolDefault("ItemScaling.ScaleUncommon", sConfig.GetBoolDefault("ItemScaling.Quality.Uncommon", true));
    ScaleRare = sConfig.GetBoolDefault("ItemScaling.ScaleRare", sConfig.GetBoolDefault("ItemScaling.Quality.Rare", true));
    ScaleEpic = sConfig.GetBoolDefault("ItemScaling.ScaleEpic", sConfig.GetBoolDefault("ItemScaling.Quality.Epic", true));
    ScaleLegendary = sConfig.GetBoolDefault("ItemScaling.ScaleLegendary", sConfig.GetBoolDefault("ItemScaling.Quality.Legendary", true));
    ScaleArtifact = sConfig.GetBoolDefault("ItemScaling.ScaleArtifact", sConfig.GetBoolDefault("ItemScaling.Quality.Artifact", true));
    ScaleHeirloom = sConfig.GetBoolDefault("ItemScaling.ScaleHeirloom", sConfig.GetBoolDefault("ItemScaling.Quality.Heirloom", false));

    std::string reqPolicyStr = ToLower(sConfig.GetStringDefault("ItemScaling.RequiredLevel.Policy", "target"));
    if (reqPolicyStr == "player")
        ReqLevelPolicy = REQ_POLICY_PLAYER;
    else if (reqPolicyStr == "target-capped-player")
        ReqLevelPolicy = REQ_POLICY_TARGET_CAPPED_PLAYER;
    else
        ReqLevelPolicy = REQ_POLICY_TARGET;

    PreserveNativeLoot = sConfig.GetBoolDefault("ItemScaling.PreserveNativeLoot", true);

    DynamicFloorDungeons = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Dungeons", 3));
    DynamicCeilingDungeons = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Dungeons", 0));
    DynamicFloorHeroicDungeons = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.HeroicDungeons", 3));
    DynamicCeilingHeroicDungeons = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.HeroicDungeons", 0));
    DynamicFloorHeroicDungeonsTBC = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.HeroicDungeons.TBC", DynamicFloorHeroicDungeons));
    DynamicCeilingHeroicDungeonsTBC = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.HeroicDungeons.TBC", DynamicCeilingHeroicDungeons));
    DynamicFloorHeroicDungeonsWrath = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.HeroicDungeons.Wrath", DynamicFloorHeroicDungeons));
    DynamicCeilingHeroicDungeonsWrath = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.HeroicDungeons.Wrath", DynamicCeilingHeroicDungeons));

    DynamicFloorRaids = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raids", 3));
    DynamicCeilingRaids = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raids", 0));
    DynamicFloorHeroicRaids = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.HeroicRaids", DynamicFloorRaids));
    DynamicCeilingHeroicRaids = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.HeroicRaids", DynamicCeilingRaids));
    DynamicFloorRaid10M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid10M", DynamicFloorRaids));
    DynamicCeilingRaid10M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid10M", DynamicCeilingRaids));
    DynamicFloorRaid10MHeroic = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid10MHeroic", DynamicFloorHeroicRaids));
    DynamicCeilingRaid10MHeroic = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid10MHeroic", DynamicCeilingHeroicRaids));
    DynamicFloorRaid15M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid15M", DynamicFloorRaids));
    DynamicCeilingRaid15M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid15M", DynamicCeilingRaids));
    DynamicFloorRaid20M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid20M", DynamicFloorRaids));
    DynamicCeilingRaid20M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid20M", DynamicCeilingRaids));
    DynamicFloorRaid25M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid25M", DynamicFloorRaids));
    DynamicCeilingRaid25M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid25M", DynamicCeilingRaids));
    DynamicFloorRaid25MHeroic = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid25MHeroic", DynamicFloorHeroicRaids));
    DynamicCeilingRaid25MHeroic = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid25MHeroic", DynamicCeilingHeroicRaids));
    DynamicFloorRaid40M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Floor.Raid40M", DynamicFloorRaids));
    DynamicCeilingRaid40M = ClampLevelOffset(sConfig.GetIntDefault("ItemScaling.Dynamic.Ceiling.Raid40M", DynamicCeilingRaids));

    FloorVarianceEnable = sConfig.GetBoolDefault("ItemScaling.Dynamic.Floor.Variance.Enable", true);
    CeilingVarianceEnable = sConfig.GetBoolDefault("ItemScaling.Dynamic.Ceiling.Variance.Enable", false);
    VarianceScope = ClampUInt8(sConfig.GetIntDefault("ItemScaling.Dynamic.Variance.Scope", 0), 0, 1);

    FloorVarianceDungeons = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Dungeons", "-1:20.0, -2:10.0, -3:5.0"));
    CeilingVarianceDungeons = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Dungeons", ""));
    FloorVarianceHeroicDungeons = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.HeroicDungeons", "-1:20.0, -2:10.0, -3:5.0"));
    CeilingVarianceHeroicDungeons = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.HeroicDungeons", ""));
    FloorVarianceHeroicDungeonsTBC = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.HeroicDungeons.TBC", ""));
    CeilingVarianceHeroicDungeonsTBC = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.HeroicDungeons.TBC", ""));
    FloorVarianceHeroicDungeonsWrath = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.HeroicDungeons.Wrath", ""));
    CeilingVarianceHeroicDungeonsWrath = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.HeroicDungeons.Wrath", ""));
    FloorVarianceRaids = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raids", ""));
    CeilingVarianceRaids = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raids", ""));
    FloorVarianceHeroicRaids = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.HeroicRaids", ""));
    CeilingVarianceHeroicRaids = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.HeroicRaids", ""));

    FloorVarianceRaid10M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid10M", ""));
    CeilingVarianceRaid10M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid10M", ""));
    FloorVarianceRaid10MHeroic = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid10MHeroic", ""));
    CeilingVarianceRaid10MHeroic = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid10MHeroic", ""));
    FloorVarianceRaid15M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid15M", ""));
    CeilingVarianceRaid15M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid15M", ""));
    FloorVarianceRaid20M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid20M", ""));
    CeilingVarianceRaid20M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid20M", ""));
    FloorVarianceRaid25M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid25M", ""));
    CeilingVarianceRaid25M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid25M", ""));
    FloorVarianceRaid25MHeroic = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid25MHeroic", ""));
    CeilingVarianceRaid25MHeroic = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid25MHeroic", ""));
    FloorVarianceRaid40M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Floor.Variance.Raid40M", ""));
    CeilingVarianceRaid40M = ParseVarianceWeights(sConfig.GetStringDefault("ItemScaling.Dynamic.Ceiling.Variance.Raid40M", ""));

    DynamicOverrides.clear();

    UseAutoBalanceSettings = sConfig.GetBoolDefault("ItemScaling.UseAutoBalanceSettings", false);
    if (UseAutoBalanceSettings)
    {
        std::string abMethod = ToLower(sConfig.GetStringDefault("AutoBalance.LevelScaling.Method", ""));
        if (abMethod == "fixed")
            Method = SCALING_METHOD_FIXED;
        else if (abMethod == "dynamic")
            Method = SCALING_METHOD_DYNAMIC;
        else if (abMethod == "hybrid")
            sLog.outString("[ItemScaling] AutoBalance.LevelScaling.Method=hybrid is AutoBalance-only; keeping ItemScaling's own scaling method.");

        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.Dungeons", "").empty())
        {
            DynamicFloorDungeons = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.Dungeons", DynamicFloorDungeons));
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.Dungeons", "").empty())
        {
            DynamicCeilingDungeons = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.Dungeons", DynamicCeilingDungeons));
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.HeroicDungeons", "").empty())
        {
            DynamicFloorHeroicDungeons = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.HeroicDungeons", DynamicFloorHeroicDungeons));
            DynamicFloorHeroicDungeonsTBC = DynamicFloorHeroicDungeons;
            DynamicFloorHeroicDungeonsWrath = DynamicFloorHeroicDungeons;
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.HeroicDungeons", "").empty())
        {
            DynamicCeilingHeroicDungeons = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.HeroicDungeons", DynamicCeilingHeroicDungeons));
            DynamicCeilingHeroicDungeonsTBC = DynamicCeilingHeroicDungeons;
            DynamicCeilingHeroicDungeonsWrath = DynamicCeilingHeroicDungeons;
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.Raids", "").empty())
        {
            DynamicFloorRaids = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.Raids", DynamicFloorRaids));
            DynamicFloorRaid10M = DynamicFloorRaids;
            DynamicFloorRaid15M = DynamicFloorRaids;
            DynamicFloorRaid20M = DynamicFloorRaids;
            DynamicFloorRaid25M = DynamicFloorRaids;
            DynamicFloorRaid40M = DynamicFloorRaids;
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.Raids", "").empty())
        {
            DynamicCeilingRaids = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.Raids", DynamicCeilingRaids));
            DynamicCeilingRaid10M = DynamicCeilingRaids;
            DynamicCeilingRaid15M = DynamicCeilingRaids;
            DynamicCeilingRaid20M = DynamicCeilingRaids;
            DynamicCeilingRaid25M = DynamicCeilingRaids;
            DynamicCeilingRaid40M = DynamicCeilingRaids;
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.HeroicRaids", "").empty())
        {
            DynamicFloorHeroicRaids = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Floor.HeroicRaids", DynamicFloorHeroicRaids));
            DynamicFloorRaid10MHeroic = DynamicFloorHeroicRaids;
            DynamicFloorRaid25MHeroic = DynamicFloorHeroicRaids;
        }
        if (!sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.HeroicRaids", "").empty())
        {
            DynamicCeilingHeroicRaids = ClampLevelOffset(sConfig.GetIntDefault("AutoBalance.LevelScaling.DynamicLevel.Ceiling.HeroicRaids", DynamicCeilingHeroicRaids));
            DynamicCeilingRaid10MHeroic = DynamicCeilingHeroicRaids;
            DynamicCeilingRaid25MHeroic = DynamicCeilingHeroicRaids;
        }

        std::string abPerInstance = sConfig.GetStringDefault("AutoBalance.LevelScaling.DynamicLevel.PerInstance", "");
        if (abPerInstance.empty())
            abPerInstance = sConfig.GetStringDefault("AutoBalance.DynamicLevel.PerInstance", "");
        if (!abPerInstance.empty())
            ParseAutoBalanceDynamicOverrides(abPerInstance);
    }

    std::string perInstanceConfig = sConfig.GetStringDefault("ItemScaling.Dynamic.PerInstance", "");
    if (!perInstanceConfig.empty())
        ParseItemScalingDynamicOverrides(perInstanceConfig);

    if (!reload)
    {
        std::string syntheticStartRaw = sConfig.GetStringDefault("ItemScaling.SyntheticEntry.Start",
            sConfig.GetStringDefault("ItemScaling.SyntheticEntryStart", "auto").c_str());
        std::string syntheticStartLower = ToLower(std::string(TrimView(syntheticStartRaw)));
        if (syntheticStartLower == "auto" || syntheticStartLower == "0")
        {
            AutoSyntheticEntry = true;
            SyntheticEntryStart = 0;
        }
        else
        {
            AutoSyntheticEntry = false;
            uint32 parsedStart = 0;
            if (ParseStrictUInt32(syntheticStartLower, parsedStart) && parsedStart > 0)
            {
                SyntheticEntryStart = parsedStart;
            }
            else
            {
                sLog.outError("[ItemScaling] Invalid ItemScaling.SyntheticEntry.Start '%s'; falling back to 100000.",
                    syntheticStartRaw.c_str());
                SyntheticEntryStart = 100000;
            }
        }

        SyntheticEntryAutoOffset = ClampUInt32(
            sConfig.GetIntDefault("ItemScaling.SyntheticEntry.AutoOffset",
                sConfig.GetIntDefault("ItemScaling.SyntheticEntryAutoOffset", 1000)),
            1, 1000000);
        SyntheticEntryMaximum = ClampUInt32(
            sConfig.GetIntDefault("ItemScaling.SyntheticEntry.Maximum",
                sConfig.GetIntDefault("ItemScaling.SyntheticEntryMaximum", 2000000)),
            60000, 10000000);

        if (!AutoSyntheticEntry && SyntheticEntryStart > SyntheticEntryMaximum)
        {
            sLog.outError("[ItemScaling] ItemScaling.SyntheticEntry.Start (%u) exceeds ItemScaling.SyntheticEntry.Maximum (%u).",
                SyntheticEntryStart, SyntheticEntryMaximum);
        }
    }

    BracketStep = ClampUInt8(sConfig.GetIntDefault("ItemScaling.BracketStep", 1), 1, 80);

    ExcludedMapIds.clear();
    std::string excludedMaps = sConfig.GetStringDefault("ItemScaling.ExcludedMapIds", "");
    if (!excludedMaps.empty())
    {
        std::replace(excludedMaps.begin(), excludedMaps.end(), ',', ' ');
        for (std::string_view tok : SplitWhitespace(excludedMaps))
        {
            uint32 id = 0;
            if (ParseStrictUInt32(tok, id))
                ExcludedMapIds.insert(id);
        }
    }

    ExcludedItemIds.clear();
    std::string excludedItems = sConfig.GetStringDefault("ItemScaling.ExcludedItemIds", "");
    if (!excludedItems.empty())
    {
        std::replace(excludedItems.begin(), excludedItems.end(), ',', ' ');
        for (std::string_view tok : SplitWhitespace(excludedItems))
        {
            uint32 id = 0;
            if (ParseStrictUInt32(tok, id))
                ExcludedItemIds.insert(id);
        }
    }

    Debug = sConfig.GetBoolDefault("ItemScaling.Debug", false);
    Announce = sConfig.GetBoolDefault("ItemScaling.Announce", true);
}

uint8 ItemScalingConfig::GetGeneratorRevision() const
{
    // Both equip-spell settings use Turtle's persisted revision-2 identity.
    return ITEM_SCALING_GENERATOR_REVISION;
}

bool ItemScalingConfig::IsQualityEnabled(uint32 quality) const
{
    switch (quality)
    {
        case ITEM_QUALITY_POOR:      return ScalePoor;
        case ITEM_QUALITY_NORMAL:    return ScaleNormal;
        case ITEM_QUALITY_UNCOMMON:  return ScaleUncommon;
        case ITEM_QUALITY_RARE:      return ScaleRare;
        case ITEM_QUALITY_EPIC:      return ScaleEpic;
        case ITEM_QUALITY_LEGENDARY: return ScaleLegendary;
        case ITEM_QUALITY_ARTIFACT:  return ScaleArtifact;
        case HeirloomQuality:        return ScaleHeirloom;
        default:                     return false;
    }
}

bool ItemScalingConfig::IsMapExcluded(uint32 mapId) const
{
    return ExcludedMapIds.find(mapId) != ExcludedMapIds.end();
}

bool ItemScalingConfig::IsItemExcluded(uint32 itemId) const
{
    return ExcludedItemIds.find(itemId) != ExcludedItemIds.end();
}

uint8 ItemScalingConfig::GetDynamicFloor(bool isRaid, bool isHeroic, uint32 expansion, uint32 maxPlayers, uint32 mapId) const
{
    if (mapId > 0)
    {
        auto it = DynamicOverrides.find(mapId);
        if (it != DynamicOverrides.end() && it->second.floor >= 0)
            return static_cast<uint8>(it->second.floor);
    }

    if (isRaid)
    {
        if (isHeroic)
        {
            if (maxPlayers > 0 && maxPlayers <= 10) return DynamicFloorRaid10MHeroic;
            if (maxPlayers > 0 && maxPlayers <= 25) return DynamicFloorRaid25MHeroic;
            return DynamicFloorHeroicRaids;
        }

        if (maxPlayers > 0 && maxPlayers <= 10) return DynamicFloorRaid10M;
        if (maxPlayers > 0 && maxPlayers <= 15) return DynamicFloorRaid15M;
        if (maxPlayers > 0 && maxPlayers <= 20) return DynamicFloorRaid20M;
        if (maxPlayers > 0 && maxPlayers <= 25) return DynamicFloorRaid25M;
        if (maxPlayers > 25)  return DynamicFloorRaid40M;
        return DynamicFloorRaids;
    }

    if (isHeroic)
    {
        if (expansion == 1) return DynamicFloorHeroicDungeonsTBC;
        if (expansion == 2) return DynamicFloorHeroicDungeonsWrath;
        return DynamicFloorHeroicDungeons;
    }

    return DynamicFloorDungeons;
}

uint8 ItemScalingConfig::GetDynamicCeiling(bool isRaid, bool isHeroic, uint32 expansion, uint32 maxPlayers, uint32 mapId) const
{
    if (mapId > 0)
    {
        auto it = DynamicOverrides.find(mapId);
        if (it != DynamicOverrides.end() && it->second.ceiling >= 0)
            return static_cast<uint8>(it->second.ceiling);
    }

    if (isRaid)
    {
        if (isHeroic)
        {
            if (maxPlayers > 0 && maxPlayers <= 10) return DynamicCeilingRaid10MHeroic;
            if (maxPlayers > 0 && maxPlayers <= 25) return DynamicCeilingRaid25MHeroic;
            return DynamicCeilingHeroicRaids;
        }

        if (maxPlayers > 0 && maxPlayers <= 10) return DynamicCeilingRaid10M;
        if (maxPlayers > 0 && maxPlayers <= 15) return DynamicCeilingRaid15M;
        if (maxPlayers > 0 && maxPlayers <= 20) return DynamicCeilingRaid20M;
        if (maxPlayers > 0 && maxPlayers <= 25) return DynamicCeilingRaid25M;
        if (maxPlayers > 25)  return DynamicCeilingRaid40M;
        return DynamicCeilingRaids;
    }

    if (isHeroic)
    {
        if (expansion == 1) return DynamicCeilingHeroicDungeonsTBC;
        if (expansion == 2) return DynamicCeilingHeroicDungeonsWrath;
        return DynamicCeilingHeroicDungeons;
    }

    return DynamicCeilingDungeons;
}

uint8 ItemScalingConfig::GetDynamicFloor(Map const* map) const
{
    if (!map) return DynamicFloorDungeons;
    uint32 maxP = ResolveMapMaxPlayers(map);
    return GetDynamicFloor(map->IsRaid(), false, 0, maxP, map->GetId());
}

uint8 ItemScalingConfig::GetDynamicCeiling(Map const* map) const
{
    if (!map) return DynamicCeilingDungeons;
    uint32 maxP = ResolveMapMaxPlayers(map);
    return GetDynamicCeiling(map->IsRaid(), false, 0, maxP, map->GetId());
}

VarianceWeights ItemScalingConfig::GetDynamicFloorVarianceWeights(bool isRaid, bool isHeroic, uint32 expansion, uint32 maxPlayers, uint32 /*mapId*/) const
{
    if (isRaid)
    {
        if (isHeroic)
        {
            if (maxPlayers > 0 && maxPlayers <= 10 && FloorVarianceRaid10MHeroic.HasAny())
                return FloorVarianceRaid10MHeroic;
            if (maxPlayers > 0 && maxPlayers <= 25 && FloorVarianceRaid25MHeroic.HasAny())
                return FloorVarianceRaid25MHeroic;
            if (FloorVarianceHeroicRaids.HasAny())
                return FloorVarianceHeroicRaids;
            return FloorVarianceRaids;
        }

        if (maxPlayers > 0 && maxPlayers <= 10 && FloorVarianceRaid10M.HasAny()) return FloorVarianceRaid10M;
        if (maxPlayers > 0 && maxPlayers <= 15 && FloorVarianceRaid15M.HasAny()) return FloorVarianceRaid15M;
        if (maxPlayers > 0 && maxPlayers <= 20 && FloorVarianceRaid20M.HasAny()) return FloorVarianceRaid20M;
        if (maxPlayers > 0 && maxPlayers <= 25 && FloorVarianceRaid25M.HasAny()) return FloorVarianceRaid25M;
        if (maxPlayers > 25 && FloorVarianceRaid40M.HasAny())  return FloorVarianceRaid40M;
        return FloorVarianceRaids;
    }
    if (isHeroic)
    {
        if (expansion == 1 && FloorVarianceHeroicDungeonsTBC.HasAny())
            return FloorVarianceHeroicDungeonsTBC;
        if (expansion == 2 && FloorVarianceHeroicDungeonsWrath.HasAny())
            return FloorVarianceHeroicDungeonsWrath;
        if (FloorVarianceHeroicDungeons.HasAny())
            return FloorVarianceHeroicDungeons;
    }
    return FloorVarianceDungeons;
}

VarianceWeights ItemScalingConfig::GetDynamicCeilingVarianceWeights(bool isRaid, bool isHeroic, uint32 expansion, uint32 maxPlayers, uint32 /*mapId*/) const
{
    if (isRaid)
    {
        if (isHeroic)
        {
            if (maxPlayers > 0 && maxPlayers <= 10 && CeilingVarianceRaid10MHeroic.HasAny())
                return CeilingVarianceRaid10MHeroic;
            if (maxPlayers > 0 && maxPlayers <= 25 && CeilingVarianceRaid25MHeroic.HasAny())
                return CeilingVarianceRaid25MHeroic;
            if (CeilingVarianceHeroicRaids.HasAny())
                return CeilingVarianceHeroicRaids;
            return CeilingVarianceRaids;
        }

        if (maxPlayers > 0 && maxPlayers <= 10 && CeilingVarianceRaid10M.HasAny()) return CeilingVarianceRaid10M;
        if (maxPlayers > 0 && maxPlayers <= 15 && CeilingVarianceRaid15M.HasAny()) return CeilingVarianceRaid15M;
        if (maxPlayers > 0 && maxPlayers <= 20 && CeilingVarianceRaid20M.HasAny()) return CeilingVarianceRaid20M;
        if (maxPlayers > 0 && maxPlayers <= 25 && CeilingVarianceRaid25M.HasAny()) return CeilingVarianceRaid25M;
        if (maxPlayers > 25 && CeilingVarianceRaid40M.HasAny())  return CeilingVarianceRaid40M;
        return CeilingVarianceRaids;
    }
    if (isHeroic)
    {
        if (expansion == 1 && CeilingVarianceHeroicDungeonsTBC.HasAny())
            return CeilingVarianceHeroicDungeonsTBC;
        if (expansion == 2 && CeilingVarianceHeroicDungeonsWrath.HasAny())
            return CeilingVarianceHeroicDungeonsWrath;
        if (CeilingVarianceHeroicDungeons.HasAny())
            return CeilingVarianceHeroicDungeons;
    }
    return CeilingVarianceDungeons;
}

VarianceWeights ItemScalingConfig::GetDynamicFloorVarianceWeights(Map const* map) const
{
    if (!map) return FloorVarianceDungeons;
    uint32 maxP = ResolveMapMaxPlayers(map);
    return GetDynamicFloorVarianceWeights(map->IsRaid(), false, 0, maxP, map->GetId());
}

VarianceWeights ItemScalingConfig::GetDynamicCeilingVarianceWeights(Map const* map) const
{
    if (!map) return CeilingVarianceDungeons;
    uint32 maxP = ResolveMapMaxPlayers(map);
    return GetDynamicCeilingVarianceWeights(map->IsRaid(), false, 0, maxP, map->GetId());
}

std::string ItemScalingConfig::GetInstanceCategoryDescription(Map const* map) const
{
    if (!map) return "Unknown";
    uint32 maxP = ResolveMapMaxPlayers(map);
    if (map->IsRaid())
    {
        if (maxP > 0 && maxP <= 10) return "10-Player Raid";
        if (maxP > 0 && maxP <= 15) return "15-Player Raid";
        if (maxP > 0 && maxP <= 20) return "20-Player Raid";
        if (maxP > 0 && maxP <= 25) return "25-Player Raid";
        if (maxP > 25 && maxP <= 40) return "40-Player Raid";
        return "Raid";
    }
    return "5-Player Dungeon";
}
