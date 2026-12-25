/*
 * DungeonHistory: persistent dungeon & raid run chronicle — tracks live and past runs with dropped loot
 * (winner / guild storage / disenchant / sold), gold looted, boss kill timeline markers, trash kills,
 * and deaths/wipes with killer mob attribution.
 */

#ifndef MOD_GUILD_ADVENTURE_DUNGEON_HISTORY_H
#define MOD_GUILD_ADVENTURE_DUNGEON_HISTORY_H

#include "ObjectGuid.h"
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Creature;
class Item;
class Player;
struct ItemTemplate;

namespace GuildAdventure
{
    struct DungeonPlan;

    namespace DungeonHistory
    {
        enum class Outcome : uint8
        {
            Running   = 0,
            Completed = 1,
            Wiped     = 2,
            Stopped   = 3,
            Failed    = 4,
            Partial   = 5
        };

        enum class LootDisposition : uint8
        {
            Won        = 0,
            Storage    = 1,
            Disenchant = 2,
            Sold       = 3,
            Deleted    = 4
        };

        enum class RollKind : uint8
        {
            Loot       = 0,
            Need       = 1,
            Greed      = 2,
            Disenchant = 3
        };

        struct RosterMember
        {
            ObjectGuid guid;
            std::string name;
            uint8 classId = 0;
            uint8 role = 0; // 0=dps, 1=tank, 2=heal
        };

        struct RunSummary
        {
            uint32 runId = 0;
            uint32 ownerAccount = 0;
            uint32 dungeonId = 0;
            std::string dungeonName;
            bool isRaid = false;
            uint32 leaderGuid = 0;
            std::string leaderName;
            uint32 startedAt = 0;
            uint32 endedAt = 0;
            uint32 durationSec = 0;
            uint8 outcome = 0;
            std::string outcomeText;
            uint16 bossesKilled = 0;
            uint16 bossesTotal = 0;
            uint32 trashKilled = 0;
            uint32 deathsTotal = 0;
            uint32 wipesTotal = 0;
            uint64 goldCopper = 0;
            uint32 lootCount = 0;
            uint8 rosterCount = 0;
            std::string rosterText;
        };

        struct BossMarker
        {
            uint16 bossOrder = 0;
            uint32 bossEntry = 0;
            std::string bossName;
            uint32 offsetSec = 0;
            uint8 wipesBefore = 0;
        };

        struct LootRow
        {
            uint32 rowId = 0;
            uint32 offsetSec = 0;
            uint32 itemEntry = 0;
            std::string itemName;
            uint8 quality = 1;
            uint16 count = 1;
            uint8 disposition = 0;
            uint8 rollType = 0;
            uint32 winnerGuid = 0;
            std::string winnerName;
            uint8 winnerClass = 0;
            std::string sourceName;
        };

        struct DeathRow
        {
            uint32 offsetSec = 0;
            bool isWipe = false;
            uint32 victimGuid = 0;
            std::string victimName;
            uint8 victimClass = 0;
            uint32 killerEntry = 0;
            std::string killerName;
            std::string spellName;
        };

        struct RunDetail
        {
            RunSummary summary;
            std::vector<BossMarker> bosses;
            std::vector<LootRow> loot;
            std::vector<DeathRow> deaths;
        };
    }

    class DungeonHistoryService
    {
    public:
        static DungeonHistoryService& Instance();

        void Load();
        void Update(uint32 diff);
        void Shutdown();

        // Lifecycle hooks (world thread)
        uint32 BeginRun(uint32 ownerAccount, DungeonPlan const& plan, ObjectGuid leaderGuid, std::string const& leaderName,
            uint32 mapId, uint32 instanceId, uint16 bossesTotal, std::vector<DungeonHistory::RosterMember> const& roster);
        void RefreshRun(uint32 runId, uint32 mapId, uint32 instanceId, uint16 bossesTotal,
            std::vector<DungeonHistory::RosterMember> const& roster);
        void RecordBossKill(uint32 runId, uint32 bossEntry, std::string const& bossName, uint8 wipesBefore);
        bool HasBossKill(uint32 runId, uint32 instanceId, uint32 bossEntry);
        void RecordWipe(uint32 runId, std::string const& fallbackKiller);
        // Return the final boss count, including zero, or no value if the run was not active.
        std::optional<uint16> EndRun(uint32 runId, DungeonHistory::Outcome outcome, std::string const& outcomeText);

        // Runtime event hooks (safe from map threads and world thread)
        void OnCreatureKilled(Player* killer, Creature* killed);
        void OnPlayerDied(Player* victim, uint32 killerEntry, std::string const& killerName, std::string const& spellName);
        void OnGoldLooted(Player* player, uint32 copper);
        void OnItemLooted(Player* player, Item* item, uint32 count, ObjectGuid lootGuid);
        void OnGroupRollWon(Player* player, Item* item, uint32 count, uint8 voteType);
        void OnLootAction(Player* player, ObjectGuid itemGuid, ItemTemplate const* proto, uint32 count, uint8 action);

        // A bounded in-memory snapshot for the spectator panel. No database access in the refresh loop.
        struct LiveView
        {
            DungeonHistory::RunSummary summary;
            std::vector<DungeonHistory::LootRow> epics;
        };
        std::optional<LiveView> ReadLiveView(uint32 ownerAccount, Player const* member);

        // Queries for GADV protocol (world thread)
        std::vector<DungeonHistory::RunSummary> ListRuns(uint32 ownerAccount, uint32 dungeonFilter = 0, uint32 limit = 50);
        std::optional<DungeonHistory::RunDetail> GetRunDetail(uint32 ownerAccount, uint32 runId);

    private:
        struct ActiveRun
        {
            DungeonHistory::RunSummary summary;
            uint32 mapId = 0;
            uint32 instanceId = 0;
            std::unordered_set<uint32> planBossEntries;
            std::unordered_map<uint32, std::string> planBossNames;
            std::unordered_set<uint32> recordedBosses;
            std::unordered_set<uint64> countedTrashGuids;
            std::unordered_set<ObjectGuid> members;
            std::unordered_map<uint64, std::size_t> lootByItemGuid; // item raw guid -> index into loot vector
            std::unordered_map<uint64, uint32> lastDeathByVictim;     // victim raw guid -> unix sec
            std::vector<DungeonHistory::BossMarker> bosses;
            std::vector<DungeonHistory::LootRow> loot;
            std::vector<DungeonHistory::DeathRow> deaths;
            bool dirtySummary = false;
        };

        struct PendingLootMeta
        {
            std::string sourceName;
            uint8 rollType = 0;
            uint32 seenAt = 0;
        };

        ActiveRun* FindActiveForPlayerLocked(Player const* player, bool requireSameMap = true);
        void FlushSummaryLocked(ActiveRun& run, uint32 nowUnix);
        void RecordBossKillLocked(ActiveRun& run, uint32 bossEntry, std::string const& bossName, uint8 wipesBefore, uint32 nowUnix);
        void RecordLootLocked(ActiveRun& run, Player* player, ObjectGuid itemGuid, ItemTemplate const* proto, uint32 count,
            DungeonHistory::LootDisposition disp, DungeonHistory::RollKind rollKind, std::string const& sourceName, uint32 nowUnix);
        void PruneOldRunsLocked(uint32 ownerAccount);

        std::mutex _lock;
        uint32 _nextRunId = 1;
        uint32 _nextLootRowId = 1;
        uint32 _flushTimer = 0;
        std::unordered_map<uint32, ActiveRun> _active;
        std::unordered_map<uint64, uint32> _byMember;
        std::unordered_map<uint64, PendingLootMeta> _pendingLootMeta;
    };
}

#define sDungeonHistory GuildAdventure::DungeonHistoryService::Instance()

#endif
