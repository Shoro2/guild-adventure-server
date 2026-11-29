/*
 * ProgressionService implementation. See ProgressionService.h.
 */

#include "ProgressionService.h"
#include "BotSettings.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureSettings.h"
#include "GuildAdventureUtil.h"
#include "GuildBank.h"
#include "GuildBudget.h"
#include "GuildEvents.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "StringFormat.h"
#include <algorithm>
#include <cmath>
#include <random>

using namespace GuildAdventure;

namespace
{
    constexpr uint8 DeathKnightUnlockLevel = 55;

    uint32 ParseUnlockValue(UnlockTemplate const& unlock)
    {
        try
        {
            return uint32(std::stoul(unlock.value));
        }
        catch (...)
        {
            LOG_ERROR("module", "mod-guild-adventure: unlock {} has a non-numeric value '{}'", unlock.id, unlock.value);
            return 0;
        }
    }
}

char const* GuildAdventure::ToToken(UnlockState state)
{
    switch (state)
    {
        case UnlockState::Owned:     return "owned";
        case UnlockState::Available: return "available";
        case UnlockState::Locked:    return "locked";
        case UnlockState::Covered:   return "covered";
    }
    return "locked";
}

char const* GuildAdventure::ToToken(UnlockPayFrom from)
{
    switch (from)
    {
        case UnlockPayFrom::Bank:           return "bank";
        case UnlockPayFrom::BankThenLeader: return "bankleader";
        case UnlockPayFrom::Leader:         return "leader";
    }
    return "bank";
}

ProgressionService& ProgressionService::Instance()
{
    static ProgressionService instance;
    return instance;
}

int32 ProgressionService::AwardForEvent(AdventureGuild& guild, std::string const& eventType, ObjectGuid /*bot*/)
{
    int32 const points = sGuildAdventureMgr.GetRenownPoints(eventType);
    if (points)
        AddRenown(guild, points);
    return points;
}

void ProgressionService::AddRenown(AdventureGuild& guild, int32 points)
{
    if (points < 0 && uint32(-points) > guild.renownTotal)
        guild.renownTotal = 0;
    else
        guild.renownTotal = uint32(int64(guild.renownTotal) + points);

    uint8 const oldLevel = guild.renownLevel;
    RecalculateLevel(guild);

    if (guild.renownLevel > oldLevel)
        for (uint8 level = oldLevel + 1; level <= guild.renownLevel; ++level)
            RecordEvent(guild, "RENOWN_LEVEL", ObjectGuid::Empty, Acore::StringFormat("The guild reached renown level {}.", level), level);

    ApplyUnlocks(guild);
    sGuildAdventureMgr.SaveGuild(guild);
    PushGuildState(guild);
    if (guild.renownLevel != oldLevel)
        PushUnlocks(guild);
}

void ProgressionService::RecalculateLevel(AdventureGuild& guild)
{
    uint8 const maxLevel = sGuildAdventureMgr.GetMaxRenownLevel();
    uint8 level = 1;
    uint32 needed = 0;
    while (level < maxLevel)
    {
        uint32 const step = sGuildAdventureMgr.GetRenownToNext(level);
        if (!step || guild.renownTotal < needed + step)
            break;
        needed += step;
        ++level;
    }
    guild.renownLevel = level;
}

uint32 ProgressionService::GetPointsInLevel(AdventureGuild const& guild) const
{
    uint32 needed = 0;
    for (uint8 level = 1; level < guild.renownLevel; ++level)
        needed += sGuildAdventureMgr.GetRenownToNext(level);
    return guild.renownTotal >= needed ? guild.renownTotal - needed : 0;
}

bool ProgressionService::ApplyUnlocks(AdventureGuild& guild)
{
    Settings const& settings = GetSettings();
    bool changed = false;

    // The level follows the curve of ga_renown_level as it is now: it is stored with the guild and the curve can change
    // between two starts (2026-11-27: five times the points). A lower level takes no owned unlock away.
    uint8 const storedLevel = guild.renownLevel;
    RecalculateLevel(guild);
    if (guild.renownLevel != storedLevel)
        changed = true;

    for (UnlockTemplate const& unlock : sGuildAdventureMgr.GetUnlocks())
    {
        if (unlock.goldCost || unlock.renownLevel > guild.renownLevel || guild.ownedUnlocks.count(unlock.id))
            continue;

        guild.ownedUnlocks.insert(unlock.id);
        sGuildAdventureMgr.SaveUnlock(guild, unlock.id);
        changed = true;

        // The starting unlocks (level 1) are owned silently when the guild is founded.
        if (unlock.renownLevel > 1)
            RecordEvent(guild, "UNLOCK", ObjectGuid::Empty, Acore::StringFormat("Unlocked: {}.", unlock.description), unlock.renownLevel);
    }

    uint32 slots = settings.startSlots;
    uint32 offline = settings.offlineWindowStartMinutes;
    for (UnlockTemplate const& unlock : sGuildAdventureMgr.GetUnlocks())
    {
        if (!guild.ownedUnlocks.count(unlock.id))
            continue;
        if (unlock.kind == UnlockKind::Slots)
            slots = std::max(slots, ParseUnlockValue(unlock));
        else if (unlock.kind == UnlockKind::Offline)
            offline = std::max(offline, ParseUnlockValue(unlock));
    }

    // Unlocks only ever raise the values; a higher GM override stays.
    slots = std::min<uint32>(std::max<uint32>(slots, guild.unlockedSlots), settings.maxSlots);
    offline = std::min<uint32>(std::max<uint32>(offline, guild.offlineWindowMin), settings.offlineWindowMaxMinutes);
    if (slots != guild.unlockedSlots || offline != guild.offlineWindowMin)
    {
        guild.unlockedSlots = uint8(slots);
        guild.offlineWindowMin = uint16(offline);
        changed = true;
    }

    if (changed)
        sGuildAdventureMgr.SaveGuild(guild);
    return changed;
}

UnlockState ProgressionService::GetUnlockState(AdventureGuild const& guild, UnlockTemplate const& unlock) const
{
    if (guild.ownedUnlocks.count(unlock.id))
        return UnlockState::Owned;
    // A tier that gives no more than the guild has already (10 slots for gold when renown gave 30) would buy nothing.
    if (unlock.kind == UnlockKind::Slots && ParseUnlockValue(unlock) <= guild.unlockedSlots)
        return UnlockState::Covered;
    if (unlock.kind == UnlockKind::Offline && ParseUnlockValue(unlock) <= guild.offlineWindowMin)
        return UnlockState::Covered;
    return unlock.renownLevel <= guild.renownLevel ? UnlockState::Available : UnlockState::Locked;
}

UnlockPayFrom ProgressionService::GetPayFrom(AdventureGuild const& guild) const
{
    int32 const value = sBotSettings.GetForGuild(guild.ownerAccount, Setting::UnlocksPayFrom);
    return UnlockPayFrom(std::clamp<int32>(value, 0, 2));
}

uint64 ProgressionService::GetUnlockFunds(AdventureGuild const& guild) const
{
    UnlockPayFrom const from = GetPayFrom(guild);
    uint64 funds = 0;
    if (from != UnlockPayFrom::Leader)
        funds += GuildBank::Money(guild.ownerAccount);
    if (from != UnlockPayFrom::Bank)
        if (Player* leader = ObjectAccessor::FindPlayer(guild.leader))
            funds += leader->GetMoney();
    return funds;
}

namespace
{
    std::string Copper(uint64 copper)
    {
        return GuildAdventure::GuildBudget::MoneyText(uint32(std::min<uint64>(copper, UINT32_MAX)));
    }
}

UnlockBuyResult ProgressionService::BuyUnlock(AdventureGuild& guild, UnlockTemplate const& unlock, std::string const& who)
{
    UnlockBuyResult result;
    switch (GetUnlockState(guild, unlock))
    {
        case UnlockState::Owned:
            result.code = "BAD_REQUEST";
            result.message = "You own that unlock already.";
            return result;
        case UnlockState::Covered:
            result.code = "COVERED";
            result.message = unlock.kind == UnlockKind::Slots
                ? Acore::StringFormat("Your guild has {} bot slots already: {} would add nothing.", guild.unlockedSlots, unlock.description)
                : Acore::StringFormat("Your guild has an offline window of {} min already: {} would add nothing.", guild.offlineWindowMin,
                    unlock.description);
            return result;
        case UnlockState::Locked:
            result.code = "LOCKED";
            result.message = Acore::StringFormat("Reach renown level {} first.", unlock.renownLevel);
            return result;
        case UnlockState::Available:
            break;
    }

    uint64 const cost = unlock.goldCost;
    UnlockPayFrom const from = GetPayFrom(guild);
    uint64 const bank = from != UnlockPayFrom::Leader ? GuildBank::Money(guild.ownerAccount) : 0;
    Player* leader = from != UnlockPayFrom::Bank ? ObjectAccessor::FindPlayer(guild.leader) : nullptr;
    uint64 const purse = leader ? leader->GetMoney() : 0;
    uint64 const fromBank = std::min(bank, cost);
    uint64 const fromLeader = cost - fromBank;

    if (fromLeader > purse)
    {
        std::string const leaderText = leader ? Acore::StringFormat("the guild leader has {}", Copper(purse))
                                              : std::string("the guild leader is not in the world");
        std::string have;
        if (from == UnlockPayFrom::Bank)
            have = Acore::StringFormat("the guild bank has {}", Copper(bank));
        else if (from == UnlockPayFrom::Leader)
            have = leaderText;
        else
            have = Acore::StringFormat("the guild bank has {} and {}", Copper(bank), leaderText);
        result.code = "NOT_ENOUGH_GOLD";
        result.message = Acore::StringFormat("{} costs {}, but {}.", unlock.description, Copper(cost), have);
        return result;
    }

    std::string const why = Acore::StringFormat("bought the unlock: {}", unlock.description);
    if (fromBank && !GuildBank::Withdraw(guild.ownerAccount, fromBank, why))
    {
        result.code = "NOT_ENOUGH_GOLD";
        result.message = "The guild bank could not pay (the adventure guild has no WoW guild bank).";
        return result;
    }
    if (fromLeader)
    {
        leader->ModifyMoney(-int32(fromLeader));
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        leader->SaveGoldToDB(trans);
        CharacterDatabase.CommitTransaction(trans);
    }

    guild.ownedUnlocks.insert(unlock.id);
    sGuildAdventureMgr.SaveUnlock(guild, unlock.id);
    ApplyUnlocks(guild);

    std::string paid;
    if (fromBank)
        paid = Acore::StringFormat("{} from the guild bank", Copper(fromBank));
    if (fromLeader)
        paid += Acore::StringFormat("{}{} from {}'s purse", paid.empty() ? "" : " and ", Copper(fromLeader), leader->GetName());
    if (paid.empty())
        paid = "for free";

    LOG_INFO("module.ga.activity", "activity: adventure guild of account {} bought the unlock {} \"{}\" ({}; {}): {} bot slots, "
        "offline window {} min", guild.ownerAccount, unlock.id, unlock.description, paid, who, guild.unlockedSlots, guild.offlineWindowMin);
    RecordEvent(guild, "UNLOCK", ObjectGuid::Empty, Acore::StringFormat("Bought: {} ({}).", unlock.description, paid), unlock.renownLevel);
    sGuildAdventureMgr.SaveGuild(guild);
    PushGuildState(guild);
    PushUnlocks(guild);

    result.ok = true;
    result.message = Acore::StringFormat("Unlocked: {} ({}).", unlock.description, paid);
    return result;
}

bool ProgressionService::HasFeature(AdventureGuild const& guild, std::string const& key) const
{
    for (UnlockTemplate const& unlock : sGuildAdventureMgr.GetUnlocks())
        if (unlock.kind == UnlockKind::Feature && unlock.value == key && guild.ownedUnlocks.count(unlock.id))
            return true;
    return false;
}

std::vector<std::string> ProgressionService::GetFeatures(AdventureGuild const& guild) const
{
    std::vector<std::string> features;
    for (UnlockTemplate const& unlock : sGuildAdventureMgr.GetUnlocks())
        if (unlock.kind == UnlockKind::Feature && guild.ownedUnlocks.count(unlock.id) &&
            std::find(features.begin(), features.end(), unlock.value) == features.end())
            features.push_back(unlock.value);
    return features;
}

uint16 ProgressionService::GetMaxOfflineWindow() const
{
    uint32 best = GetSettings().offlineWindowStartMinutes;
    for (UnlockTemplate const& unlock : sGuildAdventureMgr.GetUnlocks())
        if (unlock.kind == UnlockKind::Offline)
            best = std::max(best, ParseUnlockValue(unlock));
    return uint16(std::min<uint32>(best, GetSettings().offlineWindowMaxMinutes));
}

bool ProgressionService::IsDeathKnightUnlocked(AdventureGuild const& guild) const
{
    if (CharacterCacheEntry const* leader = sCharacterCache->GetCharacterCacheByGuid(guild.leader))
        if (leader->Level >= DeathKnightUnlockLevel)
            return true;

    for (auto const& [guid, bot] : guild.bots)
        if (bot.snapshot.level >= DeathKnightUnlockLevel)
            return true;
    return false;
}

void ProgressionService::SetSlots(AdventureGuild& guild, uint8 slots)
{
    guild.unlockedSlots = std::clamp<uint8>(slots, 1, GetSettings().maxSlots);
    sGuildAdventureMgr.SaveGuild(guild);
    PushGuildState(guild);
    PushUnlocks(guild); // tiers the new count covers
}

void ProgressionService::SetOfflineWindow(AdventureGuild& guild, uint16 minutes)
{
    guild.offlineWindowMin = std::min<uint16>(minutes, GetSettings().offlineWindowMaxMinutes);
    sGuildAdventureMgr.SaveGuild(guild);
    PushGuildState(guild);
    PushUnlocks(guild);
}

// ---------------------------------------------------------------------------------------------------------------
// P2.3: Daily zone bounties / wanted contracts
// ---------------------------------------------------------------------------------------------------------------

uint32 ProgressionService::CurrentBountyDay()
{
    return uint32(GameTime::GetGameTime().count() / DAY);
}

uint32 ProgressionService::NextBountyReset()
{
    return (CurrentBountyDay() + 1) * DAY;
}

void ProgressionService::LoadBounties()
{
    _bounties.clear();
    uint32 const today = CurrentBountyDay();
    QueryResult result = CharacterDatabase.Query("SELECT owner_account, day_key, slot, kind, zone_id, min_level, target, "
        "progress, renown_reward, copper_reward, completed, completed_at FROM ga_guild_bounty WHERE day_key = {} "
        "ORDER BY owner_account, slot ASC", today);
    if (!result)
        return;

    do
    {
        Field* fields = result->Fetch();
        uint32 const owner = fields[0].Get<uint32>();
        GuildBounty b;
        b.dayKey = fields[1].Get<uint32>();
        b.slot = fields[2].Get<uint8>();
        b.kind = fields[3].Get<std::string>();
        b.zoneId = fields[4].Get<uint32>();
        b.minLevel = fields[5].Get<uint8>();
        b.target = fields[6].Get<uint32>();
        b.progress = fields[7].Get<uint32>();
        b.renownReward = fields[8].Get<uint32>();
        b.copperReward = fields[9].Get<uint32>();
        b.completed = fields[10].Get<uint8>() != 0;
        b.completedAt = fields[11].Get<uint32>();
        _bounties[owner].push_back(std::move(b));
    } while (result->NextRow());
}

void ProgressionService::SaveBountyRow(uint32 ownerAccount, GuildBounty const& bounty) const
{
    std::string kindEsc = bounty.kind;
    CharacterDatabase.EscapeString(kindEsc);
    CharacterDatabase.Execute("REPLACE INTO ga_guild_bounty (owner_account, day_key, slot, kind, zone_id, min_level, "
        "target, progress, renown_reward, copper_reward, completed, completed_at) VALUES ({}, {}, {}, '{}', {}, {}, {}, {}, {}, {}, {}, {})",
        ownerAccount, bounty.dayKey, uint32(bounty.slot), kindEsc, bounty.zoneId, uint32(bounty.minLevel),
        bounty.target, bounty.progress, bounty.renownReward, bounty.copperReward, uint32(bounty.completed ? 1 : 0),
        bounty.completedAt);
}

void ProgressionService::GenerateBounties(AdventureGuild& guild, uint32 dayKey, bool keepCompleted)
{
    std::vector<GuildBounty> existing;
    if (keepCompleted)
    {
        auto itr = _bounties.find(guild.ownerAccount);
        if (itr != _bounties.end())
            for (GuildBounty const& b : itr->second)
                if (b.dayKey == dayKey && b.completed)
                    existing.push_back(b);
    }

    // Determine guild active level range from roster bots (fallback to leader level).
    uint8 minLvl = 255;
    uint8 maxLvl = 0;
    uint32 sumLvl = 0;
    uint32 lvlCount = 0;
    for (auto const& [guid, bot] : guild.bots)
    {
        if (bot.state != BotState::Active)
            continue;
        Player* p = ObjectAccessor::FindConnectedPlayer(guid);
        uint8 const lvl = p ? p->GetLevel() : bot.snapshot.level;
        minLvl = std::min(minLvl, lvl);
        maxLvl = std::max(maxLvl, lvl);
        sumLvl += lvl;
        ++lvlCount;
    }
    if (!lvlCount)
    {
        uint8 const leaderLvl = std::max<uint8>(1, guild.leaderPlan.snapshot.level);
        minLvl = leaderLvl;
        maxLvl = leaderLvl;
        sumLvl = leaderLvl;
        lvlCount = 1;
    }
    uint8 const avgLvl = uint8(std::clamp<uint32>(sumLvl / lvlCount, 1, 60));
    uint8 const lowBand = minLvl > 3 ? uint8(minLvl - 3) : 1;
    uint8 const highBand = uint8(std::min<uint32>(60, uint32(maxLvl) + 4));

    // Candidate zones: faction-allowed LEVEL_ZONE templates, avoiding already-completed bounty zones.
    std::vector<ZoneTemplate const*> matching;
    std::vector<ZoneTemplate const*> fallback;
    auto zoneUsed = [&](uint32 zid)
    {
        for (GuildBounty const& b : existing)
            if (b.zoneId == zid)
                return true;
        return false;
    };
    for (ZoneTemplate const& z : sGuildAdventureMgr.GetZones())
    {
        if (!z.AllowsTeam(guild.team) || !z.AllowsOrder(OrderType::LevelZone) || zoneUsed(z.zoneId))
            continue;
        if (z.maxLevel >= lowBand && z.minLevel <= highBand)
            matching.push_back(&z);
        else
            fallback.push_back(&z);
    }

    uint32 const seed = (guild.ownerAccount * 2654435761u) ^ (dayKey * 40503u) ^ (++_rerollSalt * 2246822519u);
    std::mt19937 rng(seed);
    std::shuffle(matching.begin(), matching.end(), rng);
    std::sort(fallback.begin(), fallback.end(), [avgLvl](ZoneTemplate const* a, ZoneTemplate const* b)
    {
        int const midA = (int(a->minLevel) + int(a->maxLevel)) / 2;
        int const midB = (int(b->minLevel) + int(b->maxLevel)) / 2;
        return std::abs(midA - int(avgLvl)) < std::abs(midB - int(avgLvl));
    });
    for (ZoneTemplate const* z : fallback)
        if (matching.size() < 6)
            matching.push_back(z);

    std::vector<GuildBounty> result;
    result.reserve(3);
    auto findCompletedSlot = [&](uint8 slot) -> GuildBounty const*
    {
        for (GuildBounty const& b : existing)
            if (b.slot == slot)
                return &b;
        return nullptr;
    };

    std::size_t pickIdx = 0;
    for (uint8 slot = 1; slot <= 3; ++slot)
    {
        if (GuildBounty const* kept = findCompletedSlot(slot))
        {
            result.push_back(*kept);
            continue;
        }
        if (pickIdx >= matching.size())
            break;
        ZoneTemplate const* z = matching[pickIdx++];
        GuildBounty b;
        b.dayKey = dayKey;
        b.slot = slot;
        b.zoneId = z->zoneId;
        b.minLevel = z->minLevel;
        if (slot == 2)
        {
            b.kind = "quest";
            b.target = z->minLevel >= 30 ? 4u : 3u;
        }
        else if (slot == 1)
        {
            b.kind = "kill";
            b.target = 15u + std::min<uint32>(15u, z->minLevel / 4u);
        }
        else
        {
            b.kind = "kill";
            b.target = 20u + std::min<uint32>(20u, z->minLevel / 3u);
        }
        uint32 const scaleLvl = std::max<uint32>(1u, (uint32(z->minLevel) + uint32(z->maxLevel)) / 2u);
        b.renownReward = 10u + (scaleLvl / 3u);
        b.copperReward = std::max<uint32>(2500u, scaleLvl * 500u);
        result.push_back(std::move(b));
    }

    _bounties[guild.ownerAccount] = result;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    trans->Append("DELETE FROM ga_guild_bounty WHERE owner_account = {} AND (day_key = {} OR day_key < {})",
        guild.ownerAccount, dayKey, dayKey > 7 ? dayKey - 7 : 0u);
    for (GuildBounty const& b : result)
    {
        std::string kindEsc = b.kind;
        CharacterDatabase.EscapeString(kindEsc);
        trans->Append("INSERT INTO ga_guild_bounty (owner_account, day_key, slot, kind, zone_id, min_level, target, "
            "progress, renown_reward, copper_reward, completed, completed_at) VALUES ({}, {}, {}, '{}', {}, {}, {}, {}, {}, {}, {}, {})",
            guild.ownerAccount, b.dayKey, uint32(b.slot), kindEsc, b.zoneId, uint32(b.minLevel),
            b.target, b.progress, b.renownReward, b.copperReward, uint32(b.completed ? 1 : 0), b.completedAt);
    }
    CharacterDatabase.CommitTransaction(trans);
}

std::vector<GuildBounty> const& ProgressionService::EnsureDailyBounties(AdventureGuild& guild)
{
    uint32 const today = CurrentBountyDay();
    auto& list = _bounties[guild.ownerAccount];
    if (list.empty() || list.front().dayKey != today)
        GenerateBounties(guild, today, false);
    return _bounties[guild.ownerAccount];
}

bool ProgressionService::CanRerollBounties(AdventureGuild const& guild) const
{
    uint32 const today = CurrentBountyDay();
    auto rr = _rerolledDay.find(guild.ownerAccount);
    if (rr != _rerolledDay.end() && rr->second == today)
        return false;
    auto itr = _bounties.find(guild.ownerAccount);
    if (itr != _bounties.end() && !itr->second.empty() && itr->second.front().dayKey == today)
    {
        bool anyOpen = false;
        for (GuildBounty const& b : itr->second)
            if (!b.completed)
                anyOpen = true;
        return anyOpen;
    }
    return true;
}

bool ProgressionService::RerollDailyBounties(AdventureGuild& guild, bool ignoreLimit, std::string& error)
{
    EnsureDailyBounties(guild);
    uint32 const today = CurrentBountyDay();
    if (!ignoreLimit)
    {
        auto rr = _rerolledDay.find(guild.ownerAccount);
        if (rr != _rerolledDay.end() && rr->second == today)
        {
            error = "You already rerolled today's bounties.";
            return false;
        }
    }
    bool anyOpen = false;
    for (GuildBounty const& b : _bounties[guild.ownerAccount])
        if (!b.completed)
            anyOpen = true;
    if (!anyOpen && !ignoreLimit)
    {
        error = "All daily bounties are already completed.";
        return false;
    }
    if (!ignoreLimit)
        _rerolledDay[guild.ownerAccount] = today;
    GenerateBounties(guild, today, !ignoreLimit);
    PushBounties(guild);
    return true;
}

void ProgressionService::OnBountyProgress(AdventureGuild& guild, ObjectGuid actorGuid, std::string const& kind,
    uint32 zoneId, uint32 amount)
{
    if (!zoneId || !amount)
        return;

    EnsureDailyBounties(guild);
    auto itr = _bounties.find(guild.ownerAccount);
    if (itr == _bounties.end())
        return;

    bool shouldPush = false;
    for (GuildBounty& b : itr->second)
    {
        if (b.completed || b.zoneId != zoneId || b.kind != kind)
            continue;

        uint32 const before = b.progress;
        b.progress = std::min(b.target, b.progress + amount);
        if (b.progress == before)
            continue;

        bool const finishedNow = b.progress >= b.target;
        if (finishedNow)
        {
            b.completed = true;
            b.completedAt = uint32(GameTime::GetGameTime().count());
        }
        SaveBountyRow(guild.ownerAccount, b);

        if (finishedNow)
        {
            ZoneTemplate const* z = sGuildAdventureMgr.GetZone(b.zoneId);
            std::string const zoneName = z ? z->name : GetAreaName(b.zoneId);
            if (b.copperReward)
                GuildBank::Deposit(guild.ownerAccount, b.copperReward,
                    Acore::StringFormat("daily bounty in {}", zoneName.empty() ? "a zone" : zoneName));
            RecordEvent(guild, "BOUNTY", actorGuid,
                Acore::StringFormat("Daily bounty completed in {} (+{} renown, {}).",
                    zoneName.empty() ? "a zone" : zoneName, b.renownReward, Copper(b.copperReward)),
                0, b.zoneId, int32(b.renownReward));
            if (b.renownReward)
                AddRenown(guild, int32(b.renownReward));
            shouldPush = true;
        }
        else if (kind == "quest" || before == 0 || (b.progress % 5 == 0))
        {
            shouldPush = true;
        }
    }

    if (shouldPush)
        PushBounties(guild);
}
