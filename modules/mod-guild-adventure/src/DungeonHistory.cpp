/*
 * DungeonHistory implementation. See DungeonHistory.h.
 */

#include "DungeonHistory.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "Dungeons.h"
#include "GameObject.h"
#include "GameTime.h"
#include "Group.h"
#include "InstanceScript.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "LootMgr.h"
#include "LootRules.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "SharedDefines.h"
#include "StringFormat.h"
#include <algorithm>
#include <unordered_map>

using namespace GuildAdventure;
namespace DH = GuildAdventure::DungeonHistory;
namespace LR = GuildAdventure::LootRules;

namespace
{
    constexpr uint32 FlushIntervalMs = 15 * IN_MILLISECONDS;
    constexpr uint32 MaxRunsPerGuild = 200;
    constexpr uint32 WipeLookbackSec = 90;

    std::string EscapeSql(std::string value, std::size_t maxLen)
    {
        if (value.size() > maxLen)
            value.resize(maxLen);
        CharacterDatabase.EscapeString(value);
        return value;
    }

    std::string CleanName(std::string value, std::size_t maxLen)
    {
        std::string out;
        out.reserve(std::min(value.size(), maxLen));
        for (char c : value)
        {
            unsigned char const u = static_cast<unsigned char>(c);
            if (u < 32 || c == '^' || c == '|' || c == '~')
                continue;
            out.push_back(c);
            if (out.size() >= maxLen)
                break;
        }
        return out;
    }

    std::string FormatRoster(std::vector<DH::RosterMember> const& roster)
    {
        std::string out;
        for (DH::RosterMember const& m : roster)
        {
            if (m.name.empty())
                continue;
            if (!out.empty())
                out += ",";
            out += Acore::StringFormat("{}:{}:{}", CleanName(m.name, 32), uint32(m.classId), uint32(m.role));
        }
        return out;
    }

    std::string ResolveLootSourceName(Player* player, ObjectGuid lootGuid)
    {
        if (!player || !lootGuid)
            return {};
        if (lootGuid.IsAnyTypeCreature())
        {
            if (Creature* c = ObjectAccessor::GetCreature(*player, lootGuid))
                return CleanName(c->GetName(), 96);
            if (CreatureTemplate const* tpl = sObjectMgr->GetCreatureTemplate(lootGuid.GetEntry()))
                return CleanName(tpl->Name, 96);
        }
        else if (lootGuid.IsGameObject())
        {
            if (GameObject* go = ObjectAccessor::GetGameObject(*player, lootGuid))
                return CleanName(go->GetName(), 96);
            if (GameObjectTemplate const* tpl = sObjectMgr->GetGameObjectTemplate(lootGuid.GetEntry()))
                return CleanName(tpl->name, 96);
        }
        return {};
    }

    DH::LootDisposition MapLootAction(uint8 action)
    {
        switch (action)
        {
            case LR::ActionStore:      return DH::LootDisposition::Storage;
            case LR::ActionDisenchant: return DH::LootDisposition::Disenchant;
            case LR::ActionSell:       return DH::LootDisposition::Sold;
            case LR::ActionDelete:     return DH::LootDisposition::Deleted;
            default:                   return DH::LootDisposition::Won;
        }
    }

    bool ShouldRecordCommonLoot(ItemTemplate const* proto, DH::LootDisposition disp)
    {
        if (!proto)
            return false;
        if (proto->Quality == ITEM_QUALITY_POOR)
            return false;
        if (proto->Quality >= ITEM_QUALITY_UNCOMMON)
            return true;
        if (proto->Class == ITEM_CLASS_QUEST || proto->Class == ITEM_CLASS_RECIPE)
            return true;
        return disp == DH::LootDisposition::Storage;
    }
}

DungeonHistoryService& DungeonHistoryService::Instance()
{
    static DungeonHistoryService instance;
    return instance;
}

void DungeonHistoryService::Load()
{
    std::lock_guard<std::mutex> guard(_lock);
    _active.clear();
    _byMember.clear();
    _pendingLootMeta.clear();

    // Mark any unclosed rows left behind by a prior server restart/crash as ended so no stale LIVE rows remain.
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    CharacterDatabase.Execute(
        "UPDATE ga_dungeon_run_history "
        "SET ended_at = IF(ended_at = 0, GREATEST(started_at + duration_sec, {}), ended_at), "
        "    outcome = 3, "
        "    outcome_text = IF(outcome_text = '', 'server restarted', outcome_text) "
        "WHERE outcome = 0", nowUnix);

    _nextRunId = 1;
    if (QueryResult res = CharacterDatabase.Query("SELECT COALESCE(MAX(run_id), 0) FROM ga_dungeon_run_history"))
        _nextRunId = res->Fetch()[0].Get<uint32>() + 1;

    _nextLootRowId = 1;
    if (QueryResult res = CharacterDatabase.Query("SELECT COALESCE(MAX(id), 0) FROM ga_dungeon_run_loot"))
        _nextLootRowId = res->Fetch()[0].Get<uint32>() + 1;

    LOG_INFO("module", "mod-guild-adventure: DungeonHistory loaded (next run_id {}, next loot_id {})", _nextRunId, _nextLootRowId);
}

void DungeonHistoryService::Update(uint32 diff)
{
    _flushTimer += diff;
    if (_flushTimer < FlushIntervalMs)
        return;
    _flushTimer = 0;

    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    for (auto& [id, run] : _active)
    {
        uint32 const elapsed = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;
        run.summary.durationSec = elapsed;
        if (run.dirtySummary)
            FlushSummaryLocked(run, nowUnix);
    }
    // Prune stale pending loot metadata older than 2 minutes.
    for (auto it = _pendingLootMeta.begin(); it != _pendingLootMeta.end();)
    {
        if (nowUnix > it->second.seenAt && nowUnix - it->second.seenAt > 120)
            it = _pendingLootMeta.erase(it);
        else
            ++it;
    }
}

void DungeonHistoryService::Shutdown()
{
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    for (auto& [id, run] : _active)
    {
        run.summary.endedAt = nowUnix;
        run.summary.durationSec = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;
        run.summary.outcome = uint8(DH::Outcome::Stopped);
        run.summary.outcomeText = "server shutdown";
        FlushSummaryLocked(run, nowUnix);
    }
    _active.clear();
    _byMember.clear();
}

uint32 DungeonHistoryService::BeginRun(uint32 ownerAccount, DungeonPlan const& plan, ObjectGuid leaderGuid,
    std::string const& leaderName, uint32 mapId, uint32 instanceId, uint16 bossesTotal,
    std::vector<DH::RosterMember> const& roster)
{
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);

    uint32 const runId = _nextRunId++;
    ActiveRun run;
    run.mapId = mapId;
    run.instanceId = instanceId;
    run.summary.runId = runId;
    run.summary.ownerAccount = ownerAccount;
    run.summary.dungeonId = plan.id;
    run.summary.dungeonName = CleanName(plan.name, 96);
    run.summary.isRaid = plan.raid;
    run.summary.leaderGuid = leaderGuid.GetCounter();
    run.summary.leaderName = CleanName(leaderName, 44);
    run.summary.startedAt = nowUnix;
    run.summary.endedAt = 0;
    run.summary.durationSec = 0;
    run.summary.outcome = uint8(DH::Outcome::Running);
    run.summary.bossesTotal = bossesTotal;
    run.summary.rosterCount = uint8(std::min<std::size_t>(roster.size(), 255));
    run.summary.rosterText = FormatRoster(roster);

    for (DungeonBoss const& b : plan.bosses)
    {
        if (b.entry)
        {
            run.planBossEntries.insert(b.entry);
            run.planBossNames[b.entry] = CleanName(b.name, 96);
        }
    }
    for (DH::RosterMember const& m : roster)
    {
        if (!m.guid.IsEmpty())
        {
            run.members.insert(m.guid);
            _byMember[m.guid.GetRawValue()] = runId;
        }
    }
    if (!leaderGuid.IsEmpty())
    {
        run.members.insert(leaderGuid);
        _byMember[leaderGuid.GetRawValue()] = runId;
    }

    CharacterDatabase.Execute(
        "INSERT INTO ga_dungeon_run_history "
        "(run_id, owner_account, dungeon_id, dungeon_name, is_raid, leader_guid, leader_name, started_at, ended_at, "
        " duration_sec, outcome, outcome_text, bosses_killed, bosses_total, trash_killed, deaths_total, wipes_total, "
        " gold_copper, loot_count, roster_count, roster_text) "
        "VALUES ({}, {}, {}, '{}', {}, {}, '{}', {}, 0, 0, 0, '', 0, {}, 0, 0, 0, 0, 0, {}, '{}')",
        runId, ownerAccount, plan.id, EscapeSql(run.summary.dungeonName, 100), plan.raid ? 1u : 0u,
        run.summary.leaderGuid, EscapeSql(run.summary.leaderName, 48), nowUnix, uint32(bossesTotal),
        uint32(run.summary.rosterCount), EscapeSql(run.summary.rosterText, 4000));

    _active.emplace(runId, std::move(run));
    PruneOldRunsLocked(ownerAccount);
    return runId;
}

void DungeonHistoryService::RefreshRun(uint32 runId, uint32 mapId, uint32 instanceId, uint16 bossesTotal,
    std::vector<DH::RosterMember> const& roster)
{
    if (!runId)
        return;
    std::lock_guard<std::mutex> guard(_lock);
    auto it = _active.find(runId);
    if (it == _active.end())
        return;
    ActiveRun& run = it->second;
    if (mapId)
        run.mapId = mapId;
    if (instanceId)
        run.instanceId = instanceId;
    if (bossesTotal && bossesTotal != run.summary.bossesTotal)
    {
        run.summary.bossesTotal = bossesTotal;
        run.dirtySummary = true;
    }
    bool rosterChanged = false;
    for (DH::RosterMember const& m : roster)
    {
        if (m.guid.IsEmpty())
            continue;
        if (run.members.insert(m.guid).second)
            rosterChanged = true;
        _byMember[m.guid.GetRawValue()] = runId;
    }
    if (rosterChanged || roster.size() > run.summary.rosterCount)
    {
        run.summary.rosterCount = uint8(std::min<std::size_t>(roster.size(), 255));
        run.summary.rosterText = FormatRoster(roster);
        run.dirtySummary = true;
    }
}

void DungeonHistoryService::RecordBossKillLocked(ActiveRun& run, uint32 bossEntry, std::string const& bossName,
    uint8 wipesBefore, uint32 nowUnix)
{
    uint32 const dedupKey = bossEntry ? bossEntry : (0x80000000u | uint32(run.bosses.size() + 1));
    if (bossEntry && !run.recordedBosses.insert(dedupKey).second)
        return;
    if (!bossEntry)
    {
        for (DH::BossMarker const& existing : run.bosses)
            if (existing.bossName == bossName)
                return;
    }

    uint32 const offset = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;
    DH::BossMarker marker;
    marker.bossOrder = uint16(run.bosses.size() + 1);
    marker.bossEntry = bossEntry;
    marker.bossName = CleanName(bossName, 96);
    if (marker.bossName.empty() && bossEntry)
        if (CreatureTemplate const* tpl = sObjectMgr->GetCreatureTemplate(bossEntry))
            marker.bossName = CleanName(tpl->Name, 96);
    marker.offsetSec = offset;
    marker.wipesBefore = wipesBefore;
    run.bosses.push_back(marker);
    run.summary.bossesKilled = uint16(run.bosses.size());
    run.summary.durationSec = offset;
    run.dirtySummary = true;

    CharacterDatabase.Execute(
        "INSERT INTO ga_dungeon_run_boss (run_id, boss_order, boss_entry, boss_name, offset_sec, wipes_before) "
        "VALUES ({}, {}, {}, '{}', {}, {})",
        run.summary.runId, uint32(marker.bossOrder), marker.bossEntry, EscapeSql(marker.bossName, 100),
        marker.offsetSec, uint32(marker.wipesBefore));
    FlushSummaryLocked(run, nowUnix);
}

void DungeonHistoryService::RecordBossKill(uint32 runId, uint32 bossEntry, std::string const& bossName, uint8 wipesBefore)
{
    if (!runId)
        return;
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    auto it = _active.find(runId);
    if (it == _active.end())
        return;
    RecordBossKillLocked(it->second, bossEntry, bossName, wipesBefore, nowUnix);
}

bool DungeonHistoryService::HasBossKill(uint32 runId, uint32 instanceId, uint32 bossEntry)
{
    std::lock_guard<std::mutex> guard(_lock);
    auto const it = _active.find(runId);
    return instanceId && it != _active.end() && it->second.instanceId == instanceId &&
        it->second.recordedBosses.count(bossEntry);
}

void DungeonHistoryService::RecordWipe(uint32 runId, std::string const& fallbackKiller)
{
    if (!runId)
        return;
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    auto it = _active.find(runId);
    if (it == _active.end())
        return;
    ActiveRun& run = it->second;
    uint32 const offset = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;

    // Attribute the wipe to the killer mob that scored the most recent deaths (within WipeLookbackSec).
    std::unordered_map<std::string, std::pair<uint32, uint32>> counts; // name -> (count, entry)
    for (DH::DeathRow const& d : run.deaths)
    {
        if (d.isWipe || d.killerName.empty())
            continue;
        if (offset >= d.offsetSec && (offset - d.offsetSec) <= WipeLookbackSec)
        {
            auto& slot = counts[d.killerName];
            ++slot.first;
            if (!slot.second && d.killerEntry)
                slot.second = d.killerEntry;
        }
    }
    std::string killerName = CleanName(fallbackKiller, 96);
    uint32 killerEntry = 0;
    uint32 bestCount = 0;
    for (auto const& [name, info] : counts)
        if (info.first > bestCount)
        {
            bestCount = info.first;
            killerName = name;
            killerEntry = info.second;
        }

    DH::DeathRow row;
    row.offsetSec = offset;
    row.isWipe = true;
    row.victimName = run.summary.isRaid ? "Raid" : "Group";
    row.killerEntry = killerEntry;
    row.killerName = killerName;
    run.deaths.push_back(row);
    ++run.summary.wipesTotal;
    run.summary.durationSec = offset;
    run.dirtySummary = true;

    CharacterDatabase.Execute(
        "INSERT INTO ga_dungeon_run_death (run_id, offset_sec, is_wipe, victim_guid, victim_name, victim_class, "
        " killer_entry, killer_name, spell_name) VALUES ({}, {}, 1, 0, '{}', 0, {}, '{}', '')",
        runId, offset, EscapeSql(row.victimName, 48), killerEntry, EscapeSql(killerName, 100));
    FlushSummaryLocked(run, nowUnix);
}

std::optional<uint16> DungeonHistoryService::EndRun(uint32 runId, DH::Outcome outcome, std::string const& outcomeText)
{
    if (!runId)
        return std::nullopt;
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    auto it = _active.find(runId);
    if (it == _active.end())
        return std::nullopt;
    ActiveRun& run = it->second;
    run.summary.endedAt = nowUnix;
    run.summary.durationSec = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;
    run.summary.outcome = uint8(outcome);
    run.summary.outcomeText = CleanName(outcomeText, 155);
    FlushSummaryLocked(run, nowUnix);

    for (ObjectGuid const& member : run.members)
    {
        auto mit = _byMember.find(member.GetRawValue());
        if (mit != _byMember.end() && mit->second == runId)
            _byMember.erase(mit);
    }
    uint16 const bossesKilled = run.summary.bossesKilled;
    _active.erase(it);
    return bossesKilled;
}

DungeonHistoryService::ActiveRun* DungeonHistoryService::FindActiveForPlayerLocked(Player const* player, bool requireSameMap)
{
    if (!player)
        return nullptr;
    auto mit = _byMember.find(player->GetGUID().GetRawValue());
    if (mit == _byMember.end())
        return nullptr;
    auto it = _active.find(mit->second);
    if (it == _active.end())
        return nullptr;
    ActiveRun& run = it->second;
    if (requireSameMap && run.mapId && player->GetMapId() != run.mapId)
        return nullptr;
    if (requireSameMap && run.instanceId && player->GetInstanceId() && player->GetInstanceId() != run.instanceId)
        return nullptr;
    return &run;
}

std::optional<DungeonHistoryService::LiveView> DungeonHistoryService::ReadLiveView(uint32 ownerAccount, Player const* member)
{
    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(member);
    if (!run || run->summary.ownerAccount != ownerAccount || !run->members.count(member->GetGUID()))
        return std::nullopt;

    LiveView result;
    result.summary = run->summary;
    for (auto it = run->loot.rbegin(); it != run->loot.rend() && result.epics.size() < 3; ++it)
        if (it->quality == ITEM_QUALITY_EPIC || it->quality == ITEM_QUALITY_LEGENDARY)
            result.epics.push_back(*it);
    return result;
}

void DungeonHistoryService::OnCreatureKilled(Player* killer, Creature* killed)
{
    if (!killer || !killed || !killer->GetMap() || !killer->GetMap()->IsDungeon())
        return;
    if (killed->IsCritter() || killed->IsTotem() || killed->IsPet() || killed->IsTrigger())
        return;

    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(killer, true);
    if (!run)
        return;

    uint32 const entry = killed->GetEntry();
    // Killing Razorgore while eggs remain resets the event. The kill hook
    // can run before JustDied, so check the eggs rather than the boss flag.
    if (entry == 12435 && killed->GetMapId() == 469)
        if (InstanceScript* script = killed->GetInstanceScript(); script && script->GetData(2 /* DATA_EGG_EVENT */) != DONE)
            return;
    // A raid plan counts encounters. An extra world-boss unit (Vek'lor,
    // the Eye of C'Thun, a second member of a council) is still a kill in
    // the trace, but must not increase the history or spectator numerator.
    bool const planned = run->planBossEntries.count(entry) != 0;
    bool const useFlags = !run->summary.isRaid || run->planBossEntries.empty();
    if (planned || (useFlags && (killed->IsDungeonBoss() || killed->isWorldBoss())))
    {
        std::string bossName;
        if (auto nameIt = run->planBossNames.find(entry); nameIt != run->planBossNames.end() && !nameIt->second.empty())
            bossName = nameIt->second;
        else
            bossName = killed->GetName();
        RecordBossKillLocked(*run, entry, bossName, uint8(std::min<uint32>(run->summary.wipesTotal, 255)), nowUnix);
        return;
    }

    if (run->countedTrashGuids.insert(killed->GetGUID().GetRawValue()).second)
    {
        ++run->summary.trashKilled;
        run->dirtySummary = true;
    }
}

void DungeonHistoryService::OnPlayerDied(Player* victim, uint32 killerEntry, std::string const& killerName, std::string const& spellName)
{
    if (!victim || !victim->GetMap() || !victim->GetMap()->IsDungeon())
        return;

    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(victim, true);
    if (!run)
        return;

    // Deduplicate if both OnPlayerJustDied and OrderService::OnDied fire for the same death.
    uint64 const raw = victim->GetGUID().GetRawValue();
    if (auto prev = run->lastDeathByVictim.find(raw); prev != run->lastDeathByVictim.end() && nowUnix <= prev->second + 3)
        return;
    run->lastDeathByVictim[raw] = nowUnix;

    uint32 const offset = nowUnix >= run->summary.startedAt ? (nowUnix - run->summary.startedAt) : 0;
    DH::DeathRow row;
    row.offsetSec = offset;
    row.isWipe = false;
    row.victimGuid = victim->GetGUID().GetCounter();
    row.victimName = CleanName(victim->GetName(), 44);
    row.victimClass = victim->getClass();
    row.killerEntry = killerEntry;
    row.killerName = CleanName(killerName, 96);
    if (row.killerName.empty() && killerEntry)
        if (CreatureTemplate const* tpl = sObjectMgr->GetCreatureTemplate(killerEntry))
            row.killerName = CleanName(tpl->Name, 96);
    if (row.killerName.empty())
        row.killerName = "Unknown";
    row.spellName = CleanName(spellName, 76);

    run->deaths.push_back(row);
    ++run->summary.deathsTotal;
    run->dirtySummary = true;

    CharacterDatabase.Execute(
        "INSERT INTO ga_dungeon_run_death (run_id, offset_sec, is_wipe, victim_guid, victim_name, victim_class, "
        " killer_entry, killer_name, spell_name) VALUES ({}, {}, 0, {}, '{}', {}, {}, '{}', '{}')",
        run->summary.runId, offset, row.victimGuid, EscapeSql(row.victimName, 48), uint32(row.victimClass),
        row.killerEntry, EscapeSql(row.killerName, 100), EscapeSql(row.spellName, 80));
}

void DungeonHistoryService::OnGoldLooted(Player* player, uint32 copper)
{
    if (!player || !copper || !player->GetMap() || !player->GetMap()->IsDungeon())
        return;
    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(player, true);
    if (!run)
        return;
    run->summary.goldCopper += copper;
    run->dirtySummary = true;
}

void DungeonHistoryService::RecordLootLocked(ActiveRun& run, Player* player, ObjectGuid itemGuid, ItemTemplate const* proto,
    uint32 count, DH::LootDisposition disp, DH::RollKind rollKind, std::string const& sourceName, uint32 nowUnix)
{
    if (!player || !proto || !count)
        return;
    if (!ShouldRecordCommonLoot(proto, disp))
        return;

    uint32 const offset = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;
    uint32 const winnerGuid = player->GetGUID().GetCounter();

    // Update existing tracked item row (e.g. won in group roll -> LootService routes it to Guild Storage / DE / Sell).
    if (!itemGuid.IsEmpty())
    {
        if (auto it = run.lootByItemGuid.find(itemGuid.GetRawValue()); it != run.lootByItemGuid.end() && it->second < run.loot.size())
        {
            DH::LootRow& existing = run.loot[it->second];
            existing.disposition = uint8(disp);
            if (rollKind != DH::RollKind::Loot && existing.rollType == uint8(DH::RollKind::Loot))
                existing.rollType = uint8(rollKind);
            if (!sourceName.empty() && existing.sourceName.empty())
                existing.sourceName = CleanName(sourceName, 96);
            CharacterDatabase.Execute(
                "UPDATE ga_dungeon_run_loot SET disposition = {}, roll_type = {}, source_name = '{}' WHERE id = {}",
                uint32(existing.disposition), uint32(existing.rollType), EscapeSql(existing.sourceName, 100), existing.rowId);
            return;
        }
    }

    // Merge stacks of white/common items with the same item_entry + disposition + winner to avoid 40x Runecloth spam.
    if (proto->Quality <= ITEM_QUALITY_NORMAL)
    {
        for (DH::LootRow& existing : run.loot)
        {
            if (existing.itemEntry == proto->ItemId && existing.disposition == uint8(disp) &&
                existing.winnerGuid == winnerGuid)
            {
                existing.count = uint16(std::min<uint32>(uint32(existing.count) + count, 65000u));
                CharacterDatabase.Execute("UPDATE ga_dungeon_run_loot SET count = {} WHERE id = {}",
                    uint32(existing.count), existing.rowId);
                return;
            }
        }
    }

    uint32 const rowId = _nextLootRowId++;
    DH::LootRow row;
    row.rowId = rowId;
    row.offsetSec = offset;
    row.itemEntry = proto->ItemId;
    row.itemName = CleanName(proto->Name1, 116);
    row.quality = uint8(proto->Quality);
    row.count = uint16(std::min<uint32>(count, 65000u));
    row.disposition = uint8(disp);
    row.rollType = uint8(rollKind);
    row.winnerGuid = winnerGuid;
    row.winnerName = CleanName(player->GetName(), 44);
    row.winnerClass = player->getClass();
    row.sourceName = CleanName(sourceName, 96);

    std::size_t const idx = run.loot.size();
    run.loot.push_back(row);
    if (!itemGuid.IsEmpty())
        run.lootByItemGuid[itemGuid.GetRawValue()] = idx;
    run.summary.lootCount = uint32(run.loot.size());
    run.dirtySummary = true;

    CharacterDatabase.Execute(
        "INSERT INTO ga_dungeon_run_loot (id, run_id, offset_sec, item_entry, item_name, quality, count, "
        " disposition, roll_type, winner_guid, winner_name, winner_class, source_name) "
        "VALUES ({}, {}, {}, {}, '{}', {}, {}, {}, {}, {}, '{}', {}, '{}')",
        rowId, run.summary.runId, offset, row.itemEntry, EscapeSql(row.itemName, 120), uint32(row.quality),
        uint32(row.count), uint32(row.disposition), uint32(row.rollType), row.winnerGuid,
        EscapeSql(row.winnerName, 48), uint32(row.winnerClass), EscapeSql(row.sourceName, 100));
}

void DungeonHistoryService::OnItemLooted(Player* player, Item* item, uint32 count, ObjectGuid lootGuid)
{
    if (!player || !item || !player->GetMap() || !player->GetMap()->IsDungeon())
        return;
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto || proto->Quality == ITEM_QUALITY_POOR)
        return;

    std::string const sourceName = ResolveLootSourceName(player, lootGuid);
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());

    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(player, true);
    if (!run)
        return;

    if (!sourceName.empty())
    {
        auto& meta = _pendingLootMeta[item->GetGUID().GetRawValue()];
        meta.sourceName = sourceName;
        meta.seenAt = nowUnix;
    }

    // Record Uncommon+ and Quest/Recipe items immediately as Won; LootService::Act updates disposition if moved to Storage/DE/Sold.
    if (proto->Quality >= ITEM_QUALITY_UNCOMMON || proto->Class == ITEM_CLASS_QUEST || proto->Class == ITEM_CLASS_RECIPE)
        RecordLootLocked(*run, player, item->GetGUID(), proto, count, DH::LootDisposition::Won, DH::RollKind::Loot, sourceName, nowUnix);
}

void DungeonHistoryService::OnGroupRollWon(Player* player, Item* item, uint32 count, uint8 voteType)
{
    if (!player || !item || !player->GetMap() || !player->GetMap()->IsDungeon())
        return;
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto)
        return;

    DH::RollKind rollKind = DH::RollKind::Loot;
    if (voteType == NEED)
        rollKind = DH::RollKind::Need;
    else if (voteType == GREED)
        rollKind = DH::RollKind::Greed;
    else if (voteType == DISENCHANT)
        rollKind = DH::RollKind::Disenchant;

    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(player, true);
    if (!run)
        return;

    std::string sourceName;
    if (auto mit = _pendingLootMeta.find(item->GetGUID().GetRawValue()); mit != _pendingLootMeta.end())
        sourceName = mit->second.sourceName;
    if (sourceName.empty() && !run->bosses.empty())
    {
        // Rolls on boss loot resolve within 0-30 s after the boss falls; attribute when fresh.
        uint32 const offset = nowUnix >= run->summary.startedAt ? (nowUnix - run->summary.startedAt) : 0;
        DH::BossMarker const& lastBoss = run->bosses.back();
        if (offset >= lastBoss.offsetSec && offset - lastBoss.offsetSec <= 45)
            sourceName = lastBoss.bossName;
    }
    auto& meta = _pendingLootMeta[item->GetGUID().GetRawValue()];
    meta.rollType = uint8(rollKind);
    if (!sourceName.empty())
        meta.sourceName = sourceName;
    meta.seenAt = nowUnix;

    RecordLootLocked(*run, player, item->GetGUID(), proto, count, DH::LootDisposition::Won, rollKind, sourceName, nowUnix);
}

void DungeonHistoryService::OnLootAction(Player* player, ObjectGuid itemGuid, ItemTemplate const* proto, uint32 count, uint8 action)
{
    if (!player || !proto || proto->Quality == ITEM_QUALITY_POOR)
        return;

    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::lock_guard<std::mutex> guard(_lock);
    ActiveRun* run = FindActiveForPlayerLocked(player, true);
    if (!run)
        return;

    std::string sourceName;
    DH::RollKind rollKind = DH::RollKind::Loot;
    if (!itemGuid.IsEmpty())
        if (auto mit = _pendingLootMeta.find(itemGuid.GetRawValue()); mit != _pendingLootMeta.end())
        {
            sourceName = mit->second.sourceName;
            rollKind = DH::RollKind(mit->second.rollType);
            _pendingLootMeta.erase(mit);
        }

    RecordLootLocked(*run, player, itemGuid, proto, count, MapLootAction(action), rollKind, sourceName, nowUnix);
}

void DungeonHistoryService::FlushSummaryLocked(ActiveRun& run, uint32 nowUnix)
{
    if (run.summary.outcome == uint8(DH::Outcome::Running))
        run.summary.durationSec = nowUnix >= run.summary.startedAt ? (nowUnix - run.summary.startedAt) : 0;

    CharacterDatabase.Execute(
        "UPDATE ga_dungeon_run_history SET ended_at = {}, duration_sec = {}, outcome = {}, outcome_text = '{}', "
        " bosses_killed = {}, bosses_total = {}, trash_killed = {}, deaths_total = {}, wipes_total = {}, "
        " gold_copper = {}, loot_count = {}, roster_count = {}, roster_text = '{}' "
        "WHERE run_id = {}",
        run.summary.endedAt, run.summary.durationSec, uint32(run.summary.outcome), EscapeSql(run.summary.outcomeText, 160),
        uint32(run.summary.bossesKilled), uint32(run.summary.bossesTotal), run.summary.trashKilled,
        run.summary.deathsTotal, run.summary.wipesTotal, run.summary.goldCopper, run.summary.lootCount,
        uint32(run.summary.rosterCount), EscapeSql(run.summary.rosterText, 4000), run.summary.runId);
    run.dirtySummary = false;
}

void DungeonHistoryService::PruneOldRunsLocked(uint32 ownerAccount)
{
    // Async best-effort cap: keep the newest MaxRunsPerGuild rows per guild.
    CharacterDatabase.Execute(
        "DELETE h, l, b, d FROM ga_dungeon_run_history h "
        "LEFT JOIN ga_dungeon_run_loot l ON l.run_id = h.run_id "
        "LEFT JOIN ga_dungeon_run_boss b ON b.run_id = h.run_id "
        "LEFT JOIN ga_dungeon_run_death d ON d.run_id = h.run_id "
        "WHERE h.owner_account = {} AND h.outcome != 0 AND h.run_id NOT IN ("
        "  SELECT run_id FROM (SELECT run_id FROM ga_dungeon_run_history WHERE owner_account = {} ORDER BY started_at DESC, run_id DESC LIMIT {}) t"
        ")", ownerAccount, ownerAccount, MaxRunsPerGuild);
}

std::vector<DH::RunSummary> DungeonHistoryService::ListRuns(uint32 ownerAccount, uint32 dungeonFilter, uint32 limit)
{
    limit = std::clamp<uint32>(limit, 1u, 100u);
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());
    std::vector<DH::RunSummary> result;
    std::unordered_set<uint32> liveIds;

    {
        std::lock_guard<std::mutex> guard(_lock);
        for (auto const& [id, run] : _active)
        {
            if (run.summary.ownerAccount != ownerAccount)
                continue;
            if (dungeonFilter && run.summary.dungeonId != dungeonFilter)
                continue;
            DH::RunSummary snap = run.summary;
            snap.durationSec = nowUnix >= snap.startedAt ? (nowUnix - snap.startedAt) : 0;
            snap.lootCount = uint32(run.loot.size());
            result.push_back(std::move(snap));
            liveIds.insert(id);
        }
    }

    std::string sql = Acore::StringFormat(
        "SELECT run_id, owner_account, dungeon_id, dungeon_name, is_raid, leader_guid, leader_name, started_at, ended_at, "
        " duration_sec, outcome, outcome_text, bosses_killed, bosses_total, trash_killed, deaths_total, wipes_total, "
        " gold_copper, loot_count, roster_count, roster_text "
        "FROM ga_dungeon_run_history WHERE owner_account = {} {} ORDER BY started_at DESC, run_id DESC LIMIT {}",
        ownerAccount, dungeonFilter ? Acore::StringFormat("AND dungeon_id = {}", dungeonFilter) : std::string(), limit);

    if (QueryResult qr = CharacterDatabase.Query(sql))
    {
        do
        {
            Field* f = qr->Fetch();
            uint32 const id = f[0].Get<uint32>();
            if (liveIds.count(id))
                continue;
            DH::RunSummary s;
            s.runId = id;
            s.ownerAccount = f[1].Get<uint32>();
            s.dungeonId = f[2].Get<uint32>();
            s.dungeonName = f[3].Get<std::string>();
            s.isRaid = f[4].Get<uint8>() != 0;
            s.leaderGuid = f[5].Get<uint32>();
            s.leaderName = f[6].Get<std::string>();
            s.startedAt = f[7].Get<uint32>();
            s.endedAt = f[8].Get<uint32>();
            s.durationSec = f[9].Get<uint32>();
            s.outcome = f[10].Get<uint8>();
            s.outcomeText = f[11].Get<std::string>();
            s.bossesKilled = f[12].Get<uint16>();
            s.bossesTotal = f[13].Get<uint16>();
            s.trashKilled = f[14].Get<uint32>();
            s.deathsTotal = f[15].Get<uint32>();
            s.wipesTotal = f[16].Get<uint32>();
            s.goldCopper = f[17].Get<uint64>();
            s.lootCount = f[18].Get<uint32>();
            s.rosterCount = f[19].Get<uint8>();
            s.rosterText = f[20].Get<std::string>();
            result.push_back(std::move(s));
        } while (qr->NextRow());
    }

    std::sort(result.begin(), result.end(), [](DH::RunSummary const& a, DH::RunSummary const& b)
    {
        bool const aLive = a.outcome == uint8(DH::Outcome::Running);
        bool const bLive = b.outcome == uint8(DH::Outcome::Running);
        if (aLive != bLive)
            return aLive;
        if (a.startedAt != b.startedAt)
            return a.startedAt > b.startedAt;
        return a.runId > b.runId;
    });
    if (result.size() > limit)
        result.resize(limit);
    return result;
}

std::optional<DH::RunDetail> DungeonHistoryService::GetRunDetail(uint32 ownerAccount, uint32 runId)
{
    if (!runId)
        return std::nullopt;
    uint32 const nowUnix = uint32(GameTime::GetGameTime().count());

    // Live in-memory snapshot first (instant, reflects every drop/death/copper without waiting for flush).
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (auto it = _active.find(runId); it != _active.end())
        {
            ActiveRun const& run = it->second;
            if (run.summary.ownerAccount != ownerAccount)
                return std::nullopt;
            DH::RunDetail det;
            det.summary = run.summary;
            det.summary.durationSec = nowUnix >= det.summary.startedAt ? (nowUnix - det.summary.startedAt) : 0;
            det.summary.lootCount = uint32(run.loot.size());
            det.bosses = run.bosses;
            det.loot = run.loot;
            det.deaths = run.deaths;
            return det;
        }
    }

    DH::RunDetail det;
    QueryResult sumRes = CharacterDatabase.Query(
        "SELECT run_id, owner_account, dungeon_id, dungeon_name, is_raid, leader_guid, leader_name, started_at, ended_at, "
        " duration_sec, outcome, outcome_text, bosses_killed, bosses_total, trash_killed, deaths_total, wipes_total, "
        " gold_copper, loot_count, roster_count, roster_text "
        "FROM ga_dungeon_run_history WHERE run_id = {} AND owner_account = {}", runId, ownerAccount);
    if (!sumRes)
        return std::nullopt;

    Field* f = sumRes->Fetch();
    det.summary.runId = f[0].Get<uint32>();
    det.summary.ownerAccount = f[1].Get<uint32>();
    det.summary.dungeonId = f[2].Get<uint32>();
    det.summary.dungeonName = f[3].Get<std::string>();
    det.summary.isRaid = f[4].Get<uint8>() != 0;
    det.summary.leaderGuid = f[5].Get<uint32>();
    det.summary.leaderName = f[6].Get<std::string>();
    det.summary.startedAt = f[7].Get<uint32>();
    det.summary.endedAt = f[8].Get<uint32>();
    det.summary.durationSec = f[9].Get<uint32>();
    det.summary.outcome = f[10].Get<uint8>();
    det.summary.outcomeText = f[11].Get<std::string>();
    det.summary.bossesKilled = f[12].Get<uint16>();
    det.summary.bossesTotal = f[13].Get<uint16>();
    det.summary.trashKilled = f[14].Get<uint32>();
    det.summary.deathsTotal = f[15].Get<uint32>();
    det.summary.wipesTotal = f[16].Get<uint32>();
    det.summary.goldCopper = f[17].Get<uint64>();
    det.summary.lootCount = f[18].Get<uint32>();
    det.summary.rosterCount = f[19].Get<uint8>();
    det.summary.rosterText = f[20].Get<std::string>();

    if (QueryResult bRes = CharacterDatabase.Query(
        "SELECT boss_order, boss_entry, boss_name, offset_sec, wipes_before "
        "FROM ga_dungeon_run_boss WHERE run_id = {} ORDER BY offset_sec ASC, id ASC", runId))
    {
        do
        {
            Field* bf = bRes->Fetch();
            DH::BossMarker m;
            m.bossOrder = bf[0].Get<uint16>();
            m.bossEntry = bf[1].Get<uint32>();
            m.bossName = bf[2].Get<std::string>();
            m.offsetSec = bf[3].Get<uint32>();
            m.wipesBefore = bf[4].Get<uint8>();
            det.bosses.push_back(std::move(m));
        } while (bRes->NextRow());
    }

    if (QueryResult lRes = CharacterDatabase.Query(
        "SELECT id, offset_sec, item_entry, item_name, quality, count, disposition, roll_type, "
        " winner_guid, winner_name, winner_class, source_name "
        "FROM ga_dungeon_run_loot WHERE run_id = {} ORDER BY id ASC LIMIT 250", runId))
    {
        do
        {
            Field* lf = lRes->Fetch();
            DH::LootRow r;
            r.rowId = lf[0].Get<uint32>();
            r.offsetSec = lf[1].Get<uint32>();
            r.itemEntry = lf[2].Get<uint32>();
            r.itemName = lf[3].Get<std::string>();
            r.quality = lf[4].Get<uint8>();
            r.count = lf[5].Get<uint16>();
            r.disposition = lf[6].Get<uint8>();
            r.rollType = lf[7].Get<uint8>();
            r.winnerGuid = lf[8].Get<uint32>();
            r.winnerName = lf[9].Get<std::string>();
            r.winnerClass = lf[10].Get<uint8>();
            r.sourceName = lf[11].Get<std::string>();
            det.loot.push_back(std::move(r));
        } while (lRes->NextRow());
    }

    if (QueryResult dRes = CharacterDatabase.Query(
        "SELECT offset_sec, is_wipe, victim_guid, victim_name, victim_class, killer_entry, killer_name, spell_name "
        "FROM ga_dungeon_run_death WHERE run_id = {} ORDER BY offset_sec ASC, id ASC LIMIT 200", runId))
    {
        do
        {
            Field* df = dRes->Fetch();
            DH::DeathRow r;
            r.offsetSec = df[0].Get<uint32>();
            r.isWipe = df[1].Get<uint8>() != 0;
            r.victimGuid = df[2].Get<uint32>();
            r.victimName = df[3].Get<std::string>();
            r.victimClass = df[4].Get<uint8>();
            r.killerEntry = df[5].Get<uint32>();
            r.killerName = df[6].Get<std::string>();
            r.spellName = df[7].Get<std::string>();
            det.deaths.push_back(std::move(r));
        } while (dRes->NextRow());
    }

    return det;
}
