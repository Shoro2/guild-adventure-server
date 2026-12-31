/*
 * BotDriver implementation. See BotDriver.h.
 */

#include "BotDriver.h"
#include "GearPlans.h"
#include "LootRollAction.h"
#include "Ammunition.h"
#include "AiFactory.h"
#include "AttackAction.h"
#include "CheckMountStateAction.h"
#include "GenericSpellActions.h"
#include "PartyMemberToDispel.h"
#include "Pet.h"
#include "PetController.h"
#include "PlayerbotRepository.h"
#include "Spell.h"
#include <algorithm>
#include <memory>
#include <mutex>
#include <unordered_map>
#include "AiObjectContext.h"
#include "Bag.h"
#include "BotSettings.h"
#include "CatchUp.h"
#include "RaidPatrol.h"
#include "RaidPackThreat.h"
#include "RazorgoreGate.h"
#include "InstanceScript.h"
#include "TankTrinkets.h"
#include "CombatData.h"
#include "Creature.h"
#include "ThreatManager.h"
#include "DBCStores.h"
#include "DungeonRoles.h"
#include "Engine.h"
#include "FightEscape.h"
#include "FightProfiles.h"
#include "Fishing.h"
#include "GameTime.h"
#include "GenericTriggers.h"
#include "GrindTargetValue.h"
#include "PvpValues.h"
#include "Group.h"
#include "GroundGuard.h"
#include "GuildAdventureSettings.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "LootRollAction.h"
#include "Storage/LootService.h"
#include "GroupMgr.h"
#include "Item.h"
#include "ItemEnchantmentMgr.h"
#include "ItemUsageValue.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "NewRpgBaseAction.h"
#include "NewRpgInfo.h"
#include "NonCombatActions.h"
#include "PaladinActions.h"
#include "PaladinBlessingAction.h"
#include "HunterActions.h"
#include "InventoryChangeFailureAction.h"
#include "MageActions.h"
#include "ShamanActions.h"
#include "MovementActions.h"
#include "RangeTriggers.h"
#include "ReachTargetActions.h"
#include "ChooseTargetActions.h"
#include "CellImpl.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "OrderService.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotFactory.h"
#include "PlayerbotGuildMgr.h"
#include "PlayerbotSpellRepository.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestPackets.h"
#include "QuestSupport.h"
#include "RunTrace.h"
#include "SpellAuraDefines.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StatWeights.h"
#include "StatsWeightCalculator.h"
#include "Timer.h"
#include "Transport.h"
#include "TravelMgr.h"
#include "WorldIndex.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <cstring>
#include <atomic>
#include <shared_mutex>
#include "DatabaseEnv.h"

using namespace GuildAdventure;

namespace
{
    // Non-combat strategies the profiles switch. Everything else of playerbots' defaults (food, loot, gather, buff,
    // mount, quest packets, chat) stays as it is. Always strip mod-playerbots' master-fishing strategies so bots
    // never autonomously equip a fishing pole near dungeon/overworld water (our own Fishing task drives fishing).
    constexpr char const* AdventureStrategies = "+new rpg,+grind,-follow,-stay,-rpg,-travel,-move random,-master fishing,-use bobber";
    // Without "grind" a walking bot does not run after every quest mob in sight (it still fights back).
    constexpr char const* TravelStrategies = "+new rpg,-grind,-follow,-stay,-rpg,-travel,-move random,-master fishing,-use bobber";
    constexpr char const* FollowStrategies = "+follow,-new rpg,-grind,-stay,-rpg,-travel,-move random,-master fishing,-use bobber";
    constexpr char const* HoldStrategies = "-new rpg,-grind,-follow,-stay,-rpg,-travel,-move random,-master fishing,-use bobber";
}

char const* GuildAdventure::ToString(StrategyProfile profile)
{
    switch (profile)
    {
        case StrategyProfile::None:      return "none";
        case StrategyProfile::Adventure: return "adventure";
        case StrategyProfile::Travel:    return "travel";
        case StrategyProfile::Follow:    return "follow";
        case StrategyProfile::Hold:      return "hold";
    }
    return "none";
}

char const* GuildAdventure::ToString(RpgState state)
{
    switch (state)
    {
        case RpgState::Idle:         return "idle";
        case RpgState::GoGrind:      return "go grind";
        case RpgState::GoCamp:       return "go camp";
        case RpgState::WanderRandom: return "wander random";
        case RpgState::WanderNpc:    return "wander npc";
        case RpgState::DoQuest:      return "do quest";
        case RpgState::TravelFlight: return "travel flight";
        case RpgState::Rest:         return "rest";
        case RpgState::Other:        return "other";
    }
    return "other";
}

PlayerbotAI* BotDriver::GetAI(Player* bot)
{
    // (A placeholder AI is no AI for the module: its character is played by hand, GuildBotHolder::StartPlaceholder.)
    if (!bot || GuildAdventure::IdleAI::IsSet(bot->GetGUID()))
        return nullptr;
    return GET_PLAYERBOT_AI(bot);
}

bool BotDriver::HasProfile(Player* bot, StrategyProfile profile)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return false;

    if (ai->HasStrategy("master fishing", BOT_STATE_NON_COMBAT) || ai->HasStrategy("use bobber", BOT_STATE_NON_COMBAT))
        return false;
    bool const rpg = ai->HasStrategy("new rpg", BOT_STATE_NON_COMBAT);
    bool const grind = ai->HasStrategy("grind", BOT_STATE_NON_COMBAT);
    bool const follow = ai->HasStrategy("follow", BOT_STATE_NON_COMBAT);
    switch (profile)
    {
        case StrategyProfile::Adventure: return rpg && grind && !follow;
        case StrategyProfile::Travel:    return rpg && !grind && !follow;
        case StrategyProfile::Follow:    return follow && !rpg && !grind;
        case StrategyProfile::Hold:      return !rpg && !grind && !follow;
        case StrategyProfile::None:      return true;
    }
    return false;
}

void BotDriver::ApplyProfile(Player* bot, StrategyProfile profile)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;

    switch (profile)
    {
        case StrategyProfile::Adventure:
            ai->ChangeStrategy(AdventureStrategies, BOT_STATE_NON_COMBAT);
            break;
        case StrategyProfile::Travel:
            ai->ChangeStrategy(TravelStrategies, BOT_STATE_NON_COMBAT);
            break;
        case StrategyProfile::Follow:
            ai->ChangeStrategy(FollowStrategies, BOT_STATE_NON_COMBAT);
            break;
        case StrategyProfile::Hold:
            ai->ChangeStrategy(HoldStrategies, BOT_STATE_NON_COMBAT);
            break;
        case StrategyProfile::None:
            break;
    }
}

Player* BotDriver::GetMaster(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    return ai ? ai->GetMaster() : nullptr;
}

void BotDriver::SetMaster(Player* bot, Player* master)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || master == bot)
        return;
    ai->SetMaster(master);
}

void BotDriver::LeaveNormalGroup(Player* bot)
{
    Group* group = bot ? bot->GetGroup() : nullptr;
    if (!group || group->isBGGroup() || group->isBFGroup() || group->isLFGGroup())
        return;

    bot->RemoveFromGroup();
}

bool BotDriver::JoinGroupOf(Player* bot, Player* master)
{
    if (!bot || !master || bot == master)
        return false;

    Group* group = master->GetGroup();
    if (group && bot->GetGroup() == group)
        return true;

    if (bot->GetGroup())
        LeaveNormalGroup(bot);
    if (bot->GetGroup())
        return false;

    if (!group)
    {
        group = new Group;
        if (!group->Create(master))
        {
            delete group;
            return false;
        }
        sGroupMgr->AddGroup(group);
    }

    if (group->isBGGroup() || group->isBFGroup() || group->isLFGGroup() || group->IsFull())
        return false;

    return group->AddMember(bot);
}

RpgState BotDriver::GetRpgState(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return RpgState::Other;

    switch (ai->rpgInfo.GetStatus())
    {
        case RPG_IDLE:          return RpgState::Idle;
        case RPG_GO_GRIND:      return RpgState::GoGrind;
        case RPG_GO_CAMP:       return RpgState::GoCamp;
        case RPG_WANDER_RANDOM: return RpgState::WanderRandom;
        case RPG_WANDER_NPC:    return RpgState::WanderNpc;
        case RPG_DO_QUEST:      return RpgState::DoQuest;
        case RPG_TRAVEL_FLIGHT: return RpgState::TravelFlight;
        case RPG_REST:          return RpgState::Rest;
        default:                return RpgState::Other;
    }
}

uint32 BotDriver::GetRpgStateSeconds(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    return ai ? GetMSTimeDiffToNow(ai->rpgInfo.startT) / IN_MILLISECONDS : 0;
}

uint32 BotDriver::GetRpgQuest(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return 0;
    if (auto const* data = std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data))
        return data->questId;
    return 0;
}

namespace
{
    // Until when the module holds each bot's AI (PauseAI, any length): a new way for NewRpg does not cut such a hold.
    std::mutex moduleHoldLock;
    std::unordered_map<ObjectGuid, uint32> moduleHolds;

    struct NextCheckPeek : PlayerbotAIBase
    {
        static uint32 Of(PlayerbotAIBase const* ai) { return ai->*(&NextCheckPeek::nextAICheckDelay); }
    };

    void ClearNormalMoveWait(PlayerbotAI* ai)
    {
        if (AiObjectContext* ctx = ai->GetAiObjectContext())
            if (auto* val = ctx->GetValue<LastMovement&>("last movement"))
            {
                LastMovement& lm = val->Get();
                if (lm.priority <= MovementPriority::MOVEMENT_NORMAL)
                    lm.lastdelayTime = 0.0f;
            }
    }

    bool HasModuleHold(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(moduleHoldLock);
        auto const found = moduleHolds.find(guid);
        return found != moduleHolds.end() && int32(found->second - getMSTime()) > 0;
    }

    // A new way for NewRpg: what holds the AI now is the wait of its last short move, up to Playerbots.MaxWaitForMove
    // (at a quest's place NewRpg walks 8 yd at random and the AI sleeps until that walk should be over), not something
    // the new way must wait for. The new task's walk set off 6 to 10 s after the planner gave it (Nayeli, a druid of the
    // Horde test guild, stood 31 to 54 s in five minutes so, between its spawns of "Dream Dust in the Swamp", 2026-11-27).
    void WakeForNewWay(PlayerbotAI* ai, Player* bot)
    {
        // mod-playerbots' GetReactDelay() returns 100 * urand(20, 200) = 2-20 s whenever PLAYER_FLAGS_RESTING is set
        // (every capital city & inn, including watch mode where HasGameClientMaster() is false because master == none).
        // Wake any non-module delay up to 20.5 s when giving the bot a new destination, and clear MovementAction's
        // normal-priority lastdelayTime so MoveTo() splices the next waypoint mid-stride instead of rejecting it via
        // IsWaitingForLastMove() and stopping at the old waypoint.
        constexpr uint32 MoveWaitMs = 20500;
        if (bot->IsInCombat() || bot->IsNonMeleeSpellCast(false) || !bot->IsAlive() || bot->IsSitState())
            return;
        if (HasModuleHold(bot->GetGUID()))
            return;
        ClearNormalMoveWait(ai);
        uint32 const delay = NextCheckPeek::Of(ai);
        if (!delay || delay > MoveWaitMs)
            return;
        ai->SetNextCheckDelay(0);
    }
}

void BotDriver::WakeFromIdleYield(Player* bot, bool watched)
{
    if (!bot || !bot->IsAlive() || bot->IsInCombat() || bot->IsNonMeleeSpellCast(false) ||
        bot->IsInFlight() || bot->GetTransport() || bot->IsSitState() || bot->GetLootGUID())
        return;
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;

    RpgState const state = GetRpgState(bot);
    bool const pureMove = state == RpgState::GoCamp || state == RpgState::GoGrind;
    bool const questOrNpc = state == RpgState::DoQuest || state == RpgState::WanderNpc;
    if (!pureMove && !questOrNpc)
        return;

    if (HasModuleHold(bot->GetGUID()))
        return;

    uint32 const delay = NextCheckPeek::Of(ai);
    bool const splineDone = !bot->isMoving() || !bot->movespline || bot->movespline->Finalized();
    if (pureMove)
    {
        if (splineDone)
        {
            ClearNormalMoveWait(ai);
            uint32 const cap = watched ? 0u : 150u;
            if (delay > cap)
                ai->SetNextCheckDelay(cap);
        }
        else
        {
            // When approaching the end of a long spline (e.g. MoveFarTo's partial mmap path), clear any leftover
            // normal-priority MoveDelay and clamp the outdoor 1-3 s GetReactDelay() sleep so NewRpg splices the
            // next segment right as remaining drops below 10 yd instead of stopping dead at the endpoint.
            G3D::Vector3 const end = bot->movespline->FinalDestination();
            float const remaining = bot->GetExactDist(end.x, end.y, end.z);
            float const spliceDist = bot->IsMounted() ? 24.0f : 12.0f;
            if (remaining <= spliceDist)
            {
                ClearNormalMoveWait(ai);
                uint32 const cap = watched ? 100u : 250u;
                if (delay > cap)
                    ai->SetNextCheckDelay(cap);
            }
            else if (delay > 5500u)
            {
                // Strictly above MaxWaitForMove (5000 ms): came from PLAYER_FLAGS_RESTING GetReactDelay() (up to 20 s).
                ai->SetNextCheckDelay(watched ? 500u : 1000u);
            }
        }
    }
    else if (questOrNpc && delay > 2500u)
    {
        // Preserve normal 1-2 s loot/interaction delays while crushing 2.5-20 s resting-city sleeps.
        uint32 const cap = splineDone ? (watched ? 300u : 800u) : 1500u;
        if (delay > cap)
            ai->SetNextCheckDelay(cap);
    }
}

void BotDriver::GoTo(Player* bot, uint32 mapId, float x, float y, float z, bool grindOnArrival)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;

    WorldPosition const pos(mapId, x, y, z);
    // (A new way only: the planner asserts the same one again every few seconds.)
    bool same = false;
    if (auto const* camp = std::get_if<NewRpgInfo::GoCamp>(&ai->rpgInfo.data); camp && !grindOnArrival)
        same = camp->pos.GetMapId() == mapId && camp->pos.GetExactDist2d(x, y) < 3.0f;
    else if (auto const* grind = std::get_if<NewRpgInfo::GoGrind>(&ai->rpgInfo.data); grind && grindOnArrival)
        same = grind->pos.GetMapId() == mapId && grind->pos.GetExactDist2d(x, y) < 3.0f;
    if (grindOnArrival)
        ai->rpgInfo.ChangeToGoGrind(pos);
    else
        ai->rpgInfo.ChangeToGoCamp(pos);
    if (!same)
        WakeForNewWay(ai, bot);
}

void BotDriver::DoQuest(Player* bot, Quest const* quest, int32 objectiveIndex, bool hasSpot, float x, float y, float z)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || !quest)
        return;

    bool same = false;
    if (auto const* data = std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data))
        same = data->questId == quest->GetQuestId() && (!hasSpot || data->pos.GetExactDist2d(x, y) < 3.0f);
    ai->rpgInfo.ChangeToDoQuest(quest->GetQuestId(), quest);
    if (!same)
        WakeForNewWay(ai, bot);
    if (!hasSpot)
        return;

    if (auto* data = std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data))
    {
        data->pos = WorldPosition(bot->GetMapId(), x, y, z);
        data->objectiveIdx = objectiveIndex;
        data->lastReachPOI = 0;
    }
}

void BotDriver::Visit(Player* bot, ObjectGuid target)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;

    auto const* before = std::get_if<NewRpgInfo::WanderNpc>(&ai->rpgInfo.data);
    if (!before || before->npcOrGo != target)
        WakeForNewWay(ai, bot);
    ai->rpgInfo.ChangeToWanderNpc();
    if (auto* data = std::get_if<NewRpgInfo::WanderNpc>(&ai->rpgInfo.data))
    {
        data->npcOrGo = target;
        data->lastReach = 0;
    }
    // The planner sends the bot to this NPC on purpose: a give-up from an earlier approach in passing (NewRpg's own, or
    // the ground guard's, GiveUpQuestGiverAt) does not hold for it.
    ai->rpgInfo.ignoredQuestGivers.erase(target);
}

bool BotDriver::IsRealGuild(uint32 guildId)
{
    return PlayerbotGuildMgr::instance().IsRealGuild(guildId);
}

// World thread, while the maps do not update (as playerbots' own hourly validation, BotGuildCacheWorldScript).
void BotDriver::ReloadRealGuilds()
{
    PlayerbotGuildMgr::instance().ValidateGuildCache();
}

bool BotDriver::IsVisiting(Player* bot, ObjectGuid target)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return false;
    auto const* data = std::get_if<NewRpgInfo::WanderNpc>(&ai->rpgInfo.data);
    return data && data->npcOrGo == target;
}

bool BotDriver::HasReachedVisitTarget(Player* bot, ObjectGuid target)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return false;
    auto const* data = std::get_if<NewRpgInfo::WanderNpc>(&ai->rpgInfo.data);
    return data && data->npcOrGo == target && data->lastReach;
}

bool BotDriver::FollowRaidMount(Player* bot, bool retry)
{
    if (bot->IsMounted() || bot->IsInCombat() || bot->GetVehicle() || bot->GetTransport() || bot->IsInFlight())
        return false;
    auto mounting = [&]()
    {
        Spell const* current = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        return current && current->GetSpellInfo()->HasAura(SPELL_AURA_MOUNTED);
    };
    if (mounting())
        return true;
    if (!retry || bot->IsNonMeleeSpellCast(false) || bot->IsInWater() || bot->IsFalling() ||
        bot->IsCharmed() || bot->HasUnitState(UNIT_STATE_CONTROLLED) || !bot->getAttackers().empty())
        return false;
    if (PlayerbotAI* ai = GetAI(bot))
    {
        // The raid has already committed to a safe ride. Execute() waits for
        // the master's completed aura, costing the whole cast time in distance.
        // Keep the action's eligibility check and the ordinary mount cast.
        CheckMountStateAction action(ai);
        if (action.isUseful() && action.Mount())
            return bot->IsMounted() || mounting();
    }
    return false;
}

void BotDriver::SetMountAllowed(Player* bot, bool allowed)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    if (ai->HasStrategy("mount", BOT_STATE_NON_COMBAT) != allowed)
        ai->ChangeStrategy(allowed ? "+mount" : "-mount", BOT_STATE_NON_COMBAT);
    if (!allowed && bot->IsMounted())
    {
        bot->Dismount();
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
    }
}

namespace
{
    std::mutex sMountBlockLock;
    std::unordered_map<ObjectGuid, std::string> sMountBlockReason;

    void NoteMountBlock(ObjectGuid guid, char const* reason)
    {
        std::lock_guard<std::mutex> guard(sMountBlockLock);
        if (!reason || !reason[0])
            sMountBlockReason.erase(guid);
        else
            sMountBlockReason[guid] = reason;
    }

    bool IsCapitalWmoZone(uint32 zoneId)
    {
        switch (zoneId)
        {
            case 1519: // Stormwind City
            case 1537: // Ironforge
            case 1657: // Darnassus
            case 1637: // Orgrimmar
            case 1497: // Undercity
            case 1638: // Thunder Bluff
            case 3487: // Silvermoon City
            case 3557: // The Exodar
                return true;
            default:
                return false;
        }
    }
}

std::string BotDriver::LastMountBlockReason(ObjectGuid guid)
{
    std::lock_guard<std::mutex> guard(sMountBlockLock);
    auto const it = sMountBlockReason.find(guid);
    return it != sMountBlockReason.end() ? it->second : std::string();
}

bool BotDriver::ClearStaleFallingFlag(Player* bot)
{
    if (!bot || !bot->IsInWorld() || bot->IsInFlight() || bot->GetTransport())
        return false;
    if (!bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR))
        return false;
    float const pz = bot->GetPositionZ();
    bool const onNonFallingSpline = bot->movespline && !bot->movespline->Finalized() && !bot->movespline->isFalling();
    bool const splineFinalized = !bot->movespline || bot->movespline->Finalized();
    bool onGround = false;
    if (splineFinalized && bot->GetMap())
    {
        float const groundZ = bot->GetMap()->GetHeight(
            bot->GetPhaseMask(), bot->GetPositionX(), bot->GetPositionY(), pz + 2.0f, true, 6.0f);
        onGround = (groundZ > INVALID_HEIGHT && (pz - groundZ) <= 2.0f);
    }
    if (!onNonFallingSpline && !onGround)
        return false;
    bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR);
    bot->SetFallInformation(uint32(GameTime::GetGameTime().count()), pz);
    return true;
}

bool BotDriver::TryMountForTravel(Player* bot, float nextX, float nextY, float nextZ, float totalDist)
{
    constexpr float MinTravelYards = 45.0f;
    constexpr float LookaheadYards = 20.0f;
    constexpr float SampleStepYards = 4.0f;
    constexpr uint32 RetryBlockedMs = 3 * IN_MILLISECONDS;
    constexpr uint32 RetryCastMs = 10 * IN_MILLISECONDS;
    constexpr uint32 RetryNoMountMs = 30 * IN_MILLISECONDS;

    if (!bot || !bot->IsAlive() || !bot->IsInWorld())
        return false;
    if (bot->IsMounted())
    {
        NoteMountBlock(bot->GetGUID(), "");
        return false;
    }
    ClearStaleFallingFlag(bot);

    auto block = [&](char const* reason) -> bool
    {
        NoteMountBlock(bot->GetGUID(), reason);
        return false;
    };

    if (bot->IsInCombat() || bot->IsInFlight() || bot->IsSitState() || bot->IsNonMeleeSpellCast(false) ||
        bot->HasUnitState(UNIT_STATE_CASTING | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING | UNIT_STATE_ROOT))
        return block("busy_or_combat");
    if (bot->GetTransport() || bot->GetVehicle())
        return block("transport");
    if (bot->IsFalling())
        return block("falling");
    if (bot->IsInWater() || bot->IsUnderWater())
        return block("swimming");
    if (totalDist < MinTravelYards)
        return block("too_short");
    Map* map = bot->FindMap();
    if (!map || map->IsDungeon() || map->IsBattlegroundOrArena() || !bot->IsOutdoors())
        return block("indoors");
    if (bot->HasAuraType(SPELL_AURA_TRANSFORM) && bot->IsInDisallowedMountForm())
        return block("form_disallowed");

    PlayerbotAI* ai = GetAI(bot);
    if (!ai || !ai->HasStrategy("mount", BOT_STATE_NON_COMBAT))
        return block("strategy_off");
    if (HasModuleHold(bot->GetGUID()))
        return block("module_hold");

    uint32 const ridingSkill = bot->GetPureSkillValue(SKILL_RIDING);
    if (ridingSkill < 75)
        return block("no_riding");

    static std::unordered_map<ObjectGuid, uint32> sNextMountTry;
    uint32 const now = getMSTime();
    if (auto it = sNextMountTry.find(bot->GetGUID()); it != sNextMountTry.end() && int32(it->second - now) > 0)
        return false;

    // Pick the fastest known ground mount the bot has Riding skill for.
    uint32 bestSpell = 0;
    SpellInfo const* bestInfo = nullptr;
    int32 bestSpeed = -1;
    for (auto const& [spellId, state] : bot->GetSpellMap())
    {
        if (!state || state->State == PLAYERSPELL_REMOVED || !state->Active)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->IsPassive() || info->Effects[0].ApplyAuraName != SPELL_AURA_MOUNTED)
            continue;
        if (info->Effects[1].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
            info->Effects[2].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
            info->Id == 54729)
            continue;
        if (PlayerbotSpellRepository::Instance().GetRequiredRidingSkill(info) > ridingSkill)
            continue;
        int32 const speed = std::max(info->Effects[1].BasePoints, info->Effects[2].BasePoints);
        if (speed > bestSpeed)
        {
            bestSpeed = speed;
            bestSpell = spellId;
            bestInfo = info;
        }
    }
    if (!bestSpell || !bestInfo)
    {
        sNextMountTry[bot->GetGUID()] = now + RetryNoMountMs;
        return block("no_mount_spell");
    }

    // Build sampled points along the next 20 yd of the route (use real navmesh path when available).
    float const px = bot->GetPositionX();
    float const py = bot->GetPositionY();
    float const pz = bot->GetPositionZ();
    std::vector<G3D::Vector3> ahead;
    ahead.emplace_back(px, py, pz);

    auto appendWalked = [&](auto const& pts, std::size_t startIdx)
    {
        float walked = 0.0f;
        for (std::size_t i = startIdx; i < pts.size() && walked < LookaheadYards; ++i)
        {
            G3D::Vector3 const& prev = ahead.back();
            G3D::Vector3 const& cur = pts[i];
            float const seg = std::hypot(cur.x - prev.x, cur.y - prev.y);
            if (seg < 0.25f)
                continue;
            float const take = std::min(seg, LookaheadYards - walked);
            int const subSteps = std::max(1, int(std::ceil(take / SampleStepYards)));
            for (int s = 1; s <= subSteps; ++s)
            {
                float const frac = (take * float(s) / float(subSteps)) / seg;
                ahead.emplace_back(prev.x + (cur.x - prev.x) * frac,
                    prev.y + (cur.y - prev.y) * frac,
                    prev.z + (cur.z - prev.z) * frac);
            }
            walked += take;
        }
    };

    PathGenerator path(bot);
    if (path.CalculatePath(nextX, nextY, nextZ, false) &&
        !(path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH)) && path.GetPath().size() >= 2)
    {
        appendWalked(path.GetPath(), 1);
    }
    else
    {
        float const dist = std::hypot(nextX - px, nextY - py);
        if (dist >= 1.0f)
        {
            G3D::Vector3 const dst(nextX, nextY, nextZ);
            std::vector<G3D::Vector3> straight = { dst };
            appendWalked(straight, 0);
        }
    }

    // (1) Check the next 20 yd for indoor/cave transitions or deep water that would immediately dismount the bot.
    // Exempt capital WMOs (e.g. Ironforge 1537) whose outdoor floor sits inside/below terrain gridZ.
    uint32 const phase = bot->GetPhaseMask();
    float const colH = bot->GetCollisionHeight();
    for (std::size_t i = 1; i < ahead.size(); ++i)
    {
        G3D::Vector3& pt = ahead[i];
        float const gz = map->GetHeight(phase, pt.x, pt.y, pt.z + 3.0f, true, 8.0f);
        if (gz > INVALID_HEIGHT)
            pt.z = gz;
        PositionFullTerrainStatus terrainStatus;
        map->GetFullTerrainStatusForPosition(phase, pt.x, pt.y, pt.z + 1.0f, colH, terrainStatus);
        float const gridZ = map->GetGridHeight(pt.x, pt.y);
        AreaTableEntry const* ptArea = terrainStatus.areaId ? sAreaTableStore.LookupEntry(terrainStatus.areaId) : nullptr;
        uint32 const ptZoneId = (ptArea && ptArea->zone) ? ptArea->zone : terrainStatus.areaId;
        bool const inCapitalWmo = IsCapitalWmoZone(terrainStatus.areaId) || IsCapitalWmoZone(ptZoneId);
        bool const underCave = !inCapitalWmo && gridZ > INVALID_HEIGHT && pt.z < gridZ - 4.0f;
        if (!terrainStatus.outdoors || underCave || map->IsInWater(phase, pt.x, pt.y, pt.z, colH))
        {
            sNextMountTry[bot->GetGUID()] = now + RetryBlockedMs;
            return block("way_ahead_terrain");
        }
    }

    // (2) Check the next 20 yd for hostile creatures standing on/blocking the path that would aggro & dismount.
    if (ahead.size() >= 2)
    {
        std::list<Unit*> enemies;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, LookaheadYards + 25.0f);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, enemies, check);
        Cell::VisitObjects(bot, searcher, LookaheadYards + 25.0f);

        for (Unit* unit : enemies)
        {
            Creature const* c = unit ? unit->ToCreature() : nullptr;
            if (!c || !c->IsAlive() || c->IsPet() || c->IsTotem() || c->IsCritter() || c->IsCivilian() ||
                c->IsInEvadeMode() || !bot->IsHostileTo(c) ||
                c->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC))
                continue;
            float const threatRadius = std::max(10.0f, c->GetAggroRange(bot) + 3.0f);
            float const cx = c->GetPositionX();
            float const cy = c->GetPositionY();
            float const cz = c->GetPositionZ();
            for (std::size_t i = 1; i < ahead.size(); ++i)
            {
                G3D::Vector3 const& a = ahead[i - 1];
                G3D::Vector3 const& b = ahead[i];
                if (std::fabs(cz - 0.5f * (a.z + b.z)) > 12.0f)
                    continue;
                float const vx = b.x - a.x;
                float const vy = b.y - a.y;
                float const lenSq = vx * vx + vy * vy;
                float const t = lenSq > 0.0001f ? std::clamp(((cx - a.x) * vx + (cy - a.y) * vy) / lenSq, 0.0f, 1.0f) : 0.0f;
                float const d = std::hypot(cx - (a.x + vx * t), cy - (a.y + vy * t));
                if (d <= threatRadius)
                {
                    sNextMountTry[bot->GetGUID()] = now + RetryBlockedMs;
                    return block("way_ahead_mob");
                }
            }
        }
    }

    // Clear shapeshift if needed (just like CheckMountStateAction::Mount), stop movement, and cast the mount spell.
    if (bot->GetShapeshiftForm() != FORM_NONE)
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    if (bot->isMoving())
    {
        bot->StopMoving();
        bot->GetMotionMaster()->Clear();
    }
    if (!ai->CanCastSpell(bestSpell, bot))
    {
        sNextMountTry[bot->GetGUID()] = now + RetryBlockedMs;
        return block("cast_failed");
    }

    NoteMountBlock(bot->GetGUID(), "");
    ai->CastSpell(bestSpell, bot);
    uint32 const castMs = std::clamp<uint32>(bestInfo->CalcCastTime(), 1500, 3500);
    PauseAI(bot, castMs + 350);
    sNextMountTry[bot->GetGUID()] = now + RetryCastMs;
    return true;
}

bool BotDriver::HasLootTarget(Player* bot, float range, std::string* name, WorldObject** found)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return false;
    LootObject target = ai->GetAiObjectContext()->GetValue<LootObject>("loot target")->Get();
    if (target.IsEmpty() || !target.IsLootPossible(bot))
        return false;
    WorldObject* object = target.GetWorldObject(bot);
    if (!object || bot->GetDistance(object) > range)
        return false;
    if (name)
        *name = object->GetName();
    if (found)
        *found = object;
    return true;
}

void BotDriver::DeferLootTarget(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    AiObjectContext* context = ai->GetAiObjectContext();
    LootObject target = context->GetValue<LootObject>("loot target")->Get();
    if (target.IsEmpty())
        return;
    if (LootObjectStack* stack = context->GetValue<LootObjectStack*>("available loot")->Get())
        stack->DeferLoot(target.guid);
    context->GetValue<LootObject>("loot target")->Set(LootObject());
}

bool BotDriver::EquipForLevel(Player* bot, uint32 quality)
{
    if (!GetAI(bot))
        return false;
    uint32 const clampedQuality = std::clamp<uint32>(quality, ITEM_QUALITY_UNCOMMON, ITEM_QUALITY_EPIC);
    PlayerbotFactory factory(bot, bot->GetLevel(), clampedQuality);
    factory.InitBags(false);
    PlayerbotFactory::DestroyEquippedGear(bot);
    factory.InitEquipment(false);
    factory.InitAmmo();
    factory.InitReagents();
    factory.InitConsumables();
    factory.InitFood();
    factory.InitPotions();
    return true;
}

bool BotDriver::Attack(Player* bot, Unit* target, bool requireSight)
{
    if (bot && target && target->IsPlayer() && bot->GetMap()->IsRaid() && target->IsCharmed() &&
        bot->IsInSameRaidWith(target->ToPlayer()))
        return false;
    if (bot && target && bot->GetMap()->IsRaid())
    {
        DungeonCombatHold hold;
        if (GetDungeonCombatHold(bot, hold) && (hold.WaitForThreat(target->GetGUID()) ||
            (target->GetEntry() == 10184 && bot->GetMapId() == 249 && hold.holdOnyxiaDamage)))
            return false;
    }
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || !target || !target->IsInWorld() || !target->IsAlive() || !bot->IsAlive() || !bot->IsValidAttackTarget(target) ||
        (requireSight && !bot->IsWithinLOSInMap(target)))
        return false;

    // What AttackAction::Attack does once its checks passed.
    AiObjectContext* context = ai->GetAiObjectContext();
    Unit* const old = context->GetValue<Unit*>("current target")->Get();
    if (old == target && bot->GetVictim() == target)
        return true;
    bot->SetSelection(target->GetGUID());
    context->GetValue<Unit*>("old target")->Set(old);
    context->GetValue<Unit*>("current target")->Set(target);
    if (!bot->IsInCombat() && !bot->IsInFlight() && !bot->GetTransport())
    {
        bool const moveControlled = bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
        if (bot->isMoving() && !moveControlled)
        {
            if (auto* lm = context->GetValue<LastMovement&>("last movement");
                lm && lm->Get().priority < MovementPriority::MOVEMENT_COMBAT)
                lm->Get().clear();
            bot->GetMotionMaster()->Clear(false);
            bot->StopMoving();
        }
        if (ai->CanMove() && !bot->HasInArc(CAST_ANGLE_IN_FRONT, target))
            bot->SetFacingToObject(target);
    }
    ai->ChangeEngine(BOT_STATE_COMBAT);
    WakeForNewWay(ai, bot);
    uint8 const customRange = FightProfiles::PullRange(bot);
    bool const startMelee = bot->IsWithinMeleeRange(target) ||
        (customRange > 0 ? (customRange <= FightProfiles::MinPullRange) : PlayerbotAI::IsMelee(bot));
    bot->Attack(target, startMelee);
    return true;
}

bool BotDriver::FightsInMelee(Player* bot)
{
    return bot && GetAI(bot) && PlayerbotAI::IsMelee(bot);
}

float BotDriver::StandRange(Player* bot)
{
    if (uint8 const customRange = FightProfiles::PullRange(bot); customRange > 0)
        return float(customRange);
    PlayerbotAI* ai = GetAI(bot);
    return ai ? ai->GetRange(bot->getClass() == CLASS_HUNTER ? "shoot" : "spell") : 0.0f;
}

bool BotDriver::SetCombatStrategy(Player* bot, char const* name, bool on)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || ai->HasStrategy(name, BOT_STATE_COMBAT) == on)
        return false;
    ai->ChangeStrategy(std::string(on ? "+" : "-") + name, BOT_STATE_COMBAT);
    return true;
}

bool BotDriver::SetStrategyEverywhere(Player* bot, char const* name, bool on)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return false;
    bool changed = false;
    for (BotState state : { BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT })
        if (ai->HasStrategy(name, state) != on)
        {
            ai->ChangeStrategy(std::string(on ? "+" : "-") + name, state);
            changed = true;
        }
    return changed;
}

bool BotDriver::HasCombatStrategy(Player* bot, char const* name)
{
    PlayerbotAI* ai = GetAI(bot);
    return ai && ai->HasStrategy(name, BOT_STATE_COMBAT);
}

uint32 BotDriver::BlessingLeftTo(Player* paladin, ObjectGuid& target)
{
    target.Clear();
    // (GET_PLAYERBOT_AI, not GetAI: the placeholder AI of a hand-played character is what the plan counts.)
    PlayerbotAI* ai = paladin && paladin->getClass() == CLASS_PALADIN ? GET_PLAYERBOT_AI(paladin) : nullptr;
    if (!ai)
        return 0;
    ai::blessing::PaladinBlessingPlanner planner(ai);
    ai::blessing::PendingBlessing const next = planner.Plan();
    target = next.target;
    return next.spellId;
}

std::string BotDriver::ComplementTotems(Player* first, Player* second)
{
    PlayerbotAI* one = GetAI(first);
    PlayerbotAI* two = GetAI(second);
    if (!one || !two || first->getClass() != CLASS_SHAMAN || second->getClass() != CLASS_SHAMAN)
        return "";
    // Per element: the strategy, its totem spell, and the other one of the element.
    struct Swap { char const* strategy; char const* other; char const* otherSpell; };
    static Swap const Swaps[] = {
        { "strength of earth", "stoneskin", "stoneskin totem" },
        { "stoneskin", "strength of earth", "strength of earth totem" },
        { "magma", "flametongue", "flametongue totem" },
        { "searing", "flametongue", "flametongue totem" },
        { "wrath", "flametongue", "flametongue totem" },
        { "flametongue", "searing", "searing totem" },
        { "mana spring", "healing stream", "healing stream totem" },
        { "healing stream", "mana spring", "mana spring totem" },
        { "windfury", "wrath of air", "wrath of air totem" },
        { "wrath of air", "windfury", "windfury totem" },
    };
    std::string changed;
    for (Swap const& swap : Swaps)
    {
        if (!one->HasStrategy(swap.strategy, BOT_STATE_COMBAT) || !two->HasStrategy(swap.strategy, BOT_STATE_COMBAT) ||
            two->HasStrategy(swap.other, BOT_STATE_COMBAT) || !SpellIdByName(second, swap.otherSpell))
            continue;
        two->ChangeStrategy(std::string("-") + swap.strategy, BOT_STATE_COMBAT);
        two->ChangeStrategy(std::string("+") + swap.other, BOT_STATE_COMBAT);
        changed += (changed.empty() ? "" : ", ") + std::string(swap.other) + " for " + swap.strategy;
    }
    if (!changed.empty())
        PlayerbotRepository::instance().Save(two);
    return changed;
}

uint32 BotDriver::SpellIdByName(Player* bot, std::string const& name)
{
    PlayerbotAI* ai = GetAI(bot);
    Value<uint32>* id = ai ? ai->GetAiObjectContext()->GetValue<uint32>("spell id", name) : nullptr;
    return id ? id->Get() : 0;
}

bool BotDriver::CouldCast(Player* bot, Unit* target, std::string const& name)
{
    uint32 const spell = SpellIdByName(bot, name);
    SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    return info && !bot->HasSpellCooldown(spell) && !bot->GetGlobalCooldownMgr().HasGlobalCooldown(info) &&
        int32(bot->GetPower(Powers(info->PowerType))) >= info->CalcPowerCost(bot, info->GetSchoolMask()) &&
        (target == bot || (bot->IsWithinCombatRange(target, info->GetMaxRange(info->IsPositive())) && bot->IsWithinLOSInMap(target)));
}

bool BotDriver::CastFirst(Player* bot, Unit* target, std::initializer_list<char const*> names)
{
    for (char const* name : names)
    {
        if (!CouldCast(bot, target, name))
            continue;
        if (bot != target && !bot->isMoving() && !bot->HasInArc(float(M_PI) * 0.9f, target))
            bot->SetFacingToObject(target);
        if (bot->CastSpell(target, SpellIdByName(bot, name), false) == SPELL_CAST_OK)
            return true;
    }
    return false;
}

Unit* BotDriver::IntendedTarget(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return nullptr;
    Unit* target = ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return target ? target : bot->GetVictim();
}

void BotDriver::SetRti(Player* bot, std::string const& icon)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    if (Value<std::string>* value = ai->GetAiObjectContext()->GetValue<std::string>("rti"); value && value->Get() != icon)
        value->Set(icon);
}

void BotDriver::DropTarget(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
    ai->GetAiObjectContext()->GetValue<Unit*>("old target")->Set(nullptr);
    bot->AttackStop();
    bot->InterruptNonMeleeSpells(false);
    bot->SetSelection(ObjectGuid::Empty);
    bot->SetTarget();
    bot->StopMoving();
    bot->GetMotionMaster()->Clear();
    if (Pet* pet = bot->GetPet())
    {
        pet->AttackStop();
        pet->InterruptNonMeleeSpells(false);
    }
    ai->ChangeEngine(BOT_STATE_NON_COMBAT);
}

namespace
{
    // Until when "attack anything" leaves each creature a bot let go of alone (BotDriver::LetGo). Written in the world
    // thread (Escape::CheckPull), read by the AI in the map threads.
    std::mutex& LetGoLock()
    {
        static std::mutex lock;
        return lock;
    }

    std::unordered_map<ObjectGuid, std::unordered_map<ObjectGuid, uint32>>& LetGoUntil()
    {
        static std::unordered_map<ObjectGuid, std::unordered_map<ObjectGuid, uint32>> until;
        return until;
    }

    std::mutex& PullFilterLock()
    {
        static std::mutex lock;
        return lock;
    }

    std::unordered_map<ObjectGuid, BotDriver::PullFilter>& PullFilters()
    {
        static std::unordered_map<ObjectGuid, BotDriver::PullFilter> filters;
        return filters;
    }

    bool GetPullFilter(ObjectGuid guid, BotDriver::PullFilter& out)
    {
        std::lock_guard<std::mutex> guard(PullFilterLock());
        auto it = PullFilters().find(guid);
        if (it == PullFilters().end())
            return false;
        out = it->second;
        return true;
    }
}

void BotDriver::SetPullFilter(Player const* bot, PullFilter filter)
{
    if (!bot)
        return;
    std::lock_guard<std::mutex> guard(PullFilterLock());
    PullFilters()[bot->GetGUID()] = std::move(filter);
}

void BotDriver::SetPullFilterHold(ObjectGuid guid, bool holdAll)
{
    if (guid.IsEmpty())
        return;
    std::lock_guard<std::mutex> guard(PullFilterLock());
    if (auto it = PullFilters().find(guid); it != PullFilters().end())
        it->second.holdAll = holdAll;
}

void BotDriver::ClearPullFilter(ObjectGuid guid)
{
    if (guid.IsEmpty())
        return;
    std::lock_guard<std::mutex> guard(PullFilterLock());
    PullFilters().erase(guid);
}

bool BotDriver::IsLetGo(Player const* bot, Unit const* target)
{
    std::lock_guard<std::mutex> guard(LetGoLock());
    auto const mine = LetGoUntil().find(bot->GetGUID());
    if (mine == LetGoUntil().end())
        return false;
    auto const it = mine->second.find(target->GetGUID());
    return it != mine->second.end() && int32(it->second - getMSTime()) > 0;
}

void BotDriver::LetGo(Player* bot, Unit* target)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    // mod-playerbots' "attack anything" leaves it alone for a while (GuildAttackAnythingAction): it picked the same
    // creature again at every look, and each time the walk stopped.
    if (target)
    {
        constexpr uint32 LetGoHoldMs = 30 * IN_MILLISECONDS;
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(LetGoLock());
        std::unordered_map<ObjectGuid, uint32>& mine = LetGoUntil()[bot->GetGUID()];
        if (mine.size() > 16)
            for (auto it = mine.begin(); it != mine.end();)
                it = int32(it->second - now) <= 0 ? mine.erase(it) : std::next(it);
        mine[target->GetGUID()] = now + LetGoHoldMs;
    }
    ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
    // (And as its old target: mod-playerbots goes back to that one when it has none, and a shaman let go of the Horde's
    // flight master in Light's Hope attacked her again a second later, round 147.)
    if (target && ai->GetAiObjectContext()->GetValue<Unit*>("old target")->Get() == target)
        ai->GetAiObjectContext()->GetValue<Unit*>("old target")->Set(nullptr);
    if (target && bot->GetSelectedUnit() == target)
        bot->SetSelection(ObjectGuid::Empty);
    if (bot->GetVictim() == target)
        bot->AttackStop();
    for (CurrentSpellTypes type : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL })
        if (Spell* spell = bot->GetCurrentSpell(type); spell && target && spell->m_targets.GetUnitTargetGUID() == target->GetGUID())
            bot->InterruptSpell(type, false);
    if (target && bot->GetTarget() == target->GetGUID())
        bot->SetTarget();
    MotionMaster* motion = bot->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() == CHASE_MOTION_TYPE)
    {
        bot->StopMoving();
        motion->Clear();
    }
    if (Pet* pet = bot->GetPet(); pet && target && pet->GetVictim() == target)
        pet->AttackStop();
    ai->ChangeEngine(BOT_STATE_NON_COMBAT);
}

void BotDriver::Rest(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    ai->rpgInfo.ChangeToRest();
}

void BotDriver::Fly(Player* bot, uint32 flightMasterEntry, uint32 mapId, float x, float y, float z, std::vector<uint32> const& route)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    ai->rpgInfo.ChangeToTravelFlight(flightMasterEntry, WorldPosition(mapId, x, y, z), route);
}

void BotDriver::Hop(Player* bot, float x, float y, float z)
{
    if (!bot || !bot->IsInWorld())
        return;
    bot->StopMoving();
    bot->GetMotionMaster()->Clear();
    bot->NearTeleportTo(x, y, z, bot->GetOrientation());
}

void BotDriver::LeaveTransport(Player* bot)
{
    if (Transport* transport = bot ? bot->GetTransport() : nullptr)
        transport->RemovePassenger(bot, true);
}

bool BotDriver::HasAIGivenUp(Player* bot, uint32 questId)
{
    PlayerbotAI* ai = GetAI(bot);
    return ai && ai->lowPriorityQuest.count(questId);
}

void BotDriver::ForgetAIGivenUp(Player* bot, uint32 questId)
{
    if (PlayerbotAI* ai = GetAI(bot))
        ai->lowPriorityQuest.erase(questId);
}

void BotDriver::AbandonQuest(Player* bot, uint32 questId)
{
    if (!bot || !bot->GetSession())
        return;

    uint16 const slot = bot->FindQuestSlot(questId);
    if (slot >= MAX_QUEST_LOG_SIZE)
        return;

    // The same path as the client's "abandon quest" (and NewRpg's quest-log cleanup).
    WorldPacket packet(CMSG_QUESTLOG_REMOVE_QUEST);
    packet << uint8(slot);
    WorldPackets::Quest::QuestLogRemoveQuest removeQuest(std::move(packet));
    removeQuest.Read();
    bot->GetSession()->HandleQuestLogRemoveQuest(removeQuest);
}

void BotDriver::ResetDeathCount(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    if (Value<uint32>* count = ai->GetAiObjectContext()->GetValue<uint32>("death count"))
        if (count->Get())
            count->Set(0);
}

bool BotDriver::ResurrectAtSpiritHealer(Player* bot, Creature* healer)
{
    if (!bot || !healer || !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) || !bot->GetSession())
        return false;
    if (!bot->IsWithinDistInMap(healer, INTERACTION_DISTANCE))
        return false;
    bot->StopMoving();
    bot->GetMotionMaster()->Clear();
    WorldPacket packet(CMSG_SPIRIT_HEALER_ACTIVATE, 8);
    packet << healer->GetGUID();
    bot->GetSession()->HandleSpiritHealerActivateOpcode(packet);
    return bot->IsAlive();
}

void BotDriver::BuyFromVendor(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    ai->DoSpecificAction("buy", Event("buy", "vendor"), true);
}

namespace
{
    // The module's last long pause of each bot's AI: who set it (for AIState).
    struct LongPause
    {
        uint32 at = 0;
        uint32 ms = 0;
        char const* file = nullptr;
        uint32 line = 0;
    };
    std::mutex longPauseLock;
    std::unordered_map<ObjectGuid, LongPause> longPauses;
    constexpr uint32 LongPauseMs = 3 * IN_MILLISECONDS;
}

void BotDriver::PauseAI(Player* bot, uint32 ms, std::source_location where)
{
    if (PlayerbotAI* ai = GetAI(bot))
    {
        ai->SetNextCheckDelay(ms);
        {
            std::lock_guard<std::mutex> guard(moduleHoldLock);
            moduleHolds[bot->GetGUID()] = getMSTime() + ms;
        }
        if (ms >= LongPauseMs)
        {
            std::lock_guard<std::mutex> guard(longPauseLock);
            longPauses[bot->GetGUID()] = LongPause{ std::max<uint32>(getMSTime(), 1), ms, where.file_name(), where.line() };
        }
    }
}

bool BotDriver::IsAIPaused(Player const* bot)
{
    return bot && HasModuleHold(bot->GetGUID());
}

bool BotDriver::IsMandokirWatched(Player const* bot)
{
    if (!bot || !bot->IsInWorld())
        return false;
    if (bot->HasAura(24314))
        return true;
    if (bot->GetMapId() != 309 || !bot->IsInCombat())
        return false;
    if (Creature* mandokir = bot->FindNearestCreature(11382, 120.0f, true))
    {
        if (Spell const* watch = mandokir->FindCurrentSpellBySpellId(24314))
            if (watch->m_targets.GetUnitTargetGUID() == bot->GetGUID())
                return true;
    }
    return false;
}

void BotDriver::KeepAvoidAoe(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    // (A reset of the strategies, at a change of talents or a login, takes it out again: asserted every few seconds.)
    if (!ai->HasStrategy("avoid aoe", BOT_STATE_COMBAT))
        ai->ChangeStrategy("+avoid aoe", BOT_STATE_COMBAT);
    if (!ai->HasStrategy("avoid aoe", BOT_STATE_NON_COMBAT))
        ai->ChangeStrategy("+avoid aoe", BOT_STATE_NON_COMBAT);
}

namespace
{
    // Short-term per-instance memory of hostile ground hazards (bridges 1 s repulse gaps such as Viscidus Toxin 25989
    // which lasts 9 s on a 10 s periodic trigger) and tank hazard-drag hold timers.
    struct HazardMemoryKey
    {
        uint32 mapId = 0;
        uint32 instanceId = 0;
        ObjectGuid casterGuid;
        uint32 spellId = 0;
        bool operator==(HazardMemoryKey const& o) const
        {
            return mapId == o.mapId && instanceId == o.instanceId && casterGuid == o.casterGuid && spellId == o.spellId;
        }
    };
    struct HazardMemoryKeyHash
    {
        std::size_t operator()(HazardMemoryKey const& k) const noexcept
        {
            std::size_t h = std::hash<uint64>{}(k.casterGuid.GetRawValue());
            h ^= std::hash<uint32>{}(k.spellId) * 2654435761u;
            h ^= (std::size_t(k.mapId) << 16) ^ std::size_t(k.instanceId);
            return h;
        }
    };
    struct HazardMemoryEntry
    {
        BotDriver::CombatHazard hazard;
        uint32 expiresAt = 0;
    };
    std::mutex sHazardMemoryLock;
    std::unordered_map<HazardMemoryKey, HazardMemoryEntry, HazardMemoryKeyHash> sHazardMemory;
    std::unordered_map<ObjectGuid, uint32> sTankDragUntil;
    std::mutex sStunHoldLock;
    std::unordered_map<ObjectGuid, uint32> sStunHoldUntil;
    constexpr uint32 HazardMemoryTtlMs = 2500;

    float ExtractSpellHazardRadius(SpellInfo const* info)
    {
        if (!info)
            return 0.0f;
        float maxRadius = 0.0f;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            float const r = info->Effects[i].CalcRadius();
            if (r > maxRadius)
                maxRadius = r;
        }
        return maxRadius;
    }

    // Fire Shield and Disease Cloud pulse for most or all of a fight. Use the full duration so
    // the last few seconds of a shield do not suddenly force the tank out of melee.
    constexpr bool IsSustainedMeleePulse(float radius, int32 durationMs, uint32 periodMs)
    {
        return radius <= NOMINAL_MELEE_RANGE && (durationMs == -1 || durationMs >= 30 * IN_MILLISECONDS) &&
            periodMs >= 3 * IN_MILLISECONDS;
    }

    static_assert(IsSustainedMeleePulse(5.0f, 30000, 3000));  // Fire Shield III
    static_assert(IsSustainedMeleePulse(5.0f, -1, 3000));     // Disease Cloud
    static_assert(!IsSustainedMeleePulse(5.0f, 6000, 3000));  // Short burst
    static_assert(!IsSustainedMeleePulse(5.0f, -1, 1000));    // Rapid pulses
    static_assert(!IsSustainedMeleePulse(10.0f, -1, 3000));   // Wide area

    // The slime of Naxxramas takes 3000 health at the first touch and 500 a second: no step out of anything leads into it.
    bool IsSlimeSpot(Player* bot, float x, float y, float z)
    {
        return bot->GetMapId() == 533 && Escape::SlimeNear(bot, x, y, z, 1.5f);
    }

    bool IsHarmfulTrapSpell(SpellInfo const* info)
    {
        if (!info || info->IsPositive())
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            switch (info->Effects[i].Effect)
            {
                case SPELL_EFFECT_SCHOOL_DAMAGE:
                case SPELL_EFFECT_PERSISTENT_AREA_AURA:
                case SPELL_EFFECT_ENVIRONMENTAL_DAMAGE:
                    return true;
                case SPELL_EFFECT_APPLY_AURA:
                case SPELL_EFFECT_APPLY_AREA_AURA_ENEMY:
                    if (info->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE)
                        return true;
                    break;
                default:
                    break;
            }
        }
        return false;
    }

    bool SegmentHitsHazard2d(float x1, float y1, float x2, float y2, float z, BotDriver::CombatHazard const& h, float margin)
    {
        if (std::fabs(z - h.z) > 6.0f)
            return false;
        float const dx = x2 - x1;
        float const dy = y2 - y1;
        float const len2 = dx * dx + dy * dy;
        float t = len2 > 0.0f ? ((h.x - x1) * dx + (h.y - y1) * dy) / len2 : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        float const cx = x1 + t * dx;
        float const cy = y1 + t * dy;
        return std::hypot(cx - h.x, cy - h.y) <= h.radius + margin;
    }

    // The Qiraji and Vekniss of the Temple of Ahn'Qiraj whose blows hit everybody round them (a Slayer's Whirlwind, a
    // Champion's Knock Away, a Stinger's charge): only who has one of them on it stands beside them (HoldQirajiLine).
    float SplashYards(uint32 entry)
    {
        return entry == 15235 ? 21.5f : 14.0f;
    }

    std::vector<Creature*> SplashersNear(Player* bot, float range)
    {
        std::vector<Creature*> found;
        if (!bot || !bot->GetMap() || bot->GetMapId() != 531 || !bot->IsInCombat() || !bot->getAttackers().empty())
            return found;
        for (uint32 const entry : { 15250u, 15252u, 15249u, 15230u, 15235u })
        {
            std::list<Creature*> some;
            bot->GetCreatureListWithEntryInGrid(some, entry, range);
            for (Creature* creature : some)
                if (creature->IsAlive() && creature->IsInCombat() && creature->IsHostileTo(bot))
                    found.push_back(creature);
        }
        return found;
    }

    bool IsBesideSplasher(std::vector<Creature*> const& splashers, float x, float y, float less = 0.0f)
    {
        return std::any_of(splashers.begin(), splashers.end(), [&](Creature* creature)
            { return creature->GetExactDist2d(x, y) < SplashYards(creature->GetEntry()) - less; });
    }

    bool HasIdleHostileNearSpot(Player* bot, float x, float y, float z, bool wideForTankDrag = false)
    {
        if (!bot || !bot->GetMap() || !bot->GetMap()->IsDungeon())
            return false;
        float const scanRadius = wideForTankDrag ? 55.0f : 40.0f;
        std::list<Creature*> creatures;
        Acore::AnyUnitInObjectRangeCheck check(bot, scanRadius);
        Acore::CreatureListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, creatures, check);
        Cell::VisitObjects(bot, searcher, scanRadius);
        for (Creature const* c : creatures)
        {
            if (!c || !c->IsAlive() || c->IsInCombat() || !c->IsHostileTo(bot) || c->IsCritter() ||
                c->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE) || c->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE))
                continue;
            if (std::fabs(c->GetPositionZ() - z) > 8.0f)
                continue;
            if (bot->GetMapId() == 469 && SuppressionElite(c->GetEntry()) &&
                c->GetExactDist2d(x, y) < 22.0f && bot->CanSeeOrDetect(c) && bot->IsWithinLOSInMap(c))
                return true;
            float const clearance = wideForTankDrag
                ? std::max(24.0f, c->GetAggroRange(bot) + 12.0f)
                : (c->GetAggroRange(bot) + 3.0f);
            if (c->GetExactDist2d(x, y) < clearance)
                return true;
        }
        return false;
    }

    bool IsResurrectSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].Effect == SPELL_EFFECT_RESURRECT || info->Effects[i].Effect == SPELL_EFFECT_RESURRECT_NEW)
                return true;
        return false;
    }

    // The hostile area aura of a dynamic object the bot stands in (a cloud, a puddle, a fire), or none.
    Aura const* HostileGroundAura(Player* bot)
    {
        for (auto const& [spellId, application] : bot->GetAppliedAuras())
        {
            Aura const* aura = application ? application->GetBase() : nullptr;
            if (!aura || aura->GetType() != DYNOBJ_AURA_TYPE || aura->IsRemoved() || aura->GetSpellInfo()->IsPositive())
                continue;
            // (Only what does harm: a cloud of a foe, not a friend's consecration or a totem's field.)
            Unit const* caster = aura->GetCaster();
            if (caster && !caster->IsHostileTo(bot))
                continue;
            return aura;
        }
        return nullptr;
    }
}

std::string BotDriver::GroundEffectOn(Player* bot)
{
    Aura const* aura = bot ? HostileGroundAura(bot) : nullptr;
    return aura ? std::string(GuildAdventure::DbcText(aura->GetSpellInfo()->SpellName, "a ground effect")) : std::string();
}

DynamicObject const* BotDriver::GroundEffectObject(Player* bot)
{
    Aura const* aura = bot ? HostileGroundAura(bot) : nullptr;
    return aura ? const_cast<Aura*>(aura)->GetDynobjOwner() : nullptr;
}

uint32 BotDriver::GroundEffectSpellId(Player* bot)
{
    Aura const* aura = bot ? HostileGroundAura(bot) : nullptr;
    return (aura && aura->GetSpellInfo()) ? aura->GetSpellInfo()->Id : 0u;
}

bool BotDriver::StepOutOfGroundEffect(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return false;
    std::vector<CombatHazard> const hazards = CollectCombatHazards(bot, 35.0f);
    if (!hazards.empty())
    {
        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
        if (FindSafeSpotFromHazards(bot, hazards, sx, sy, sz, 2.0f))
        {
            MoveClearOfHazard(bot, sx, sy, sz, true);
            return true;
        }
    }
    ai->SetNextCheckDelay(0);
    if (ai->DoSpecificAction("avoid aoe", Event(), true))
        return true;
    // Fallback: a step straight out of the effect's circle, away from its middle, else to either side of that.
    Aura const* aura = HostileGroundAura(bot);
    DynamicObject const* dyn = aura ? const_cast<Aura*>(aura)->GetDynobjOwner() : nullptr;
    if (!dyn || !dyn->IsInWorld())
        return false;
    float const radius = dyn->GetRadius();
    if (!radius || bot->GetExactDist2d(dyn) > radius)
        return true;
    float const away = bot->GetExactDist2d(dyn) < 0.5f ? bot->GetOrientation() + float(M_PI) : dyn->GetAngle(bot);
    for (float const turn : { 0.0f, 0.8f, -0.8f, 1.6f, -1.6f })
    {
        float const angle = away + turn;
        float x = dyn->GetPositionX() + std::cos(angle) * (radius + 3.0f);
        float y = dyn->GetPositionY() + std::sin(angle) * (radius + 3.0f);
        float z = bot->GetMapHeight(x, y, bot->GetPositionZ() + 2.0f);
        if (z <= INVALID_HEIGHT || std::fabs(z - bot->GetPositionZ()) > 6.0f || !bot->IsWithinLOS(x, y, z + 1.0f))
            continue;
        bot->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
        return true;
    }
    return false;
}

// A mover can be restarted by the rotation, a formation, a chase or an encounter order.
// Test the actual path against live ground spells. Always allow escape from an existing pool.
float BotDriver::ExplodeRunYards(Player* member, Unit* burster)
{
    Aura const* fuse = burster ? burster->GetAura(25698) : nullptr;
    if (!member || !fuse || fuse->GetDuration() <= 0)
        return 0.0f;
    return std::max(0.0f, float(fuse->GetDuration()) / 1000.0f - 2.0f) * member->GetSpeed(MOVE_RUN);
}

bool BotDriver::CrossesLiveHazard(Player* bot, PathGenerator const& path, bool usesPath, float x, float y, float z)
{
    // The party drops combat on the kill, but Vek'lor's last Blizzard
    // can still be active while everyone starts walking to the leader.
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() ||
        !GetAI(bot) || !bot->GetMap()->IsDungeon() || bot->GetTransport() || bot->IsInFlight())
        return false;

    std::list<WorldObject*> objects;
    // At the lab stairs a short follow to the tank can curve north
    // into the next formation after leaving Rain of Fire. Check every
    // segment against idle packs on this landing during the fight.
    DungeonCombatHold hold;
    bool const bwlHold = bot->GetMapId() == 469 && GetDungeonCombatHold(bot, hold);
    if (bwlHold && hold.holdLabDoor && !bot->IsCharmed() &&
        !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && std::fabs(bot->GetPositionZ() - 449.2f) < 6.0f)
    {
        float const startX = bot->GetPositionX();
        if (LabDoorDrift(startX, x))
            return true;
        if (usesPath)
            for (auto const& point : path.GetPath())
                if (LabDoorDrift(startX, point.x))
                    return true;
    }
    if (bwlHold && hold.holdLabRamp && !bot->IsCharmed() &&
        !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && std::fabs(bot->GetPositionZ() - 465.0f) < 6.0f)
    {
        RaidPatrol::Point from{bot->GetPositionX(), bot->GetPositionY()};
        if (usesPath)
            for (auto const& point : path.GetPath())
            {
                if (LabRampPatrol.Blocks(from, {point.x, point.y}, 26.0f))
                    return true;
                from = {point.x, point.y};
            }
        if (LabRampPatrol.Blocks(from, {x, y}, 26.0f))
            return true;
    }
    if (bwlHold && hold.holdThroneRoom && !bot->IsCharmed() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
    {
        float const start = bot->GetPositionY();
        if (PursuesDrakonids(start, y))
            return true;
        if (usesPath)
            for (auto const& point : path.GetPath())
                if (PursuesDrakonids(start, point.y))
                    return true;
    }
    if (bwlHold && hold.holdBroodlordGate && std::fabs(bot->GetPositionZ() - 449.2f) < 4.0f &&
        bot->GetExactDist2d(-7570.0f, -1034.0f) < 75.0f)
    {
        float const start = bot->GetPositionX();
        if (PastBroodlordGate(start, x))
            return true;
        if (usesPath)
            for (auto const& point : path.GetPath())
                if (PastBroodlordGate(start, point.x))
                    return true;
    }
    // The gate rule above protects the raid until the boss falls.
    bool const lowerLab = bwlHold && !hold.holdBroodlordGate && std::fabs(bot->GetPositionZ() - 449.0f) < 5.0f &&
        bot->GetExactDist2d(-7520.0f, -1029.0f) < 70.0f;
    bool const labLanding = lowerLab || (bot->GetMapId() == 469 && bot->GetPositionZ() >= 457.0f &&
        bot->GetPositionZ() < 470.0f && bot->GetExactDist2d(-7473.0f, -917.0f) < 70.0f);
    if (!bot->IsInCombat() && !labLanding && bot->GetMapId() != 531 && bot->GetMapId() != 509)
        return false;
    float const range = std::clamp(bot->GetExactDist2d(x, y) + (labLanding ? 54.0f : 18.0f), 35.0f, 90.0f);
    Acore::AllWorldObjectsInRange check(bot, range);
    bool const stomps = bwlHold && hold.avoidWarStomp;
    bool const checkBoss = labLanding || (bot->IsInCombat() && (stomps || bot->GetMapId() == 531 ||
        bot->GetMapId() == 409 || bot->GetMapId() == 309 || bot->GetMapId() == 509));
    uint32 mask = GRID_MAP_TYPE_MASK_DYNAMICOBJECT;
    if (checkBoss)
        mask |= GRID_MAP_TYPE_MASK_CREATURE;
    if (bot->GetMapId() == 509)
        mask |= GRID_MAP_TYPE_MASK_GAMEOBJECT;
    Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(bot, objects, check, mask);
    Cell::VisitObjects(bot, searcher, range);
    // At first contact a healer can start a long movement before entering
    // combat personally. Use the pack's combat state for those early steps.
    if (labLanding && !bot->IsInCombat() && std::none_of(objects.begin(), objects.end(), [&](WorldObject* obj)
        {
            Creature* foe = obj->ToCreature();
            return foe && foe->IsAlive() && foe->IsInCombat() && foe->IsHostileTo(bot);
        }))
        return false;
    // The north patrol can be beyond the search radius when the raid
    // starts up the final bend. A follow path can double back through
    // its next waypoint even when both endpoints are on the stairs.
    if (labLanding && !lowerLab && !bot->IsCharmed() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) &&
        ((bwlHold && hold.holdLabRamp) || std::any_of(objects.begin(), objects.end(), [](WorldObject* obj)
        {
            Creature* foe = obj->ToCreature();
            return foe && foe->IsAlive() && foe->IsInCombat() &&
                (foe->GetEntry() == 12461 || foe->GetEntry() == 13996 || foe->GetEntry() == 12459) &&
                foe->GetPositionZ() >= 460.0f && foe->GetPositionY() < -905.0f;
        })))
    {
        RaidPatrol::Point from{bot->GetPositionX(), bot->GetPositionY()};
        if (usesPath)
            for (auto const& point : path.GetPath())
            {
                if (LabNorthPatrol.Blocks(from, {point.x, point.y}, 19.0f))
                    return true;
                from = {point.x, point.y};
            }
        if (LabNorthPatrol.Blocks(from, {x, y}, 19.0f))
            return true;
    }
    std::vector<Creature*> const splashers = SplashersNear(bot, 25.0f);
    bool const besideSplasher = IsBesideSplasher(splashers, bot->GetPositionX(), bot->GetPositionY(), 0.5f) && !IsBesideSplasher(splashers, x, y, 0.5f);
    for (WorldObject* obj : objects)
    {
        float r;
        bool exploding = false;
        RaidPatrol const* patrol = nullptr;
        if (DynamicObject* dyn = obj->ToDynObject())
        {
            if ((!bot->IsInCombat() && !labLanding && dyn->GetSpellId() != 26607) ||
                !dyn->IsInWorld() || dyn->GetRadius() <= 0.0f ||
                (dyn->GetCaster() && !dyn->GetCaster()->IsHostileTo(bot)))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(dyn->GetSpellId());
            if (!info || info->IsPositive())
                continue;
            // (StepRaidSapphiron leads everybody round his blizzards and out of them. A veto here held four members three seconds
            // where they stood, with the breath to come, and a shaman ten seconds in one, down to 8 %.)
            if (info->Id == 28547)
                if (Creature* dragon = bot->FindNearestCreature(15989, 120.0f, true); dragon && dragon->IsInCombat())
                    continue;
            // (Away from a Slayer's Whirlwind it goes through a friend's Consecration, a hundred a second.)
            if (besideSplasher && dyn->GetCaster() && dyn->GetCaster()->IsPlayer())
                continue;
            // AnyAoETargetUnitInObjectRangeCheck includes the target's combat reach.
            r = dyn->GetRadius() + bot->GetObjectSize() + 0.75f;
        }
        else if (GameObject* trap = obj->ToGameObject())
        {
            if (trap->GetEntry() != 180647 || !trap->isSpawned() || trap->getLootState() == GO_JUST_DEACTIVATED)
                continue;
            r = 8.75f + bot->GetObjectSize();
        }
        else
        {
            // The route down from a throne can cut through Arcane Burst even if the
            // direct line and both endpoints are clear. Check the actual spline.
            Creature* boss = obj->ToCreature();
            if (!boss || !boss->IsAlive() || !boss->IsHostileTo(bot))
                continue;
            if (stomps && boss->GetEntry() == 12460 && boss->IsInCombat() && boss->GetVictim() != bot)
                r = 17.5f;
            else if (labLanding)
            {
                if (boss->IsInCombat() || (boss->GetEntry() != 12459 && boss->GetEntry() != 12457 &&
                    boss->GetEntry() != 12461 && boss->GetEntry() != 13996))
                    continue;
                r = std::max(lowerLab ? 22.0f : 17.0f, boss->GetAttackDistance(bot) + 4.0f);
                if (!lowerLab && boss->GetEntry() == 12461)
                {
                    if (boss->GetSpawnId() == 85756)
                        patrol = &LabEastPatrol;
                    else if (boss->GetSpawnId() == 84840)
                        patrol = &LabNorthPatrol;
                }
                if (boss->GetExactDist2d(bot) <= r)
                    r = std::max(0.0f, boss->GetExactDist2d(bot) - 0.5f);
            }
            else if (!boss->IsInCombat())
                continue;
            else if (boss->GetEntry() == 15276)
                r = 11.25f;
            else if ((boss->GetEntry() == 15355 || boss->GetEntry() == 15277) && boss->HasAura(25698))
            {
                r = ExplodeYards + bot->GetObjectSize();
                exploding = true;
            }
            else if (boss->GetEntry() == 12056 && (boss->HasAura(19695) || boss->FindCurrentSpellBySpellId(19695)))
                r = 20.75f + bot->GetObjectSize();
            else if (boss->GetEntry() == 14750 && (boss->FindCurrentSpellBySpellId(24024) ||
                (boss->GetHealthPct() <= 55.0f && boss->GetVictim() != bot)))
                r = 13.0f;
            else if (boss->GetEntry() == 14507 && boss->GetHealthPct() > 50.0f &&
                boss->GetVictim() && boss->GetVictim() != bot)
            {
                // Holy Wrath chains from the tank. The stairs can route a perfectly
                // good spread destination back through the tank, pets in tow.
                obj = boss->GetVictim();
                r = 15.0f;
            }
            else
                continue;
        }
        G3D::Vector3 a(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        auto inside = [&](G3D::Vector3 const& p)
        {
            return std::abs(obj->GetPositionZ() - p.z) < 6.0f && obj->GetExactDist2d(p.x, p.y) <= r;
        };
        bool escaping = inside(a);
        bool inTime = false;
        if (exploding && escaping)
        {
            float length = usesPath && path.GetPath().size() >= 2 ? 0.0f : bot->GetExactDist(x, y, z);
            for (size_t i = 1; usesPath && i < path.GetPath().size(); ++i)
                length += (path.GetPath()[i] - path.GetPath()[i - 1]).length();
            inTime = length <= ExplodeRunYards(bot, obj->ToUnit());
        }
        auto crosses = [&](G3D::Vector3 const& b)
        {
            if (patrol && std::abs(a.z - 465.0f) < 6.0f && std::abs(b.z - 465.0f) < 6.0f &&
                patrol->Blocks({a.x, a.y}, {b.x, b.y}, 18.0f))
                return true;
            G3D::Vector3 const delta = b - a;
            float const len2 = delta.x * delta.x + delta.y * delta.y;
            float const t = std::clamp(((obj->GetPositionX() - a.x) * delta.x + (obj->GetPositionY() - a.y) * delta.y)
                / std::max(len2, 0.0001f), 0.0f, 1.0f);
            // A safe endpoint across an exploding Guardian is not an escape. (Unless there is time for all of it: eight
            // members stood on the rocks beside a Defender, every way down led a yard or two nearer to it, and they waited
            // there for the six seconds until it burst, 2026-12-26.)
            if (exploding && escaping && !inTime && obj->GetExactDist2d(a.x + delta.x * t, a.y + delta.y * t)
                + 0.5f < obj->GetExactDist2d(a.x, a.y))
                return true;
            if (!escaping && (inside(a + delta * t) || inside(b)))
                return true;
            escaping = escaping && inside(b);
            a = b;
            return false;
        };
        if (usesPath && path.GetPath().size() >= 2)
        {
            for (auto const& point : path.GetPath())
                if (crosses(point))
                    return true;
        }
        else if (crosses({ x, y, z }))
            return true;
        if (escaping)
            return true;
    }
    return false;
}

std::vector<BotDriver::CombatHazard> BotDriver::CollectCombatHazards(Player* bot, float range)
{
    std::vector<CombatHazard> hazards;
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
        return hazards;

    Map* map = bot->GetMap();
    uint32 const mapId = map->GetId();
    uint32 const instanceId = bot->GetInstanceId();
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::vector<std::pair<HazardMemoryKey, CombatHazard>> observedMemory;

    std::list<WorldObject*> objects;
    Acore::AllWorldObjectsInRange check(bot, range);
    Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(
        bot, objects, check, GRID_MAP_TYPE_MASK_DYNAMICOBJECT | GRID_MAP_TYPE_MASK_GAMEOBJECT | GRID_MAP_TYPE_MASK_CREATURE);
    Cell::VisitObjects(bot, searcher, range);

    for (WorldObject* obj : objects)
    {
        if (!obj || !obj->IsInWorld())
            continue;
        if (DynamicObject* dyn = obj->ToDynObject())
        {
            if (dyn->GetRadius() <= 0.0f)
                continue;
            Unit const* caster = dyn->GetCaster();
            if (caster && !caster->IsHostileTo(bot))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(dyn->GetSpellId());
            if (!info || info->IsPositive())
                continue;
            bool const persistent = info->GetMaxDuration() < 0 || info->GetMaxDuration() >= 5000;
            bool const fromPlayer = caster && (caster->IsPlayer() || caster->IsControlledByPlayer());
            CombatHazard h{ dyn->GetPositionX(), dyn->GetPositionY(), dyn->GetPositionZ(),
                dyn->GetRadius() + bot->GetObjectSize(), persistent, fromPlayer };
            hazards.push_back(h);
            HazardMemoryKey key{ mapId, instanceId, caster ? caster->GetGUID() : dyn->GetGUID(), dyn->GetSpellId() };
            observedMemory.emplace_back(key, h);
        }
        else if (GameObject* go = obj->ToGameObject())
        {
            if (!go->isSpawned() || go->GetGoType() != GAMEOBJECT_TYPE_TRAP)
                continue;
            // Sand Trap is a single-use game object. It detonates after five
            // seconds even if the player who spawned it has already moved.
            if (go->GetEntry() == 180647 && go->getLootState() != GO_JUST_DEACTIVATED)
            {
                hazards.push_back({ go->GetPositionX(), go->GetPositionY(), go->GetPositionZ(),
                    8.0f + bot->GetObjectSize(), true, false });
                continue;
            }
            // Live Onyxia Eggs (176511, trap.type = 1, 5 yd trigger -> Summon Onyxia Whelp 17647): treat every armed
            // egg as a 12.5 yd persistent hazard so AvoidAoe, SetBehind, ReachMelee, and Charge/Intercept never touch eggs.
            if (go->GetEntry() == 176511 && go->getLootState() == GO_READY)
            {
                hazards.push_back({ go->GetPositionX(), go->GetPositionY(), go->GetPositionZ(), 12.5f, true, false });
                continue;
            }
            GameObjectTemplate const* proto = go->GetGOInfo();
            if (!proto || proto->trap.type != 0 || !proto->trap.spellId)
                continue;
            // Onyxia's cracks erupt on Bellowing Roar. The 13 yd effect
            // propagates to objects, while the player hit is only 5 yd.
            // Treating every crack as a permanent 13 yd trap seals the room.
            if (mapId == 249 && (proto->trap.spellId == 17731 || proto->trap.spellId == 69294))
                continue;
            Unit const* owner = go->GetOwner();
            if (owner && !owner->IsHostileTo(bot))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(proto->trap.spellId);
            if (!IsHarmfulTrapSpell(info))
                continue;
            float radius = std::max(ExtractSpellHazardRadius(info), float(proto->trap.diameter) * 0.5f);
            radius = std::clamp(radius, 4.0f, 15.0f);
            bool const fromPlayer = owner && (owner->IsPlayer() || owner->IsControlledByPlayer());
            hazards.push_back({ go->GetPositionX(), go->GetPositionY(), go->GetPositionZ(), radius, true, fromPlayer });
        }
        else if (Creature* creature = obj->ToCreature())
        {
            uint32 const ce = creature->GetEntry();
            // (Ouro's Dirt Mounds run faster than anybody: where one is now says nothing. StepRaidOuro leads the raid.)
            if (ce == 15712)
                continue;
            // (A Qiraji Lasher or Slayer whirls after its tank: one that stepped out of the Whirlwind led the Lasher into the raid,
            // which hit thirty members four times for 800, 2026-12-28.)
            if ((ce == 15249 || ce == 15250) && creature->GetVictim() == bot)
                continue;
            bool const passiveHazardSummon = ce == 15925 || ce == 15933;
            if (!creature->IsAlive() || (!passiveHazardSummon && !creature->IsInCombat()) || !creature->IsHostileTo(bot))
                continue;
            if ((ce == 15355 || ce == 15277) && creature->HasAura(25698))
            {
                hazards.push_back({ creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                    ExplodeYards + bot->GetObjectSize(), false, false, ShadowStormFrom - 0.2f });
                continue;
            }
            // A second rider can begin casting while the raid is leaving the
            // first blast. Give other movement actions both circles to avoid.
            if (ce == 14750 && (creature->FindCurrentSpellBySpellId(24024) ||
                (creature->GetHealthPct() <= 55.0f && creature->GetVictim() != bot)))
            {
                hazards.push_back({ creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                    13.0f, false });
                continue;
            }
            // Inferno's aura triggers 19698. Its damage reaches 20 yd plus
            // the target's reach. Drop the hazard as soon as the channel ends.
            if (ce == 12056 && (creature->HasAura(19695) || creature->FindCurrentSpellBySpellId(19695)))
            {
                hazards.push_back({ creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                    20.75f + bot->GetObjectSize(), false });
                continue;
            }
            // Explode Bug is a visible warning on a living scarab or scorpion.
            // Use the triggered blast radius, not the 40 yd selection radius of
            // the warning. Do not drag Vek'nilash across the raid to dodge it.
            if ((ce == 15316 || ce == 15317) && creature->HasAura(804))
            {
                bool holdingMelee = false;
                for (Unit const* attacker : bot->getAttackers())
                    if (attacker->GetEntry() == 15275 && attacker->GetVictim() == bot)
                        holdingMelee = true;
                if (!holdingMelee)
                {
                    float const radius = ExtractSpellHazardRadius(sSpellMgr->GetSpellInfo(26059));
                    hazards.push_back({ creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                        radius + bot->GetObjectSize(), false });
                }
                continue;
            }
            // Vek'lor punishes anyone running through him, including players escaping Blizzard.
            // Recompute from his visible position on every pass, never remember his old throne.
            if (ce == 15276)
            {
                hazards.push_back({ creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                    10.5f, false });
                continue;
            }
            bool const isTriggerNpc = creature->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
            float detectedRadius = 0.0f;
            bool detectedPersistent = false;
            uint32 detectedSpell = 0;

            for (auto const& [spellId, aura] : creature->GetOwnedAuras())
            {
                if (!aura || aura->IsRemoved())
                    continue;
                SpellInfo const* auraInfo = aura->GetSpellInfo();
                if (!auraInfo)
                    continue;
                for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                {
                    uint32 const apply = auraInfo->Effects[i].ApplyAuraName;
                    if (apply != SPELL_AURA_PERIODIC_TRIGGER_SPELL && apply != SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE)
                        continue;
                    uint32 const trigId = auraInfo->Effects[i].TriggerSpell;
                    SpellInfo const* trig = trigId ? sSpellMgr->GetSpellInfo(trigId) : nullptr;
                    if (!trig || trig->IsPositive())
                        continue;
                    if (isTriggerNpc)
                    {
                        bool harmfulArea = false;
                        bool persistArea = false;
                        for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                        {
                            uint32 const eff = trig->Effects[e].Effect;
                            if (eff == SPELL_EFFECT_PERSISTENT_AREA_AURA)
                            {
                                harmfulArea = true;
                                persistArea = true;
                            }
                            else if (eff == SPELL_EFFECT_SCHOOL_DAMAGE || eff == SPELL_EFFECT_APPLY_AREA_AURA_ENEMY)
                                harmfulArea = true;
                        }
                        if (harmfulArea)
                        {
                            float const r = std::clamp(ExtractSpellHazardRadius(trig), 5.0f, 18.0f);
                            if (r > detectedRadius)
                            {
                                detectedRadius = r;
                                detectedPersistent = persistArea || auraInfo->GetMaxDuration() < 0;
                                detectedSpell = trigId;
                            }
                        }
                    }
                    else if (!auraInfo->IsPassive())
                    {
                        // Temporary self-AoEs (e.g. Inferno) can be waited out.
                        bool selfAreaDmg = false;
                        for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                        {
                            if (trig->Effects[e].Effect == SPELL_EFFECT_SCHOOL_DAMAGE &&
                                (trig->Effects[e].TargetA.GetTarget() == TARGET_SRC_CASTER ||
                                    trig->Effects[e].TargetB.GetTarget() == TARGET_UNIT_SRC_AREA_ENEMY ||
                                    trig->Effects[e].TargetA.GetTarget() == TARGET_UNIT_SRC_AREA_ENEMY))
                                selfAreaDmg = true;
                        }
                        if (selfAreaDmg)
                        {
                            float const r = ExtractSpellHazardRadius(trig);
                            // Running just pulls the aura along and blocks every route back into melee.
                            // Ranged allies can still stand clear while someone else holds the creature.
                            // (Naxxramas, 2026-12-28: the cloud of a Sludge Belcher reaches 10 yd. Its tank ran from it, the Belcher
                            // after it, thirty yards back into the slime with twelve members, two of them at 4 and 15 % health.)
                            bool const holds = creature->GetVictim() == bot || (ce == 16029 && FightsInMelee(bot));
                            if (IsSustainedMeleePulse(holds ? std::min(r, NOMINAL_MELEE_RANGE) : r, aura->GetMaxDuration(),
                                    auraInfo->Effects[i].Amplitude) &&
                                !auraInfo->IsChanneled() &&
                                aura->GetCasterGUID() == creature->GetGUID() && !creature->IsTrigger() &&
                                bot->IsValidAttackTarget(creature) &&
                                (creature->GetVictim() == bot || FightsInMelee(bot) || IsTank(bot)))
                                continue;

                            if (r >= 5.0f && r <= 22.0f && r > detectedRadius)
                            {
                                detectedRadius = r;
                                detectedSpell = trigId;
                            }
                        }
                    }
                }
            }
            // Enforce true damage radii for persistent passive AQ40 hazard summons even when aura detection returned a
            // smaller radius or ran between periodic ticks: Viscidus Toxic Slime (15925, Toxin 25989 ~10 yd), Lord Kri
            // Poison Cloud (15933, 10 yd).
            if (ce == 15925)
            {
                detectedRadius = std::max(detectedRadius, 11.0f);
                detectedPersistent = true;
                if (!detectedSpell)
                    detectedSpell = 25989;
            }
            else if (ce == 15933)
            {
                detectedRadius = std::max(detectedRadius, 10.0f);
                detectedPersistent = true;
            }
            if (detectedRadius > 0.0f)
            {
                CombatHazard h{ creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                    detectedRadius, detectedPersistent };
                hazards.push_back(h);
                if (detectedPersistent && detectedSpell)
                {
                    HazardMemoryKey key{ mapId, instanceId, creature->GetGUID(), detectedSpell };
                    observedMemory.emplace_back(key, h);
                }
            }
        }
    }

    // Update and merge short-term hazard memory (bridges pulsing DynamicObject gaps like Viscidus 9 s / 10 s Toxin).
    {
        std::lock_guard<std::mutex> lock(sHazardMemoryLock);
        for (auto const& [key, h] : observedMemory)
            sHazardMemory[key] = { h, now + HazardMemoryTtlMs };
        if (sHazardMemory.size() > 512)
        {
            for (auto it = sHazardMemory.begin(); it != sHazardMemory.end(); )
                it = (now >= it->second.expiresAt) ? sHazardMemory.erase(it) : std::next(it);
        }
        for (auto it = sHazardMemory.begin(); it != sHazardMemory.end(); )
        {
            if (now >= it->second.expiresAt)
            {
                it = sHazardMemory.erase(it);
                continue;
            }
            if (it->first.mapId == mapId && it->first.instanceId == instanceId)
            {
                CombatHazard const& mh = it->second.hazard;
                if (bot->GetExactDist2d(mh.x, mh.y) <= range)
                {
                    // Drop remembered hazard immediately if its creature caster died or left combat.
                    if (it->first.casterGuid.IsCreature())
                    {
                        Creature const* c = map->GetCreature(it->first.casterGuid);
                        if (!c || !c->IsAlive() || !c->IsInCombat())
                        {
                            it = sHazardMemory.erase(it);
                            continue;
                        }
                    }
                    bool covered = false;
                    for (CombatHazard const& existing : hazards)
                        if (std::hypot(existing.x - mh.x, existing.y - mh.y) <= 1.5f && existing.radius >= mh.radius - 0.5f)
                        {
                            covered = true;
                            break;
                        }
                    if (!covered)
                        hazards.push_back(mh);
                }
            }
            ++it;
        }
    }

    return hazards;
}

bool BotDriver::CrossesCombatHazard(Player const* bot, float x, float y, std::vector<CombatHazard> const& hazards)
{
    float const px = bot->GetPositionX(), py = bot->GetPositionY();
    for (auto const& h : hazards)
    {
        if (std::fabs(bot->GetPositionZ() - h.z) > 6.0f)
            continue;
        float const distance = std::hypot(px - h.x, py - h.y);
        if (distance > h.radius + 0.75f)
        {
            if (SegmentHitsHazard2d(px, py, x, y, bot->GetPositionZ(), h, 0.75f))
                return true;
        }
        else if (distance > 1.0f && (x - px) * (px - h.x) + (y - py) * (py - h.y) < -0.5f)
            return true; // Already inside. Walk outward or tangentially.
    }
    return false;
}

bool BotDriver::IsPointInCombatHazard(float x, float y, float z, std::vector<CombatHazard> const& hazards, float margin)
{
    for (CombatHazard const& h : hazards)
        if (std::fabs(z - h.z) <= 6.0f && std::hypot(x - h.x, y - h.y) <= h.radius + margin)
            return true;
    return false;
}

bool BotDriver::FindWayThroughHazards(Player* bot, std::vector<CombatHazard> const& hazards, float& outX, float& outY, float& outZ)
{
    if (!bot || !bot->GetMap() || hazards.empty())
        return false;
    float const px = bot->GetPositionX(), py = bot->GetPositionY(), pz = bot->GetPositionZ();
    float best = 1.0e9f;
    for (float const yards : { 6.0f, 9.0f, 12.0f, 16.0f, 20.0f, 25.0f })
        for (uint8 step = 0; step < 16; ++step)
        {
            float const angle = float(step) * (float(M_PI) / 8.0f);
            float const x = px + std::cos(angle) * yards, y = py + std::sin(angle) * yards;
            float const z = bot->GetMapHeight(x, y, pz + 3.0f);
            if (z <= INVALID_HEIGHT || std::fabs(z - pz) > 4.0f || IsPointInCombatHazard(x, y, z, hazards, 1.5f))
                continue;
            float cost = yards * 0.3f;
            for (float at = 1.0f; at < yards; at += 1.0f)
                for (CombatHazard const& h : hazards)
                    if (std::fabs(pz - h.z) <= 6.0f &&
                        std::hypot(px + std::cos(angle) * at - h.x, py + std::sin(angle) * at - h.y) <= h.radius + 0.5f)
                        cost += 1.0f;
            if (cost >= best || !bot->GetMap()->isInLineOfSight(px, py, pz + 1.5f, x, y, z + 1.5f, bot->GetPhaseMask(),
                    LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing) || HasIdleHostileNearSpot(bot, x, y, z, false) || IsSlimeSpot(bot, x, y, z))
                continue;
            best = cost;
            outX = x;
            outY = y;
            outZ = z;
        }
    return best < 1.0e9f;
}

bool BotDriver::FindSafeSpotFromHazards(Player* bot, std::vector<CombatHazard> const& hazards,
    float& outX, float& outY, float& outZ, float margin, bool tankDrag, Unit const* dragTarget)
{
    if (!bot || !bot->GetMap() || hazards.empty())
        return false;
    Map const* map = bot->GetMap();
    float const px = bot->GetPositionX();
    float const py = bot->GetPositionY();
    float const pz = bot->GetPositionZ();
    Unit const* victim = dragTarget ? dragTarget : bot->GetVictim();
    bool const healing = !tankDrag && dragTarget && dragTarget->IsPlayer();
    bool const isMelee = !healing && FightsInMelee(bot);
    Player* const column = !tankDrag && bot->GetMapId() == 469 && bot->HasAura(22247) ? GetMaster(bot) : nullptr;
    bool const victimEngulfed = victim && IsPointInCombatHazard(victim->GetPositionX(), victim->GetPositionY(),
        victim->GetPositionZ(), hazards, 1.0f);

    // An exploding Anubisath leaves a ring: its Shadow Storm still hits whoever is more than 25 yd off, 1600 to 3100 each.
    // The raid left the explosion for 26 to 34 yd and had two dead (Temple of Ahn'Qiraj, 2026-12-26). Who is on its way
    // into that ring goes on.
    auto const beyond = [&hazards](float x, float y)
    {
        return std::any_of(hazards.begin(), hazards.end(), [x, y](CombatHazard const& h)
            { return h.outer > 0.0f && std::hypot(x - h.x, y - h.y) > h.outer; });
    };
    if (bot->isMoving() && !bot->movespline->Finalized() &&
        std::any_of(hazards.begin(), hazards.end(), [](CombatHazard const& h) { return h.outer > 0.0f; }))
        if (auto const to = bot->movespline->FinalDestination(); !beyond(to.x, to.y) && !IsPointInCombatHazard(to.x, to.y, to.z, hazards, 0.3f))
        {
            outX = to.x;
            outY = to.y;
            outZ = to.z;
            return true;
        }

    // Tank drag searches farther first so the boss walks completely out of persistent clouds.
    std::initializer_list<float> const radii = tankDrag
        ? std::initializer_list<float>{ 14.0f, 18.0f, 10.0f, 22.0f }
        : std::initializer_list<float>{ 5.0f, 8.0f, 11.0f, 15.0f, 19.0f };

    // (Not to the feet of a Slayer: a paladin whose mind a Mindslayer had consecrated the ground under the raid, ten melee
    // members stepped out of it to their target, and a Knock Away and a Whirlwind at once killed two, 2026-12-27.)
    std::vector<Creature*> const splashers = tankDrag ? std::vector<Creature*>() : SplashersNear(bot, 45.0f);
    float bestScore = -1e9f;
    bool found = false;
    for (float const yards : radii)
    {
        for (int step = 0; step < 16; ++step)
        {
            float const angle = float(step) * (float(M_PI) / 8.0f);
            float const x = px + std::cos(angle) * yards;
            float const y = py + std::sin(angle) * yards;
            float const z = bot->GetMapHeight(x, y, pz + 3.0f);
            if (z <= INVALID_HEIGHT || std::fabs(z - pz) > 4.0f)
                continue;
            if (IsPointInCombatHazard(x, y, z, hazards, margin) || CrossesCombatHazard(bot, x, y, hazards) || beyond(x, y))
                continue;
            if (!map->isInLineOfSight(px, py, pz + 1.5f, x, y, z + 1.5f, bot->GetPhaseMask(),
                    LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                continue;
            if (IsBesideSplasher(splashers, x, y) || HasIdleHostileNearSpot(bot, x, y, z, tankDrag))
                continue;
            if (tankDrag)
            {
                if (HasIdleHostileNearSpot(bot, (px + x) * 0.5f, (py + y) * 0.5f, (pz + z) * 0.5f, true))
                    continue;
                // Anchor boss-drag within 35 yd of the boss's home position so repeated drags never walk a boss
                // across the temple into uncleared trash packs (ZG Jin'do dragged 95 yd west into 22 Mistresses).
                if (Creature const* vc = victim ? victim->ToCreature() : nullptr)
                {
                    Position const& home = vc->GetHomePosition();
                    float const candHomeDist = home.GetExactDist2d(x, y);
                    float const curHomeDist = home.GetExactDist2d(vc);
                    if (candHomeDist > 35.0f && candHomeDist > curHomeDist - 2.0f)
                        continue;
                }
            }
            if (tankDrag && victim && !map->isInLineOfSight(victim->GetPositionX(), victim->GetPositionY(),
                    victim->GetPositionZ() + 1.5f, x, y, z + 1.5f, bot->GetPhaseMask(),
                    LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                continue;
            if (IsSlimeSpot(bot, x, y, z))
                continue;

            // Minimum clearance from all nearby hazards (rewards spots cleanly away from clusters).
            float minClearance = 100.0f;
            for (CombatHazard const& h : hazards)
                if (std::fabs(z - h.z) <= 6.0f)
                    minClearance = std::min(minClearance, std::hypot(x - h.x, y - h.y) - h.radius);

            float score = std::min(minClearance, 12.0f) * 3.0f - yards * 0.6f;
            if (column && column->IsAlive() && column->GetMap() == bot->GetMap() &&
                std::abs(column->GetPositionZ() - z) <= 5.0f)
                score -= SuppressionDodgeCost(column->GetExactDist2d(x, y));
            if (tankDrag && victim)
            {
                float const dv = victim->GetExactDist2d(x, y);
                if (dv > 26.0f)
                    score -= (dv - 26.0f) * 4.0f;
                else if (dv >= 12.0f && dv <= 22.0f)
                    score += 18.0f;
            }
            else if (victim)
            {
                float const dv = victim->GetExactDist2d(x, y);
                if (isMelee)
                {
                    if (!victimEngulfed && dv <= victim->GetCombatReach() + 2.5f)
                        score += 40.0f; // clean melee flank: keep attacking!
                    else if (victimEngulfed)
                        score -= std::fabs(dv - 12.0f) * 0.5f; // wait cleanly outside engulfed boss
                    else
                        score -= dv * 0.8f;
                }
                else
                {
                    // Stay in healing range even when the tank also moves.
                    if (healing && dv > 29.0f)
                        score -= (dv - 29.0f) * 4.0f;
                    // Ranged/healer: keep comfortable casting range (10..30 yd) with LOS.
                    if (dv >= 10.0f && dv <= 30.0f && map->isInLineOfSight(victim->GetPositionX(), victim->GetPositionY(),
                            victim->GetPositionZ() + 1.5f, x, y, z + 1.5f, bot->GetPhaseMask(),
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                        score += 20.0f;
                }
            }
            if (!found || score > bestScore)
            {
                // In the Temple a clear straight line can still produce a spline
                // through Vek'lor. Keep searching this ring after a route veto.
                if ((bot->GetMapId() == 531 || bot->GetMapId() == 469) && sGroundGuard.WouldCancel(bot, x, y, z))
                    continue;
                found = true;
                bestScore = score;
                outX = x;
                outY = y;
                outZ = z;
            }
        }
        // For non-tank emergency exits, take the closest ring that yields a genuinely clear spot.
        if (found && !tankDrag && bestScore > -10.0f)
            break;
    }
    return found;
}

bool BotDriver::FindSafeMeleeSpot(Player* bot, Unit const* target, std::vector<CombatHazard> const& hazards,
    float& outX, float& outY, float& outZ, float margin)
{
    if (!bot || !target || !bot->GetMap())
        return false;
    Map const* map = bot->GetMap();
    float const tx = target->GetPositionX();
    float const ty = target->GetPositionY();
    float const tz = target->GetPositionZ();
    float const reach = std::max(2.0f, target->GetCombatReach() + bot->GetCombatReach() * 0.5f);
    bool const isTank = IsTank(bot);
    float const behindAngle = target->GetOrientation() + float(M_PI);

    float bestScore = -1e9f;
    bool found = false;
    for (float const ring : { reach, reach + 1.0f })
    {
        for (int step = 0; step < 16; ++step)
        {
            float const angle = float(step) * (float(M_PI) / 8.0f);
            float const x = tx + std::cos(angle) * ring;
            float const y = ty + std::sin(angle) * ring;
            float const z = bot->GetMapHeight(x, y, tz + 3.0f);
            if (z <= INVALID_HEIGHT || std::fabs(z - tz) > 4.0f)
                continue;
            if (IsPointInCombatHazard(x, y, z, hazards, margin))
                continue;
            if (!map->isInLineOfSight(tx, ty, tz + 1.5f, x, y, z + 1.5f, bot->GetPhaseMask(),
                    LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                continue;
            if (!map->isInLineOfSight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ() + 1.5f,
                    x, y, z + 1.5f, bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                continue;
            float score = 50.0f - bot->GetExactDist2d(x, y) * 1.5f;
            if (!isTank)
            {
                float diff = std::fabs(Position::NormalizeOrientation(angle - behindAngle));
                if (diff > float(M_PI))
                    diff = 2.0f * float(M_PI) - diff;
                score -= diff * 4.0f; // prefer clean flank behind boss for melee DPS
            }
            if (!found || score > bestScore)
            {
                found = true;
                bestScore = score;
                outX = x;
                outY = y;
                outZ = z;
            }
        }
        if (found)
            break;
    }
    return found;
}

void BotDriver::SetTankHazardDrag(ObjectGuid botGuid, uint32 durationMs)
{
    std::lock_guard<std::mutex> lock(sHazardMemoryLock);
    sTankDragUntil[botGuid] = std::max<uint32>(getMSTime(), 1) + durationMs;
}

void BotDriver::HoldStuns(Player const* bot, uint32 durationMs)
{
    std::lock_guard<std::mutex> lock(sStunHoldLock);
    sStunHoldUntil[bot->GetGUID()] = std::max<uint32>(getMSTime(), 1) + durationMs;
}

bool BotDriver::StunsHeld(Player const* bot)
{
    std::lock_guard<std::mutex> lock(sStunHoldLock);
    auto const it = sStunHoldUntil.find(bot->GetGUID());
    return it != sStunHoldUntil.end() && int32(it->second - getMSTime()) > 0;
}

bool BotDriver::IsTankHazardDragging(ObjectGuid botGuid)
{
    std::lock_guard<std::mutex> lock(sHazardMemoryLock);
    auto it = sTankDragUntil.find(botGuid);
    if (it == sTankDragUntil.end())
        return false;
    if (getMSTime() >= it->second)
    {
        sTankDragUntil.erase(it);
        return false;
    }
    return true;
}

void BotDriver::ClearCombatHazardState(ObjectGuid botGuid)
{
    std::lock_guard<std::mutex> lock(sHazardMemoryLock);
    sTankDragUntil.erase(botGuid);
}

Unit const* BotDriver::ActiveMeleeThreat(Player const* tank, Unit const* preferredThreat)
{
    if (!tank || !tank->IsAlive() || !tank->IsInWorld())
        return nullptr;
    auto inThreatReach = [&](Unit const* u) -> bool
    {
        if (!u || !u->IsAlive() || !u->IsInWorld() || u->GetMap() != tank->GetMap() || !tank->IsHostileTo(u))
            return false;
        return tank->IsWithinMeleeRange(u) || tank->GetExactDist(u) <= u->GetMeleeRange(tank) + 7.5f;
    };
    if (inThreatReach(preferredThreat))
        return preferredThreat;
    Unit const* closest = nullptr;
    float bestDist = 1e9f;
    for (Unit const* att : tank->getAttackers())
    {
        if (!inThreatReach(att))
            continue;
        float const d = tank->GetExactDist(att);
        if (d < bestDist)
        {
            bestDist = d;
            closest = att;
        }
    }
    return closest;
}

namespace
{
    struct PackDirection
    {
        float x = 0, y = 0;
        unsigned nearby = 0, behind = 0, whelps = 0;

        explicit PackDirection(Player* tank, PackArc* arc = nullptr)
        {
            for (Unit* attacker : tank->getAttackers())
            {
                if (!attacker || !attacker->IsCreature() || !attacker->IsAlive() ||
                    attacker->GetVictim() != tank || !tank->IsWithinDistInMap(attacker, 8.0f))
                    continue;
                float const angle = tank->GetAngle(attacker);
                if (arc)
                    arc->Add(angle - tank->GetOrientation());
                x += std::cos(angle);
                y += std::sin(angle);
                ++nearby;
                if (attacker->GetEntry() >= 14022 && attacker->GetEntry() <= 14025)
                    ++whelps;
                if (std::cos(angle - tank->GetOrientation()) < 0.0f)
                    ++behind;
            }
        }

        float Facing() const { return Position::NormalizeOrientation(std::atan2(y, x)); }

        unsigned SuppressedWhelps(Player* tank) const
        {
            return whelps && tank->GetMapId() == 469 && tank->HasAura(22247) ? whelps : 0;
        }
    };
}

void BotDriver::FaceHeldPack(Player* tank)
{
    // Do not wait out the attack delay after a pull or a ground dodge.
    if (tank->IsFalling() || tank->IsBeingTeleported() ||
        tank->HasUnitState(UNIT_STATE_LOST_CONTROL | UNIT_STATE_CASTING | UNIT_STATE_ROOT) || tank->IsCharmed() ||
        tank->GetTransport() || tank->GetVehicle())
        return;
    if (tank->getAttackers().size() < 2)
        return;
    bool const moving = !tank->IsStopped() || tank->isMoving();
    if (moving && (tank->GetMapId() != 469 || !tank->HasAura(22247) ||
        !tank->HasUnitMovementFlag(MOVEMENTFLAG_FORWARD) ||
        tank->GetMotionMaster()->GetCurrentMovementGeneratorType() != POINT_MOTION_TYPE))
        return;
    PackDirection const pack(tank);
    if (pack.nearby < 2 || pack.behind * 2 <= pack.nearby)
        return;
    float face = pack.Facing();
    if (moving)
    {
        // Whelps can close from behind after a dodge has started. Keep
        // the chosen exit and finish at the normal backward speed.
        float x, y, z;
        if (pack.whelps >= 3 && TurnToPack(pack.nearby, pack.behind, std::hypot(pack.x, pack.y)) &&
            tank->GetMotionMaster()->GetDestination(x, y, z) &&
            StepBackFromPack(tank->GetExactDist2d(x, y), std::cos(tank->GetAngle(x, y) - face), true, pack.whelps) &&
            !sGroundGuard.WouldCancel(tank, x, y, z))
        {
            tank->GetMotionMaster()->MovePointBackwards(0, x, y, z, true, true, MOTION_SLOT_ACTIVE, face);
            sRunTrace.RaidNote(tank->GetGUID(), "move", "turn_on_whelps", pack.whelps, x, y, z);
        }
        return;
    }
    if (!TurnToPack(pack.nearby, pack.behind, std::hypot(pack.x, pack.y)))
    {
        PackArc arc;
        PackDirection(tank, &arc);
        float const turn = arc.Turn();
        if (turn == 0.0f)
            return;
        face = Position::NormalizeOrientation(tank->GetOrientation() + turn);
    }
    if (Unit* target = tank->GetVictim(); target && target->IsCreature() && target->ToCreature()->IsDungeonBoss() &&
        std::cos(face - tank->GetAngle(target)) < 0.2f)
        return;
    tank->SetFacingTo(face);
    sRunTrace.RaidNote(tank->GetGUID(), "turn", "face_pack", pack.behind);
}

void BotDriver::MoveClearOfHazard(Player* player, float x, float y, float z, bool insideHazard)
{
    auto* motion = player->GetMotionMaster();
    motion->Clear();
    if (player->IsInCombat() && player->GetMap()->IsDungeon() &&
        sRoleService.GetRole(player->GetGUID()) == DungeonRole::Tank)
    {
        PackDirection const pack(player);
        if (pack.nearby >= 2 && std::hypot(pack.x, pack.y) >= 0.5f * pack.nearby)
        {
            float const face = pack.Facing();
            if (StepBackFromPack(player->GetExactDist2d(x, y), std::cos(player->GetAngle(x, y) - face),
                insideHazard, pack.SuppressedWhelps(player)))
            {
                motion->MovePointBackwards(0, x, y, z, true, true, MOTION_SLOT_ACTIVE, face);
                sRunTrace.RaidNote(player->GetGUID(), "move", "back_from_pack", pack.nearby, x, y, z);
            }
            else
                motion->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN, 0.0f, face);
            return;
        }
    }
    motion->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN);
}

bool BotDriver::MoveTankFacing(Player* tank, Unit const* preferredThreat, float x, float y, float z, bool generatePath)
{
    if (!tank || !tank->IsAlive() || !tank->IsInWorld())
        return false;
    Unit const* threat = ActiveMeleeThreat(tank, preferredThreat);
    float const dx = x - tank->GetPositionX();
    float const dy = y - tank->GetPositionY();
    float const moveDist = std::hypot(dx, dy);
    if (moveDist < 0.5f)
    {
        if (threat)
            tank->SetFacingToObject(const_cast<Unit*>(threat));
        return threat != nullptr;
    }
    if (!threat)
    {
        tank->GetMotionMaster()->Clear();
        tank->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN, 0.0f, 0.0f, generatePath);
        return false;
    }
    float const moveAngle = std::atan2(dy, dx);
    float const bossAngle = tank->GetAngle(threat);
    float diff = std::fabs(Position::NormalizeOrientation(bossAngle - moveAngle));
    if (diff > float(M_PI))
        diff = 2.0f * float(M_PI) - diff;
    // Boss already sits inside our front 180-deg arc (<= 75 deg off travel vector): full-speed forward run is safe.
    if (diff <= float(M_PI) * 0.42f)
    {
        tank->GetMotionMaster()->Clear();
        tank->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_RUN, 0.0f, bossAngle, generatePath);
        return false;
    }
    // Moving away from the boss (>= 112 deg off boss vector): authentic WoW backpedal via MovePointBackwards
    // (OrientationInversed + MOVE_RUN_BACK + PathGenerator + GroundGuard) keeps full Dodge/Parry/Block and 0% Daze.
    if (diff >= float(M_PI) * 0.62f)
    {
        tank->GetMotionMaster()->Clear();
        tank->GetMotionMaster()->MovePointBackwards(0, x, y, z, generatePath, true, MOTION_SLOT_ACTIVE, bossAngle);
        return true;
    }
    // Lateral strafe (75..112 deg): lock orientation toward the boss via MoveSplineFlag::OrientationFixed while
    // running sideways at full speed (StopMoving first so Launch() snapshots unit->GetOrientation() == bossAngle).
    if (sGroundGuard.WouldCancel(tank, x, y, z))
    {
        tank->SetFacingToObject(const_cast<Unit*>(threat));
        return true;
    }
    PathGenerator path(tank);
    bool const hasPath = generatePath && path.CalculatePath(x, y, z, true) &&
        !(path.GetPathType() & PATHFIND_NOPATH) && path.GetPath().size() > 2;
    tank->GetMotionMaster()->Clear();
    if (!tank->IsStopped())
        tank->StopMoving();
    tank->SetOrientation(bossAngle);
    Movement::MoveSplineInit init(tank);
    init.SetOrientationFixed(true);
    init.SetWalk(false);
    init.SetFacing(threat);
    if (hasPath)
        init.MovebyPath(path.GetPath());
    else
        init.MoveTo(x, y, z, true);
    init.Launch();
    return true;
}

bool BotDriver::GiveUpQuestGiverAt(Player* bot, float x, float y, float z)
{
    constexpr float Reach = 15.0f;
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || !ai->rpgInfo.questGiver)
        return false;
    WorldObject* giver = ObjectAccessor::GetWorldObject(*bot, ai->rpgInfo.questGiver);
    if (!giver || giver->GetExactDist(x, y, z) > Reach)
        return false;
    ai->rpgInfo.ignoredQuestGivers.insert(ai->rpgInfo.questGiver);
    ai->rpgInfo.questGiver.Clear();
    return true;
}

namespace
{
    // The pet a warlock levels with. mod-playerbots gives a demonology warlock the strategy "felguard" and an
    // affliction one "felhunter"; below the level of those demons its fallback is the succubus from level 20, which
    // holds nothing: every creature was on the warlock from its first cast. Until it has its Felguard the warlock
    // keeps a Voidwalker (the strategies of the pets replace one another).
    // The totem strategies of mod-playerbots' shaman, all but "searing".
    char const* const FullTotems[] = { "strength of earth", "stoneskin", "tremor", "earthbind", "magma", "flametongue", "wrath",
        "frost resistance", "healing stream", "mana spring", "cleansing", "fire resistance", "wrath of air", "windfury",
        "nature resistance", "grounding" };

    // In the open world a shaman sets a Searing Totem and nothing else (BotDriver::KeepTotems).
    bool ApplySoloTotems(PlayerbotAI* ai, Player* bot)
    {
        if (bot->getClass() != CLASS_SHAMAN)
            return false;
        Map const* map = bot->FindMap();
        if (!map || map->IsDungeon() || map->IsBattlegroundOrArena())
            return false;
        bool changed = false;
        for (char const* name : FullTotems)
            if (ai->HasStrategy(name, BOT_STATE_COMBAT))
            {
                ai->ChangeStrategy(std::string("-") + name, BOT_STATE_COMBAT);
                changed = true;
            }
        if (!ai->HasStrategy("searing", BOT_STATE_COMBAT))
        {
            ai->ChangeStrategy("+searing", BOT_STATE_COMBAT);
            changed = true;
        }
        return changed;
    }

    void ApplySoloPet(PlayerbotAI* ai, Player* bot)
    {
        constexpr uint32 SummonVoidwalker = 697;
        constexpr uint32 SummonFelguard = 30146;
        constexpr uint32 SummonFelhunter = 691;
        if (bot->getClass() != CLASS_WARLOCK)
            return;
        Map const* map = bot->FindMap();
        if (map && (map->IsDungeon() || map->IsBattlegroundOrArena()))
        {
            // Never force Voidwalker inside dungeons/raids (it has low DPS and fights the tank on threat); swap back
            // to the spec's group pet if Voidwalker was carried over from open-world solo levelling.
            if (ai->HasStrategy("voidwalker", BOT_STATE_NON_COMBAT))
            {
                uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
                char const* groupPet = "imp";
                if (tab == 1 && bot->HasSpell(SummonFelguard))
                    groupPet = "felguard";
                else if (tab == 0 && bot->HasSpell(SummonFelhunter))
                    groupPet = "felhunter";
                ai->ChangeStrategy("-voidwalker", BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy(std::string("+") + groupPet, BOT_STATE_NON_COMBAT);
            }
            return;
        }
        if (!bot->HasSpell(SummonVoidwalker) || bot->HasSpell(SummonFelguard))
            return;
        if (!ai->HasStrategy("voidwalker", BOT_STATE_NON_COMBAT))
            ai->ChangeStrategy("+voidwalker", BOT_STATE_NON_COMBAT);
    }
}

void BotDriver::ResetStrategies(Player* bot)
{
    if (PlayerbotAI* ai = GetAI(bot))
    {
        ai->ResetStrategies();
        ApplySoloPet(ai, bot);
        ApplySoloTotems(ai, bot);
        // playerbots loads what it stored for the bot at every login (SyncStrategies): store the new ones now, a
        // server that stops without logging the bots out would bring the old ones back.
        PlayerbotRepository::instance().Save(ai);
    }
}

uint8 BotDriver::KeepTotems(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || bot->getClass() != CLASS_SHAMAN)
        return 0;
    Map const* map = bot->FindMap();
    if (!map)
        return 0;
    if (!map->IsDungeon() && !map->IsBattlegroundOrArena())
    {
        if (!ApplySoloTotems(ai, bot))
            return 0;
        PlayerbotRepository::instance().Save(ai);
        return 1;
    }
    // In a dungeon: what its talents give, when the open world's one totem is still set.
    if (!ai->HasStrategy("searing", BOT_STATE_COMBAT))
        return 0;
    for (char const* name : FullTotems)
        if (ai->HasStrategy(name, BOT_STATE_COMBAT))
            return 0;
    ai->ResetStrategies();
    ApplySoloPet(ai, bot);
    PlayerbotRepository::instance().Save(ai);
    return 2;
}

bool BotDriver::SetTotems(Player* bot, char const* water, char const* air, char const* earth)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || bot->getClass() != CLASS_SHAMAN)
        return false;
    struct TotemSlotDef { char const* strategy; char const* spell; uint32 fallbackId; };
    static TotemSlotDef const Water[] = {
        { "healing stream",  "healing stream totem",  5394 },
        { "mana spring",     "mana spring totem",     5675 },
        { "cleansing",       "cleansing totem",       8170 },
        { "fire resistance", "fire resistance totem", 8184 },
    };
    static TotemSlotDef const Air[] = {
        { "wrath of air",      "wrath of air totem",      3738 },
        { "windfury",          "windfury totem",          8512 },
        { "nature resistance", "nature resistance totem", 10595 },
        { "grounding",         "grounding totem",         8177 },
    };
    static TotemSlotDef const Earth[] = {
        { "strength of earth", "strength of earth totem", 8075 },
        { "stoneskin",         "stoneskin totem",         8071 },
        { "tremor",            "tremor totem",            8143 },
        { "earthbind",         "earthbind totem",         2484 },
    };
    constexpr uint8 TotemBarEarth = 133;
    constexpr uint8 TotemBarWater = 134;
    constexpr uint8 TotemBarAir = 135;
    bool changed = false;
    auto slot = [&](TotemSlotDef const (&defs)[4], uint8 barButton, char const* wanted)
    {
        if (!wanted || !*wanted)
            return;
        TotemSlotDef const* matched = nullptr;
        for (TotemSlotDef const& def : defs)
        {
            if (std::strcmp(def.strategy, wanted) == 0)
                matched = &def;
            else if (ai->HasStrategy(def.strategy, BOT_STATE_COMBAT))
            {
                ai->ChangeStrategy(std::string("-") + def.strategy, BOT_STATE_COMBAT);
                changed = true;
            }
        }
        if (!ai->HasStrategy(wanted, BOT_STATE_COMBAT))
        {
            ai->ChangeStrategy(std::string("+") + wanted, BOT_STATE_COMBAT);
            changed = true;
        }
        // Keep the Call of the Elements totem bar button in sync immediately so Call of the Elements
        // never overwrites a tactical totem (Tremor, Cleansing, Nature Resistance) with a stale slot spell.
        if (matched)
        {
            uint32 barSpell = SpellIdByName(bot, matched->spell);
            if (!barSpell && matched->fallbackId && bot->HasSpell(matched->fallbackId))
                barSpell = matched->fallbackId;
            if (barSpell)
            {
                ActionButton const* btn = bot->GetActionButton(barButton);
                if (!btn || btn->GetType() != ACTION_BUTTON_SPELL || btn->GetAction() != barSpell)
                    bot->addActionButton(barButton, barSpell, ACTION_BUTTON_SPELL);
            }
        }
    };
    slot(Water, TotemBarWater, water);
    slot(Air, TotemBarAir, air);
    slot(Earth, TotemBarEarth, earth);
    if (ai->HasStrategy("searing", BOT_STATE_COMBAT))
    {
        ai->ChangeStrategy("-searing", BOT_STATE_COMBAT);
        changed = true;
    }
    if (changed)
        PlayerbotRepository::instance().Save(ai);
    return changed;
}

void BotDriver::SetFocusHeal(Player* bot, std::list<ObjectGuid> const& targets)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    ai->GetAiObjectContext()->GetValue<std::list<ObjectGuid>>("focus heal targets")->Set(targets);
    bool const has = ai->HasStrategy("focus heal targets", BOT_STATE_COMBAT);
    if (targets.empty() && has)
        ai->ChangeStrategy("-focus heal targets", BOT_STATE_COMBAT);
    else if (!targets.empty() && !has)
        ai->ChangeStrategy("+focus heal targets", BOT_STATE_COMBAT);
}

std::string BotDriver::SyncStrategies(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return "";

    auto combat = [&]()
    {
        std::vector<std::string> names = ai->GetStrategies(BOT_STATE_COMBAT);
        // A fight profile's strategy stands for rotation strategies it took out (FightProfiles.h): they are what the
        // talents' rotation is compared with, and the profile goes in again after the reset.
        if (auto ours = std::find(names.begin(), names.end(), "ga rotation"); ours != names.end())
        {
            names.erase(ours);
            for (std::string const& name : FightProfiles::StandStrategies(bot, 0))
                if (std::find(names.begin(), names.end(), name) == names.end())
                    names.push_back(name);
        }
        std::sort(names.begin(), names.end());
        return names;
    };
    std::vector<std::string> const before = combat();
    // "avoid aoe" is the module's own (KeepAvoidAoe), not a part of the talents' rotation: the reset takes it out and
    // the planner put it back a few seconds later, and every login logged "combat strategies avoid aoe -> nothing"
    // (634 such lines on the integration server, for every class; read as "no combat strategy left" for the death
    // knights on 2026-11-14). It stays through the reset.
    bool const avoidCombat = ai->HasStrategy("avoid aoe", BOT_STATE_COMBAT);
    bool const avoidCalm = ai->HasStrategy("avoid aoe", BOT_STATE_NON_COMBAT);
    ai->ResetStrategies();
    if (avoidCombat && !ai->HasStrategy("avoid aoe", BOT_STATE_COMBAT))
        ai->ChangeStrategy("+avoid aoe", BOT_STATE_COMBAT);
    if (avoidCalm && !ai->HasStrategy("avoid aoe", BOT_STATE_NON_COMBAT))
        ai->ChangeStrategy("+avoid aoe", BOT_STATE_NON_COMBAT);
    ApplySoloPet(ai, bot);
    ApplySoloTotems(ai, bot);
    std::vector<std::string> const after = combat();
    if (before == after)
        return "";

    PlayerbotRepository::instance().Save(ai);
    auto only = [](std::vector<std::string> const& in, std::vector<std::string> const& notIn)
    {
        std::string text;
        for (std::string const& name : in)
            if (!std::binary_search(notIn.begin(), notIn.end(), name))
                text += (text.empty() ? "" : ", ") + name;
        return text.empty() ? std::string("nothing") : text;
    };
    return only(before, after) + " -> " + only(after, before);
}

void BotDriver::HoldOffStuckTeleport(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return;
    // MoveFarTo teleports once GetMSTimeDiffToNow(stuckTs) reaches its stuckTime (90 s); a minute is well inside it,
    // and the planner ticks every second.
    constexpr uint32 HoldOffMs = MINUTE * IN_MILLISECONDS;
    NewRpgInfo& info = ai->rpgInfo;
    if (info.stuckTs && GetMSTimeDiffToNow(info.stuckTs) >= HoldOffMs)
        info.stuckTs = getMSTime();
}

uint32 BotDriver::GetDeathCount(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    Value<uint32>* count = ai ? ai->GetAiObjectContext()->GetValue<uint32>("death count") : nullptr;
    return count ? count->Get() : 0;
}

bool BotDriver::WantsItem(Player* bot, Item* item)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || !item)
        return false;
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto)
        return false;

    // Keep the main-hand / off-hand weapon temporarily set aside while this bot fishes.
    if (sOrderService.IsFishingWeapon(bot->GetGUID(), item->GetGUID()))
        return true;

    // Ammunition: what the ranged weapon it holds shoots and it can use stays with it (playerbots' own answer is
    // "no use" at exactly the stock it buys, which a sweep of the bags read as "not wanted"). How much it may carry
    // is Ammo::Trim's matter, which sells what is over its stock, the worst kind first (Ammunition.h).
    if (proto->Class == ITEM_CLASS_PROJECTILE)
        return Ammo::Fits(bot, proto);

    // playerbots' qualifier: "entry" or "entry,randomPropertyId" (ItemUsageValue::GetItemIdFromQualifier).
    std::string qualifier = std::to_string(proto->ItemId);
    if (int32 const randomProperty = item->GetItemRandomPropertyId())
        qualifier += "," + std::to_string(randomProperty);
    Value<ItemUsage>* usage = ai->GetAiObjectContext()->GetValue<ItemUsage>("item usage", qualifier);
    if (!usage)
        return false;
    switch (usage->Get())
    {
        case ITEM_USAGE_EQUIP:
        case ITEM_USAGE_REPLACE:
            // A second one of a kind it may wear once is no upgrade: it goes the loot filter's way (WearsUniqueAlready).
            // Nor is a piece for the off hand under its two-hand weapon (OffHandUnderTwoHand).
            // Nor a caster's weapon worth less than the hands it would take (CasterHandsNoBetter).
            return item->IsEquipped() || (!WearsUniqueAlready(bot, proto) && !OffHandUnderTwoHand(bot, proto) &&
                !CasterHandsNoBetter(bot, proto, item->GetItemRandomPropertyId()));
        case ITEM_USAGE_QUEST:
        {
            // Not for a quest the planner leaves alone: nothing works on it (a hunter kept the Arcane Crystals it
            // gathered for the attunement to Naxxramas, round 179). Any other quest in the log that asks for it keeps it.
            bool leftAloneOnly = false;
            for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            {
                uint32 const questId = bot->GetQuestSlotQuestId(slot);
                Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
                if (!quest)
                    continue;
                bool asks = false;
                for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                    if (quest->RequiredItemId[i] == proto->ItemId)
                        asks = true;
                if (!asks)
                    continue;
                if (!sQuestSupport.IsLeftAlone(bot, questId))
                    return true;
                leftAloneOnly = true;
            }
            return !leftAloneOnly;
        }
        case ITEM_USAGE_USE:
        case ITEM_USAGE_AMMO:
            return true;
        case ITEM_USAGE_KEEP:
            // Food and drink to three stacks, class reagents; not trade goods kept for a profession: those reach the
            // bot's crafting from the guild storage as well (CP-7).
            return proto->Class == ITEM_CLASS_CONSUMABLE || proto->Class == ITEM_CLASS_REAGENT;
        default:
            // A necklace, ring or trinket for a bare place (Gear::FillEmptySlots puts it on).
            return FillsEmptyPlace(bot, proto);
    }
}

bool BotDriver::IsJewellery(ItemTemplate const* proto)
{
    if (!proto || proto->Class != ITEM_CLASS_ARMOR)
        return false;
    switch (proto->InventoryType)
    {
        case INVTYPE_NECK:
        case INVTYPE_FINGER:
        case INVTYPE_TRINKET:
        case INVTYPE_HOLDABLE:
        case INVTYPE_RELIC:
            return true;
        default:
            return false;
    }
}

bool BotDriver::FillsEmptyPlace(Player* bot, ItemTemplate const* proto)
{
    // mod-playerbots answers "bad equip" for every such piece and a bare place (RandomItemMgr::CanEquipArmor: the
    // armour kind of the class, cloaks excepted; a necklace's kind is "miscellaneous"). On the integration server
    // none of 30 guild bots wore a necklace or a trinket and three wore a ring, with 28 Malachite Pendants, six
    // rings and nine off-hand pieces in their guild's storage.
    if (!bot || !IsJewellery(proto) || proto->RequiredLevel > bot->GetLevel() || bot->CanUseItem(proto) != EQUIP_ERR_OK)
        return false;
    // While holding a two-handed fishing pole, do not treat the temporarily empty off hand as bare for holdables.
    if (Fishing::HasPoleEquipped(bot) && Fishing::IsHandGear(proto))
        return false;
    // Something to hold in the off hand is for those who cast with it; another class's free hand waits for a shield
    // or a second weapon.
    if (proto->InventoryType == INVTYPE_HOLDABLE)
        switch (bot->getClass())
        {
            case CLASS_MAGE:
            case CLASS_PRIEST:
            case CLASS_WARLOCK:
            case CLASS_DRUID:
                break;
            default:
                return false;
        }
    // Not a second one of a kind it may wear once.
    if (WearsUniqueAlready(bot, proto))
        return false;
    if (int priority = GearPlan::Priority(bot, proto))
        return priority > 0;
    // A bare place for it (not the off hand under a two-handed weapon).
    return bot->FindEquipSlot(proto, NULL_SLOT, false) != NULL_SLOT;
}

bool BotDriver::OffHandUnderTwoHand(Player const* bot, ItemTemplate const* proto)
{
    if (!bot || !proto)
        return false;
    if (proto->InventoryType != INVTYPE_HOLDABLE && proto->InventoryType != INVTYPE_SHIELD && proto->InventoryType != INVTYPE_WEAPONOFFHAND)
        return false;
    if (Fishing::HasPoleEquipped(bot))
        return false;
    return bot->IsTwoHandUsed();
}

namespace
{
    bool IsCasterForHands(Player* bot)
    {
        switch (bot->getClass())
        {
            case CLASS_MAGE:
            case CLASS_PRIEST:
            case CLASS_WARLOCK:
                return true;
            case CLASS_DRUID:
                return AiFactory::GetPlayerSpecTab(bot) != DRUID_TAB_FERAL;
            case CLASS_SHAMAN:
                return !bot->CanDualWield();
            default:
                return false;
        }
    }

    bool IsDoubleHand(ItemTemplate const* proto)
    {
        return proto->Class == ITEM_CLASS_WEAPON && !(ITEM_SUBCLASS_MASK_SINGLE_HAND & (1 << proto->SubClass)) &&
            !(ITEM_SUBCLASS_MASK_WEAPON_RANGED & (1 << proto->SubClass));
    }

    // What a piece's stats are worth to the caster, without mod-playerbots' factor for its weapon type
    // (StatsWeightCalculator::CalculateItemTypePenalty: a two-hand weapon half, a caster's one-hand weapon 65 %).
    float CasterHandsValue(StatsWeightCalculator& calculator, ItemTemplate const* proto, int32 randomProperty)
    {
        float const score = calculator.CalculateItem(proto->ItemId, randomProperty);
        if (proto->Class != ITEM_CLASS_WEAPON)
            return score;
        return IsDoubleHand(proto) ? score / 0.5f : score / 0.65f;
    }
}

bool BotDriver::CasterHandsNoBetter(Player* bot, ItemTemplate const* proto, int32 randomProperty)
{
    if (!bot || !proto || proto->Class != ITEM_CLASS_WEAPON || !IsCasterForHands(bot))
        return false;
    bool const twoHand = proto->InventoryType == INVTYPE_2HWEAPON;
    bool const mainHand = proto->InventoryType == INVTYPE_WEAPON || proto->InventoryType == INVTYPE_WEAPONMAINHAND;
    if (!twoHand && !mainHand)
        return false;
    Item const* mh = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    Item const* oh = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    bool const wearsTwoHand = mh && mh->GetTemplate()->InventoryType == INVTYPE_2HWEAPON;
    // A one-hander beside a one-hander: mod-playerbots compares like with like.
    if (mainHand && !wearsTwoHand)
        return false;
    StatsWeightCalculator calculator(bot);
    float const candidate = CasterHandsValue(calculator, proto, randomProperty);
    float worn = 0.0f;
    if (mh)
        worn += CasterHandsValue(calculator, mh->GetTemplate(), mh->GetItemRandomPropertyId());
    if (twoHand && oh && !wearsTwoHand)
        worn += CasterHandsValue(calculator, oh->GetTemplate(), oh->GetItemRandomPropertyId());
    return candidate <= worn;
}

bool BotDriver::WearsUniqueAlready(Player const* bot, ItemTemplate const* proto, uint8 exceptSlot)
{
    if (!bot || !proto)
        return false;
    // The core's own rule for putting it on: the unique-equipped flag and the limit category (gems included).
    if (bot->CanEquipUniqueItem(proto, exceptSlot) != EQUIP_ERR_OK)
        return true;
    if (!proto->MaxCount)
        return false;
    uint32 worn = 0;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            slot != exceptSlot && item && item->GetEntry() == proto->ItemId)
            worn += item->GetCount();
    return worn >= uint32(proto->MaxCount);
}

bool BotDriver::IsUpgrade(Player* bot, uint32 itemEntry, int32 randomProperty)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai || !itemEntry)
        return false;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!proto || Fishing::IsPole(proto))
        return false;
    // While fishing, the bot's real combat weapon sits in its bags and a fishing pole occupies main hand: never rate
    // hand weapons, shields or off-hands as upgrades against the fishing pole (otherwise guild storage, crafters and
    // vendors send downgrade weapons that only beat the pole).
    if (Fishing::HasPoleEquipped(bot) && Fishing::IsHandGear(proto))
        return false;
    // Not a second ring, trinket or weapon of a kind it may wear only once (mod-playerbots says "replace" for the
    // other finger: WearsUniqueAlready).
    if (WearsUniqueAlready(bot, proto))
        return false;
    if (int priority = GearPlan::Priority(bot, proto))
        return priority > 0;
    // Nor a piece for the off hand under its two-hand weapon: the staff would have to go (OffHandUnderTwoHand).
    if (OffHandUnderTwoHand(bot, proto))
        return false;
    // Nor a caster's weapon worth less than the hands it would take (CasterHandsNoBetter).
    if (CasterHandsNoBetter(bot, proto, randomProperty))
        return false;
    std::string qualifier = std::to_string(itemEntry);
    if (randomProperty)
        qualifier += "," + std::to_string(randomProperty);
    Value<ItemUsage>* usage = ai->GetAiObjectContext()->GetValue<ItemUsage>("item usage", qualifier);
    if (!usage)
        return false;
    ItemUsage const result = usage->Get();
    if (result == ITEM_USAGE_EQUIP || result == ITEM_USAGE_REPLACE)
        return true;
    // Jewellery for a bare place, whatever its stats are worth to the class (the owner: a bot takes the best it can
    // use; a bare place takes anything usable).
    return FillsEmptyPlace(bot, sObjectMgr->GetItemTemplate(itemEntry));
}

float BotDriver::ItemScore(Player* bot, uint32 itemEntry, int32 randomProperty)
{
    if (!GetAI(bot) || !itemEntry)
        return 0.0f;
    StatsWeightCalculator calculator(bot);
    calculator.SetItemSetBonus(false);
    calculator.SetOverflowPenalty(false);
    return calculator.CalculateItem(itemEntry, randomProperty);
}

void BotDriver::ItemScores(Player* bot, std::vector<std::pair<uint32, int32>> const& items, std::vector<float>& scores)
{
    scores.assign(items.size(), 0.0f);
    if (!GetAI(bot) || items.empty())
        return;
    StatsWeightCalculator calculator(bot);
    calculator.SetItemSetBonus(false);
    calculator.SetOverflowPenalty(false);
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].first && sObjectMgr->GetItemTemplate(items[i].first))
            scores[i] = calculator.CalculateItem(items[i].first, items[i].second);
}

void BotDriver::PieceScores(Player* bot, std::vector<ItemTemplate const*> const& pieces, std::vector<PieceScore>& scores)
{
    scores.assign(pieces.size(), PieceScore());
    if (!GetAI(bot) || pieces.empty())
        return;
    StatsWeightCalculator calculator(bot);
    calculator.SetItemSetBonus(false);
    calculator.SetOverflowPenalty(false);
    std::array<float, EQUIPMENT_SLOT_END> worn;
    worn.fill(-1.0f);
    auto at = [&](uint8 slot)
    {
        if (slot >= EQUIPMENT_SLOT_END)
            return 0.0f;
        if (worn[slot] < 0.0f)
        {
            Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            worn[slot] = item ? std::max(calculator.CalculateItem(item->GetEntry(), item->GetItemRandomPropertyId()), 0.0f) : 0.0f;
        }
        return worn[slot];
    };
    auto weaker = [&](uint8 first, uint8 second) { return std::min(at(first), at(second)); };
    for (std::size_t i = 0; i < pieces.size(); ++i)
    {
        ItemTemplate const* proto = pieces[i];
        if (!proto)
            continue;
        scores[i].piece = calculator.CalculateItem(proto->ItemId, 0);
        switch (proto->InventoryType)
        {
            case INVTYPE_FINGER:
                scores[i].worn = weaker(EQUIPMENT_SLOT_FINGER1, EQUIPMENT_SLOT_FINGER2);
                break;
            case INVTYPE_TRINKET:
                scores[i].worn = weaker(EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2);
                break;
            case INVTYPE_2HWEAPON:
                scores[i].worn = bot->CanTitanGrip() ? weaker(EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND) :
                    at(EQUIPMENT_SLOT_MAINHAND) + at(EQUIPMENT_SLOT_OFFHAND);
                break;
            case INVTYPE_WEAPON:
            {
                // (Not in place of a shield or an off-hand piece: that is no second weapon.)
                Item const* off = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
                bool const second = bot->CanDualWield() && !bot->IsTwoHandUsed() && (!off || off->GetTemplate()->Class == ITEM_CLASS_WEAPON);
                scores[i].worn = second ? weaker(EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND) : at(EQUIPMENT_SLOT_MAINHAND);
                break;
            }
            default:
                scores[i].worn = at(bot->FindEquipSlot(proto, NULL_SLOT, true));
                break;
        }
    }
}

uint8 BotDriver::SpecTab(Player* bot)
{
    return bot ? AiFactory::GetPlayerSpecTab(bot) : 0;
}

namespace
{
    // The tree and variant of a dungeon role's profile (role 1 tank, 2 healer): RoleScore, EnchantScore, BuffScore.
    bool RoleProfileOf(uint8 cls, uint8 role, uint8& tab, uint8& variant)
    {
        variant = 0;
        if (role == 1)
            switch (cls)
            {
                case CLASS_WARRIOR: tab = 2; return true;
                case CLASS_PALADIN: tab = 1; return true;
                case CLASS_DEATH_KNIGHT: tab = 0; variant = 1; return true;
                case CLASS_DRUID: tab = 1; variant = 1; return true;
                default: return false;
            }
        if (role == 2)
            switch (cls)
            {
                case CLASS_PALADIN: tab = 0; return true;
                case CLASS_PRIEST: tab = 1; return true;
                case CLASS_SHAMAN: tab = 2; return true;
                case CLASS_DRUID: tab = 2; return true;
                default: return false;
            }
        return false;
    }
}

void BotDriver::LoadStatWeights()
{
    sStatWeights.Load();
}

void BotDriver::ConfigureNewRpg()
{
#ifdef PLAYERBOTS_DIRECT_GOCAMP_HOOK
    NewRpgBaseAction::SetDirectGoCamp(true);
    LOG_INFO("module", "mod-guild-adventure: NewRpg GoCamp direct walk enabled (patch 0003: no quest-giver detours or random fallback nudges)");
#else
    LOG_WARN("module", "mod-guild-adventure: mod-playerbots has no direct GoCamp hook (patch 0003: "
        "tools/apply-playerbots-patches.ps1): GoCamp walks may detour to nearby quest givers");
#endif
}

void BotDriver::SetRoleMode(ObjectGuid bot, uint8 role)
{
    sStatWeights.SetRoleMode(bot, role);
}

namespace
{
    // playerbots' stat weights of the tank and healer trees (StatsWeightCalculator::GenerateBasicWeights). role 1 tank,
    // 2 healer; weights holds STATS_TYPE_MAX zeros.
    void FillPlayerbotsRoleWeights(uint8 cls, uint8 role, float* weights)
    {
        weights[STATS_TYPE_STAMINA] = 0.1f;
        weights[STATS_TYPE_ARMOR] = 0.001f;
        weights[STATS_TYPE_BONUS] = 1.0f;
        weights[STATS_TYPE_MELEE_DPS] = 0.01f;
        weights[STATS_TYPE_RANGED_DPS] = 0.01f;
        if (role == 2)
        {
            bool const plateOrMail = cls == CLASS_PALADIN || cls == CLASS_SHAMAN;
            weights[STATS_TYPE_INTELLECT] += plateOrMail ? 0.9f : 0.8f;
            weights[STATS_TYPE_SPIRIT] += plateOrMail ? 0.15f : 0.6f;
            weights[STATS_TYPE_HEAL_POWER] += 1.0f;
            weights[STATS_TYPE_MANA_REGENERATION] += 0.9f;
            weights[STATS_TYPE_CRIT] += 0.6f;
            weights[STATS_TYPE_HASTE] += 0.8f;
            // (A healer in a dungeon is hit now and then: stamina counts a little more than for a healer that levels.)
            weights[STATS_TYPE_STAMINA] += 0.2f;
            if (!plateOrMail)
                weights[STATS_TYPE_ATTACK_POWER] -= 1.0f;
        }
        else if (cls == CLASS_DRUID)
        {
            weights[STATS_TYPE_AGILITY] += 2.2f;
            weights[STATS_TYPE_STRENGTH] += 2.4f;
            weights[STATS_TYPE_STAMINA] += 4.0f;
            weights[STATS_TYPE_ATTACK_POWER] += 1.0f;
            weights[STATS_TYPE_DEFENSE] += 0.3f;
            weights[STATS_TYPE_DODGE] += 0.7f;
            weights[STATS_TYPE_ARMOR] += 0.15f;
            weights[STATS_TYPE_HIT] += 3.0f;
            weights[STATS_TYPE_CRIT] += 1.3f;
            weights[STATS_TYPE_HASTE] += 2.3f;
            weights[STATS_TYPE_EXPERTISE] += 3.7f;
        }
        else
        {
            weights[STATS_TYPE_AGILITY] += 0.2f;
            weights[STATS_TYPE_STRENGTH] += 1.3f;
            weights[STATS_TYPE_STAMINA] += 3.0f;
            weights[STATS_TYPE_ATTACK_POWER] += 0.2f;
            weights[STATS_TYPE_DEFENSE] += 2.5f;
            weights[STATS_TYPE_PARRY] += 2.0f;
            weights[STATS_TYPE_DODGE] += 2.0f;
            weights[STATS_TYPE_ARMOR] += 0.15f;
            weights[STATS_TYPE_HIT] += 2.0f;
            weights[STATS_TYPE_EXPERTISE] += 3.0f;
            weights[STATS_TYPE_MELEE_DPS] += 2.0f;
            if (cls == CLASS_DEATH_KNIGHT)
            {
                weights[STATS_TYPE_BLOCK_RATING] -= 2.0f;
                weights[STATS_TYPE_BLOCK_VALUE] -= 2.0f;
                weights[STATS_TYPE_SPELL_POWER] -= 1.0f;
            }
            else
            {
                weights[STATS_TYPE_BLOCK_RATING] += 1.0f;
                weights[STATS_TYPE_BLOCK_VALUE] += 0.5f;
                weights[STATS_TYPE_SPELL_POWER] -= 2.0f;
            }
        }
    }
}

namespace
{
    // The weights of a role (1 tank, 2 healer): mod-playerbots' tank or healer tree, then the guild/bot stat weights
    // profile in their place (StatWeightsService::Apply).
    void FillRoleWeights(Player const* bot, uint8 role, float* weights)
    {
        if (!bot)
            return;
        uint8 const cls = bot->getClass();
        FillPlayerbotsRoleWeights(cls, role, weights);
        uint8 tab = 0;
        uint8 variant = 0;
        if (RoleProfileOf(cls, role, tab, variant))
            sStatWeights.Apply(sBotSettings.GetOwner(bot->GetGUID()), bot->GetGUID(), cls, tab, variant, bot->GetLevel(), weights);
    }
}

float BotDriver::RoleScore(Player const* bot, uint8 role, uint32 itemEntry, int32 randomProperty)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!bot || !proto || (role != 1 && role != 2))
        return 0.0f;
    uint8 const cls = bot->getClass();

    // The item's stats as playerbots reads them for a tank or a healer (what its on-use and proc effects count for).
    StatsCollector collector(role == 2 ? CollectorType::SPELL_HEAL : CollectorType::MELEE_TANK, cls, bot->GetLevel());
    collector.CollectItemStats(proto);
    if (randomProperty > 0)
    {
        if (ItemRandomPropertiesEntry const* random = sItemRandomPropertiesStore.LookupEntry(randomProperty))
            for (uint32 i = PROP_ENCHANTMENT_SLOT_0; i < MAX_ENCHANTMENT_SLOT; ++i)
                if (SpellItemEnchantmentEntry const* enchant = sSpellItemEnchantmentStore.LookupEntry(random->Enchantment[i - PROP_ENCHANTMENT_SLOT_0]))
                    collector.CollectEnchantStats(enchant);
    }
    else if (randomProperty < 0)
    {
        if (ItemRandomSuffixEntry const* suffix = sItemRandomSuffixStore.LookupEntry(-randomProperty))
            for (uint32 k = 0; k < MAX_ITEM_ENCHANTMENT_EFFECTS; ++k)
                if (SpellItemEnchantmentEntry const* enchant = sSpellItemEnchantmentStore.LookupEntry(suffix->Enchantment[k]))
                    collector.CollectEnchantStats(enchant, uint32((suffix->AllocationPct[k] * GenerateEnchSuffixFactor(itemEntry)) / 10000));
    }

    float weights[STATS_TYPE_MAX] = {};
    FillRoleWeights(bot, role, weights);

    float score = 0.0f;
    for (uint32 i = 0; i < STATS_TYPE_MAX; ++i)
        score += weights[i] * collector.stats[i];

    if (role == 1 && proto->InventoryType == INVTYPE_TRINKET && score == 0.0f && (proto->AllowableClass & bot->getClassMask()))
        score = TankTrinkets::Estimate(itemEntry, weights[STATS_TYPE_STAMINA], weights[STATS_TYPE_ARMOR], weights[STATS_TYPE_DEFENSE]);

    // The hands of the role: a warrior or paladin tank holds a one-hand weapon and a shield, a holy paladin too; a
    // death knight tank a two-hand weapon.
    if (proto->Class == ITEM_CLASS_WEAPON)
    {
        bool const twoHand = proto->InventoryType == INVTYPE_2HWEAPON;
        if (twoHand && ((role == 1 && (cls == CLASS_WARRIOR || cls == CLASS_PALADIN)) || (role == 2 && cls == CLASS_PALADIN)))
            score *= 0.05f;
        else if (!twoHand && role == 1 && cls == CLASS_DEATH_KNIGHT &&
            (proto->InventoryType == INVTYPE_WEAPON || proto->InventoryType == INVTYPE_WEAPONMAINHAND))
            score *= 0.1f;
    }
    return std::max(score, 0.0f);
}

float BotDriver::EnchantScore(Player* bot, int8 role, uint32 enchantId, Item const* item)
{
    SpellItemEnchantmentEntry const* enchant = enchantId ? sSpellItemEnchantmentStore.LookupEntry(enchantId) : nullptr;
    if (!bot || !enchant)
        return 0.0f;
    // What works against one kind of creature only (Demonslaying, Beastslaying, Elemental Slayer) counts nothing: two
    // death knights had their runes replaced with Demonslaying for the Temple of Ahn'Qiraj (2026-12-26).
    for (uint32 const spell : enchant->spellid)
        if (SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr)
            if (info->TargetCreatureType || info->HasAura(SPELL_AURA_MOD_DAMAGE_DONE_CREATURE) ||
                info->HasAura(SPELL_AURA_MOD_FLAT_SPELL_DAMAGE_VERSUS) || info->HasAura(SPELL_AURA_MOD_MELEE_ATTACK_POWER_VERSUS) ||
                info->HasAura(SPELL_AURA_MOD_RANGED_ATTACK_POWER_VERSUS))
                return 0.0f;
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    bool const weapon = proto && proto->Class == ITEM_CLASS_WEAPON;
    bool const ranged = weapon && (proto->InventoryType == INVTYPE_RANGED || proto->InventoryType == INVTYPE_RANGEDRIGHT ||
        proto->InventoryType == INVTYPE_THROWN);
    uint32 const delay = weapon ? proto->Delay : 0;
    if (role == 1 || role == 2)
    {
        uint8 const cls = bot->getClass();
        StatsCollector collector(role == 2 ? CollectorType::SPELL_HEAL : CollectorType::MELEE_TANK, cls, bot->GetLevel());
        collector.CollectEnchantStats(enchant, 0, delay, ranged);
        float weights[STATS_TYPE_MAX] = {};
        FillRoleWeights(bot, uint8(role), weights);
        float score = 0.0f;
        for (uint32 i = 0; i < STATS_TYPE_MAX; ++i)
            score += weights[i] * collector.stats[i];
        return std::max(score, 0.0f);
    }
    if (!GetAI(bot))
        return 0.0f;
    StatsWeightCalculator calculator(bot);
    return std::max(calculator.CalculateEnchant(enchantId, delay, ranged), 0.0f);
}

float BotDriver::BuffScore(Player* bot, int8 role, uint32 itemEntry, SpellInfo const* buff)
{
    if (!bot || !buff)
        return 0.0f;
    uint8 const cls = bot->getClass();
    float weights[STATS_TYPE_MAX] = {};
    bool melee = false;
    bool ranged = false;
    if (role == 1 || role == 2)
    {
        FillRoleWeights(bot, uint8(role), weights);
        melee = role == 1;
    }
    else
    {
        if (!GetAI(bot) || !sObjectMgr->GetItemTemplate(itemEntry))
            return 0.0f;
        // (The calculator makes its weights when it rates an item.)
        StatsWeightCalculator calculator(bot);
        calculator.CalculateItem(itemEntry, 0);
        std::copy_n(calculator.GetStatWeights(), size_t(STATS_TYPE_MAX), weights);
        ranged = cls == CLASS_HUNTER;
        melee = !ranged && FightsInMelee(bot);
    }

    // What the buff gives, as playerbots' collector files the stats of gear.
    float stats[STATS_TYPE_MAX] = {};
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = buff->Effects[i];
        if (effect.Effect != SPELL_EFFECT_APPLY_AURA)
            continue;
        float const value = float(effect.CalcValue(bot));
        int32 const misc = effect.MiscValue;
        switch (effect.ApplyAuraName)
        {
            case SPELL_AURA_MOD_STAT:
                if (misc == STAT_STRENGTH || misc == -1)
                    stats[STATS_TYPE_STRENGTH] += value;
                if (misc == STAT_AGILITY || misc == -1)
                    stats[STATS_TYPE_AGILITY] += value;
                if (misc == STAT_STAMINA || misc == -1)
                    stats[STATS_TYPE_STAMINA] += value;
                if (misc == STAT_INTELLECT || misc == -1)
                    stats[STATS_TYPE_INTELLECT] += value;
                if (misc == STAT_SPIRIT || misc == -1)
                    stats[STATS_TYPE_SPIRIT] += value;
                break;
            case SPELL_AURA_MOD_ATTACK_POWER:
                if (melee)
                    stats[STATS_TYPE_ATTACK_POWER] += value;
                break;
            case SPELL_AURA_MOD_RANGED_ATTACK_POWER:
                if (ranged)
                    stats[STATS_TYPE_ATTACK_POWER] += value;
                break;
            case SPELL_AURA_MOD_DAMAGE_DONE:
                if (misc & SPELL_SCHOOL_MASK_NORMAL)
                {
                    if (melee || ranged)
                        stats[STATS_TYPE_ATTACK_POWER] += value;
                }
                // (One school of magic only, firepower or shadow power: half, the bot's school is not looked at.)
                else if (misc & SPELL_SCHOOL_MASK_MAGIC)
                    stats[STATS_TYPE_SPELL_POWER] += (misc & SPELL_SCHOOL_MASK_MAGIC) == SPELL_SCHOOL_MASK_MAGIC ? value : value * 0.5f;
                break;
            case SPELL_AURA_MOD_HEALING_DONE:
                stats[STATS_TYPE_HEAL_POWER] += value;
                break;
            case SPELL_AURA_MOD_RESISTANCE:
                if (misc & SPELL_SCHOOL_MASK_NORMAL)
                    stats[STATS_TYPE_ARMOR] += value;
                else
                    stats[STATS_TYPE_RESISTANCE] += value;
                break;
            case SPELL_AURA_MOD_INCREASE_HEALTH:
            case SPELL_AURA_MOD_INCREASE_HEALTH_2:
                stats[STATS_TYPE_STAMINA] += value / 10.0f;
                break;
            case SPELL_AURA_MOD_POWER_REGEN:
                if (misc == POWER_MANA)
                    stats[STATS_TYPE_MANA_REGENERATION] += value;
                break;
            case SPELL_AURA_MOD_REGEN:
                stats[STATS_TYPE_HEALTH_REGENERATION] += value;
                break;
            case SPELL_AURA_MOD_SPELL_CRIT_CHANCE:
                // (A percent of crit chance: about 14 rating at level 60, 46 at level 80.)
                if (!melee && !ranged)
                    stats[STATS_TYPE_CRIT] += value * 14.0f;
                break;
            case SPELL_AURA_MOD_RATING:
                if (misc & ((1 << CR_CRIT_MELEE) | (1 << CR_CRIT_RANGED) | (1 << CR_CRIT_SPELL)))
                    stats[STATS_TYPE_CRIT] += value;
                if (misc & ((1 << CR_HIT_MELEE) | (1 << CR_HIT_RANGED) | (1 << CR_HIT_SPELL)))
                    stats[STATS_TYPE_HIT] += value;
                if (misc & ((1 << CR_HASTE_MELEE) | (1 << CR_HASTE_RANGED) | (1 << CR_HASTE_SPELL)))
                    stats[STATS_TYPE_HASTE] += value;
                if (misc & (1 << CR_DEFENSE_SKILL))
                    stats[STATS_TYPE_DEFENSE] += value;
                if (misc & (1 << CR_DODGE))
                    stats[STATS_TYPE_DODGE] += value;
                if (misc & (1 << CR_PARRY))
                    stats[STATS_TYPE_PARRY] += value;
                if (misc & (1 << CR_EXPERTISE))
                    stats[STATS_TYPE_EXPERTISE] += value;
                if (misc & (1 << CR_ARMOR_PENETRATION))
                    stats[STATS_TYPE_ARMOR_PENETRATION] += value;
                break;
            default:
                break;
        }
    }

    float score = 0.0f;
    for (uint32 i = 0; i < STATS_TYPE_MAX; ++i)
        score += weights[i] * stats[i];
    return std::max(score, 0.0f);
}

namespace
{
    bool IsWantedByFilter(Creature const* creature, BotDriver::PullFilter const& filter)
    {
        uint32 const entry = creature->GetEntry();
        if ((filter.workEntry && entry == filter.workEntry) || filter.wantedEntries.count(entry))
            return true;
        if (CreatureTemplate const* info = creature->GetCreatureTemplate())
        {
            if ((info->KillCredit[0] && (info->KillCredit[0] == filter.workEntry || filter.wantedEntries.count(info->KillCredit[0]))) ||
                (info->KillCredit[1] && (info->KillCredit[1] == filter.workEntry || filter.wantedEntries.count(info->KillCredit[1]))))
                return true;
        }
        return false;
    }

    bool IsBystanderCandidate(Player const* bot, Creature const* creature, bool wanted)
    {
        if (wanted || creature->GetVictim() == bot || creature->IsInCombatWith(bot))
            return false;
        bool const civilian = creature->GetCreatureTemplate() &&
            (creature->GetCreatureTemplate()->flags_extra & CREATURE_FLAG_EXTRA_CIVILIAN);
        constexpr uint32 Services = UNIT_NPC_FLAG_GOSSIP | UNIT_NPC_FLAG_QUESTGIVER | UNIT_NPC_FLAG_TRAINER | UNIT_NPC_FLAG_VENDOR |
            UNIT_NPC_FLAG_FLIGHTMASTER | UNIT_NPC_FLAG_INNKEEPER | UNIT_NPC_FLAG_BANKER | UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_AUCTIONEER |
            UNIT_NPC_FLAG_STABLEMASTER | UNIT_NPC_FLAG_SPIRITHEALER | UNIT_NPC_FLAG_BATTLEMASTER;
        FactionTemplateEntry const* faction = creature->GetFactionTemplateEntry();
        bool const serves = (creature->GetNpcFlags() & Services) && faction && !faction->IsHostileToPlayers();
        // (L34, as Escape's IsBystander: a plain beast is no bystander by the civilian flag alone.)
        bool const plainBeast = creature->GetCreatureType() == CREATURE_TYPE_BEAST && !creature->GetNpcFlags() && !creature->isElite();
        return (civilian && !plainBeast) || serves;
    }

    bool IsHolidayCandidate(Player const* bot, Creature const* creature, bool wanted)
    {
        return !wanted && creature->GetVictim() != bot && !creature->IsInCombatWith(bot) &&
            !creature->IsHostileTo(bot) && sWorldIndex.IsEventSpawn(creature->GetSpawnId());
    }

    bool InWayAheadMapThread(Player const* bot, Creature const* creature, float reach)
    {
        if (creature->GetExactDist2d(bot) <= reach)
            return true;
        if (!bot->isMoving() || !bot->movespline || bot->movespline->Finalized())
            return false;
        auto const& path = bot->movespline->_Spline().getPoints();
        if (path.empty())
            return false;
        float const px = bot->GetPositionX();
        float const py = bot->GetPositionY();
        std::size_t nearest = 0;
        float nearestDist = -1.0f;
        for (std::size_t i = 0; i < path.size(); ++i)
        {
            float const d = std::hypot(path[i].x - px, path[i].y - py);
            if (nearestDist < 0.0f || d < nearestDist)
            {
                nearest = i;
                nearestDist = d;
            }
        }
        float const cx = creature->GetPositionX();
        float const cy = creature->GetPositionY();
        float fx = px, fy = py;
        float walked = 0.0f;
        constexpr float AheadYards = 45.0f;
        for (std::size_t i = std::min(nearest + 1, path.size() - 1); i < path.size() && walked < AheadYards; ++i)
        {
            float tx = path[i].x;
            float ty = path[i].y;
            float const step = std::hypot(tx - fx, ty - fy);
            if (step < 0.5f)
                continue;
            if (walked + step > AheadYards)
            {
                float const frac = (AheadYards - walked) / step;
                tx = fx + (tx - fx) * frac;
                ty = fy + (ty - fy) * frac;
            }
            float const dx = tx - fx;
            float const dy = ty - fy;
            float const len2 = dx * dx + dy * dy;
            float const t = len2 > 0.0001f ? std::clamp(((cx - fx) * dx + (cy - fy) * dy) / len2, 0.0f, 1.0f) : 0.0f;
            float const nx = fx + dx * t;
            float const ny = fy + dy * t;
            if (std::hypot(cx - nx, cy - ny) <= reach)
                return true;
            walked += step;
            fx = tx;
            fy = ty;
        }
        return false;
    }

    bool ShouldSkipGrindCandidate(Player const* bot, Unit const* unit, BotDriver::PullFilter const& filter, bool& outWanted)
    {
        outWanted = false;
        if (!bot || !unit)
            return true;
        if (unit->GetVictim() == bot || unit->IsInCombatWith(bot))
            return false;
        if (BotDriver::IsLetGo(bot, unit))
            return true;
        if (filter.undying.count(unit->GetGUID()))
            return true;
        Creature const* creature = unit->ToCreature();
        if (!creature)
            return false;
        if (creature->GetSpawnId() && filter.avoidedSpawns.count(creature->GetSpawnId()))
            return true;
        outWanted = IsWantedByFilter(creature, filter);
        if (IsBystanderCandidate(bot, creature, outWanted))
            return true;
        if (!filter.allowHoliday && IsHolidayCandidate(bot, creature, outWanted))
            return true;
        if (filter.restrictToWork && !outWanted)
        {
            if (!creature->IsHostileTo(bot))
                return true;
            constexpr float ReachMargin = 5.0f;
            constexpr float MinReach = 12.0f;
            float const reach = std::max(MinReach, creature->GetAggroRange(bot) + ReachMargin);
            if (!InWayAheadMapThread(bot, creature, reach))
                return true;
        }
        return false;
    }

    uint32 CountTargetingGroupMembers(Player* bot, Unit* unit)
    {
        Group* group = bot->GetGroup();
        if (!group)
            return 0;
        uint32 count = 0;
        for (Group::member_citerator itr = group->GetMemberSlots().begin(); itr != group->GetMemberSlots().end(); ++itr)
        {
            Player* member = ObjectAccessor::FindPlayer(itr->guid);
            if (!member || !member->IsAlive() || member == bot)
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if ((memberAI && *memberAI->GetAiObjectContext()->GetValue<Unit*>("current target") == unit) ||
                (!memberAI && member->GetTarget() == unit->GetGUID()))
                ++count;
        }
        return count;
    }

    // Replaces mod-playerbots' "grind target" value for guild bots: filters out bystanders, holiday spawns, off-work
    // mobs, and let-go / undying targets BEFORE AttackAnythingAction ever picks them and clears MotionMaster, and
    // prefers active quest/objective targets over closer non-quest mobs so bots neither stutter along roads nor stall
    // beside quest mobs while a closer non-quest mob sits in front of them.
    class GuildGrindTargetValue : public GrindTargetValue
    {
    public:
        explicit GuildGrindTargetValue(PlayerbotAI* botAI) : GrindTargetValue(botAI) { }

        Unit* Calculate() override
        {
            BotDriver::PullFilter filter;
            if (!GetPullFilter(bot->GetGUID(), filter) || !filter.enabled)
                return GrindTargetValue::Calculate();

            GuidVector const attackers = context->GetValue<GuidVector>("attackers")->Get();
            for (ObjectGuid const guid : attackers)
            {
                Unit* unit = botAI->GetUnit(guid);
                if (unit && unit->IsAlive())
                    return unit;
            }
            if (filter.holdAll)
                return nullptr;

            auto findWantedCritter = [&]() -> Unit*
            {
                // AttackersValue::IsPossibleTarget excludes out-of-combat critters (e.g. Giant Marsh Frog for Q1218),
                // so PossibleTargetsValue never lists them; scan directly when the active work entry is a critter.
                if (!filter.workEntry)
                    return nullptr;
                CreatureTemplate const* workTpl = sObjectMgr->GetCreatureTemplate(filter.workEntry);
                if (!workTpl || workTpl->type != CREATURE_TYPE_CRITTER)
                    return nullptr;
                std::list<Creature*> critters;
                bot->GetCreatureListWithEntryInGrid(critters, filter.workEntry, sPlayerbotAIConfig.SightDistance);
                Unit* best = nullptr;
                float bestDist = 0.0f;
                for (Creature* creature : critters)
                {
                    if (!creature || !creature->IsAlive() || !creature->IsInWorld() || creature->IsDuringRemoveFromWorld() ||
                        creature->IsInEvadeMode() || !bot->CanSeeOrDetect(creature) || !bot->IsValidAttackTarget(creature) ||
                        BotDriver::IsLetGo(bot, creature) || filter.undying.count(creature->GetGUID()) ||
                        std::fabs(bot->GetPositionZ() - creature->GetPositionZ()) > 16.0f ||
                        !bot->IsWithinLOSInMap(creature))
                        continue;
                    float const dist = bot->GetDistance(creature);
                    if (!best || dist < bestDist)
                    {
                        best = creature;
                        bestDist = dist;
                    }
                }
                return best;
            };

            GuidVector const targets = *context->GetValue<GuidVector>("possible targets");
            if (targets.empty())
                return findWantedCritter();

            Group* group = bot->GetGroup();
            uint32 const memberCount = group ? group->GetMembersCount() : 1u;
            Player* master = botAI->GetMaster();
            if (master && (master == bot || master->GetMapId() != bot->GetMapId() || master->IsBeingTeleported() ||
                !GET_PLAYERBOT_AI(master)))
                master = nullptr;
            bool const followMaster = !bot->InBattleground() && master &&
                botAI->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT);
            bool const canFightElite = context->GetValue<bool>("can fight elite")->Get();
            bool const inactiveGrindStatus = botAI->rpgInfo.GetStatus() != RPG_WANDER_RANDOM &&
                botAI->rpgInfo.GetStatus() != RPG_IDLE;
            bool const inDungeon = bot->GetMap() && bot->GetMap()->IsDungeon();

            for (uint32 assistCount = 0; assistCount < memberCount; ++assistCount)
            {
                Unit* bestWanted = nullptr;
                float bestWantedDist = 0.0f;
                Unit* bestOther = nullptr;
                float bestOtherDist = 0.0f;

                for (ObjectGuid const guid : targets)
                {
                    Unit* unit = botAI->GetUnit(guid);
                    if (!unit || !unit->IsAlive() || !unit->IsInWorld() || unit->IsDuringRemoveFromWorld())
                        continue;

                    bool wanted = false;
                    if (ShouldSkipGrindCandidate(bot, unit, filter, wanted))
                        continue;

                    if (!wanted && unit->ToCreature() && !unit->ToCreature()->GetCreatureTemplate()->lootid &&
                        bot->GetReactionTo(unit) >= REP_NEUTRAL)
                        continue;
                    if (!bot->IsHostileTo(unit) && unit->GetNpcFlags() != UNIT_NPC_FLAG_NONE)
                        continue;
                    if (!wanted && !bot->isHonorOrXPTarget(unit))
                        continue;
                    // Outdoors, wanted quest mobs on hillsides (e.g. Dun Morogh slopes) often sit > 5 yd higher/lower
                    // while well within spell range and clear LOS; keep the tight 5-yd floor check in dungeons and for
                    // ambient non-quest mobs.
                    float const maxDz = (wanted && !inDungeon) ? 16.0f : INTERACTION_DISTANCE;
                    if (std::fabs(bot->GetPositionZ() - unit->GetPositionZ()) > maxDz)
                        continue;
                    if (!bot->InBattleground() && CountTargetingGroupMembers(bot, unit) > assistCount)
                        continue;
                    if (followMaster && master->GetExactDist2d(unit) > sPlayerbotAIConfig.LootDistance)
                        continue;
                    if (!bot->InBattleground() && int(unit->GetLevel()) - int(bot->GetLevel()) > 4 && !unit->GetGUID().IsPlayer())
                        continue;
                    if (Creature* creature = unit->ToCreature())
                        if (CreatureTemplate const* tpl = creature->GetCreatureTemplate())
                            if (tpl->rank > CREATURE_ELITE_NORMAL && !canFightElite)
                                continue;
                    if (!bot->IsWithinLOSInMap(unit))
                        continue;

                    if (!wanted && inactiveGrindStatus && unit->ToCreature())
                    {
                        float const aggroRange = std::min(30.0f, unit->ToCreature()->GetAggroRange(bot) + 10.0f);
                        if (bot->GetDistance(unit) > aggroRange)
                            continue;
                    }

                    float dist = bot->GetDistance(unit);
                    if (group)
                    {
                        float minDist = dist;
                        for (Group::member_citerator itr = group->GetMemberSlots().begin(); itr != group->GetMemberSlots().end(); ++itr)
                        {
                            if (Player* member = ObjectAccessor::FindPlayer(itr->guid); member && member->IsAlive())
                                minDist = std::min(minDist, member->GetDistance(unit));
                        }
                        dist = minDist;
                    }

                    if (wanted)
                    {
                        if (!bestWanted || dist < bestWantedDist)
                        {
                            bestWanted = unit;
                            bestWantedDist = dist;
                        }
                    }
                    else
                    {
                        if (!bestOther || dist < bestOtherDist)
                        {
                            bestOther = unit;
                            bestOtherDist = dist;
                        }
                    }
                }
                if (bestWanted)
                    return bestWanted;
                if (Unit* critter = findWantedCritter())
                    return critter;
                if (bestOther)
                    return bestOther;
            }
            return nullptr;
        }
    };

    // Not the creature the module just let go of beside the bot's way (Escape::CheckPull: nothing its work wants, a
    // bystander, a foe it cannot get to). mod-playerbots' grind target is the nearest creature within its aggro range
    // and ten yards while NewRpg walks, and "attack anything" took it again at every look of the AI; the module let it
    // go four times a second, and each pick stopped the walk: in an hour of the integration server, 2026-11-26, 67 walks
    // stood ten seconds before the planner's own steps took them, 25 of them seconds after such a let-go (the line is
    // written once per creature in ten minutes, so more of the others were). Kept for 30 s from the last let-go.
    class GuildAttackAnythingAction : public AttackAnythingAction
    {
    public:
        explicit GuildAttackAnythingAction(PlayerbotAI* botAI) : AttackAnythingAction(botAI) { }

        bool isUseful() override
        {
            if (Unit* target = GetTarget())
            {
                if (BotDriver::IsLetGo(bot, target))
                    return false;
                BotDriver::PullFilter filter;
                if (GetPullFilter(bot->GetGUID(), filter) && filter.enabled)
                {
                    bool wanted = false;
                    if (filter.holdAll || ShouldSkipGrindCandidate(bot, target, filter, wanted))
                        return false;
                }
            }
            return AttackAnythingAction::isUseful();
        }
    };

    // mod-playerbots' grind strategy has "drink" and "food" as its default actions, and they judge by numbers of
    // their own: drink below 85 % mana (a constant), food below Playerbots.LowHealth. So a bot on an objective drank
    // after nearly every fight whatever the guild leader had set (the owner: [quote left out]; his paladin took ten drinks in five minutes without one
    // rest of the module). The module's versions add the leader's thresholds; everything else is mod-playerbots'.
    // The core can resolve and erase the last roll inside the vote. The regular
    // action takes a fresh snapshot after all outstanding token votes.
    class GuildLootRollAction final : public LootRollAction
    {
    public:
        explicit GuildLootRollAction(PlayerbotAI* ai) : LootRollAction(ai) { }

        bool Execute(Event event) override
        {
            bool handled = false;
            if (Group* group = bot->GetGroup())
                for (Roll const* roll : group->GetRolls())
                {
                    auto const vote = roll->playerVote.find(bot->GetGUID());
                    if (vote != roll->playerVote.end() && vote->second == NOT_EMITED_YET &&
                        (GearPlan::Vote(bot, roll) || sLootService.VoteToken(bot, roll)))
                        handled = true;
                }
            return LootRollAction::Execute(event) || handled;
        }
    };

    class GuildMasterLootRollAction final : public MasterLootRollAction
    {
    public:
        explicit GuildMasterLootRollAction(PlayerbotAI* ai) : MasterLootRollAction(ai) { }

        bool Execute(Event event) override
        {
            if (Group* group = bot->GetGroup())
            {
                WorldPacket copy(event.getPacket());
                copy.rpos(0);
                ObjectGuid key;
                copy >> key;
                for (Roll const* roll : group->GetRolls())
                    if (roll->itemGUID == key && (GearPlan::Vote(bot, roll) || sLootService.VoteToken(bot, roll)))
                        return true;
            }
            return MasterLootRollAction::Execute(event);
        }
    };

    class GuildDrinkAction : public DrinkAction
    {
    public:
        explicit GuildDrinkAction(PlayerbotAI* botAI) : DrinkAction(botAI) { }

        bool isUseful() override
        {
            uint32 const maxMana = bot->GetMaxPower(POWER_MANA);
            if (!maxMana || float(bot->GetPower(POWER_MANA)) * 100.0f / float(maxMana) >= float(sBotSettings.For(bot).restBelowMana))
                return false;
            // Not in water it cannot sit down in: the drink fails there, and the action still waits out its ten to
            // twenty-seven seconds, time after time (the module's rest takes the bot to dry ground first).
            if (Escape::TooWetToRest(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()))
                return false;
            return DrinkAction::isUseful();
        }
    };

    class GuildEatAction : public EatAction
    {
    public:
        explicit GuildEatAction(PlayerbotAI* botAI) : EatAction(botAI) { }

        bool isUseful() override
        {
            if (bot->GetHealthPct() >= float(sBotSettings.For(bot).restBelowHealth))
                return false;
            if (Escape::TooWetToRest(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()))
                return false;
            return EatAction::isUseful();
        }
    };

    // Which of mod-playerbots' actions held a bot's AI longer than a move's wait (5.5 s): the AI state line names it, so
    // a walk that does not get on says what it waited for (Grushka, a warlock of the Horde test guild, stood 22 s after
    // won fights with "ai held for 11918 ms more", and nothing said by which action, 2026-11-27).
    struct HoldSetter
    {
        std::string action;
        uint32 ms = 0;
        uint32 at = 0;
    };
    std::mutex holdSetterLock;
    std::unordered_map<ObjectGuid, HoldSetter> holdSetters;
    std::unordered_map<ObjectGuid, PlayerbotAI*> holdWatched;
    constexpr uint32 HoldNoteMs = 5500;

    // Dungeon/raid per-bot action failure backoff (Paket D, inspired by TortoiseBots ActionFailureBackoff):
    // After 3 consecutive failures of the same action on the same target within 10 s, suppress retries with
    // exponential backoff 1 s -> 2 s -> 4 s. Resets immediately on success or target change so bots never
    // hammer an impossible/OOR/LOS-blocked action on every tick while staying responsive to state changes.
    struct ActionFailureEntry
    {
        ObjectGuid targetGuid;
        uint32 windowStartMs = 0;
        uint8 consecutiveFails = 0;
        uint8 backoffStep = 0; // 0 none, 1 -> 1000 ms, 2 -> 2000 ms, 3 -> 4000 ms
        uint32 backoffUntilMs = 0;
    };
    std::mutex actionBackoffLock;
    std::unordered_map<ObjectGuid, std::unordered_map<std::string, ActionFailureEntry>> actionBackoffs;
    constexpr uint32 ActionBackoffWindowMs = 10000;
    constexpr uint8 ActionBackoffThreshold = 3;
    constexpr uint8 ActionBackoffMaxStep = 3;

    void NoteDungeonActionResult(ObjectGuid botGuid, std::string const& actionName, ObjectGuid targetGuid, bool executed)
    {
        if (actionName.empty())
            return;
        uint32 const now = std::max<uint32>(getMSTime(), 1);
        std::lock_guard<std::mutex> guard(actionBackoffLock);
        if (executed)
        {
            if (auto botIt = actionBackoffs.find(botGuid); botIt != actionBackoffs.end())
            {
                botIt->second.erase(actionName);
                if (botIt->second.empty())
                    actionBackoffs.erase(botIt);
            }
            return;
        }

        if (actionBackoffs.size() > 256)
            actionBackoffs.clear();

        ActionFailureEntry& entry = actionBackoffs[botGuid][actionName];
        bool const targetChanged = !entry.targetGuid.IsEmpty() && !targetGuid.IsEmpty() && entry.targetGuid != targetGuid;
        bool const windowExpired = !entry.windowStartMs || getMSTimeDiff(entry.windowStartMs, now) > ActionBackoffWindowMs;
        if (targetChanged || windowExpired)
        {
            entry.targetGuid = targetGuid;
            entry.windowStartMs = now;
            entry.consecutiveFails = 0;
            entry.backoffStep = 0;
            entry.backoffUntilMs = 0;
        }
        else if (entry.targetGuid.IsEmpty())
        {
            entry.targetGuid = targetGuid;
        }

        if (entry.consecutiveFails < 255)
            ++entry.consecutiveFails;
        if (entry.consecutiveFails >= ActionBackoffThreshold)
        {
            if (entry.backoffStep < ActionBackoffMaxStep)
                ++entry.backoffStep;
            uint32 const delayMs = 1000u << (entry.backoffStep - 1);
            entry.backoffUntilMs = now + delayMs;
        }
    }

    bool IsDungeonActionBackedOff(ObjectGuid botGuid, std::string const& actionName, ObjectGuid currentTargetGuid)
    {
        uint32 const now = std::max<uint32>(getMSTime(), 1);
        std::lock_guard<std::mutex> guard(actionBackoffLock);
        auto botIt = actionBackoffs.find(botGuid);
        if (botIt == actionBackoffs.end())
            return false;
        auto actIt = botIt->second.find(actionName);
        if (actIt == botIt->second.end())
            return false;
        ActionFailureEntry const& entry = actIt->second;
        bool const targetChanged = !entry.targetGuid.IsEmpty() && !currentTargetGuid.IsEmpty() &&
            entry.targetGuid != currentTargetGuid;
        bool const windowExpired = !entry.windowStartMs || getMSTimeDiff(entry.windowStartMs, now) > ActionBackoffWindowMs;
        if (targetChanged || windowExpired)
        {
            botIt->second.erase(actIt);
            if (botIt->second.empty())
                actionBackoffs.erase(botIt);
            return false;
        }
        return entry.backoffUntilMs != 0 && int32(entry.backoffUntilMs - now) > 0;
    }

    void ClearDungeonActionBackoff(ObjectGuid botGuid)
    {
        std::lock_guard<std::mutex> guard(actionBackoffLock);
        actionBackoffs.erase(botGuid);
    }

    // Shared spell classification helpers used by HoldWatch (recording raid buff claims) and
    // GuildDungeonCombatMultiplier (checking claims, AoE peel rules, and boss-sphere gap-closers).
    bool IsHealingSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (info->Effects[i].Effect == SPELL_EFFECT_HEAL || info->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT ||
                info->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH)
                return true;
            if (info->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL ||
                info->Effects[i].ApplyAuraName == SPELL_AURA_SCHOOL_ABSORB)
                return true;
        }
        return false;
    }

    bool IsOffensiveAoeSpellInfo(SpellInfo const* info)
    {
        if (!info || info->IsPositive())
            return false;
        if (info->IsAffectingArea())
            return true;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            if (info->Effects[i].ChainTarget > 1)
                return true;
            if (uint32 const trigId = info->Effects[i].TriggerSpell)
                if (SpellInfo const* trig = sSpellMgr->GetSpellInfo(trigId); trig && !trig->IsPositive() && trig->IsAffectingArea())
                    return true;
        }
        return false;
    }

    struct DungeonAoeSpec
    {
        bool isAoe = false;
        bool atTarget = false;
        float spellRadius = 8.0f;
        float checkYards = 12.0f;
    };

    // Data-driven classification of offensive AoE / cleave / splash spells across both FightProfiles and stock
    // mod-playerbots actions inside dungeons and raids (locale-safe via first-rank spell ID + SpellInfo metadata).
    DungeonAoeSpec ClassifyDungeonAoe(Player* bot, uint32 firstSpellId, SpellInfo const* info,
        CastSpellAction* spellAct, std::string const& actionName)
    {
        switch (firstSpellId)
        {
            case 48505: // Starfall (positive self-buff that rains 30-yd AoE around caster)
                return { true, false, 30.0f, 34.0f };
            case 50589: // Immolation Aura triggers 50590 around the warlock.
            case 46924: // Bladestorm applies an aura to the warrior. Its 50622 hits enemies within 8 yd.
            case 13877: // Blade Flurry
            case 12328: // Sweeping Strikes
                return { true, false, 8.0f, 12.0f };
            case 2643:  // Multi-Shot can hit secondary targets beside the primary.
                return { true, true, 10.0f, 16.0f };
            case 27243: // Seed of Corruption
            case 44457: // Living Bomb
                return { true, true, 12.0f, 18.0f };
            case 48045: // Mind Sear
                return { true, true, 10.0f, 16.0f };
            case 1949:  // Hellfire
                return { true, false, 10.0f, 16.0f };
            case 13813: // Explosive Trap
            case 8190:  // Magma Totem
            case 1535:  // Fire Nova
                return { true, false, 10.0f, 15.0f };
            default:
                break;
        }
        // Never classify friendly buffs or healing spells (e.g. Gift of the Naaru, Lifeblood, Chain Heal, Prayer of
        // Healing) as offensive AoE even if a stock mod-playerbots action reports ActionThreatType::Aoe.
        if (info && (info->IsPositive() || IsHealingSpellInfo(info)))
            return {};
        bool const isAoe = IsOffensiveAoeSpellInfo(info) ||
            (spellAct && spellAct->getThreatType() == Action::ActionThreatType::Aoe) ||
            actionName == "dps aoe";
        if (!isAoe)
            return {};
        float radius = 0.0f;
        if (info)
        {
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                if (!info->Effects[i].IsEffect())
                    continue;
                radius = std::max(radius, info->Effects[i].CalcRadius(bot));
                if (uint32 const trigId = info->Effects[i].TriggerSpell)
                    if (SpellInfo const* trig = sSpellMgr->GetSpellInfo(trigId); trig && !trig->IsPositive())
                        for (uint8 j = 0; j < MAX_SPELL_EFFECTS; ++j)
                            if (trig->Effects[j].IsEffect())
                                radius = std::max(radius, trig->Effects[j].CalcRadius(bot));
            }
        }
        if (radius < 1.0f)
            radius = 8.0f;
        bool const atTarget = info && info->GetMaxRange(false) > 10.0f;
        float const checkYards = atTarget
            ? std::clamp(radius + 10.0f, 18.0f, 34.0f)
            : std::clamp(radius + 4.0f, 12.0f, 16.0f);
        return { true, atTarget, radius, checkYards };
    }

    // Find an unengaged hostile/neutral creature (or breakable-CC'd target) near (cx, cy, cz) on the same dungeon/raid
    // floor whose pull or CC break would be triggered by casting an AoE spell centered at (cx, cy).
    Creature* DungeonAoeHazardTarget(Player* bot, Unit const* centerUnit, float cx, float cy, float cz,
        float spellRadius, float checkYards, bool& outIsCc)
    {
        outIsCc = false;
        float const ccYards = std::max(spellRadius + 3.0f, 10.0f);
        float const look = bot->GetExactDist2d(cx, cy) + checkYards;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, look);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, look);
        Creature* nearest = nullptr;
        float best = 1.0e9f;
        for (Unit* unit : units)
        {
            Creature* c = unit->ToCreature();
            if (!c || !c->IsAlive() || c->IsPet() || c->IsTotem() || c->IsCritter() || c->IsInEvadeMode() ||
                c->IsFriendlyTo(bot) || !bot->IsValidAttackTarget(c) ||
                c->HasUnitFlag(UnitFlags(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC)))
                continue;
            // Ignore harmless low-level neutral non-elites (e.g. AQ20 Silicate Feeders, Lv 55 rank 0), Buru Eggs
            // (15514), BWL Suppression Room Corrupted Whelps (14022..14025), AQ40 swarm non-elites (Viscidus Globs
            // 15667, Vekniss Borers 15622, Vekniss Hatchlings 15962), retreating/passive fleeing adds (e.g. Razorgore
            // Phase 2 retreating troops, REACT_PASSIVE), and feigned MC Core Hounds (11671 in Play Dead 19822) so
            // they never paralyze raid AoE.
            if ((!c->IsHostileTo(bot) && !c->isElite() && c->GetLevel() + 3 <= bot->GetLevel()) ||
                c->GetEntry() == 15514 || c->GetEntry() == 15667 || c->GetEntry() == 15622 || c->GetEntry() == 15962 ||
                (c->GetEntry() >= 14022 && c->GetEntry() <= 14025) ||
                c->HasUnitState(UNIT_STATE_FLEEING) || c->HasUnitFlag(UNIT_FLAG_FLEEING) ||
                c->GetReactState() == REACT_PASSIVE ||
                (c->GetEntry() == 11671 && (c->HasAura(19822) || c->HasUnitFlag2(UNIT_FLAG2_FEIGN_DEATH))))
                continue;
            // The Vekniss Drones round Fankriss come back every 25 seconds. While he fights they hold no area spell: twelve
            // Hatchlings killed a healer in two seconds while all casters kept theirs because of a Drone 17 yd away.
            if (c->GetEntry() == 15300)
                if (Creature* fankriss = c->FindNearestCreature(15510, 120.0f, true); fankriss && fankriss->IsInCombat())
                    continue;
            if (std::fabs(c->GetPositionZ() - cz) > 10.0f)
                continue;
            float const d = c->GetExactDist2d(cx, cy);
            // Summoned non-boss raid encounter adds (e.g. Nefarian Phase-3 Bone Constructs 14605, Onyxia Whelps,
            // AQ40/Naxx boss summons) often spawn briefly OOC and are meant to be AoE'd down immediately.
            bool const raidSummonAdd = bot->GetMap() && bot->GetMap()->IsRaid() &&
                !c->IsDungeonBoss() && !c->isWorldBoss() && (c->IsSummon() || c->GetSpawnId() == 0);
            bool const ccHit = c->HasBreakableByDamageCrowdControlAura() && d <= ccYards;
            bool const bystander = !raidSummonAdd && !c->IsInCombat() && d <= checkYards &&
                (d <= 12.0f || bot->IsWithinLOSInMap(c) || (centerUnit && centerUnit->IsWithinLOSInMap(c)));
            if (!ccHit && !bystander)
                continue;
            if (d < best)
            {
                best = d;
                nearest = c;
                outIsCc = ccHit && !bystander;
            }
        }
        return nearest;
    }

    bool IsBossSphereGapCloserSpell(uint32 firstSpellId, SpellInfo const* info)
    {
        switch (firstSpellId)
        {
            case 100:   // Charge
            case 20252: // Intercept
            case 16979: // Feral Charge - Bear
            case 49376: // Feral Charge - Cat
            case 36554: // Shadowstep
                return true;
            default:
                break;
        }
        if (!info || info->IsPositive())
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            uint32 const eff = info->Effects[i].Effect;
            if (eff == SPELL_EFFECT_CHARGE || eff == SPELL_EFFECT_CHARGE_DEST || eff == SPELL_EFFECT_TELEPORT_UNITS)
                return true;
        }
        return false;
    }

    // Unified raid-buff claim key shared across stock CastBuffSpellAction and FightProfiles RuleSpellAction so mixed
    // raid buffers deduplicate against each other by first-rank spell ID when resolvable.
    uint32 RaidBuffClaimKey(uint32 firstSpellId, std::string const& actionName)
    {
        if (firstSpellId)
            return 0x40000000u | (firstSpellId & 0x3FFFFFFFu);
        return 0x40000000u | (uint32(std::hash<std::string>{}(actionName)) & 0x3FFFFFFFu);
    }

    class HoldWatch : public ActionExecutionListener
    {
    public:
        HoldWatch(PlayerbotAI* ai, ObjectGuid guid) : _ai(ai), _guid(guid) { }
        bool Before(Action* /*action*/, Event /*event*/) override { return true; }
        bool AllowExecution(Action* /*action*/, Event /*event*/) override { return true; }
        bool OverrideResult(Action* /*action*/, bool executed, Event /*event*/) override { return executed; }
        void After(Action* action, bool executed, Event event) override
        {
            if (!action)
                return;
            std::string const actionName = action->getName();
            Player* bot = _ai ? _ai->GetBot() : nullptr;
            bool const inDungeon = bot && bot->GetMap() && bot->GetMap()->IsDungeon();
            if (inDungeon)
            {
                ObjectGuid targetGuid;
                if (Unit* tgt = action->GetTarget())
                    targetGuid = tgt->GetGUID();
                else if (Unit* sel = bot->GetSelectedUnit())
                    targetGuid = sel->GetGUID();
                NoteDungeonActionResult(_guid, actionName, targetGuid, executed);
            }
            if (sRunTrace.IsActive())
                sRunTrace.RecordAction(_guid, actionName, executed ? "OK" : "FAILED", action->getRelevance(), event.GetSource());
            if (executed)
            {
                if (inDungeon)
                {
                    // Record 4 s coordination claims when dispels or party buffs succeed so sibling raid healers/buffers
                    // pick distinct targets instead of double-casting onto the same member.
                    if (CastCureSpellAction* cure = dynamic_cast<CastCureSpellAction*>(action))
                    {
                        if (Unit* target = cure->GetTarget())
                        {
                            for (uint32 dt = DISPEL_MAGIC; dt <= DISPEL_POISON; ++dt)
                                BotDriver::RecordCoordinationClaim(target->GetGUID(), 0x20000000u | dt, _guid, 4000);
                        }
                    }
                    else
                    {
                        bool fpBasic = false;
                        bool fpItem = false;
                        uint32 const fpSpellId = FightProfiles::ActionSpellId(bot, action, &fpBasic, &fpItem);
                        CastBuffSpellAction* buff = dynamic_cast<CastBuffSpellAction*>(action);
                        uint32 resolvedId = fpSpellId;
                        if (!resolvedId && buff && _ai && _ai->GetAiObjectContext())
                            if (auto* val = _ai->GetAiObjectContext()->GetValue<uint32>("spell id", buff->getSpell()))
                                resolvedId = val->Get();
                        uint32 const firstId = resolvedId ? sSpellMgr->GetFirstSpellInChain(resolvedId) : 0;
                        SpellInfo const* info = resolvedId ? sSpellMgr->GetSpellInfo(resolvedId) : nullptr;
                        bool const isFpBuff = fpSpellId && !fpBasic && !fpItem && info && info->IsPositive() && !IsHealingSpellInfo(info);
                        if (buff || isFpBuff)
                        {
                            if (Unit* target = action->GetTarget(); target && target != bot && target->IsPlayer())
                            {
                                uint32 const key = RaidBuffClaimKey(firstId, actionName);
                                BotDriver::RecordCoordinationClaim(target->GetGUID(), key, _guid, 4000);
                            }
                        }
                    }
                }
            }
            uint32 const hold = std::max(NextCheckPeek::Of(_ai), action->GetDuration());
            if (hold <= HoldNoteMs)
                return;
            std::lock_guard<std::mutex> guard(holdSetterLock);
            holdSetters[_guid] = HoldSetter{ actionName, hold, std::max<uint32>(getMSTime(), 1) };
        }

    private:
        PlayerbotAI* _ai;
        ObjectGuid _guid;
    };

    // PlayerbotAI::engines is protected: read through a class derived from it. The engines live as long as the AI and
    // own their listeners (they delete them).
    struct EnginePeek : PlayerbotAI
    {
        static Engine* Of(PlayerbotAI* ai, int state) { return (ai->*(&EnginePeek::engines))[state]; }
    };

    // A hold no action left behind (a value, a packet, a teleport): seen from the planner's step when the AI's wait grew
    // since its last look by more than the time between, with what the bot was doing then.
    struct HoldSeen
    {
        uint32 delay = 0;
        uint32 at = 0;
    };
    std::unordered_map<ObjectGuid, HoldSeen> holdSeen;

    std::string HoldContext(Player* bot)
    {
        std::string text = "set outside an action";
        if (Spell const* spell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL); spell && spell->GetSpellInfo())
            text += Acore::StringFormat(", channelling {} ({})", GuildAdventure::DbcText(spell->GetSpellInfo()->SpellName), spell->GetSpellInfo()->Id);
        else if (Spell const* cast = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL); cast && cast->GetSpellInfo())
            text += Acore::StringFormat(", casting {} ({})", GuildAdventure::DbcText(cast->GetSpellInfo()->SpellName), cast->GetSpellInfo()->Id);
        if (bot->IsBeingTeleportedFar() || bot->IsBeingTeleportedNear())
            text += ", being teleported";
        if (bot->IsSitState())
            text += ", sitting";
        if (bot->IsInFlight())
            text += ", on a flight";
        if (bot->GetTransport())
            text += ", on a transport";
        if (bot->IsMounted())
            text += ", mounted";
        if (bot->isMoving())
            text += ", moving";
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot); ai && !ai->AllowActivity(ALL_ACTIVITY))
            text += ", inactive for playerbots";
        return text;
    }

    void WatchHolds(PlayerbotAI* ai, ObjectGuid guid)
    {
        {
            uint32 const now = std::max<uint32>(getMSTime(), 1);
            uint32 const delay = NextCheckPeek::Of(ai);
            std::lock_guard<std::mutex> guard(holdSetterLock);
            HoldSeen& seen = holdSeen[guid];
            uint32 const passed = seen.at ? getMSTimeDiff(seen.at, now) : 0;
            uint32 const expected = seen.delay > passed ? seen.delay - passed : 0;
            if (delay > HoldNoteMs && delay > expected + 1500)
            {
                bool moduleHold = false;
                {
                    std::lock_guard<std::mutex> holdGuard(moduleHoldLock);
                    auto const found = moduleHolds.find(guid);
                    moduleHold = found != moduleHolds.end() && int32(found->second - now) > 0;
                }
                auto const known = holdSetters.find(guid);
                if (!moduleHold && (known == holdSetters.end() || getMSTimeDiff(known->second.at, now) > 2000))
                    holdSetters[guid] = HoldSetter{ HoldContext(ai->GetBot()), delay, now };
            }
            seen = HoldSeen{ delay, now };
            auto [it, fresh] = holdWatched.try_emplace(guid, ai);
            if (!fresh && it->second == ai)
                return;
            it->second = ai;
        }
        for (int state = 0; state < int(BOT_STATE_MAX); ++state)
            if (Engine* engine = EnginePeek::Of(ai, state))
                engine->AddActionExecutionListener(new HoldWatch(ai, guid));
    }

    // No Water Walking, on itself or on its party: mod-playerbots' shaman casts it whenever it swims, and a character
    // that walks on the water cannot dive. The module's swims go through the water and its tasks dive to their targets
    // on the floor, so it took the aura off again, and the shaman cast it anew for a Fish Oil of the guild storage each
    // time (44 that day for three shamans of the test guild on "Clam Bait" in Desolace, whose crawlers live 55 to 70 yd
    // down; Mojowind rose 20 yd in 90 s on a swim to the shore and was stuck, 2026-11-26).
    class GuildWaterWalkingAction : public CastWaterWalkingAction
    {
    public:
        explicit GuildWaterWalkingAction(PlayerbotAI* botAI) : CastWaterWalkingAction(botAI) { }
        bool isUseful() override { return false; }
    };

    class GuildWaterWalkingOnPartyAction : public CastWaterWalkingOnPartyAction
    {
    public:
        explicit GuildWaterWalkingOnPartyAction(PlayerbotAI* botAI) : CastWaterWalkingOnPartyAction(botAI) { }
        bool isUseful() override { return false; }
    };

    // A paladin's Consecration only against several foes (the owner, 2026-11-14: [quote left out]): mod-playerbots' strategies cast it in every fight, against a single creature too, whatever the
    // spec. Foes in a fight within its eight yards, at least Fight.ConsecrationMinFoes of them (2); a tank holding
    // several keeps it.
    class GuildConsecrationAction : public CastConsecrationAction
    {
    public:
        explicit GuildConsecrationAction(PlayerbotAI* botAI) : CastConsecrationAction(botAI) { }

        bool isUseful() override
        {
            uint32 const wanted = sBotSettings.For(bot).consecrationMinFoes;
            if (wanted > 1)
            {
                constexpr float ConsecrationYards = 8.0f;
                std::list<Unit*> units;
                Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, ConsecrationYards);
                Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
                Cell::VisitObjects(bot, searcher, ConsecrationYards);
                uint32 foes = 0;
                for (Unit* unit : units)
                    if (unit->IsAlive() && unit->IsInCombat() && bot->IsValidAttackTarget(unit) && !unit->IsTotem() && ++foes >= wanted)
                        break;
                if (foes < wanted)
                {
                    // (Under GuildAdventure.Debug, once per half minute: a test sees the rule at work.)
                    if (GetSettings().debug && getMSTimeDiff(_noteAt, getMSTime()) >= 30 * IN_MILLISECONDS && bot->IsInCombat())
                    {
                        _noteAt = getMSTime();
                        LOG_INFO("module.ga.activity", "activity: {} does not cast Consecration: {} foe(s) in a fight within 8 yd "
                            "(from {})", bot->GetName(), foes, wanted);
                    }
                    return false;
                }
            }
            // (Nor while a creature in no fight stands in its reach: neutral ones too, which fight what hits them.)
            if (Creature* bystander = Escape::BystanderInReach(bot, 9.0f))
            {
                if (getMSTimeDiff(_noteAt, getMSTime()) >= 30 * IN_MILLISECONDS && bot->IsInCombat())
                {
                    _noteAt = getMSTime();
                    LOG_INFO("module.ga.activity", "activity: {} does not cast Consecration: {} (level {}) stands {:.0f} yd away "
                        "and is in no fight; it would draw it in", bot->GetName(), bystander->GetName(), uint32(bystander->GetLevel()),
                        bot->GetExactDist(bystander));
                }
                return false;
            }
            return CastConsecrationAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    // A paladin's Seal of Command chains its swings to creatures beside the target: not put on while one in no fight
    // stands there (Escape::StepSealOfCommand takes it off); the next seal of mod-playerbots' list is another one.
    class GuildSealOfCommandAction : public CastSealOfCommandAction
    {
    public:
        explicit GuildSealOfCommandAction(PlayerbotAI* botAI) : CastSealOfCommandAction(botAI) { }
        bool isUseful() override
        {
            return !(bot->IsInCombat() && Escape::BystanderInReach(bot, 5.0f)) && CastSealOfCommandAction::isUseful();
        }
    };

    // mod-playerbots' "flee" (its ranged combat strategy: a character that fights at range and has its foe in melee
    // reach) backs off five yards straight away from the target, again and again while the foe follows, and looks at
    // nothing behind it: a mage's fight drifted 22 to 27 yards that way into three more Kurzen of their camp, 22 to 29
    // seconds into a fight it had pulled alone, and it died (Mageyo, 2026-11-14, round 108). The same steps at the
    // same angles, but each looked at for creatures that are not in the fight yet (Escape::StepWakes); with none open
    // the character fights on where it stands.
    class GuildFleeAction : public FleeAction
    {
    public:
        explicit GuildFleeAction(PlayerbotAI* botAI) : FleeAction(botAI) { }

        bool isUseful() override
        {
            if (FightProfiles::PullRange(bot) > 0)
                return false;
            // Hunters have a 5 yd combat-range minimum on Auto Shot / ranged abilities (~8 yd center-to-center),
            // wider than upstream FleeAction::isUseful()'s IsWithinMeleeRange check (F-103a).
            if (bot->getClass() == CLASS_HUNTER)
            {
                if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
                    return false;
                Unit* target = AI_VALUE(Unit*, "current target");
                if (target && target->IsInWorld() && bot->IsWithinCombatRange(target, 5.5f))
                    return true;
            }
            return FleeAction::isUseful();
        }

        bool Execute(Event /*event*/) override
        {
            if (FightProfiles::PullRange(bot) > 0)
                return false;
            Unit* target = AI_VALUE(Unit*, "current target");
            if (!target)
                return false;
            float const distance = sPlayerbotAIConfig.FleeDistance;
            float const away = target->GetAngle(bot);
            Creature* blocker = nullptr;
            for (float delta = 0.0f; delta <= float(M_PI) / 2.0f + 0.01f; delta += float(M_PI) / 8.0f)
                for (float const sign : { 1.0f, -1.0f })
                {
                    if (delta == 0.0f && sign < 0.0f)
                        continue;
                    float const angle = away + sign * delta;
                    float x = bot->GetPositionX() + std::cos(angle) * distance;
                    float y = bot->GetPositionY() + std::sin(angle) * distance;
                    float z = bot->GetPositionZ();
                    bool const exact = bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(),
                        bot->GetPositionY(), bot->GetPositionZ(), x, y, z);
                    if (exact && std::fabs(z - bot->GetPositionZ()) > 3.0f)
                        continue; // never kite off ledges or through WMO floors (e.g. Scarlet Monastery z=18 -> z=0)
                    if (!exact)
                    {
                        x = bot->GetPositionX() + std::cos(angle) * distance;
                        y = bot->GetPositionY() + std::sin(angle) * distance;
                        z = bot->GetPositionZ();
                        // Inside WMO dungeons, skip unvalidated fallback coordinates that would push into voids/ledges.
                        if (bot->GetMap() && bot->GetMap()->IsDungeon())
                            continue;
                    }
                    if (IsSlimeSpot(bot, x, y, z))
                        continue;
                    Creature* wakes = nullptr;
                    if (Escape::StepWakes(bot, x, y, &wakes))
                    {
                        if (!blocker)
                            blocker = wakes;
                        continue;
                    }
                    if (MoveTo(target->GetMapId(), x, y, z, false, false, true, exact, MovementPriority::MOVEMENT_COMBAT,
                            false, true))
                        return true;
                }
            if (blocker && getMSTimeDiff(_noteAt, getMSTime()) >= 30 * IN_MILLISECONDS)
            {
                _noteAt = getMSTime();
                LOG_INFO("module.ga.activity", "activity: {} does not back away from {}: every way back leads toward {} "
                    "(level {}, {:.0f} yd away), which is not in the fight yet; it fights on where it stands",
                    bot->GetName(), target->GetName(), blocker->GetName(), blocker->GetLevel(), bot->GetExactDist(blocker));
            }
            return false;
        }

    private:
        uint32 _noteAt = 0;
    };

    // A mage's "blink back" turns its back on the target and blinks twenty yards: banned in dungeons/raids (blinking
    // backward pulls adjacent packs or clips into boss rooms) and outdoors whenever it would wake unpulled creatures.
    class GuildBlinkBackAction : public CastBlinkBackAction
    {
    public:
        explicit GuildBlinkBackAction(PlayerbotAI* botAI) : CastBlinkBackAction(botAI) { }

        bool isUseful() override
        {
            if (bot && bot->GetMap() && bot->GetMap()->IsDungeon())
                return false;
            if (FightProfiles::PullRange(bot) > 0)
                return false;
            if (Unit* target = AI_VALUE(Unit*, "current target"))
            {
                float const angle = target->GetAngle(bot);
                for (float const yards : { 10.0f, 20.0f })
                    if (Escape::StepWakes(bot, bot->GetPositionX() + std::cos(angle) * yards,
                            bot->GetPositionY() + std::sin(angle) * yards))
                        return false;
            }
            return CastBlinkBackAction::isUseful();
        }
    };

    // A mage's area spells not where they would hit a creature far above it that is not in the fight yet
    // (Escape::StrongBystanderWithin). Twilight Marauder Morna, a level-60 elite of 3.45 times the health and 4.6 times
    // the damage on a long round through Silithus, is flagged a civilian: she attacks nothing by herself and helps
    // nobody, but she fights what hits her. A level-60 mage's fights drew her in twice in three hours ("3 foes at
    // once (Twilight Marauder Morna level 60)", once "it was attacked" on a walk), and it died of the second, round 192.
    enum class AreaAt : uint8 { Self, Front, Target };
    bool AreaHitsBystander(Player* bot, Unit* target, AreaAt at, float yards, char const* spell, uint32& noteAt)
    {
        float x = bot->GetPositionX();
        float y = bot->GetPositionY();
        if (at == AreaAt::Target)
        {
            if (!target)
                return false;
            x = target->GetPositionX();
            y = target->GetPositionY();
        }
        Creature* bystander = Escape::StrongBystanderWithin(bot, x, y, yards);
        // (A cone reaches what stands in front of the mage; a quarter circle to either side of its facing to spare.)
        if (bystander && at == AreaAt::Front && !bot->HasInArc(float(M_PI), bystander))
            bystander = nullptr;
        if (!bystander)
            return false;
        if (getMSTimeDiff(noteAt, getMSTime()) >= 30 * IN_MILLISECONDS)
        {
            noteAt = getMSTime();
            LOG_INFO("module.ga.activity", "activity: {} does not cast {}: {} (level {}{}) stands {:.0f} yd from where it would "
                "land and is not in the fight; the spell would draw it in", bot->GetName(), spell, bystander->GetName(),
                uint32(bystander->GetLevel()), bystander->isElite() ? " elite" : "", bystander->GetExactDist2d(x, y));
        }
        return true;
    }

    // A shaman's Fire Nova not while a creature that is in no fight stands within its 10 yd of the fire totem it bursts
    // from (12 yd: the creature's size): mod-playerbots' enhancement shaman casts it whenever its foe is in melee, and its
    // flames hit neutral creatures too. Rhazko (23, enhancement) fought one creature beside four kodos of the Barrens
    // (neutral, standing 7-18 yd from its target, no call for help between them); two seconds later all four were on it
    // and it died, round 243.
    class GuildFireNovaAction : public CastFireNovaAction
    {
    public:
        explicit GuildFireNovaAction(PlayerbotAI* botAI) : CastFireNovaAction(botAI) { }
        bool isUseful() override
        {
            Creature* totem = bot->GetMap()->GetCreature(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE]);
            // Not against a single foe: mod-playerbots' enhancement shaman casts it whenever a foe is in its melee reach
            // (its aoe strategy's trigger "enemy within melee"), and each cast costs 22 % of its base mana. Thrakgar
            // (34) spent 60-70 % of its mana on one creature of its level, and on a Lashtail Raptor (36) all of it in 44 s;
            // it died with the raptor at 5 % and nothing left to heal itself with, round 256 (as Consecration, DQ19).
            {
                constexpr uint32 FireNovaMinFoes = 2;
                constexpr float FireNovaYards = 10.0f;
                WorldObject const* centre = totem ? static_cast<WorldObject const*>(totem) : static_cast<WorldObject const*>(bot);
                std::list<Unit*> units;
                Acore::AnyUnfriendlyUnitInObjectRangeCheck check(centre, bot, FireNovaYards + 2.0f);
                Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(centre, units, check);
                Cell::VisitObjects(centre, searcher, FireNovaYards + 2.0f);
                uint32 foes = 0;
                for (Unit* unit : units)
                    if (unit->IsAlive() && unit->IsInCombat() && bot->IsValidAttackTarget(unit) && !unit->IsTotem() &&
                        ++foes >= FireNovaMinFoes)
                        break;
                if (foes < FireNovaMinFoes)
                {
                    if (GetSettings().debug && getMSTimeDiff(_foesNoteAt, getMSTime()) >= 30 * IN_MILLISECONDS && bot->IsInCombat())
                    {
                        _foesNoteAt = getMSTime();
                        LOG_INFO("module.ga.activity", "activity: {} does not cast Fire Nova: {} foe(s) in a fight within 10 yd of "
                            "its {} (from {})", bot->GetName(), foes, totem ? "fire totem" : "place", FireNovaMinFoes);
                    }
                    return false;
                }
            }
            if (totem)
                if (Creature* bystander = Escape::BystanderWithin(bot, totem->GetPositionX(), totem->GetPositionY(), 12.0f))
                {
                    if (getMSTimeDiff(_noteAt, getMSTime()) >= 30 * IN_MILLISECONDS)
                    {
                        _noteAt = getMSTime();
                        LOG_INFO("module.ga.activity", "activity: {} does not cast Fire Nova: {} (level {}{}) stands {:.0f} yd from its "
                            "{} and is in no fight; the flames would draw it in", bot->GetName(), bystander->GetName(),
                            uint32(bystander->GetLevel()), bystander->IsHostileTo(bot) ? "" : ", neutral",
                            bystander->GetExactDist2d(totem), totem->GetName());
                    }
                    return false;
                }
            return CastFireNovaAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
        uint32 _foesNoteAt = 0;
    };

    // A shaman's Call of the Elements not in the open world: there it sets one Searing Totem (BotDriver::KeepTotems), but
    // mod-playerbots' enhancement strategy casts Call of the Elements at the start of every fight in melee, which sets
    // every totem of its bar (Strength of Earth, Healing Stream, Searing: 20 % of its base mana at once). On the j5
    // instance a level-32 shaman cast it 128 times and Fire Nova 338 times in about 1200 fights of two days, 1108 of them
    // against one creature (its mana fell from 30 % to 1 % in three seconds). In a dungeon or a battleground its
    // talents' totems stay.
    class GuildCallOfTheElementsAction : public CastCallOfTheElementsAction
    {
    public:
        explicit GuildCallOfTheElementsAction(PlayerbotAI* botAI) : CastCallOfTheElementsAction(botAI) { }
        bool isUseful() override
        {
            Map const* map = bot->FindMap();
            if (map && !map->IsDungeon() && !map->IsBattlegroundOrArena())
            {
                if (GetSettings().debug && getMSTimeDiff(_noteAt, getMSTime()) >= 30 * IN_MILLISECONDS && bot->IsInCombat())
                {
                    _noteAt = getMSTime();
                    LOG_INFO("module.ga.activity", "activity: {} does not cast Call of the Elements: in the open world it sets "
                        "one Searing Totem", bot->GetName());
                }
                return false;
            }
            return CastCallOfTheElementsAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    class GuildFrostNovaAction : public CastFrostNovaAction
    {
    public:
        explicit GuildFrostNovaAction(PlayerbotAI* botAI) : CastFrostNovaAction(botAI) { }
        bool isUseful() override
        {
            return !AreaHitsBystander(bot, nullptr, AreaAt::Self, 12.0f, "Frost Nova", _noteAt) && CastFrostNovaAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    class GuildConeOfColdAction : public CastConeOfColdAction
    {
    public:
        explicit GuildConeOfColdAction(PlayerbotAI* botAI) : CastConeOfColdAction(botAI) { }
        bool isUseful() override
        {
            return !AreaHitsBystander(bot, nullptr, AreaAt::Front, 12.0f, "Cone of Cold", _noteAt) && CastConeOfColdAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    class GuildBlizzardAction : public CastBlizzardAction
    {
    public:
        explicit GuildBlizzardAction(PlayerbotAI* botAI) : CastBlizzardAction(botAI) { }
        bool isUseful() override
        {
            return !AreaHitsBystander(bot, AI_VALUE(Unit*, "current target"), AreaAt::Target, 10.0f, "Blizzard", _noteAt) &&
                CastBlizzardAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    class GuildFlamestrikeAction : public CastFlamestrikeAction
    {
    public:
        explicit GuildFlamestrikeAction(PlayerbotAI* botAI) : CastFlamestrikeAction(botAI) { }
        bool isUseful() override
        {
            return !AreaHitsBystander(bot, AI_VALUE(Unit*, "current target"), AreaAt::Target, 10.0f, "Flamestrike", _noteAt) &&
                CastFlamestrikeAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    // A hunter's Multi-Shot (it jumps to creatures beside its target), Volley (an area at the target) and Explosive Trap
    // (an area at its feet) not while a creature in no fight stands in their reach: neutral ones too, which fight what
    // hits them, and a formation comes with its member. The rule of Fire Nova (round 243) and Seal of Command (round 242)
    // for a hunter's area shots; the test guild's hunters fight among Arathi's neutral ogres and the Barrens' kodos.
    bool HunterAreaHitsBystander(Player* bot, float x, float y, float yards, char const* spell, uint32& noteAt)
    {
        Creature* bystander = Escape::BystanderWithin(bot, x, y, yards);
        if (!bystander)
            return false;
        if (getMSTimeDiff(noteAt, getMSTime()) >= 30 * IN_MILLISECONDS)
        {
            noteAt = getMSTime();
            LOG_INFO("module.ga.activity", "activity: {} does not cast {}: {} (level {}{}) stands {:.0f} yd from where it would hit "
                "and is in no fight; it would draw it in", bot->GetName(), spell, bystander->GetName(), uint32(bystander->GetLevel()),
                bystander->IsHostileTo(bot) ? "" : ", neutral", bystander->GetExactDist2d(x, y));
        }
        return true;
    }

    class GuildMultiShotAction : public CastMultiShotAction
    {
    public:
        explicit GuildMultiShotAction(PlayerbotAI* botAI) : CastMultiShotAction(botAI) { }
        bool isUseful() override
        {
            Unit* target = AI_VALUE(Unit*, "current target");
            return !(target && HunterAreaHitsBystander(bot, target->GetPositionX(), target->GetPositionY(), 12.0f, "Multi-Shot",
                _noteAt)) && CastMultiShotAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    class GuildVolleyAction : public CastVolleyAction
    {
    public:
        explicit GuildVolleyAction(PlayerbotAI* botAI) : CastVolleyAction(botAI) { }
        bool isUseful() override
        {
            Unit* target = AI_VALUE(Unit*, "current target");
            return !(target && HunterAreaHitsBystander(bot, target->GetPositionX(), target->GetPositionY(), 12.0f, "Volley", _noteAt)) &&
                CastVolleyAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    class GuildExplosiveTrapAction : public CastExplosiveTrapAction
    {
    public:
        explicit GuildExplosiveTrapAction(PlayerbotAI* botAI) : CastExplosiveTrapAction(botAI) { }
        bool isUseful() override
        {
            return !HunterAreaHitsBystander(bot, bot->GetPositionX(), bot->GetPositionY(), 12.0f, "Explosive Trap", _noteAt) &&
                CastExplosiveTrapAction::isUseful();
        }

    private:
        uint32 _noteAt = 0;
    };

    // Phase 4: Enemy-pet -> owner redirect helper. Returns the live, attackable, in-LOS owner within 45 yd when
    // `unit` is an enemy pet/minion, so bots kill the enemy Hunter/Warlock rather than wasting DPS on its pet.
    Unit* ResolveEnemyPetOwner(Player* self, Unit* unit)
    {
        if (!self || !unit || !unit->IsInWorld() || !unit->IsAlive())
            return nullptr;
        if (!unit->IsPet() && !unit->IsSummon())
            return nullptr;
        Unit* owner = unit->GetCharmerOrOwner();
        if (!owner || owner == unit || !owner->IsAlive() || !owner->IsInWorld() || !owner->IsInCombat())
            return nullptr;
        if (!self->IsValidAttackTarget(owner) || !self->IsWithinLOSInMap(owner))
            return nullptr;
        if (owner->HasBreakableByDamageCrowdControlAura() || self->GetDistance(owner) > 45.0f)
            return nullptr;
        return owner;
    }

    // Estimated seconds to kill `foe` (run-up time to combat reach + remaining HP kill time), used for target-switch
    // hysteresis so melee/ranged bots finish an in-reach target instead of chasing a distant mob at similar HP.
    float EstimateTargetTtk(Player* self, Unit* foe)
    {
        float const reach = BotDriver::FightsInMelee(self) ? 5.0f : BotDriver::StandRange(self);
        float const dist = self->GetDistance(foe);
        float const travel = std::max(0.0f, dist - reach) / 7.0f;
        float const kill = (foe->GetHealthPct() / 100.0f) * 6.0f;
        return travel + kill;
    }

    bool IsBotHardCrowdControlled(Player const* bot)
    {
        if (!bot)
            return false;
        return bot->HasUnitState(UNIT_STATE_FLEEING | UNIT_STATE_CONFUSED | UNIT_STATE_STUNNED) ||
            bot->HasAuraType(SPELL_AURA_MOD_FEAR) || bot->HasAuraType(SPELL_AURA_MOD_CHARM);
    }

    // Keep defensive charges for the dungeon tank's damage check. Still allow
    // the stock action to use an unrelated trinket in the other slot.
    bool ReserveTankTrinket(Player const* bot, Item const* item)
    {
        return TankTrinkets::DefensiveUse(item->GetEntry()) && bot->GetMap()->IsDungeon() &&
            sStatWeights.GetRoleMode(bot->GetGUID()) == uint8(DungeonRole::Tank);
    }

    class GuildTrinketAction : public UseTrinketAction
    {
    public:
        using UseTrinketAction::UseTrinketAction;

        bool isUseful() override
        {
            if (!bot || IsBotHardCrowdControlled(bot) || !UseTrinketAction::isUseful())
                return false;
            for (uint8 slot : { EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 })
                if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); item && !ReserveTankTrinket(bot, item))
                    for (auto const& spell : item->GetTemplate()->Spells)
                        if (spell.SpellId && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE && !bot->HasSpellCooldown(spell.SpellId))
                            return true;
            return false;
        }

        bool Execute(Event) override
        {
            for (uint8 slot : { EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 })
                if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); item && !ReserveTankTrinket(bot, item) && UseTrinket(item))
                    return true;
            return false;
        }
    };

    // Replaces mod-playerbots' TogglePetSpellAutoCastAction so mod-playerbots never re-enables Growl/Torment/Suffering
    // inside groups/dungeons/raids (routes through centralized PetController::SyncAutocast).
    class GuildTogglePetSpellAction : public Action
    {
    public:
        explicit GuildTogglePetSpellAction(PlayerbotAI* botAI) : Action(botAI, "toggle pet spell") { }

        bool isUseful() override
        {
            return bot && bot->GetPet() && bot->GetPet()->IsAlive();
        }

        bool Execute(Event /*event*/) override
        {
            if (!bot)
                return false;
            Pet* pet = bot->GetPet();
            if (!pet || !pet->IsAlive())
                return false;
            bool const inGroup = bot->GetGroup() != nullptr || (bot->FindMap() && bot->FindMap()->IsDungeon());
            return GuildAdventure::PetController::SyncAutocast(bot, pet, inGroup, true);
        }
    };

    enum class CombatGuardKind : uint8
    {
        OffensiveRacial,
        WarStomp
    };

    // Suppress offensive racials while hard-CC'd and keep Tauren Druids from shifting out for War Stomp.
    class GuildGuardedAction : public Action
    {
    public:
        GuildGuardedAction(PlayerbotAI* botAI, Action* inner, CombatGuardKind kind)
            : Action(botAI, inner ? inner->getName() : "guarded"), _inner(inner), _kind(kind) { }

        bool isUseful() override
        {
            if (!_inner || !bot)
                return false;
            if (IsBotHardCrowdControlled(bot))
                return false;
            if (_kind == CombatGuardKind::OffensiveRacial || _kind == CombatGuardKind::WarStomp)
            {
                if (!sBotSettings.IsOn(bot, GuildAdventure::Setting::FightRacials))
                    return false;
                if (_kind == CombatGuardKind::WarStomp && bot->GetShapeshiftForm() != FORM_NONE)
                    return false;
            }
            return _inner->isUseful();
        }

        bool isPossible() override { return _inner && _inner->isPossible(); }
        bool Execute(Event event) override { return _inner && _inner->Execute(event); }
        std::vector<NextAction> getPrerequisites() override { return _inner ? _inner->getPrerequisites() : std::vector<NextAction>{}; }
        std::vector<NextAction> getAlternatives() override { return _inner ? _inner->getAlternatives() : std::vector<NextAction>{}; }
        std::vector<NextAction> getContinuers() override { return _inner ? _inner->getContinuers() : std::vector<NextAction>{}; }
        ActionThreatType getThreatType() override { return _inner ? _inner->getThreatType() : ActionThreatType::None; }
        bool isUsefulWithoutControl() override { return false; }
        Unit* GetTarget() override { return _inner ? _inner->GetTarget() : Action::GetTarget(); }
        Value<Unit*>* GetTargetValue() override { return _inner ? _inner->GetTargetValue() : Action::GetTargetValue(); }
        std::string const GetTargetName() override { return _inner ? _inner->GetTargetName() : Action::GetTargetName(); }

    private:
        Action* _inner;
        CombatGuardKind _kind;
    };

    // Combat target-switching hysteresis & enemy-pet -> owner redirect (P1.1 / Phase 4): once a bot is fighting a valid,
    // reachable, un-CC'd target in combat, keep it unless the candidate's estimated TTK (travel + remaining HP) is at
    // least 20% faster, the candidate is casting while the current target is not, or the current target is an enemy pet
    // whose owner is alive and attackable. Also blocks switching FROM a real target TO an enemy pet whose owner lives.
    // Urgent raid encounter adds (some spawn REACT_PASSIVE / not-in-combat until struck, e.g. AQ20 Hive'Zara Larva
    // 15555, Naxx Maexxna Web Wrap 16486, ZG Brain Wash Totem 15112 / Powerful Healing Ward 14987, AQ40 Giant Eye /
    // Flesh Tentacles 15630 / 15802, BWL Nefarian Corrupted Totems 14662..14666): never drop or switch off them.
    bool IsUrgentRaidAddEntry(uint32 entry)
    {
        switch (entry)
        {
            case 15555: // Hive'Zara Larva (AQ20 Ayamiss)
            case 15667: // Glob of Viscidus (AQ40 — passive moving globs, lock assigned glob until dead)
            case 15112: // Brain Wash Totem (ZG Jin'do)
            case 14987: // Powerful Healing Ward (ZG Jin'do)
            case 16486: // Web Wrap (Naxx Maexxna)
            case 15630: // Giant Eye Tentacle (AQ40 C'Thun)
            case 15802: // Flesh Tentacle (AQ40 C'Thun)
            case 14662: // Corrupted Fire Nova Totem (BWL Nefarian)
            case 14663: // Corrupted Stoneskin Totem (BWL Nefarian)
            case 14664: // Corrupted Healing Stream Totem (BWL Nefarian)
            case 14666: // Corrupted Windfury Totem (BWL Nefarian)
                return true;
            default:
                return false;
        }
    }

    template<class Base>
    class GuildStableTargetAction : public Base
    {
    public:
        explicit GuildStableTargetAction(PlayerbotAI* botAI) : Base(botAI) { }

        bool isUseful() override
        {
            Player* self = this->bot;
            PlayerbotAI* ai = this->botAI;
            if (self && ai && self->IsInCombat())
            {
                // Hold target switches while a next-swing spell (Heroic Strike, Cleave, Maul, Raptor Strike) is queued
                // on a live in-range victim, since switching targets cancels the queued swing as Interrupted.
                if (self->GetCurrentSpell(CURRENT_MELEE_SPELL))
                    if (Unit* victim = self->GetVictim(); victim && victim->IsAlive() && self->IsWithinMeleeRange(victim))
                        return false;
                Map const* map = self->FindMap();
                bool const dungeonTank = map && map->IsDungeon() && ai->HasStrategy("tank", BOT_STATE_COMBAT);
                if (!dungeonTank)
                {
                    AiObjectContext* ctx = ai->GetAiObjectContext();
                    Unit* cur = ctx ? ctx->GetValue<Unit*>("current target")->Get() : nullptr;
                    // On Onyxia Phase 2 (map 249, airborne), never let a ranged DPS switch off live airborne Onyxia
                    // onto Onyxian Whelps (even during brief ceiling LOS flickers).
                    if (map && map->GetId() == 249 && !BotDriver::FightsInMelee(self) &&
                        cur && cur->IsAlive() && cur->IsInWorld() && cur->IsInCombat() &&
                        cur->ToCreature() && cur->GetEntry() == 10184 &&
                        (cur->IsFlying() || cur->GetPositionZ() > -72.0f))
                        return false;
                    // Urgent raid mechanic adds (incl. REACT_PASSIVE adds like AQ20 Hive'Zara Larva 15555 that are NOT
                    // IsInCombat() yet while crawling to the altar): check BEFORE the IsInCombat() gate so bots never
                    // flip back onto bosses/swarmers before tagging and killing them!
                    if (cur && cur->IsAlive() && cur->IsInWorld() && self->IsValidAttackTarget(cur) &&
                        !cur->HasBreakableByDamageCrowdControlAura())
                    {
                        if (Creature const* curCr = cur->ToCreature())
                        {
                            uint32 const ce = curCr->GetEntry();
                            if ((ce == 14986 && self->HasAura(24306)) || IsUrgentRaidAddEntry(ce))
                            {
                                auto* candVal = ctx->GetValue<Unit*>(this->GetTargetName());
                                Unit* cand = candVal ? candVal->Get() : nullptr;
                                uint32 const candEntry = (cand && cand->ToCreature()) ? cand->ToCreature()->GetEntry() : 0;
                                if (!cand || cand == cur ||
                                    (!IsUrgentRaidAddEntry(candEntry) && !(candEntry == 14986 && self->HasAura(24306))))
                                    return false;
                            }
                        }
                    }
                    if (cur && cur->IsAlive() && cur->IsInWorld() && cur->IsInCombat() &&
                        self->IsValidAttackTarget(cur) && self->IsWithinLOSInMap(cur) &&
                        !cur->HasBreakableByDamageCrowdControlAura())
                    {
                        bool const curIsEnemyPet = ResolveEnemyPetOwner(self, cur) != nullptr;
                        auto* candVal = ctx->GetValue<Unit*>(this->GetTargetName());
                        Unit* cand = candVal ? candVal->Get() : nullptr;
                        if (cand && cand != cur && cand->IsAlive())
                        {
                            if (Creature const* curCr = cur->ToCreature())
                            {
                                uint32 const ce = curCr->GetEntry();
                                // Keep ranged DPS locked onto airborne raid bosses (Onyxia P2 / Ayamiss P1) instead of
                                // drifting back onto endless swarm adds (Whelps 11262 / Swarmers 15546 / Feeders 15333),
                                // while still allowing switches onto urgent Tier-3 adds / Hornets.
                                if (!BotDriver::FightsInMelee(self) &&
                                    ((ce == 10184 && (curCr->IsFlying() || curCr->GetPositionZ() > -72.0f)) ||
                                     (ce == 15369 && (curCr->IsFlying() || curCr->GetPositionZ() > 36.0f || curCr->GetHealthPct() > 70.0f))))
                                {
                                    uint32 const candEntry = cand->ToCreature() ? cand->ToCreature()->GetEntry() : 0;
                                    if (!IsUrgentRaidAddEntry(candEntry) && candEntry != 15934)
                                        return false;
                                }
                            }
                            // Never switch from a real foe onto an enemy pet whose owner is alive.
                            if (!curIsEnemyPet && ResolveEnemyPetOwner(self, cand) != nullptr)
                                return false;
                            // Always allow switching off an enemy pet onto its owner or another real target.
                            if (!curIsEnemyPet)
                            {
                                bool const inReach = BotDriver::FightsInMelee(self) ?
                                    self->IsWithinMeleeRange(cur) :
                                    (self->GetDistance(cur) <= BotDriver::StandRange(self) + 5.0f);
                                bool const urgentCast = cand->IsNonMeleeSpellCast(false) && !cur->IsNonMeleeSpellCast(false);
                                float const curTtk = EstimateTargetTtk(self, cur);
                                float const candTtk = EstimateTargetTtk(self, cand);
                                if (inReach && !urgentCast && candTtk >= curTtk * 0.80f)
                                    return false;
                            }
                        }
                    }
                }
            }
            return Base::isUseful();
        }
    };

    // Pull-range overrides for fight profiles: when a profile specifies a custom pull range (5..40 yd), approach only
    // to that range and suppress kiting/backpedaling triggers if the enemy closes in.
    float EffectivePullDistance(Player* bot, PlayerbotAI* botAI, bool isMelee)
    {
        if (uint8 const custom = FightProfiles::PullRange(bot); custom > 0)
            return custom <= FightProfiles::MinPullRange ? sPlayerbotAIConfig.MeleeDistance : float(custom);
        return isMelee ? sPlayerbotAIConfig.MeleeDistance : botAI->GetRange("spell");
    }

    class GuildReachSpellAction : public ReachSpellAction
    {
    public:
        explicit GuildReachSpellAction(PlayerbotAI* botAI) : ReachSpellAction(botAI) { }

        bool isUseful() override
        {
            distance = EffectivePullDistance(bot, botAI, false);
            if (bot)
            {
                if (Unit* target = AI_VALUE(Unit*, "current target");
                    target && target->IsAlive() && target->GetMap() == bot->GetMap() &&
                    (target->IsFlying() || target->GetPositionZ() - bot->GetPositionZ() > 8.0f))
                {
                    // Airborne boss/target (e.g. Onyxia P2, Ayamiss P1, Sapphiron air): if already inside 3D spell
                    // combat range (using >= 28.5 yd floor so short-range profile pull overrides do not stall casters)
                    // or already standing directly beneath the target (<= 8 yd 2D), do not enter reach-spell loop.
                    float const effDist = std::max(distance, 28.5f);
                    if (bot->IsWithinCombatRange(target, effDist) || bot->GetExactDist2d(target) <= 8.0f)
                        return false;
                    return !botAI->HasStrategy("stay", botAI->GetState()) &&
                        bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) == nullptr;
                }
            }
            return ReachSpellAction::isUseful();
        }

        bool Execute(Event event) override
        {
            distance = EffectivePullDistance(bot, botAI, false);
            // Systemic airborne-target ground projection: stock ReachCombatTo() passes target->GetPositionZ() (30 yd
            // in mid-air!) into PathGenerator & MoveTo, causing GroundGuard to reject every step forever. Project
            // (targetX, targetY) onto walkable ground underneath so ranged bots smoothly close into 3D spell range.
            if (bot)
            {
                if (Unit* target = AI_VALUE(Unit*, "current target");
                    target && target->IsAlive() && target->IsInWorld() && target->GetMap() == bot->GetMap() &&
                    (target->IsFlying() || target->GetPositionZ() - bot->GetPositionZ() > 8.0f))
                {
                    if (bot->isMoving() || bot->IsNonMeleeSpellCast(false) ||
                        bot->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING | UNIT_STATE_CONTROLLED))
                        return false;
                    float gx = target->GetPositionX();
                    float gy = target->GetPositionY();
                    if (bot->GetMapId() == 249) // Onyxia's Lair: flat cavern floor (wide Y in [-243,-187] east of X=-24)
                    {
                        gx = std::clamp(gx, -54.0f, 15.0f);
                        gy = gx >= -24.0f ? std::clamp(gy, -243.0f, -187.0f) : std::clamp(gy, -233.0f, -197.0f);
                    }
                    Map* map = bot->GetMap();
                    float const probeZ = bot->GetMapId() == 249
                        ? std::min(bot->GetPositionZ() + 4.0f, -76.0f)
                        : std::min(bot->GetPositionZ() + 6.0f, target->GetPositionZ() - 1.0f);
                    float gz = map->GetHeight(bot->GetPhaseMask(), gx, gy, probeZ, true, 30.0f);
                    if (gz <= INVALID_HEIGHT)
                        gz = bot->GetPositionZ();
                    float const dz = std::max(0.0f, target->GetPositionZ() - gz);
                    float const effRange = std::max(distance, 28.5f) + bot->GetCombatReach() + target->GetCombatReach() - 3.0f;
                    float const maxHoriz = effRange > dz ? std::sqrt(effRange * effRange - dz * dz) : 4.0f;
                    float const want2d = std::clamp(maxHoriz * 0.70f, 4.0f, 15.0f);
                    // Spread deterministically around the target's ground projection so Fireball/AoE does not stack bots.
                    float const baseAng = std::atan2(bot->GetPositionY() - gy, bot->GetPositionX() - gx);
                    float const spreadAng = baseAng + (float(int32(bot->GetGUID().GetCounter() % 7) - 3) * 0.18f);
                    auto tryGroundPoint = [&](float tx, float ty) -> bool
                    {
                        if (bot->GetMapId() == 249)
                        {
                            tx = std::clamp(tx, -54.0f, 15.0f);
                            ty = tx >= -24.0f ? std::clamp(ty, -243.0f, -187.0f) : std::clamp(ty, -233.0f, -197.0f);
                            if (GameObject* egg = bot->FindNearestGameObject(176511, 35.0f, true);
                                egg && egg->getLootState() == GO_READY && egg->GetExactDist2d(tx, ty) < 14.0f)
                                return false;
                        }
                        float tz = map->GetHeight(bot->GetPhaseMask(), tx, ty, probeZ, true, 30.0f);
                        if (tz <= INVALID_HEIGHT || std::fabs(tz - bot->GetPositionZ()) > 18.0f)
                            return false;
                        PathGenerator path(bot);
                        path.CalculatePath(tx, ty, tz, false);
                        if (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_INCOMPLETE | PATHFIND_FARFROMPOLY_START | PATHFIND_FARFROMPOLY_END))
                            return false;
                        if (sGroundGuard.WouldCancel(bot, tx, ty, tz))
                            return false;
                        bot->GetMotionMaster()->Clear();
                        bot->GetMotionMaster()->MovePoint(0, tx, ty, tz, FORCED_MOVEMENT_RUN);
                        return true;
                    };
                    if (tryGroundPoint(gx + want2d * std::cos(spreadAng), gy + want2d * std::sin(spreadAng)))
                        return true;
                    if (tryGroundPoint(gx, gy))
                        return true;
                    return false;
                }
            }
            return ReachSpellAction::Execute(event);
        }
    };

    // Hazard-aware replacement for mod-playerbots' AvoidAoeAction: fixes the upstream lastMoveTimer/TellWhenAvoidAoe
    // throttle bug, avoids ALL active & remembered hazards at once (DynamicObjects, Traps, PERSISTENT_AREA_AURA trigger
    // NPCs like Viscidus Toxic Slimes, and active channeled self-AoEs), and never returns false after moving.
    class GuildAvoidAoeAction : public AvoidAoeAction
    {
    public:
        explicit GuildAvoidAoeAction(PlayerbotAI* botAI) : AvoidAoeAction(botAI, 1000) { }

        bool isUseful() override
        {
            if (!bot || !bot->IsAlive() || bot->HasSpiritOfRedemptionAura() || bot->IsInFlight() ||
                bot->GetTransport() || bot->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING))
                return false;
            // (Where a raid's step has a place for everybody, that step knows the clouds as well.)
            if (BotDriver::DungeonCombatHold hold; BotDriver::GetDungeonCombatHold(bot, hold) && hold.givenPlace)
                return false;
            uint32 const now = getMSTime();
            if (_lastMoveAt && getMSTimeDiff(_lastMoveAt, now) < 800)
                return false;
            _hazards = BotDriver::CollectCombatHazards(bot, 35.0f);
            if (_hazards.empty())
                return false;
            return BotDriver::IsPointInCombatHazard(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), _hazards, 1.0f);
        }

        bool Execute(Event /*event*/) override
        {
            if (_hazards.empty())
                _hazards = BotDriver::CollectCombatHazards(bot, 35.0f);
            if (_hazards.empty() || !BotDriver::IsPointInCombatHazard(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), _hazards, 1.0f))
                return false;
            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
            bool const packTank = bot->IsInCombat() && bot->GetMap()->IsDungeon() &&
                bot->getAttackers().size() >= 2 && sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Tank;
            if (packTank && bot->isMoving() && bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE &&
                bot->GetMotionMaster()->GetDestination(sx, sy, sz) &&
                !BotDriver::IsPointInCombatHazard(sx, sy, sz, _hazards, 1.5f))
                return false;
            if (!BotDriver::FindSafeSpotFromHazards(bot, _hazards, sx, sy, sz, 2.0f))
                return false;
            _lastMoveAt = std::max<uint32>(getMSTime(), 1);
            if (packTank)
                BotDriver::MoveClearOfHazard(bot, sx, sy, sz, true);
            else if (PlayerbotAI::IsTank(bot) && bot->IsInCombat())
                BotDriver::MoveTankFacing(bot, AI_VALUE(Unit*, "current target"), sx, sy, sz);
            else
            {
                bot->GetMotionMaster()->Clear();
                bot->GetMotionMaster()->MovePoint(0, sx, sy, sz, FORCED_MOVEMENT_RUN);
            }
            return true;
        }

    private:
        uint32 _lastMoveAt = 0;
        std::vector<BotDriver::CombatHazard> _hazards;
    };

    class GuildSetBehindAction : public SetBehindTargetAction
    {
    public:
        explicit GuildSetBehindAction(PlayerbotAI* botAI) : SetBehindTargetAction(botAI) { }

        bool isUseful() override
        {
            if (!SetBehindTargetAction::isUseful())
                return false;
            if (!bot || !bot->IsInCombat())
                return true;
            if (BotDriver::IsTankHazardDragging(bot->GetGUID()))
                return false;
            Unit* target = AI_VALUE(Unit*, "current target");
            if (!target || !target->IsAlive())
                return false;
            std::vector<BotDriver::CombatHazard> const hazards = BotDriver::CollectCombatHazards(bot, 30.0f);
            if (hazards.empty())
                return true;
            float const behindAngle = target->GetOrientation() + float(M_PI);
            float const dist = std::max(2.0f, target->GetCombatReach() + 1.5f);
            float const bx = target->GetPositionX() + std::cos(behindAngle) * dist;
            float const by = target->GetPositionY() + std::sin(behindAngle) * dist;
            if (BotDriver::IsPointInCombatHazard(bx, by, target->GetPositionZ(), hazards, 1.5f))
                return false;
            return true;
        }
    };

    class GuildReachMeleeAction : public ReachMeleeAction
    {
    public:
        explicit GuildReachMeleeAction(PlayerbotAI* botAI) : ReachMeleeAction(botAI) { }

        bool isUseful() override
        {
            distance = EffectivePullDistance(bot, botAI, true);
            _hasSafeSpot = false;
            if (bot && BotDriver::IsTankHazardDragging(bot->GetGUID()))
                return false;
            if (bot && bot->GetMap() && bot->GetMap()->IsDungeon())
            {
                BotDriver::DungeonCombatHold hold;
                if (BotDriver::GetDungeonCombatHold(bot, hold) && hold.avoidBossSphere && hold.bossSafeRadius > 0.0f)
                    if (Unit* target = AI_VALUE(Unit*, "current target"))
                        if (target->GetExactDist(hold.bossX, hold.bossY, hold.bossZ) < hold.bossSafeRadius)
                            return false;
            }
            if (!ReachMeleeAction::isUseful())
                return false;
            if (bot && bot->IsInCombat())
            {
                Unit* target = AI_VALUE(Unit*, "current target");
                if (target && target->IsAlive())
                {
                    // Onyxia's Lair (map 249): never walk melee/tanks toward a target standing in the west egg zones
                    // or within 14 yd of an armed Onyxia Egg (176511); wait on the clean center floor for Whelps to come out.
                    if (bot->GetMapId() == 249)
                    {
                        float const tx = target->GetPositionX();
                        float const ty = target->GetPositionY();
                        if (tx < -56.0f || (tx <= -24.0f && (ty > -194.0f || ty < -236.0f)) ||
                            ty > -182.0f || ty < -246.0f)
                            return false;
                        if (GameObject* egg = target->FindNearestGameObject(176511, 14.0f, true);
                            egg && egg->getLootState() == GO_READY)
                            return false;
                    }
                    std::vector<BotDriver::CombatHazard> const hazards = BotDriver::CollectCombatHazards(bot, 35.0f);
                    if (!hazards.empty())
                    {
                        bool targetHazardous = BotDriver::IsPointInCombatHazard(target->GetPositionX(), target->GetPositionY(),
                            target->GetPositionZ(), hazards, 1.5f);
                        bool pathHazardous = false;
                        for (BotDriver::CombatHazard const& h : hazards)
                            if (SegmentHitsHazard2d(bot->GetPositionX(), bot->GetPositionY(),
                                    target->GetPositionX(), target->GetPositionY(), bot->GetPositionZ(), h, 1.0f))
                            {
                                pathHazardous = true;
                                break;
                            }
                        if (targetHazardous || pathHazardous)
                        {
                            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                            if (BotDriver::FindSafeMeleeSpot(bot, target, hazards, sx, sy, sz, 1.5f))
                            {
                                _hasSafeSpot = true;
                                _safeX = sx;
                                _safeY = sy;
                                _safeZ = sz;
                            }
                            else
                            {
                                // Entire melee ring is inside active AoE hazards: hold outside instead of ping-ponging in.
                                return false;
                            }
                        }
                    }
                }
            }
            return true;
        }

        bool Execute(Event event) override
        {
            distance = EffectivePullDistance(bot, botAI, true);
            if (_hasSafeSpot && bot)
            {
                _hasSafeSpot = false;
                bot->GetMotionMaster()->Clear();
                bot->GetMotionMaster()->MovePoint(0, _safeX, _safeY, _safeZ, FORCED_MOVEMENT_RUN);
                return true;
            }
            if (int const leg = ChaseLeg())
                return leg > 0;
            if (ReachMeleeAction::Execute(event))
                return true;

            // Work around mod-playerbots' SearchForBestPath returning modified_z == INVALID_HEIGHT on PATHFIND_SHORTCUT
            // paths (e.g. cave slopes/ramps), which causes MoveTo() to return false silently while a melee bot stands
            // 9-15 yd out of reach swinging in thin air.
            if (!bot || bot->isMoving() || bot->IsNonMeleeSpellCast(false) ||
                bot->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING | UNIT_STATE_CONTROLLED))
                return false;
            Unit* target = AI_VALUE(Unit*, "current target");
            if (!target || !target->IsAlive() || !target->IsInWorld() || target->GetMapId() != bot->GetMapId() ||
                !bot->IsValidAttackTarget(target) || bot->IsWithinMeleeRange(target))
                return false;
            float const curDist = bot->GetExactDist(target);
            if (curDist > 35.0f)
                return false;
            uint32 const now = std::max<uint32>(getMSTime(), 1);
            if (_fallbackMoveAt && getMSTimeDiff(_fallbackMoveAt, now) < 900)
                return false;
            _fallbackMoveAt = now;

            PathGenerator path(bot);
            path.SetPathLengthLimit(60.0f);
            bool const ok = path.CalculatePath(target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), false);
            PathType const type = path.GetPathType();
            if (!ok || !(type & (PATHFIND_NORMAL | PATHFIND_INCOMPLETE | PATHFIND_SHORTCUT)))
                return false;
            G3D::Vector3 const end = path.GetEndPosition();
            float const endDist = target->GetExactDist(end.x, end.y, end.z);
            if (endDist + 1.0f >= curDist)
                return false;
            if (sGroundGuard.WouldCancel(bot, end.x, end.y, end.z))
                return false;
            bot->GetMotionMaster()->Clear();
            bot->GetMotionMaster()->MovePoint(0, end.x, end.y, end.z, FORCED_MOVEMENT_RUN);
            return true;
        }

    private:
        // To a foe far off in a raid it runs in legs of 15 yd, each to where the foe is now. (Mod-playerbots runs to where it was:
        // a warrior ran past a Death Knight that came to meet it, thirty yards on, and stood there alone when the next five
        // came, Naxxramas 2026-12-28.) 1: it runs, 0: not such a foe or no way.
        int ChaseLeg()
        {
            constexpr float FarYards = 25.0f, LegYards = 15.0f;
            constexpr uint32 LegMs = 1200;
            if (!bot || !bot->GetMap() || !bot->GetMap()->IsRaid() || bot->IsNonMeleeSpellCast(false) ||
                bot->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING | UNIT_STATE_CONTROLLED))
                return 0;
            Unit* target = AI_VALUE(Unit*, "current target");
            if (!target || !target->IsAlive() || target->GetMap() != bot->GetMap() || bot->GetExactDist(target) < FarYards)
                return 0;
            uint32 const now = std::max<uint32>(getMSTime(), 1);
            if (_legAt && bot->isMoving() && getMSTimeDiff(_legAt, now) < LegMs)
                return 1;
            PathGenerator path(bot);
            if (!path.CalculatePath(target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), false) ||
                path.GetPathType() != PATHFIND_NORMAL)
                return 0;
            float left = LegYards;
            Movement::PointsArray const& points = path.GetPath();
            for (std::size_t i = 1; i < points.size(); ++i)
            {
                float const yards = (points[i] - points[i - 1]).length();
                if (yards < left)
                {
                    left -= yards;
                    continue;
                }
                G3D::Vector3 const to = points[i - 1] + (points[i] - points[i - 1]) * (left / std::max(yards, 0.01f));
                float const z = bot->GetMap()->GetHeight(bot->GetPhaseMask(), to.x, to.y, to.z + 2.0f, true, 6.0f);
                float const ground = z > INVALID_HEIGHT ? z : to.z;
                if (sGroundGuard.WouldCancel(bot, to.x, to.y, ground))
                    return 0;
                _legAt = now;
                bot->GetMotionMaster()->Clear();
                bot->GetMotionMaster()->MovePoint(0, to.x, to.y, ground, FORCED_MOVEMENT_RUN);
                return 1;
            }
            return 0;
        }

        uint32 _legAt = 0;
        bool _hasSafeSpot = false;
        float _safeX = 0.0f;
        float _safeY = 0.0f;
        float _safeZ = 0.0f;
        uint32 _fallbackMoveAt = 0;
    };

    // mod-playerbots answers every SMSG_INVENTORY_CHANGE_FAILURE with this action (relevance 100): it tells the bot's
    // master the error. In a fight that came before the combat engine's "drop target" (99) every tick while the errors
    // kept coming, so a melee bot whose target had died stood beside its foes (Vosh'gajin: after his Hex). Only a
    // master with a client is told, and never in a fight.
    class GuildInventoryChangeFailureAction : public InventoryChangeFailureAction
    {
    public:
        explicit GuildInventoryChangeFailureAction(PlayerbotAI* botAI) : InventoryChangeFailureAction(botAI) { }

        bool isUseful() override
        {
            Player* master = botAI->GetMaster();
            return master && master != bot && master->GetSession() && !master->GetSession()->IsSocketClosed() &&
                !bot->IsInCombat();
        }
    };

    class GuildEnemyOutOfSpellTrigger : public EnemyOutOfSpellRangeTrigger
    {
    public:
        explicit GuildEnemyOutOfSpellTrigger(PlayerbotAI* botAI) : EnemyOutOfSpellRangeTrigger(botAI) { }

        bool IsActive() override
        {
            distance = EffectivePullDistance(bot, botAI, false);
            if (bot)
            {
                if (Unit* target = AI_VALUE(Unit*, "current target");
                    target && target->IsAlive() && target->GetMap() == bot->GetMap() &&
                    (target->IsFlying() || target->GetPositionZ() - bot->GetPositionZ() > 8.0f))
                {
                    float const effDist = std::max(distance, 28.5f);
                    if (bot->IsWithinCombatRange(target, effDist) || bot->GetExactDist2d(target) <= 8.0f)
                        return false;
                    return true;
                }
            }
            return EnemyOutOfSpellRangeTrigger::IsActive();
        }
    };

    class GuildEnemyOutOfMeleeTrigger : public EnemyOutOfMeleeTrigger
    {
    public:
        explicit GuildEnemyOutOfMeleeTrigger(PlayerbotAI* botAI) : EnemyOutOfMeleeTrigger(botAI) { }

        bool IsActive() override
        {
            distance = EffectivePullDistance(bot, botAI, true);
            return EnemyOutOfMeleeTrigger::IsActive();
        }
    };

    // Keeps wanted quest critters (e.g. Giant Marsh Frog for Q1218) valid in CombatStrategy while out of combat,
    // and prevents live in-combat raid bosses (e.g. airborne Onyxia P2 / Ayamiss P1 after DoResetThreatList() or brief
    // stalactite LOS flicker) from getting dropped via "invalid target" -> "drop target" -> BOT_STATE_NON_COMBAT.
    class GuildInvalidTargetTrigger : public InvalidTargetTrigger
    {
    public:
        explicit GuildInvalidTargetTrigger(PlayerbotAI* botAI) : InvalidTargetTrigger(botAI) { }

        bool IsActive() override
        {
            if (!InvalidTargetTrigger::IsActive())
                return false;
            Unit* target = AI_VALUE(Unit*, "current target");
            Creature* creature = target ? target->ToCreature() : nullptr;
            if (!creature)
                return true;
            // Live in-combat raid boss AND urgent raid mechanic add protection (handles threat wipes like Onyxia P2,
            // Ayamiss P2, Rajaxx, Shazzrah, AND REACT_PASSIVE / non-in-combat raid adds like Hive'Zara Larva 15555,
            // Maexxna Web Wrap 16486, Brain Wash Totem 15112, C'Thun Tentacles 15630/15802 so bots never drop target!).
            if (bot && bot->GetMap() && bot->GetMap()->IsRaid() && creature->GetMap() == bot->GetMap() &&
                creature->IsAlive() && !creature->IsInEvadeMode() &&
                !creature->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_NON_ATTACKABLE |
                    UNIT_FLAG_NON_ATTACKABLE_2 | UNIT_FLAG_IMMUNE_TO_PC) &&
                !(creature->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL) &&
                    creature->IsImmunedToDamage(SPELL_SCHOOL_MASK_MAGIC)) &&
                bot->IsValidAttackTarget(creature))
            {
                if (IsUrgentRaidAddEntry(creature->GetEntry()) && bot->GetExactDist2d(creature) <= 115.0f)
                    return false;
                if (creature->IsInCombat() &&
                    (creature->IsDungeonBoss() || creature->isWorldBoss() ||
                        GuildAdventure::CombatData::IsClassicBossEntry(creature->GetEntry())) &&
                    bot->GetExactDist2d(creature) <= 95.0f)
                    return false;
            }
            if (creature->GetCreatureType() != CREATURE_TYPE_CRITTER || creature->IsInCombat())
                return true;
            BotDriver::PullFilter filter;
            if (!GetPullFilter(bot->GetGUID(), filter) || !filter.enabled || filter.holdAll ||
                !IsWantedByFilter(creature, filter))
                return true;
            if (IsUnavailableCombatTarget(bot, creature) || creature->GetMapId() != bot->GetMapId() ||
                !creature->IsInWorld() || creature->IsDuringRemoveFromWorld() || !creature->IsVisible() ||
                !creature->IsAlive() || creature->IsInEvadeMode() || creature->IsFriendlyTo(bot) ||
                creature->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE) || creature->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) ||
                creature->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2) || creature->HasUnitFlag(UNIT_FLAG_IMMUNE_TO_PC) ||
                (creature->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL) &&
                    creature->IsImmunedToDamage(SPELL_SCHOOL_MASK_MAGIC)) ||
                creature->IsPolymorphed() || creature->HasFearAura() || creature->HasUnitState(UNIT_STATE_ISOLATED) ||
                !bot->CanSeeOrDetect(creature) || !bot->IsValidAttackTarget(creature) ||
                !bot->IsWithinLOSInMap(creature))
                return true;
            return false;
        }
    };

    template<class Base>
    class GuildNoKiteTrigger : public Base
    {
    public:
        explicit GuildNoKiteTrigger(PlayerbotAI* botAI) : Base(botAI) { }

        bool IsActive() override
        {
            if (FightProfiles::PullRange(this->bot) > 0)
                return false;
            return Base::IsActive();
        }
    };

    // Fixes Lv 16+ Hunter deadzone paralysis (F-103a): upstream EnemyTooCloseForAutoShotTrigger suppresses fleeing
    // whenever Immolation Trap is off cooldown (waiting forever when a fight profile owns the rotation or Explosive
    // Trap is skipped) and only checks IsWithinMeleeRange (~5 yd center) instead of Auto Shot's 5 yd combat-range
    // minimum (~8 yd center).
    class GuildEnemyTooCloseForAutoShotTrigger : public EnemyTooCloseForAutoShotTrigger
    {
    public:
        explicit GuildEnemyTooCloseForAutoShotTrigger(PlayerbotAI* botAI) : EnemyTooCloseForAutoShotTrigger(botAI) { }

        bool IsActive() override
        {
            if (FightProfiles::PullRange(bot) > 0)
                return false;
            if (bot->getClass() != CLASS_HUNTER)
                return EnemyTooCloseForAutoShotTrigger::IsActive();
            Unit* target = AI_VALUE(Unit*, "current target");
            if (!target || !target->IsInWorld() || !target->IsAlive())
                return false;
            if (target->GetVictim() == bot && !target->isFrozen() && !target->HasRootAura())
                return false;
            return bot->IsWithinCombatRange(target, 5.5f);
        }
    };

    // The actions and triggers a bot's context has made (AiObjectContext keeps the lists protected; a pointer to the
    // member named through a derived class is the language's own way to it).
    struct ContextAccess : AiObjectContext
    {
        static NamedObjectContextList<Strategy>& Strategies(AiObjectContext* context)
        {
            return context->*(&ContextAccess::strategyContexts);
        }
        static NamedObjectContextList<Action>& Actions(AiObjectContext* context)
        {
            return context->*(&ContextAccess::actionContexts);
        }
        static NamedObjectContextList<Trigger>& Triggers(AiObjectContext* context)
        {
            return context->*(&ContextAccess::triggerContexts);
        }
        static NamedObjectContextList<UntypedValue>& Values(AiObjectContext* context)
        {
            return context->*(&ContextAccess::valueContexts);
        }
    };

    // Per-bot dungeon combat hold state, post-wipe OOC buff hold deadlines, instant pull-brake flags, and 4 s raid dispel/buff soft-claim registry.
    std::mutex dungeonHoldLock;
    std::unordered_map<ObjectGuid, BotDriver::DungeonCombatHold> dungeonHolds;
    std::unordered_map<ObjectGuid, uint32> dungeonBuffHoldUntil;
    std::unordered_set<ObjectGuid> pullWalkInBrakes;

    // First-rank spell IDs of group/raid/party buffs held while dungeon/raid members are dead or regrouping after a wipe.
    bool IsGroupOrRaidBuffSpell(uint32 firstSpellId)
    {
        switch (firstSpellId)
        {
            case 1459:  // Arcane Intellect
            case 23028: // Arcane Brilliance
            case 1126:  // Mark of the Wild
            case 21849: // Gift of the Wild
            case 1243:  // Power Word: Fortitude
            case 21562: // Prayer of Fortitude
            case 14752: // Divine Spirit
            case 27681: // Prayer of Spirit
            case 976:   // Shadow Protection
            case 27683: // Prayer of Shadow Protection
            case 19740: // Blessing of Might
            case 25782: // Greater Blessing of Might
            case 19742: // Blessing of Wisdom
            case 25894: // Greater Blessing of Wisdom
            case 20217: // Blessing of Kings
            case 25898: // Greater Blessing of Kings
            case 20911: // Blessing of Sanctuary
            case 25899: // Greater Blessing of Sanctuary
            case 467:   // Thorns
            case 6673:  // Battle Shout
            case 469:   // Commanding Shout
            case 57330: // Horn of Winter
            case 54646: // Focus Magic
            case 50720: // Vigilance
            case 6346:  // Fear Ward
            case 1008:  // Amplify Magic
            case 604:   // Dampen Magic
            case 53563: // Beacon of Light
                return true;
            default:
                return false;
        }
    }

    struct CoordClaimKey
    {
        ObjectGuid target;
        uint32 key = 0;
        bool operator==(CoordClaimKey const& o) const { return target == o.target && key == o.key; }
    };
    struct CoordClaimKeyHash
    {
        std::size_t operator()(CoordClaimKey const& k) const noexcept
        {
            return std::hash<uint64>{}(k.target.GetRawValue()) ^ (std::hash<uint32>{}(k.key) * 2654435761u);
        }
    };
    struct CoordClaimEntry
    {
        ObjectGuid claimer;
        uint32 expiresAt = 0;
    };
    std::mutex coordClaimLock;
    std::unordered_map<CoordClaimKey, CoordClaimEntry, CoordClaimKeyHash> coordClaims;

    // The Mutagen Explosion of an injection (Grobbulus, Naxxramas) costs up to 2600; and some of the injected are struck meanwhile.
    constexpr uint32 BurstHealth = 3400;

    // Classic-60 / WotLK raid debuffs that must never be dispelled by bots (removing them breaks boss mechanics or
    // punishes the dispeller): Delusions of Jin'do (ZG shade-vision curse), Unstable Affliction, Vampiric Touch.
    bool IsNeverDispelSpell(uint32 spellId)
    {
        switch (spellId)
        {
            case 24306: // Delusions of Jin'do (Zul'Gurub)
            case 30108: case 30404: case 30405: case 47841: case 47843: // Unstable Affliction ranks
            case 34914: case 34916: case 34917: case 48159: case 48160: // Vampiric Touch ranks
                return true;
            default:
                return false;
        }
    }

    // A dispel that does harm. Princess Huhuran's Wyvern Sting: taken off, it costs 3000 nature damage. Two of her melee died of that under the bolts
    // of her last phase, 2026-12-26. So only from who can take it, before that phase; else it sleeps its twelve seconds.
    bool DispelHurts(uint32 spellId, Player const* victim)
    {
        // Whose mind is taken: the sheep that keeps it off the others is all a dispel would find. (The priests freed three
        // members the Prophet Skeram had taken within a second of each Polymorph, 2026-12-26.)
        if (victim->IsCharmed())
            return true;
        constexpr uint32 WyvernSting = 26180, HuhuranEntry = 15509, TakenOff = 3000;
        if (spellId != WyvernSting)
            return false;
        Creature const* huhuran = victim->FindNearestCreature(HuhuranEntry, 150.0f, true);
        return !huhuran || huhuran->GetHealthPct() < 40.0f || victim->GetHealth() < TakenOff + 1000;
    }

    bool IsHardCrowdControlAura(Aura const* aura)
    {
        if (!aura)
            return false;
        SpellInfo const* info = aura->GetSpellInfo();
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            switch (info->Effects[i].ApplyAuraName)
            {
                case SPELL_AURA_MOD_FEAR:
                case SPELL_AURA_MOD_CONFUSE:
                case SPELL_AURA_MOD_STUN:
                case SPELL_AURA_MOD_SILENCE:
                case SPELL_AURA_MOD_PACIFY:
                case SPELL_AURA_MOD_CHARM:
                case SPELL_AURA_MOD_POSSESS:
                    return true;
                default:
                    break;
            }
        }
        return false;
    }

    bool IsHealingReductionAura(Aura const* aura)
    {
        if (!aura || !aura->GetSpellInfo())
            return false;
        SpellInfo const* info = aura->GetSpellInfo();
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].ApplyAuraName == SPELL_AURA_MOD_HEALING_PCT && info->Effects[i].BasePoints < 0)
                return true;
        return false;
    }

    // Dispel target selection policy for dungeons/raids: respects never-dispel debuffs, prioritizes Tank/Healer CC and
    // low-HP / healing-reduction debuffs, and avoids multi-healer collisions via the 4 s soft-claim registry.
    class GuildPartyMemberToDispelValue : public PartyMemberToDispel
    {
    public:
        GuildPartyMemberToDispelValue(PlayerbotAI* ai, uint32 dispelType)
            : PartyMemberToDispel(ai, "party member to dispel")
        {
            Qualify(int32(dispelType));
        }

    protected:
        Unit* Calculate() override
        {
            if (!bot || !bot->GetMap() || !bot->GetMap()->IsDungeon())
                return PartyMemberToDispel::Calculate();
            uint32 const dispelType = uint32(std::atoi(qualifier.c_str()));
            Group* group = bot->GetGroup();
            if (!group)
                return PartyMemberToDispel::Calculate();

            bool const multiMember = group->GetMembersCount() >= 2;
            uint32 const claimKey = 0x20000000u | dispelType;
            Player* best = nullptr;
            int32 bestScore = -100000;
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                Player* member = ref->GetSource();
                if (!member || !member->IsInWorld() || !member->IsAlive() || member->GetMap() != bot->GetMap() ||
                    !bot->IsWithinDistInMap(member, 45.0f) || !bot->IsWithinLOSInMap(member))
                    continue;
                int32 auraScore = 0;
                bool hasEligible = false;
                bool blockedByProtected = false;
                for (auto const& [spellId, aura] : member->GetOwnedAuras())
                {
                    if (!aura || aura->IsPassive())
                        continue;
                    SpellInfo const* info = aura->GetSpellInfo();
                    if (!info || info->IsPositive() || info->Dispel != dispelType)
                        continue;
                    // Never dispel this dispelType on a member carrying a protected debuff of the same type
                    // (WoW dispels remove a random aura of that type, so even alongside another curse/magic/disease
                    // it could strip Delusions of Jin'do 24306 or pop UA/VT/Mutating Injection).
                    if (IsNeverDispelSpell(spellId) || DispelHurts(spellId, member))
                    {
                        blockedByProtected = true;
                        break;
                    }
                    // Grobbulus (Naxxramas) Mutating Injection (28169): explodes immediately into a slime cloud on
                    // dispel (boss_grobbulus.cpp:253). Never dispel while another alive ally stands within 22 yd, nor who does
                    // not have the health for it. (A mage burst, was injected anew in the same moment and cured a second later:
                    // 2500 and 2140 of 4340, 2026-12-30.)
                    if (spellId == 28169)
                    {
                        bool allyTooClose = member->GetHealth() < BurstHealth;
                        for (GroupReference* oref = group->GetFirstMember(); oref; oref = oref->next())
                        {
                            Player* other = oref->GetSource();
                            if (other && other != member && other->IsAlive() && other->GetMap() == member->GetMap() &&
                                member->GetExactDist2d(other) < 22.5f)
                            {
                                allyTooClose = true;
                                break;
                            }
                        }
                        if (allyTooClose)
                        {
                            blockedByProtected = true;
                            break;
                        }
                    }
                    hasEligible = true;
                    int32 s = 100;
                    if (spellId == 25187 || spellId == 26078) // Hive'Zara and Vekniss Catalyst (AQ20, AQ40): lethal Stinger Charge (25191, 26082) trigger
                        s += 1200;
                    if (IsHardCrowdControlAura(aura))
                        s += (PlayerbotAI::IsTank(member) || PlayerbotAI::IsHeal(member)) ? 1000 : 700;
                    if (GuildAdventure::CombatData::IsPriorityDispelSpell(info))
                        s += 350;
                    if (IsHealingReductionAura(aura) || aura->GetStackAmount() >= 2)
                        s += 200;
                    if (s > auraScore)
                        auraScore = s;
                }
                if (blockedByProtected || !hasEligible)
                    continue;
                bool const keyRole = PlayerbotAI::IsTank(member) || PlayerbotAI::IsHeal(member);
                int32 total = auraScore + (keyRole ? 400 : 0);
                if (member->GetHealthPct() < 55.0f)
                    total += 300;
                bool const claimed = multiMember && BotDriver::IsClaimedByOther(member->GetGUID(), claimKey, bot->GetGUID());
                if (claimed)
                {
                    // Skip targets already claimed by another healer unless critical emergency.
                    if (member->GetHealthPct() >= 45.0f)
                        continue;
                    total -= 800;
                }
                if (!best || total > bestScore)
                {
                    best = member;
                    bestScore = total;
                }
            }
            if (best && multiMember)
                BotDriver::RecordCoordinationClaim(best->GetGUID(), claimKey, bot->GetGUID(), 1500);
            return best;
        }
    };

    bool IsOffensiveHoldActionName(std::string const& name)
    {
        return name == "dps assist" || name == "dps aoe" || name == "attack least hp target" ||
            name == "aggressive target" || name == "attack anything" || name == "reach melee" ||
            name == "reach spell" || name == "shoot" || name == "auto shot" || name == "melee" ||
            name == "charge" || name == "intercept" || name == "feral charge" ||
            name == "feral charge - bear" || name == "feral charge - cat" || name == "shadowstep" ||
            name == "death grip" || name == "taunt";
    }

    bool IsBossSphereGapCloser(std::string const& name)
    {
        return name == "charge" || name == "intercept" || name == "feral charge" ||
            name == "feral charge - bear" || name == "feral charge - cat" || name == "shadowstep" ||
            name == "reach melee";
    }

    // Granular dungeon/raid combat multiplier (replaces coarse PauseAI(1500) during tank-lead/pulls):
    //   - Always bans Blink / Blink Back and Hunter Disengage inside dungeons/raids.
    //   - Suppresses "drop target" during active LOS/careful pulls on alive in-range targets.
    //   - Guards sleeping boss aggro spheres against Charge/Intercept/Feral Charge/Reach Melee during clearingRoom.
    //   - Holds offensive DPS actions during tank-lead/pulls while keeping heals, buffs, dispels, movement, self-defense,
    //     and single-target party peel alive (preserving raid careful-pull healer hold unless emergency).
    //   - Deduplicates raid buffs across sibling buffers via 4 s soft claims.
    class GuildDungeonCombatMultiplier : public Multiplier
    {
    public:
        explicit GuildDungeonCombatMultiplier(PlayerbotAI* ai) : Multiplier(ai, "ga dungeon combat") { }

        float GetValue(Action* action) override
        {
            if (!action || !bot || !bot->GetMap() || !bot->GetMap()->IsDungeon())
                return 1.0f;

            std::string const name = action->getName();
            auto veto = [&]() -> float
            {
                if (sRunTrace.IsActive())
                    sRunTrace.RecordAction(bot->GetGUID(), name, "VETOED", 0.0f);
                return 0.0f;
            };

            // NewRpg changes GO_CAMP into WANDER_NPC within ten yards.
            // Between Razorgore waves that picked Vaelastrasz through the gate.
            // Leave the camp walk, the orb and all combat actions available.
            if (bot->GetMapId() == 469 && name == "new rpg move npcs")
                if (auto* script = bot->GetInstanceScript(); script && script->GetBossState(RazorgoreGate::Encounter) != DONE)
                    return veto();

            // The rogue's non-combat strategy can still choose Unstealth
            // during a module hold. Preserve the walk and the disarm cast.
            if (bot->GetMapId() == 469 && (name == "unstealth" || name == "follow") &&
                bot->getClass() == CLASS_ROGUE && !bot->IsInCombat() && bot->HasStealthAura() &&
                (BotDriver::IsAIPaused(bot) || bot->FindCurrentSpellBySpellId(1842)))
                return veto();

            bool fpBasicAttack = false;
            bool fpItem = false;
            uint32 const fpSpellId = FightProfiles::ActionSpellId(bot, action, &fpBasicAttack, &fpItem);
            CastSpellAction* spellAct = dynamic_cast<CastSpellAction*>(action);
            uint32 resolvedSpellId = fpSpellId;
            if (!resolvedSpellId && spellAct)
                resolvedSpellId = AI_VALUE2(uint32, "spell id", spellAct->getSpell());
            uint32 const firstSpellId = resolvedSpellId ? sSpellMgr->GetFirstSpellInChain(resolvedSpellId) : 0;
            SpellInfo const* spellInfo = resolvedSpellId ? sSpellMgr->GetSpellInfo(resolvedSpellId) : nullptr;

            // The raid keeps its stuns for a moment of its own (Battleguard Sartura's whirlwinds).
            if ((firstSpellId == 853 || firstSpellId == 408 || firstSpellId == 1833 || firstSpellId == 5211 || firstSpellId == 12809 ||
                    firstSpellId == 46968) && BotDriver::StunsHeld(bot))
                return veto();

            // Aspect of the Pack stays on while Anub'Rekhan's Locust Swarm is out (StepRaidAnubrekhan).
            if (bot->GetMapId() == 533 && bot->getClass() == CLASS_HUNTER && bot->HasAura(13159, bot->GetGUID()) &&
                (firstSpellId == 13165 || firstSpellId == 61846 || firstSpellId == 34074 || firstSpellId == 13163 ||
                    (name != "aspect of the pack" && name.starts_with("aspect of the "))))
                if (Creature* anub = bot->FindNearestCreature(15956, 150.0f, true); anub && anub->IsInCombat())
                    if (Spell const* cast = anub->GetCurrentSpell(CURRENT_GENERIC_SPELL); anub->HasAura(28785) || (cast && cast->GetSpellInfo()->Id == 28785))
                        return veto();

            // A stationary elemental can draw the next pack onto a
            // caster who is still in range of the first pack.
            if (bot->GetMapId() == 469 && (firstSpellId == 31687 || name == "summon water elemental") &&
                GuildAdventure::NearLabNorthPatrol(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()))
                return veto();

            // The stock Blood rotation assumes a tank. A Blood damage dealer
            // falling back to it must not start generating tank threat.
            if (!fpSpellId && bot->getClass() == CLASS_DEATH_KNIGHT && bot->GetMap()->IsRaid() &&
                (firstSpellId == 48263 || name == "frost presence") &&
                sRoleService.GetRole(bot->GetGUID()) != DungeonRole::Tank)
                if (Group const* group = bot->GetGroup(); group && !group->IsAssistant(bot->GetGUID()) &&
                    !group->IsLeader(bot->GetGUID()))
                    return veto();

            // Even the non-combat engine can act before the first planner tick.
            // Life Tap also creates healing threat when another bot immediately
            // tops up the warlock before the tanks have tagged the linked adds.
            bool const lifeTap = firstSpellId == 1454 || name == "life tap";
            bool const resistance = bot->getClass() == CLASS_PALADIN &&
                (name == "garr fire resistance action" || name == "golemagg fire resistance action" ||
                 name == "majordomo executus shadow resistance action" || name == "shadow resistance aura" ||
                 name == "fire resistance aura" || firstSpellId == 19891 || firstSpellId == 19876);
            bool const barrier = firstSpellId == 11426 && bot->GetHealthPct() >= 90.0f && bot->getAttackers().empty();
            if (bot->GetMapId() == 409 && (resistance || barrier || lifeTap))
            {
                struct Escort { uint32 boss, first, second; };
                static constexpr Escort escorts[] = {
                    { 12057, 12099, 0 },     // Garr
                    { 11988, 11672, 0 },     // Golemagg
                    { 12018, 11663, 11664 }, // Majordomo
                    { 12098, 11662, 0 },     // Sulfuron
                };
                for (Escort const& escort : escorts)
                    if (Creature* boss = bot->FindNearestCreature(escort.boss, 100.0f, true); boss && boss->IsInCombat())
                    {
                        std::list<Creature*> adds;
                        boss->GetCreatureListWithEntryInGrid(adds, escort.first, 90.0f);
                        if (escort.second)
                            boss->GetCreatureListWithEntryInGrid(adds, escort.second, 90.0f);
                        for (Creature* add : adds)
                        {
                            if (!add->IsAlive() || add->HasAura(710) || add->HasAura(18647) ||
                                add->HasBreakableByDamageCrowdControlAura())
                                continue;
                            Player* victim = add->GetVictim() ? add->GetVictim()->ToPlayer() : nullptr;
                            if (!victim || !victim->IsAlive() || sRoleService.GetRole(victim->GetGUID()) != DungeonRole::Tank ||
                                add->GetThreatMgr().GetThreat(victim) < 250.0f)
                                return veto();
                        }
                    }
            }

            // A second trip to a trash corpse can override each attempt to
            // rejoin the raid. Only guard the walk. Keep nearby pickups,
            // loot windows, rolls, boss corpses and objects available.
            if (name == "move to loot" && bot->GetMap()->IsRaid() && !bot->IsInCombat() && !bot->GetLootGUID())
            {
                Player* tank = botAI->GetMaster();
                if (tank && tank != bot && tank->GetMap() == bot->GetMap() && tank->IsAlive() &&
                    !tank->IsInCombat() && !GuildAdventure::IdleAI::IsSet(tank->GetGUID()) && GET_PLAYERBOT_AI(tank))
                {
                    LootObject loot = AI_VALUE(LootObject, "loot target");
                    if (Creature* corpse = loot.IsEmpty() ? nullptr : botAI->GetCreature(loot.guid);
                        corpse && !corpse->IsAlive() && !corpse->IsDungeonBoss() && !corpse->isWorldBoss() &&
                        !loot.IsAtInteractDistance(bot) &&
                        GuildAdventure::RaidLootDetour(bot->GetDistance(tank), tank->GetDistance(corpse)))
                        return veto();
                }
            }

            // The stock follow angle at the first patrol stop can put a
            // raider behind the courtyard wall as soon as the tank stops.
            // The raid conductor already has a safe single-file approach.
            if (bot->GetMapId() == 509 && name == "follow" && !bot->IsInCombat())
                if (Player* tank = botAI->GetMaster(); tank && tank->GetMap() == bot->GetMap() &&
                    tank->GetExactDist2d(-8594.0f, 1490.0f) < 17.0f && bot->GetExactDist(tank) < 21.0f &&
                    !GuildAdventure::IdleAI::IsSet(tank->GetGUID()) && GET_PLAYERBOT_AI(tank))
                    return veto();

            if (bot->GetMapId() == 469 && name == "follow" && !bot->IsInCombat())
                if (Player* leader = botAI->GetMaster(); leader && leader->GetMap() == bot->GetMap())
                {
                    if (leader->HasAura(18173) || bot->HasAura(18173))
                        return veto();
                    if (!leader->IsInCombat() && !leader->isMoving() && GET_PLAYERBOT_AI(leader) &&
                        GuildAdventure::HoldFiremawFollow(leader->GetPositionX(), leader->GetPositionY(),
                            leader->GetPositionZ(), bot->GetExactDist(leader)))
                        return veto();
                }

            // The first AI pass after Vael's speech can still run non-combat
            // follow. Keep the assigned flanks through this engine change.
            if (bot->GetMapId() == 469 && name == "follow" && bot->IsInCombat())
                if (Creature* vael = bot->FindNearestCreature(13020, 45.0f, true);
                    vael && vael->IsInCombat())
                    return veto();

            // Non-combat follow can cancel a caster's retreat or walk
            // melee into Cleave while their attack is still held.
            if (bot->GetMapId() == 469 && name == "follow" && bot->GetPositionZ() < 435.0f &&
                sRoleService.GetRole(bot->GetGUID()) != GuildAdventure::DungeonRole::Tank)
                if (Creature* captain = bot->FindNearestCreature(12467, 30.0f, true);
                    captain && captain->IsInCombat() && !captain->IsInEvadeMode() &&
                    captain->GetVictim() && captain->GetVictim() != bot &&
                    GuildAdventure::HoldCaptainFollow(bot->GetPositionZ(), bot->GetExactDist2d(captain),
                        bot->IsWithinLOSInMap(captain)))
                    return veto();

            // The linked guards charge down the stairs together. Even a bot
            // still out of combat must not run up to meet the returning tank.
            if (bot->GetMapId() == 469 && name == "follow" && bot->GetPositionZ() > 444.0f &&
                sRoleService.GetRole(bot->GetGUID()) != GuildAdventure::DungeonRole::Tank)
            {
                std::list<Creature*> guards;
                bot->GetCreatureListWithEntryInGrid(guards, 12460, 85.0f);
                if (std::any_of(guards.begin(), guards.end(), [](Creature* guard)
                    { return guard->IsAlive() && guard->IsInCombat(); }))
                    return veto();

                // A follower can still be idle while the tank has already
                // engaged the lab. Keep the bomb spread through the engine
                // transition. A distant healer still needs to close the gap.
            bool const landing = GuildAdventure::LabStairLanding(bot->GetPositionX(), bot->GetPositionY(),
                bot->GetPositionZ());
            Player* leader = botAI->GetMaster();
            if (landing || (leader && leader->GetMap() == bot->GetMap() &&
                bot->GetExactDist(leader) < 33.0f && bot->IsWithinLOSInMap(leader)))
                {
                    std::list<Creature*> technicians;
                    bot->GetCreatureListWithEntryInGrid(technicians, 13996, 65.0f);
                    if (std::count_if(technicians.begin(), technicians.end(), [](Creature* c)
                        { return c->IsAlive() && c->IsInCombat() && !c->IsInEvadeMode(); }) >= 4)
                        return veto();
                }
            }

            // Healers can still be in the non-combat engine while Onyxia
            // is on the tank. Following him there crosses the Cleave cone.
            // StepRaidOnyxia moves them into range on her flanks instead.
            if (bot->GetMapId() == 249 && name == "follow")
                if (Creature* ony = bot->FindNearestCreature(10184, 150.0f, true); ony && ony->IsInCombat())
                    return veto();

            // Let the encounter movement finish before a rotation turns
            // the tank or pulls it back to the edge of melee range.
            if ((name == "tank face" || name == "set facing" || name == "reach melee" ||
                (bot->GetMapId() == 469 && GuildAdventure::IsDrakeFlank(name))) &&
                BotDriver::IsTankHazardDragging(bot->GetGUID()))
                return veto();

            // A tank who loses Vael can be next on threat again a moment
            // later. Never chase the tail between swings or during handover.
            if (bot->GetMapId() == 469 && name == "rear flank" &&
                sRoleService.GetRole(bot->GetGUID()) == GuildAdventure::DungeonRole::Tank)
                if (Creature* dragon = bot->FindNearestCreature(13020, 50.0f, true);
                    dragon && dragon->IsInCombat())
                    return veto();

            // StepRaidOssirian assigns a runner. The stock action would
            // send every healer ahead of the tank to the next crystal.
            // The stock Razorgore step runs straight through Cleave and
            // repeatedly pulls the reserve tanks off their shoulders.
            if ((bot->GetMapId() == 509 && name == "aq20 use crystal") ||
                (bot->GetMapId() == 469 && name == "bwl razorgore avoid aoe"))
            {
                BotDriver::DungeonCombatHold hold;
                if (BotDriver::GetDungeonCombatHold(bot, hold))
                    return veto();
            }

            // 0. Spirit of Redemption is already dead (15 s ghost form after CombatStop): never allow OOC Resurrection.
            if (bot->HasSpiritOfRedemptionAura() || bot->HasAura(27827))
            {
                if (name == "resurrection" || IsResurrectSpellInfo(spellInfo))
                    return veto();
            }

            // 0a. Authentic BWL & Onyxia gameplay: block stock mod-playerbots shortcuts (non-Rogue instant
            //     suppression-device toggling and free Onyxia Scale Cloak aura injection) as well as Onyxia stock
            //     movement actions that spin Onyxia on the tank or hardcode two 5-yd egg points (handled deterministically
            //     in OrderDungeons::StepRaidSuppression / StepRaidMechanics / StepRaidOnyxia).
            if (name == "bwl turn off suppression device" || name == "bwl check onyxia scale cloak" ||
                name == "ony move to side" || name == "ony avoid eggs move")
                return veto();

            // 0a2. Raid target locks: block ALL AttackAction target-switches (dps assist, dps aoe, attack anything,
            //      attack rti target, attack least hp target, etc.) while a non-tank DPS is locked onto:
            //        - an urgent raid mechanic add (incl. REACT_PASSIVE Hive'Zara Larva 15555, Web Wrap 16486,
            //          Brain Wash Totem 15112, C'Thun Tentacles 15630/15802), OR
            //        - airborne Onyxia (10184, Phase 2) for ranged DPS so they never flip onto Whelps.
            if (bot->GetMap()->IsRaid() && dynamic_cast<AttackAction*>(action) != nullptr && !PlayerbotAI::IsHeal(bot))
            {
                if (Unit* cur = AI_VALUE(Unit*, "current target");
                    cur && cur->IsAlive() && cur->IsInWorld() && cur->ToCreature() && bot->IsValidAttackTarget(cur))
                {
                    uint32 const ce = cur->GetEntry();
                    if (!PlayerbotAI::IsTank(bot) && IsUrgentRaidAddEntry(ce))
                        return veto();
                    if (bot->GetMapId() == 249 && !BotDriver::FightsInMelee(bot) && !PlayerbotAI::IsTank(bot) &&
                        ce == 10184 && cur->IsInCombat() && (cur->IsFlying() || cur->GetPositionZ() > -72.0f))
                        return veto();
                }
            }

            // 0a3. Multi-tank raid boss taunt discipline: in 20/40-man raids, mod-playerbots' tank strategy fires
            //      Taunt / Mocking Blow / Growl / Hand of Reckoning / Dark Command on cooldown whenever a raid boss's
            //      victim != bot — causing multiple tanks to taunt-ping-pong every 2 s and spin dragons/bosses in
            //      circles (starving DPS via dragon flank repositionings and spraying frontal breaths into the raid).
            //      Veto AI-driven taunts on any raid boss while another alive, un-CC'd Tank (>= 25% HP) already holds
            //      it (planned tank swaps & Wing Buffet soaks in OrderDungeons::StepRaidTankSwap call CastSpell
            //      directly and bypass this multiplier cleanly).
            if (bot->GetMap()->IsRaid())
            {
                // Unit::IsInRaidWith resolves a charmed player to the
                // hostile caster. Compare the actual players instead,
                // even before the next planner tick can publish a hold.
                if (!bot->IsCharmed() && (fpBasicAttack || dynamic_cast<AttackAction*>(action) ||
                    (spellInfo && !spellInfo->IsPositive()) || firstSpellId == 20473 || IsOffensiveHoldActionName(name)))
                {
                    Unit* target = action->GetTarget();
                    if (!target || target == bot)
                        target = AI_VALUE(Unit*, "current target");
                    if (target && target->IsPlayer() && target->IsCharmed() &&
                        bot->IsInSameRaidWith(target->ToPlayer()))
                        return veto();
                }
                bool const isTauntSpell =
                    firstSpellId == 355 || firstSpellId == 694 || firstSpellId == 1161 ||
                    firstSpellId == 62124 || firstSpellId == 31789 || firstSpellId == 6795 ||
                    firstSpellId == 5209 || firstSpellId == 56222 || firstSpellId == 49576 ||
                    (spellInfo && (spellInfo->HasAura(SPELL_AURA_MOD_TAUNT) || spellInfo->HasEffect(SPELL_EFFECT_ATTACK_ME))) ||
                    name == "taunt" || name == "mocking blow" || name == "challenging shout" ||
                    name == "hand of reckoning" || name == "righteous defense" ||
                    name == "growl" || name == "challenging roar" || name == "dark command" || name == "death grip";
                if (isTauntSpell)
                {
                    // Keep the raid maintainers's off-tank assignments intact.
                    if (bot->GetMapId() == 409)
                        for (uint32 entry : { 12057u, 11988u })
                            if (Creature* boss = bot->FindNearestCreature(entry, 85.0f, true); boss && boss->IsInCombat())
                                return veto();
                    // The off-tank handles mutated bugs. An automatic peel by
                    // Vek'nilash's current victim stacks their swings on his strike.
                    if (bot->GetMapId() == 531)
                        for (Unit const* attacker : bot->getAttackers())
                            if (attacker && attacker->GetEntry() == 15275 && attacker->GetVictim() == bot)
                                return veto();
                    auto isRaidTankPlayer = [](Player* p) -> bool
                    {
                        if (!p || !p->IsAlive() || p->GetHealthPct() < 25.0f ||
                            p->HasUnitState(UNIT_STATE_CONFUSED | UNIT_STATE_STUNNED | UNIT_STATE_FLEEING | UNIT_STATE_POSSESSED) ||
                            p->IsCharmed())
                            return false;
                        return PlayerbotAI::IsTank(p) ||
                            sRoleService.GetRole(p->GetGUID()) == GuildAdventure::DungeonRole::Tank;
                    };
                    auto bossHeldByOtherTank = [&](Creature* cr) -> bool
                    {
                        if (!cr || !cr->IsAlive() || (!cr->IsDungeonBoss() && !cr->isWorldBoss()))
                            return false;
                        Player* vic = cr->GetVictim() ? cr->GetVictim()->ToPlayer() : nullptr;
                        return vic && vic != bot && isRaidTankPlayer(vic);
                    };
                    Unit* target = action->GetTarget();
                    if (!target)
                        target = AI_VALUE(Unit*, "current target");
                    if (bot->GetMapId() == 509 && target && target->IsCreature() &&
                        (target->GetEntry() == 15325 || target->GetEntry() == 15327 || target->GetEntry() == 15343) &&
                        (firstSpellId == 355 || firstSpellId == 6795 || firstSpellId == 62124 ||
                         firstSpellId == 56222 || name == "taunt" || name == "growl" ||
                         name == "hand of reckoning" || name == "dark command") &&
                        target->GetVictim() && isRaidTankPlayer(target->GetVictim()->ToPlayer()))
                        return veto(); // Keep a taunt for the next patrol crossing the healers.
                    if (target && bossHeldByOtherTank(target->ToCreature()))
                        return veto();
                    // (Nor any other foe of a raid: three tanks taunted the same one of four Anubisath Sentinels off the fourth
                    // tank, and the other three went for a mage, 2026-12-27. OrderService::StepRaidAddTanks deals them out.)
                    if (Player* const holder = target && target->IsCreature() && target->GetVictim() ? target->GetVictim()->ToPlayer() : nullptr;
                        holder && holder != bot && firstSpellId != 1161 && firstSpellId != 5209 && isRaidTankPlayer(holder))
                        return veto();
                    if (firstSpellId == 1161 || firstSpellId == 5209 ||
                        name == "challenging shout" || name == "challenging roar")
                    {
                        std::list<Unit*> nearUnits;
                        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, 15.0f);
                        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, nearUnits, check);
                        Cell::VisitObjects(bot, searcher, 15.0f);
                        for (Unit* u : nearUnits)
                        {
                            // The patrol maintainers times area taunts on real loose
                            // groups. A low party member alone used all three in 4 s.
                            if (bot->GetMapId() == 469 && u && u->IsCreature() && u->IsInCombat() &&
                                (u->GetEntry() == 12460 || u->GetEntry() == 12461 || u->GetEntry() == 12465))
                                return veto();
                            if (bot->GetMapId() == 509 && u && u->IsCreature() && u->IsInCombat() &&
                                (u->GetEntry() == 15325 || u->GetEntry() == 15327 || u->GetEntry() == 15343))
                                return veto();
                            if (u && bossHeldByOtherTank(u->ToCreature()))
                                return veto();
                        }
                    }
                    if (firstSpellId == 31789 || name == "righteous defense")
                    {
                        if (Player* friendTarget = target ? target->ToPlayer() : nullptr)
                        {
                            if (friendTarget != bot && isRaidTankPlayer(friendTarget))
                                return veto();
                            for (Unit* att : friendTarget->getAttackers())
                                if (att && bossHeldByOtherTank(att->ToCreature()))
                                    return veto();
                        }
                    }
                }
            }

            // 0b. Bloodlord Mandokir (Zul'Gurub) Threatening Gaze (24314): watched member must generate ZERO threat
            //     (no attacks, casts, heals, or movement) from the start of SPELL_WATCH's 2 s cast until the gaze
            //     expires or Mandokir charges & levels up.
            //     Also avoid casting non-channeled periodic DoTs (including hybrid direct+DoT spells like Immolate,
            //     Flame Shock, Living Bomb, Fireball, Pyroblast, Moonfire, Rake, Holy Fire) directly onto Bloodlord
            //     Mandokir (11382), and suppress lingering HoTs (Renew, Riptide, non-Tree Rejuvenation/Regrowth) while
            //     Mandokir is actively fought so healers use direct heals and no ticking DoT/HoT triggers Guillotine.
            if (BotDriver::IsMandokirWatched(bot))
                return veto();
            if (bot->GetMapId() == 309 && bot->IsInCombat() && spellInfo && !spellInfo->IsChanneled())
            {
                if (!spellInfo->IsPositive() && spellInfo->HasAura(SPELL_AURA_PERIODIC_DAMAGE))
                {
                    Unit* target = action->GetTarget();
                    if (!target)
                        target = AI_VALUE(Unit*, "current target");
                    if (target && target->ToCreature() && target->GetEntry() == 11382)
                        return veto();
                }
                if (spellInfo->IsPositive() && spellInfo->HasAura(SPELL_AURA_PERIODIC_HEAL) &&
                    (bot->getClass() != CLASS_DRUID || !bot->HasAura(33891)))
                {
                    if (Creature* mandokir = bot->FindNearestCreature(11382, 100.0f, true);
                        mandokir && mandokir->IsInCombat())
                        return veto();
                }
            }

            // 0c. Boss/add spell & melee reflects and feigned-death immunity: Majordomo Executus Magic Reflection
            //     (20619) / Damage Shield (21075), AQ20/AQ40 Anubisath Fire+Arcane Reflect (13022) / Shadow+Frost
            //     Reflect (19595), and MC Core Hound (11671) Play Dead (19822, sets damage = 0 in molten_core.cpp).
            if (bot->IsInCombat())
            {
                Unit* target = action->GetTarget();
                if (!target)
                    target = AI_VALUE(Unit*, "current target");
                if (target && target->IsAlive() && target->ToCreature())
                {
                    if (target->GetEntry() == 11671 &&
                        (target->HasAura(19822) || target->HasUnitFlag2(UNIT_FLAG2_FEIGN_DEATH)) &&
                        dynamic_cast<CastHealingSpellAction*>(action) == nullptr &&
                        (fpBasicAttack || name == "melee" || name == "shoot" ||
                            (spellInfo && !spellInfo->IsPositive())))
                        return veto();
                    if (target->HasAura(20619) && spellInfo && !spellInfo->IsPositive() &&
                        !(spellInfo->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL))
                        return veto();
                    if (target->HasAura(21075) && (fpBasicAttack || name == "melee" ||
                        (spellInfo && !spellInfo->IsPositive() && (spellInfo->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL))))
                        return veto();
                    if (target->HasAura(13022) && spellInfo && !spellInfo->IsPositive() &&
                        (spellInfo->GetSchoolMask() & (SPELL_SCHOOL_MASK_FIRE | SPELL_SCHOOL_MASK_ARCANE)))
                        return veto();
                    if (target->HasAura(19595) && spellInfo && !spellInfo->IsPositive() &&
                        (spellInfo->GetSchoolMask() & (SPELL_SCHOOL_MASK_SHADOW | SPELL_SCHOOL_MASK_FROST)))
                        return veto();
                }
            }

            // 0d. Universal raid dispel safety + Naxxramas healer window:
            //   - Loatheb Necrotic Aura (55593, map 533): blocks all healing for 17 s with a 3 s heal window. Veto
            //     healing casts (keeping pure absorb shields like Power Word: Shield allowed) until their cast time is left, so
            //     healers conserve mana and land pre-casts cleanly as the heal window opens.
            //   - Never-dispel raid debuffs (Delusions of Jin'do 24306, Unstable Affliction, Vampiric Touch) and
            //     Grobbulus Mutating Injection (28169 within 15 yd of an ally): enforce across ALL dispel paths
            //     (self-cure NeedCureTrigger/CastCureSpellAction, party CurePartyMemberAction, and FightProfiles rules)
            //     for any spell whose SPELL_EFFECT_DISPEL covers the protected debuff's DispelType.
            if (bot->GetMapId() == 533)
            {
                // (Begun so that it lands when the aura has just ended: two heals fit in the three seconds then.)
                Aura const* necrotic = bot->GetAura(55593);
                int32 const castMs = necrotic && spellInfo ? int32(spellInfo->CalcCastTime(bot)) : 0;
                if (necrotic && necrotic->GetDuration() > (castMs > 0 ? castMs - 100 : 150))
                {
                    bool pureAbsorb = false;
                    if (spellInfo && spellInfo->HasAura(SPELL_AURA_SCHOOL_ABSORB))
                    {
                        pureAbsorb = true;
                        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT ||
                                spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL)
                            {
                                pureAbsorb = false;
                                break;
                            }
                    }
                    if (!pureAbsorb && (dynamic_cast<CastHealingSpellAction*>(action) != nullptr || IsHealingSpellInfo(spellInfo)))
                        return veto();
                }
            }
            //   - BWL Nefarian Priest Class Call (Corrupted Healing, 23401, map 469): healing casts inflict stacking
            //     Shadow damage (23402) on the healed target! Veto ALL Priest healing spells (including Renew, HoTs,
            //     AoE heals, Penance 47540, Prayer of Mending 33076, Divine Hymn 64843) while keeping pure absorbs
            //     (Power Word: Shield) and dispels allowed so Paladins/Shaman/Druids heal cleanly through the 30 s call.
            if (bot->GetMapId() == 469 && bot->getClass() == CLASS_PRIEST && bot->HasAura(23401))
            {
                bool pureAbsorb = false;
                if (spellInfo && spellInfo->HasAura(SPELL_AURA_SCHOOL_ABSORB))
                {
                    pureAbsorb = true;
                    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                        if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                            spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                            spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT ||
                            spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL)
                        {
                            pureAbsorb = false;
                            break;
                        }
                }
                else if (!spellInfo && name.find("shield") != std::string::npos)
                    pureAbsorb = true;
                bool const isPriestHeal = dynamic_cast<CastHealingSpellAction*>(action) != nullptr ||
                    IsHealingSpellInfo(spellInfo) || firstSpellId == 47540 || firstSpellId == 33076 ||
                    firstSpellId == 64843;
                if (!pureAbsorb && isPriestHeal)
                    return veto();
            }
            {
                constexpr uint32 AllDispelMask =
                    (1u << DISPEL_MAGIC) | (1u << DISPEL_CURSE) | (1u << DISPEL_DISEASE) | (1u << DISPEL_POISON);
                uint32 dispelMask = 0;
                if (spellInfo)
                {
                    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                    {
                        if (spellInfo->Effects[i].Effect != SPELL_EFFECT_DISPEL)
                            continue;
                        int32 const misc = spellInfo->Effects[i].MiscValue;
                        if (misc == DISPEL_ALL)
                            dispelMask |= AllDispelMask;
                        else if (misc >= DISPEL_MAGIC && misc <= DISPEL_POISON)
                            dispelMask |= (1u << uint32(misc));
                    }
                }
                bool const isSelfCure = dynamic_cast<CastCureSpellAction*>(action) != nullptr;
                bool const isPartyCure = dynamic_cast<CurePartyMemberAction*>(action) != nullptr;
                if (!dispelMask && (isSelfCure || isPartyCure))
                    dispelMask = AllDispelMask;
                if (dispelMask)
                {
                    Unit* target = action->GetTarget();
                    if (!target && (isSelfCure || (fpSpellId && spellInfo && spellInfo->IsPositive())))
                        target = bot;
                    if (Player* targetPlayer = target ? target->ToPlayer() : nullptr)
                    {
                        for (auto const& [auraId, aura] : targetPlayer->GetOwnedAuras())
                        {
                            if (!aura || aura->IsPassive())
                                continue;
                            SpellInfo const* auraInfo = aura->GetSpellInfo();
                            if (!auraInfo || auraInfo->IsPositive() ||
                                auraInfo->Dispel < DISPEL_MAGIC || auraInfo->Dispel > DISPEL_POISON)
                                continue;
                            if (!(dispelMask & (1u << auraInfo->Dispel)))
                                continue;
                            if (IsNeverDispelSpell(auraId) || DispelHurts(auraId, targetPlayer))
                                return veto();
                            if (auraId == 28169 && bot->GetMapId() == 533)
                            {
                                if (targetPlayer->GetHealth() < BurstHealth)
                                    return veto();
                                if (Group* grp = bot->GetGroup())
                                    for (GroupReference* ref = grp->GetFirstMember(); ref; ref = ref->next())
                                        if (Player* other = ref->GetSource(); other && other != targetPlayer &&
                                            other->IsAlive() && other->GetMap() == targetPlayer->GetMap() &&
                                            targetPlayer->GetExactDist2d(other) < 22.5f)
                                            return veto();
                            }
                        }
                    }
                }
            }

            // 0e. Shaman tactical totem guard (universal across FightProfiles "ga rotation" and stock mod-playerbots
            //     totem actions): never let a default rotation rule (Strength of Earth 8075, Stoneskin 8071, Mana
            //     Spring 5675, Healing Stream 5394, Windfury 8512, Wrath of Air 3738) overwrite an encounter-assigned
            //     or ComplementTotems element strategy (Tremor, Cleansing, Nature/Fire/Frost Resistance, Stoneskin).
            //     Mana Tide Totem (16190) always remains allowed in the Water slot.
            if (bot->getClass() == CLASS_SHAMAN && firstSpellId)
            {
                // A preset water totem must not replace a live Mana Tide during its pulses.
                if (firstSpellId == 8170 || firstSpellId == 5675 || firstSpellId == 5394 || firstSpellId == 8184)
                    if (ObjectGuid water = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_WATER])
                        if (Creature* tide = bot->GetMap()->GetCreature(water);
                            tide && tide->IsAlive() && tide->GetEntry() == 10467)
                            return veto();
                switch (firstSpellId)
                {
                    case 8075: // Strength of Earth Totem
                        if (botAI->HasStrategy("tremor", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("stoneskin", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("earthbind", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 8071: // Stoneskin Totem
                        if (botAI->HasStrategy("tremor", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("strength of earth", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("earthbind", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 5730: // Stoneclaw Totem
                        if (botAI->HasStrategy("tremor", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("earthbind", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 2484: // Earthbind Totem
                    case 2062: // Earth Elemental Totem
                        if (botAI->HasStrategy("tremor", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 5675: // Mana Spring Totem
                        if (botAI->HasStrategy("cleansing", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("fire resistance", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("healing stream", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 5394: // Healing Stream Totem
                        if (botAI->HasStrategy("cleansing", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("fire resistance", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("mana spring", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 8170: // Cleansing Totem
                        if (botAI->HasStrategy("fire resistance", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 8512: // Windfury Totem
                        if (botAI->HasStrategy("nature resistance", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("grounding", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("wrath of air", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 3738: // Wrath of Air Totem
                        if (botAI->HasStrategy("nature resistance", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("grounding", BOT_STATE_COMBAT) ||
                            botAI->HasStrategy("windfury", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 8177: // Grounding Totem
                        if (botAI->HasStrategy("nature resistance", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    case 3599:  // Searing Totem
                    case 8190:  // Magma Totem
                    case 8227:  // Flametongue Totem
                    case 30706: // Totem of Wrath
                        if (botAI->HasStrategy("frost resistance", BOT_STATE_COMBAT))
                            return veto();
                        break;
                    default:
                        break;
                }
            }

            // 0f. Hunter mana-drain Sting guard (AQ20 Moam 15340 including Stone Form & Obsidian Destroyer 15338,
            //     AQ40 Obsidian Eradicator 15262 & Obsidian Nullifier 15312): never let Serpent Sting (1978) or
            //     Scorpid Sting (3043) overwrite Viper Sting (3034) while the target still has >= 10% mana to drain
            //     (covers both FightProfiles "ga rotation" and stock mod-playerbots).
            if (bot->getClass() == CLASS_HUNTER && (firstSpellId == 1978 || firstSpellId == 3043) && bot->HasSpell(3034))
            {
                Unit* target = action->GetTarget();
                if (!target)
                    target = AI_VALUE(Unit*, "current target");
                if (target && target->IsAlive() && target->ToCreature())
                {
                    uint32 const entry = target->GetEntry();
                    if ((entry == 15340 || entry == 15338 || entry == 15262 || entry == 15312) &&
                        target->GetMaxPower(POWER_MANA) > 0 &&
                        target->GetPower(POWER_MANA) * 100 / target->GetMaxPower(POWER_MANA) >= 10)
                        return veto();
                }
            }

            // 0g. AQ40 Viscidus (15299) Phase 1 & Phase 2 combat guards:
            //     - Phase 1 (Frost build-up, HITCOUNTER_FREEZE = 200 SpellHits): veto slow Mage casts (max-rank
            //       Frostbolt, Fireball, Pyroblast, Scorch, Arcane Blast/Missiles) when the Mage knows Rank-1
            //       Frostbolt (116, 1.0-1.5 s) so StepRaidViscidus drives nonstop Rank-1 Frostbolt hits.
            //     - Phase 2 (15 s Frozen Shatter, HITCOUNTER_EXPLODE = 150 white DIRECT_DAMAGE hits): veto
            //       ON_NEXT_MELEE yellow spells (Heroic Strike 78, Cleave 845, Maul 6807, Raptor Strike 2973,
            //       Rune Strike 56815) that replace white swings with SPELL_DIRECT_DAMAGE, and veto offensive
            //       ranged/caster spells for non-healers so everyone swings white melee hits nonstop.
            if (bot->GetMapId() == 531)
            {
                if (uint8 const viscPhase = BotDriver::GetViscidusPhase(bot->GetInstanceId()); viscPhase == 1 || viscPhase == 2)
                {
                    Unit* target = action->GetTarget();
                    if (!target)
                        target = AI_VALUE(Unit*, "current target");
                    if (target && target->ToCreature() && target->GetEntry() == 15299)
                    {
                        if (viscPhase == 1 && bot->getClass() == CLASS_MAGE && bot->HasSpell(116) && firstSpellId)
                        {
                            bool const slowMageSpell =
                                (firstSpellId == 116 && resolvedSpellId != 116) ||
                                firstSpellId == 133 || firstSpellId == 11366 || firstSpellId == 2948 ||
                                firstSpellId == 30451 || firstSpellId == 5143 || firstSpellId == 44614;
                            if (slowMageSpell)
                                return veto();
                        }
                        else if (viscPhase == 2)
                        {
                            if (firstSpellId == 78 || firstSpellId == 845 || firstSpellId == 6807 ||
                                firstSpellId == 2973 || firstSpellId == 56815)
                                return veto();
                            if (!PlayerbotAI::IsHeal(bot) && !BotDriver::FightsInMelee(bot) && firstSpellId &&
                                spellInfo && !spellInfo->IsPositive())
                                return veto();
                        }
                    }
                }
            }

            // 1. Always ban hazardous leap/teleport movement abilities inside dungeons/raids (both stock actions and
            //    FightProfiles rules, locale-safely by first-rank spell ID as well as English action/spell name).
            constexpr uint32 BlinkSpell = 1953;
            constexpr uint32 DisengageSpell = 781;
            if (name == "blink" || name == "blink back" || name == "disengage" ||
                firstSpellId == BlinkSpell || firstSpellId == DisengageSpell)
                return veto();
            if (spellAct)
            {
                std::string const sp = spellAct->getSpell();
                if (sp == "blink" || sp == "blink back" || sp == "disengage")
                    return veto();
            }

            // 1a. Block melee gap-closers (Charge/Intercept/Feral Charge/Shadowstep) into active ground AoE hazards.
            if (bot->IsInCombat() && name != "reach melee" &&
                (IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo)))
            {
                Unit* target = action->GetTarget();
                if (!target)
                    target = AI_VALUE(Unit*, "current target");
                if (target && target->IsAlive())
                {
                    std::vector<BotDriver::CombatHazard> const hazards = BotDriver::CollectCombatHazards(bot, 35.0f);
                    if (!hazards.empty() && BotDriver::IsPointInCombatHazard(target->GetPositionX(), target->GetPositionY(),
                            target->GetPositionZ(), hazards, 1.5f))
                        return veto();
                }
            }

            // 1a2. Universal proximity-aware AoE guard (covers BOTH FightProfiles rules and stock mod-playerbots AoE
            //      actions across all classes in all dungeons & raids): suppress offensive AoE whenever unengaged
            //      bystanders (or breakable-CC'd mobs) stand within splash reach on the same floor.
            if (bot->IsInCombat() && dynamic_cast<CastHealingSpellAction*>(action) == nullptr)
            {
                DungeonAoeSpec const aoe = ClassifyDungeonAoe(bot, firstSpellId, spellInfo, spellAct, name);
                if (aoe.isAoe)
                {
                    Unit* centerUnit = bot;
                    if (aoe.atTarget)
                    {
                        Unit* tgt = action->GetTarget();
                        if (!tgt)
                            tgt = AI_VALUE(Unit*, "current target");
                        if (tgt && tgt->IsAlive() && tgt->GetMap() == bot->GetMap())
                            centerUnit = tgt;
                    }
                    bool isCc = false;
                    if (Creature* hazard = DungeonAoeHazardTarget(bot, centerUnit,
                            centerUnit->GetPositionX(), centerUnit->GetPositionY(), centerUnit->GetPositionZ(),
                            aoe.spellRadius, aoe.checkYards, isCc))
                    {
                        uint32 const now = getMSTime();
                        if (getMSTimeDiff(_aoeHoldNoteAt, now) >= 30 * IN_MILLISECONDS)
                        {
                            _aoeHoldNoteAt = now;
                            LOG_INFO("module.ga.activity", "activity: {} holds AoE {} in {}: {} (level {}) stands {:.0f} yd from {} ({})",
                                bot->GetName(), spellInfo ? spellInfo->SpellName[0] : name.c_str(),
                                bot->GetMap()->GetMapName(), hazard->GetName(), uint32(hazard->GetLevel()),
                                hazard->GetExactDist2d(centerUnit), centerUnit == bot ? "it" : centerUnit->GetName(),
                                isCc ? "crowd-controlled" : "not in the fight");
                        }
                        return veto();
                    }
                }
            }

            // 1b. Exponential failure backoff (1 s -> 2 s -> 4 s) after 3 consecutive failures on the same target.
            {
                ObjectGuid targetGuid;
                if (Unit* tgt = action->GetTarget())
                    targetGuid = tgt->GetGUID();
                else if (Unit* sel = bot->GetSelectedUnit())
                    targetGuid = sel->GetGUID();
                if (IsDungeonActionBackedOff(bot->GetGUID(), name, targetGuid))
                {
                    if (sRunTrace.IsActive())
                        sRunTrace.RecordAction(bot->GetGUID(), name, "BACKOFF", 0.0f);
                    return 0.0f;
                }
            }

            // 2. Raid buff soft-claim dedup: avoid multiple priests/druids/mages re-buffing the same raid member
            //    (applies to both stock CastBuffSpellAction and FightProfiles positive non-heal spells).
            bool const isStockBuff = dynamic_cast<CastBuffSpellAction*>(action) != nullptr;
            bool const isFpBuff = fpSpellId && !fpBasicAttack && !fpItem && spellInfo && spellInfo->IsPositive() &&
                !IsHealingSpellInfo(spellInfo);
            // 2a. Post-wipe / dead-member OOC buff hold: wait until every dungeon/raid member is alive & regrouped
            //     before casting party/raid buffs so buffers do not burn mana/reagents rebuffing multiple times.
            //     Resurrection, heals, dispels, food/drink, self-only personal buffs, and combat casts stay unblocked.
            if (!bot->IsInCombat() && BotDriver::IsDungeonBuffHeld(bot))
            {
                bool const isRes = name == "resurrection" || IsResurrectSpellInfo(spellInfo);
                bool const isHealOrCure = dynamic_cast<CastHealingSpellAction*>(action) != nullptr ||
                    IsHealingSpellInfo(spellInfo) || dynamic_cast<CastCureSpellAction*>(action) != nullptr;
                if (!isRes && !isHealOrCure)
                {
                    bool const isPartyBuffAction =
                        dynamic_cast<BuffOnPartyAction*>(action) != nullptr ||
                        dynamic_cast<GroupBuffOnPartyAction*>(action) != nullptr ||
                        dynamic_cast<GroupBuffSpellAction*>(action) != nullptr ||
                        dynamic_cast<BuffOnMainTankAction*>(action) != nullptr ||
                        dynamic_cast<CastBlessingAction*>(action) != nullptr ||
                        name == "cast blessing";
                    bool const isGroupSpell = (isStockBuff || isFpBuff) &&
                        (IsGroupOrRaidBuffSpell(firstSpellId ? firstSpellId : resolvedSpellId) ||
                            (action->GetTarget() && action->GetTarget() != bot && action->GetTarget()->IsPlayer()));
                    if (isPartyBuffAction || isGroupSpell)
                        return veto();
                }
            }
            if (isStockBuff || isFpBuff)
            {
                if (Unit* target = action->GetTarget(); target && target != bot && target->IsPlayer())
                {
                    uint32 const key = RaidBuffClaimKey(firstSpellId, name);
                    if (BotDriver::IsClaimedByOther(target->GetGUID(), key, bot->GetGUID()))
                        return veto();
                }
            }

            BotDriver::DungeonCombatHold hold;
            if (!BotDriver::GetDungeonCombatHold(bot, hold))
                return 1.0f;

            if (hold.holdDeepFreeze && (firstSpellId == 44572 || name == "deep freeze"))
                return veto();
            if (hold.givenTarget && (name == "dps assist" || name == "dps aoe" || name == "tank assist" || name == "attack least hp target" ||
                name == "aggressive target" || name == "attack anything"))
                if (Unit* target = AI_VALUE(Unit*, "current target"); target && target->IsAlive() && target->IsInWorld())
                    return veto();
            if (hold.holdRaidFlank && (name == "set behind" || name == "rear flank" ||
                name == "combat formation move" || GuildAdventure::IsDrakeFlank(name)))
                return veto();
            if (hold.holdRaidFlank && (name == "reach spell" || name == "reach melee" ||
                IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo)))
                if (Unit* target = AI_VALUE(Unit*, "current target"); target && target->GetEntry() == 12435 &&
                    target->GetVictim() && target->GetVictim() != bot)
                    return veto();
            // Check the actual victim on each action. A Buffet handoff
            // can happen between two updates of the raid assignments.
            if (bot->GetMapId() == 469 && bot->IsInCombat())
                for (Unit* attacker : bot->getAttackers())
                    if (attacker && attacker->GetEntry() == 11983 && attacker->GetVictim() == bot)
                    {
                        bool const closesGap = IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo);
                        if (GuildAdventure::HoldFiremawTankAction(name, closesGap,
                            name == "reach melee" && AI_VALUE(Unit*, "current target") == attacker))
                            return veto();
                        break;
                    }
            // Charging an Infernal turns Shadow Flame through the raid.
            // A feared tank can still walk back to the dragon.
            if (bot->GetMapId() == 469 && (IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo)))
            {
                Unit* chase = action->GetTarget();
                if (!chase || chase == bot)
                    chase = AI_VALUE(Unit*, "current target");
                if (chase && chase->GetEntry() >= 14022 && chase->GetEntry() <= 14025)
                {
                    // The other tanks can be over 20 yd away because they
                    // already have this whelp. Do not bring a second pack
                    // to them just to reach a target chosen by tank assist.
                    Unit* victim = chase->GetVictim();
                    bool const ally = victim && victim != bot && victim->IsPlayer() &&
                        victim->IsAlive() && bot->IsInSameRaidWith(victim->ToPlayer());
                    bool const guarded = ally && sRoleService.GetRole(victim->GetGUID()) == DungeonRole::Tank;
                    unsigned const held = ally && sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Tank ?
                        PackDirection(bot).nearby : 0;
                    if (HoldSuppressionPack(chase->GetEntry(), held, bot->IsWithinMeleeRange(chase)))
                        return veto();
                    if (GuildAdventure::HoldWhelpChase(chase->GetEntry(), name == "reach melee",
                        hold.leadSuppression, held, guarded))
                        return veto();
                }
                if (hold.holdThroneRoom && name != "reach melee")
                    return veto();
                for (Unit* attacker : bot->getAttackers())
                    if (attacker && attacker->GetEntry() == 11583 && attacker->GetVictim() == bot)
                    {
                        Unit* target = AI_VALUE(Unit*, "current target");
                        if (name != "reach melee" || target != attacker)
                            return veto();
                    }
            }

            // Walking back to Lashlayer after Knock Away is essential for
            // the reserve tanks. Charging a whelp drags him into the raid.
            if (hold.holdBroodlordGate && sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Tank &&
                (IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo)))
            {
                Unit* target = AI_VALUE(Unit*, "current target");
                if (name != "reach melee" || !target || target->GetEntry() != 12017)
                    return veto();
            }

            // Let the casters come around the laboratory door. Rain of Fire
            // still takes priority over holding the corner.
            if (hold.separateWyrmguards && (name == "bwl death talon wyrmguard tank move away" ||
                name == "combat formation move" || name == "follow" ||
                (name != "reach melee" && (IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo)))))
                return veto();
            if (hold.avoidWarStomp && (name == "follow" || name == "reach melee" || name == "rear flank" ||
                name == "set behind" || name == "bwl death talon wyrmguard ranged move away" ||
                (spellInfo && spellInfo->HasEffect(SPELL_EFFECT_CHARGE))))
                return veto();
            // (Behind the line of the Qiraji packs: "follow" and "reach spell" took casters whose foe stood round a corner
            // to the tank, into the Whirlwind, the Cleave and the Knock Away there: three dead in a second, 2026-12-26.)
            if (hold.holdLine && (name == "follow" || name == "combat formation move" || name == "reach spell" ||
                name == "reach melee" || name == "reach party member to heal" || name == "rear flank" || name == "set behind" ||
                (spellInfo && spellInfo->HasEffect(SPELL_EFFECT_CHARGE))))
                return veto();
            if (hold.standClose && name == "flee")
                return veto();
            // (The keeper of a Warder changed to a Nullifier and charged it, off its place: the Warder went for its healer,
            // 2026-12-26.)
            // (Nor does it taunt by its profile: it took a Nullifier back from the raid's tank, and with both beside it, out of
            // reach of who drains their mana, they nullified the raid, 2026-12-26. StepQiraji's KeepWarder taunts the Warder.)
            if (hold.keepsWarder && (name == "tank assist" || name == "taunt" || name == "mocking blow" || name == "challenging shout" ||
                (spellInfo && (spellInfo->HasAura(SPELL_AURA_MOD_TAUNT) || spellInfo->HasEffect(SPELL_EFFECT_ATTACK_ME))) || name == "dps assist" || name == "follow" || name == "combat formation move" ||
                name == "tank face" || name == "rear flank" || name == "set behind" ||
                (spellInfo && spellInfo->HasEffect(SPELL_EFFECT_CHARGE))))
                return veto();
            if (hold.keepTaunt && (name == "taunt" || name == "mocking blow" || name == "growl" || name == "hand of reckoning" || name == "dark command" ||
                (spellInfo && (spellInfo->HasAura(SPELL_AURA_MOD_TAUNT) || spellInfo->HasEffect(SPELL_EFFECT_ATTACK_ME)))))
                return veto();
            // (A tank's own Challenging Shout took a Champion, two Slayers and a Mindslayer off the other three: from full
            // health to a tenth in five seconds, 2026-12-26.)
            if (hold.noAreaTaunt && (firstSpellId == 1161 || firstSpellId == 5209 || name == "challenging shout" || name == "challenging roar"))
                return veto();
            // (Nor does one take a foe off another tank: three tanks taunted one Nullifier to and fro, and the other, with no
            // blow of theirs, went for the mages, 2026-12-26. HoldQirajiLine says who takes which.)
            if (hold.noAreaTaunt && (firstSpellId == 355 || firstSpellId == 694 || firstSpellId == 6795 || firstSpellId == 62124 || firstSpellId == 56222 ||
                name == "taunt" || name == "mocking blow" || name == "growl" || name == "hand of reckoning" || name == "dark command"))
            {
                Unit* foe = action->GetTarget();
                if (!foe || foe == bot)
                    foe = AI_VALUE(Unit*, "current target");
                Player* const by = foe && foe->GetVictim() ? foe->GetVictim()->ToPlayer() : nullptr;
                if (by && by != bot && by->IsAlive() && by->GetHealthPct() > 25.0f && sRoleService.GetRole(by->GetGUID()) == GuildAdventure::DungeonRole::Tank)
                    return veto();
            }
            // (Four mages had spent Counterspell on Eye Tentacles seconds before a Giant Eye Tentacle came up: its first beam
            // killed a healer, 2026-12-26. StepRaidCthun casts these itself.)
            if (hold.keepInterrupts && (firstSpellId == 2139 || firstSpellId == 57994 || name == "counterspell" || name == "wind shear" ||
                name == "counterspell on enemy healer" || name == "wind shear on enemy healer"))
                return veto();
            // Leave room for the pack to pass the healers. They may
            // still reach an injured ally and dodge a real ground effect.
            if (hold.holdLabRamp && (name == "follow" || name == "reach melee" || name == "combat formation move") &&
                GuildAdventure::LabStairLanding(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) &&
                sRoleService.GetRole(bot->GetGUID()) == DungeonRole::Healer)
                return veto();
            if (hold.holdLabDoor && name != "avoid aoe" &&
                (name == "follow" || name == "reach melee" || name == "reach spell" ||
                 name == "tank face" || name == "rear flank" || name == "set behind" ||
                 (spellInfo && spellInfo->HasEffect(SPELL_EFFECT_CHARGE))))
                return veto();
            if (lifeTap && bot->GetMap()->IsRaid() && (hold.holdDps || hold.holdBossAdds || hold.waitForPack))
                return veto();

            // The raid planner checks Geddon's escape paths against the lava.
            // A second MoveAway can carry the runner over the edge of the shelf.
            if (bot->GetMapId() == 409 && (name == "mc move from baron geddon" ||
                (name == "mc move from group" && bot->HasAura(20475))))
                return veto();

            // A linked enemy can have zero tank threat while the mage is
            // still out of combat. Ice Barrier alone drew nine Flame Imps.
            // Delay maintenance during the pull, keeping reactive shields,
            // dispels and direct heals available.
            // (Also in combat while the pack is still on its way to the tanks: with nobody else on their lists yet, three
            // Anubisath Sentinels went for the mage whose barrier they saw, 2026-12-26.)
            if (bot->GetMap()->IsRaid() && (hold.holdDps || hold.holdHeals || hold.holdBossAdds || hold.waitForPack) &&
                (firstSpellId == 11426 || IsGroupOrRaidBuffSpell(firstSpellId)) &&
                bot->GetHealthPct() >= 90.0f && bot->getAttackers().empty() && !PlayerbotAI::IsTank(bot))
            {
                Unit* target = action->GetTarget();
                if ((!target || target->GetHealthPct() >= 90.0f) &&
                    (firstSpellId != 11426 || !bot->IsInCombat() || hold.waitForPack))
                    return veto();
            }

            // 3. Active pull: do not drop target solely because a mob went temporarily out of LOS behind a corner.
            if (hold.holdBreathPosition && (dynamic_cast<MovementAction*>(action) ||
                name == "charge" || name == "intercept" || name == "feral charge - cat" ||
                (spellInfo && spellInfo->HasEffect(SPELL_EFFECT_CHARGE))))
                return veto();
            // A charmed teammate is a valid hostile target for the core. Delay cleave and
            // chain damage. Single-target attacks on the controlling totem remain available.
            // An enemy-target rule can switch back to a closer add between skull
            // updates. Only the assigned tank should spend attacks on the raptor.
            if (hold.avoidOhgan && (fpBasicAttack || dynamic_cast<AttackAction*>(action) ||
                (spellInfo && !spellInfo->IsPositive())))
                if (Unit* target = action->GetTarget(); target && target->GetEntry() == 14988)
                    return veto();
            // Test the action's own target. An enemy rule may switch targets
            // after the planner checked the skull. Leave support and kicks free.
            bool const utility = spellInfo && (spellInfo->HasEffect(SPELL_EFFECT_INTERRUPT_CAST) ||
                spellInfo->HasEffect(SPELL_EFFECT_DISPEL) || IsHealingSpellInfo(spellInfo));
            if (hold.mindTaker && firstSpellId == 50589)
                return veto();
            // (Killing Spree jumps behind its victim: at Thaddius that is among the other charge. Three rogues used it one after
            // the other when he had turned their charge round, and each was dead within the second, 2026-12-27.)
            if (hold.givenPlace && firstSpellId == 51690)
                return veto();
            // (And it strikes whoever stands near, as Blade Flurry does: an Anubisath Sentinel's Thorns took a rogue from full
            // health to 20 % in two seconds while it fought another of the pack, 2026-12-28.)
            if ((firstSpellId == 51690 || firstSpellId == 13877) && bot->GetMap()->IsRaid())
            {
                constexpr float SpreeYards = 14.0f;
                constexpr int32 Hurts = 250;
                std::list<Unit*> foes;
                Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, SpreeYards);
                Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, foes, check);
                Cell::VisitObjects(bot, searcher, SpreeYards);
                if (std::any_of(foes.begin(), foes.end(), [](Unit* foe)
                    { return foe->IsAlive() && foe->GetTotalAuraModifier(SPELL_AURA_DAMAGE_SHIELD) >= Hurts; }))
                    return veto();
            }
            // (Nor do they drink their one potion of the fight for health: it is the armor's.)
            if (hold.keepShieldWall && name == "healing potion" && PlayerbotAI::IsTank(bot))
                return veto();
            if (hold.keepShieldWall && firstSpellId == 871)
                return veto();
            // (Three tenths of his strikes, one every 1.2 s: three of them killed the paladin whose Hand of Sacrifice was
            // on the tank, 5833 of 4961 health in 3.3 s, while every healer healed the tanks. Naxxramas, 2026-12-28)
            if (hold.keepShieldWall && firstSpellId == 6940)
                return veto();
            // (Nor at Gluth: his Decimate leaves everybody a twentieth, and three tenths of the tank's came on top of the
            // paladin's own, 229 health and 2141 damage. Naxxramas, 2026-12-29)
            if (hold.noSacrifice && (firstSpellId == 6940 || firstSpellId == 64205))
                return veto();
            if (!utility && hold.holdPackAoe && ClassifyDungeonAoe(bot, firstSpellId, spellInfo, spellAct, name).isAoe)
                return veto();
            if (hold.unsafeTargets && (fpSpellId || fpBasicAttack || fpItem || spellAct ||
                dynamic_cast<AttackAction*>(action) || IsOffensiveHoldActionName(name)))
            {
                // Auto Attack and Death Coil may be tagged positive. For
                // dual-use actions decide by the actual enemy or friendly target.
                bool const attack = fpBasicAttack || dynamic_cast<AttackAction*>(action);
                Unit* target = action->GetTarget();
                bool const hostile = target && target != bot && bot->IsValidAttackTarget(target);
                bool const offensive = attack || (!utility && (hostile || !spellInfo || !spellInfo->IsPositive()));
                if (offensive)
                {
                    if (!target || target == bot)
                        target = AI_VALUE(Unit*, "current target");
                    if (!target || hold.WaitForThreat(target->GetGUID()))
                        return veto();
                }
            }
            if (hold.avoidFriendlyFire)
            {
                // (Revenge with its talent strikes a second foe.)
                if (IsOffensiveAoeSpellInfo(spellInfo) || firstSpellId == 2643 || firstSpellId == 845 ||
                    firstSpellId == 50842 || firstSpellId == 53385 || firstSpellId == 6572)
                    return veto();
            }
            // Even Beacon and blessings put the caster ahead of a body pull on untouched Firesworn or Core Ragers.
            if (hold.holdBossAdds && (spellAct || fpSpellId || fpBasicAttack || fpItem ||
                dynamic_cast<AttackAction*>(action) || IsOffensiveHoldActionName(name)))
            {
                if (dynamic_cast<CastHealingSpellAction*>(action) || IsHealingSpellInfo(spellInfo))
                    if (Unit* target = action->GetTarget(); target && target->IsAlive() && target->GetHealthPct() < 80.0f)
                        return 1.0f;
                return veto();
            }
            if (hold.holdOnyxiaDamage && (dynamic_cast<AttackAction*>(action) || spellAct || fpBasicAttack ||
                fpSpellId || IsOffensiveHoldActionName(name)) && (!spellInfo || !spellInfo->IsPositive()))
            {
                Unit* target = action->GetTarget();
                if (!target)
                    target = AI_VALUE(Unit*, "current target");
                if (target && target->GetEntry() == 10184)
                    return veto();
            }
            if (hold.suppressDropTarget && name == "drop target")
            {
                if (Unit* cur = AI_VALUE(Unit*, "current target"); cur && cur->IsAlive() && cur->IsInWorld() &&
                    cur->GetMap() == bot->GetMap() && bot->IsValidAttackTarget(cur) && bot->IsWithinDistInMap(cur, 60.0f))
                    return veto();
            }

            // 3a. Role taunt discipline: non-tank members (e.g. DPS Blood DKs, Ret Paladins, Arms/Fury Warriors, Feral
            //     Cats) never fire AI-driven taunts or Death Grip while the group/raid has a living tank. Emergency peels
            //     when the tank is dead or CC'd are issued directly via OrderDungeons::StepDungeonRescue.
            // The action engine can switch to combat before the player's
            // combat flag. A Taunt during that gap steals another lane.
            if (hold.suppressTaunts && (bot->IsInCombat() || hold.separateWyrmguards))
            {
                auto isTauntName = [](std::string const& s)
                {
                    return s == "taunt" || s == "taunt on target" || s == "dark command" || s == "death grip" ||
                        s == "growl" || s == "hand of reckoning" || s == "righteous defense" ||
                        s == "mocking blow" || s == "challenging shout" || s == "challenging roar" ||
                        s == "distracting shot";
                };
                bool isTaunt = false;
                switch (firstSpellId)
                {
                    case 355:   // Taunt
                    case 694:   // Mocking Blow
                    case 1161:  // Challenging Shout
                    case 56222: // Dark Command
                    case 49576: // Death Grip
                    case 6795:  // Growl
                    case 5209:  // Challenging Roar
                    case 62124: // Hand of Reckoning
                    case 31789: // Righteous Defense
                    case 20736: // Distracting Shot
                        isTaunt = true;
                        break;
                    default:
                        break;
                }
                if (!isTaunt && spellInfo && !spellInfo->IsPositive() &&
                    (spellInfo->HasAura(SPELL_AURA_MOD_TAUNT) || spellInfo->HasEffect(SPELL_EFFECT_ATTACK_ME)))
                    isTaunt = true;
                if (!isTaunt && (isTauntName(name) || (spellAct && isTauntName(spellAct->getSpell()))))
                    isTaunt = true;
                if (isTaunt)
                    return veto();
            }

            // 4. Clearing room: block gap-closers and melee approach into a sleeping boss's aggro sphere.
            if (hold.avoidBossSphere && hold.bossSafeRadius > 0.0f &&
                (IsBossSphereGapCloser(name) || IsBossSphereGapCloserSpell(firstSpellId, spellInfo)))
            {
                Unit* target = action->GetTarget();
                if (!target)
                    target = AI_VALUE(Unit*, "current target");
                if (target && target->IsAlive() && target->GetExactDist(hold.bossX, hold.bossY, hold.bossZ) < hold.bossSafeRadius)
                    return veto();
            }

            // 5. Granular tank-lead / careful-pull hold (keeps healers, dispels, buffs, self-defense & party peel alive).
            if (hold.holdDps || hold.holdHeals)
            {
                // Self-defense exemption: if a mob is actively hitting this bot, allow defending itself.
                bool attackedSelf = false;
                for (Unit const* attacker : bot->getAttackers())
                    if (attacker && attacker->IsAlive() && attacker->GetVictim() == bot)
                    {
                        attackedSelf = true;
                        break;
                    }
                if (attackedSelf)
                    return 1.0f;

                bool const isHeal = dynamic_cast<CastHealingSpellAction*>(action) != nullptr || IsHealingSpellInfo(spellInfo);
                bool const isCure = dynamic_cast<CastCureSpellAction*>(action) != nullptr;
                bool const isBuff = isStockBuff || isFpBuff;

                if (isHeal)
                {
                    if (!hold.holdHeals)
                        return 1.0f;
                    // Raid careful-pull drag: hold non-emergency heals so healing threat does not rip the dragged mob.
                    Unit* target = action->GetTarget();
                    if (target && target->IsAlive() && target->GetHealthPct() < hold.emergencyHealPct)
                        return 1.0f;
                    return veto();
                }
                if (isCure || isBuff || (spellInfo && spellInfo->IsPositive()))
                    return 1.0f;

                if (hold.holdDps)
                {
                    bool const isOffensive = dynamic_cast<AttackAction*>(action) != nullptr ||
                        (spellAct != nullptr) || fpBasicAttack ||
                        (fpItem && (!spellInfo || !spellInfo->IsPositive())) ||
                        IsOffensiveHoldActionName(name);
                    if (isOffensive && !utility)
                    {
                        // Single-target party-peel exemption: allow non-AoE peel on a mob hitting a non-tank ally.
                        bool const isAoe = (spellAct && spellAct->getThreatType() == Action::ActionThreatType::Aoe) ||
                            IsOffensiveAoeSpellInfo(spellInfo) || name == "dps aoe";
                        if (!isAoe)
                        {
                            Unit* target = action->GetTarget();
                            if (!target)
                                target = AI_VALUE(Unit*, "current target");
                            if (target && target->IsAlive())
                                if (Unit* victim = target->GetVictim(); victim && victim->IsPlayer() && victim != bot)
                                    if (Player* ally = victim->ToPlayer(); ally && !PlayerbotAI::IsTank(ally))
                                        return 1.0f;
                        }
                        return veto();
                    }
                }
            }

            return 1.0f;
        }

    private:
        uint32 _aoeHoldNoteAt = 0;
    };

    class GuildDungeonStrategy : public Strategy
    {
    public:
        explicit GuildDungeonStrategy(PlayerbotAI* ai) : Strategy(ai) { }
        std::string const getName() override { return "ga dungeon"; }
        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new GuildDungeonCombatMultiplier(botAI));
        }
    };

    // The actions, triggers and values the module took out of a context: an engine may still hold one in its queue for
    // this tick, so they are kept (small objects per bot and context).
    std::vector<std::unique_ptr<Action>>& RetiredActions()
    {
        static std::vector<std::unique_ptr<Action>> retired;
        return retired;
    }

    std::vector<std::unique_ptr<Trigger>>& RetiredTriggers()
    {
        static std::vector<std::unique_ptr<Trigger>> retired;
        return retired;
    }

    std::vector<std::unique_ptr<UntypedValue>>& RetiredValues()
    {
        static std::vector<std::unique_ptr<UntypedValue>> retired;
        return retired;
    }
}

void BotDriver::GuardConsumables(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    AiObjectContext* context = ai ? ai->GetAiObjectContext() : nullptr;
    if (!context)
        return;
    WatchHolds(ai, bot->GetGUID());
    Action* drink = context->GetAction("drink");
    Action* food = context->GetAction("food");
    std::unordered_map<std::string, Action*>& created = ContextAccess::Actions(context).created;
    std::unordered_map<std::string, Trigger*>& createdTriggers = ContextAccess::Triggers(context).created;
    if (Action* roll = context->GetAction("loot roll"); roll && !dynamic_cast<GuildLootRollAction*>(roll))
    {
        RetiredActions().emplace_back(roll);
        created["loot roll"] = new GuildLootRollAction(ai);
    }
    if (Action* master = context->GetAction("master loot roll"); master && !dynamic_cast<GuildMasterLootRollAction*>(master))
    {
        RetiredActions().emplace_back(master);
        created["master loot roll"] = new GuildMasterLootRollAction(ai);
    }
    if (drink && !dynamic_cast<GuildDrinkAction*>(drink))
    {
        RetiredActions().emplace_back(drink);
        created["drink"] = new GuildDrinkAction(ai);
    }
    if (food && !dynamic_cast<GuildEatAction*>(food))
    {
        RetiredActions().emplace_back(food);
        created["food"] = new GuildEatAction(ai);
    }
    if (Action* attack = context->GetAction("attack anything"); attack && !dynamic_cast<GuildAttackAnythingAction*>(attack))
    {
        RetiredActions().emplace_back(attack);
        created["attack anything"] = new GuildAttackAnythingAction(ai);
    }
    if (UntypedValue* grind = context->GetUntypedValue("grind target"); grind && !dynamic_cast<GuildGrindTargetValue*>(grind))
    {
        RetiredValues().emplace_back(grind);
        ContextAccess::Values(context).created["grind target"] = new GuildGrindTargetValue(ai);
    }
    if (Action* flee = context->GetAction("flee"); flee && !dynamic_cast<GuildFleeAction*>(flee))
    {
        RetiredActions().emplace_back(flee);
        created["flee"] = new GuildFleeAction(ai);
    }
    if (Action* reachSpell = context->GetAction("reach spell"); reachSpell && !dynamic_cast<GuildReachSpellAction*>(reachSpell))
    {
        RetiredActions().emplace_back(reachSpell);
        created["reach spell"] = new GuildReachSpellAction(ai);
    }
    if (Action* reachMelee = context->GetAction("reach melee"); reachMelee && !dynamic_cast<GuildReachMeleeAction*>(reachMelee))
    {
        RetiredActions().emplace_back(reachMelee);
        created["reach melee"] = new GuildReachMeleeAction(ai);
    }
    if (Action* avoidAoe = context->GetAction("avoid aoe"); avoidAoe && !dynamic_cast<GuildAvoidAoeAction*>(avoidAoe))
    {
        RetiredActions().emplace_back(avoidAoe);
        created["avoid aoe"] = new GuildAvoidAoeAction(ai);
    }
    if (Action* setBehind = context->GetAction("set behind"); setBehind && !dynamic_cast<GuildSetBehindAction*>(setBehind))
    {
        RetiredActions().emplace_back(setBehind);
        created["set behind"] = new GuildSetBehindAction(ai);
    }
    if (Action* failure = context->GetAction("inventory change failure");
        failure && !dynamic_cast<GuildInventoryChangeFailureAction*>(failure))
    {
        RetiredActions().emplace_back(failure);
        created["inventory change failure"] = new GuildInventoryChangeFailureAction(ai);
    }
    auto wrapTrigger = [&]<class Wrapped>(char const* name)
    {
        if (Trigger* trig = context->GetTrigger(name); trig && !dynamic_cast<Wrapped*>(trig))
        {
            RetiredTriggers().emplace_back(trig);
            createdTriggers[name] = new Wrapped(ai);
        }
    };
    wrapTrigger.template operator()<GuildEnemyOutOfSpellTrigger>("enemy out of spell");
    wrapTrigger.template operator()<GuildEnemyOutOfMeleeTrigger>("enemy out of melee");
    wrapTrigger.template operator()<GuildInvalidTargetTrigger>("invalid target");
    wrapTrigger.template operator()<GuildNoKiteTrigger<EnemyTooCloseForSpellTrigger>>("enemy too close for spell");
    wrapTrigger.template operator()<GuildNoKiteTrigger<EnemyTooCloseForShootTrigger>>("enemy too close for shoot");
    wrapTrigger.template operator()<GuildEnemyTooCloseForAutoShotTrigger>("enemy too close for auto shot");
    auto wrapStableTarget = [&]<class Wrapped>(char const* name)
    {
        if (Action* act = context->GetAction(name); act && !dynamic_cast<Wrapped*>(act))
        {
            RetiredActions().emplace_back(act);
            created[name] = new Wrapped(ai);
        }
    };
    wrapStableTarget.template operator()<GuildStableTargetAction<DpsAoeAction>>("dps aoe");
    wrapStableTarget.template operator()<GuildStableTargetAction<AttackLeastHpTargetAction>>("attack least hp target");
    wrapStableTarget.template operator()<GuildStableTargetAction<DpsAssistAction>>("dps assist");
    wrapStableTarget.template operator()<GuildStableTargetAction<TankAssistAction>>("tank assist");
    wrapStableTarget.template operator()<GuildStableTargetAction<AggressiveTargetAction>>("aggressive target");
    // Phase 4: Route "toggle pet spell" through PetController::SyncAutocast and guard offensive racials + "use trinket".
    if (Action* togglePet = context->GetAction("toggle pet spell"); togglePet && !dynamic_cast<GuildTogglePetSpellAction*>(togglePet))
    {
        RetiredActions().emplace_back(togglePet);
        created["toggle pet spell"] = new GuildTogglePetSpellAction(ai);
    }
    auto wrapGuarded = [&](char const* name, CombatGuardKind kind)
    {
        if (Action* act = context->GetAction(name); act && !dynamic_cast<GuildGuardedAction*>(act))
        {
            RetiredActions().emplace_back(act);
            created[name] = new GuildGuardedAction(ai, act, kind);
        }
    };
    wrapGuarded("blood fury", CombatGuardKind::OffensiveRacial);
    wrapGuarded("berserking", CombatGuardKind::OffensiveRacial);
    wrapGuarded("arcane torrent", CombatGuardKind::OffensiveRacial);
    wrapGuarded("war stomp", CombatGuardKind::WarStomp);
    wrapStableTarget.template operator()<GuildTrinketAction>("use trinket");
    if (bot->getClass() == CLASS_MAGE)
    {
        if (Action* blink = context->GetAction("blink back"); blink && !dynamic_cast<GuildBlinkBackAction*>(blink))
        {
            RetiredActions().emplace_back(blink);
            created["blink back"] = new GuildBlinkBackAction(ai);
        }
        if (Action* nova = context->GetAction("frost nova"); nova && !dynamic_cast<GuildFrostNovaAction*>(nova))
        {
            RetiredActions().emplace_back(nova);
            created["frost nova"] = new GuildFrostNovaAction(ai);
        }
        if (Action* cone = context->GetAction("cone of cold"); cone && !dynamic_cast<GuildConeOfColdAction*>(cone))
        {
            RetiredActions().emplace_back(cone);
            created["cone of cold"] = new GuildConeOfColdAction(ai);
        }
        if (Action* blizzard = context->GetAction("blizzard"); blizzard && !dynamic_cast<GuildBlizzardAction*>(blizzard))
        {
            RetiredActions().emplace_back(blizzard);
            created["blizzard"] = new GuildBlizzardAction(ai);
        }
        if (Action* flamestrike = context->GetAction("flamestrike"); flamestrike && !dynamic_cast<GuildFlamestrikeAction*>(flamestrike))
        {
            RetiredActions().emplace_back(flamestrike);
            created["flamestrike"] = new GuildFlamestrikeAction(ai);
        }
    }
    if (bot->getClass() == CLASS_HUNTER)
    {
        if (Action* multi = context->GetAction("multi-shot"); multi && !dynamic_cast<GuildMultiShotAction*>(multi))
        {
            RetiredActions().emplace_back(multi);
            created["multi-shot"] = new GuildMultiShotAction(ai);
        }
        if (Action* volley = context->GetAction("volley"); volley && !dynamic_cast<GuildVolleyAction*>(volley))
        {
            RetiredActions().emplace_back(volley);
            created["volley"] = new GuildVolleyAction(ai);
        }
        if (Action* trap = context->GetAction("explosive trap"); trap && !dynamic_cast<GuildExplosiveTrapAction*>(trap))
        {
            RetiredActions().emplace_back(trap);
            created["explosive trap"] = new GuildExplosiveTrapAction(ai);
        }
    }
    if (bot->getClass() == CLASS_SHAMAN)
    {
        if (Action* nova = context->GetAction("fire nova"); nova && !dynamic_cast<GuildFireNovaAction*>(nova))
        {
            RetiredActions().emplace_back(nova);
            created["fire nova"] = new GuildFireNovaAction(ai);
        }
        if (Action* call = context->GetAction("call of the elements"); call && !dynamic_cast<GuildCallOfTheElementsAction*>(call))
        {
            RetiredActions().emplace_back(call);
            created["call of the elements"] = new GuildCallOfTheElementsAction(ai);
        }
        if (Action* walk = context->GetAction("water walking"); walk && !dynamic_cast<GuildWaterWalkingAction*>(walk))
        {
            RetiredActions().emplace_back(walk);
            created["water walking"] = new GuildWaterWalkingAction(ai);
        }
        if (Action* walk = context->GetAction("water walking on party"); walk && !dynamic_cast<GuildWaterWalkingOnPartyAction*>(walk))
        {
            RetiredActions().emplace_back(walk);
            created["water walking on party"] = new GuildWaterWalkingOnPartyAction(ai);
        }
    }
    // (Only a paladin's context knows the action.)
    if (bot->getClass() == CLASS_PALADIN)
    {
        if (Action* consecration = context->GetAction("consecration"); consecration && !dynamic_cast<GuildConsecrationAction*>(consecration))
        {
            RetiredActions().emplace_back(consecration);
            created["consecration"] = new GuildConsecrationAction(ai);
        }
        if (Action* command = context->GetAction("seal of command"); command && !dynamic_cast<GuildSealOfCommandAction*>(command))
        {
            RetiredActions().emplace_back(command);
            created["seal of command"] = new GuildSealOfCommandAction(ai);
        }
    }
    // Wrap qualified "party member to dispel::1..4" values with our dungeon/raid DispelTargetPolicy + soft-claim dedup.
    {
        std::unordered_map<std::string, UntypedValue*>& createdValues = ContextAccess::Values(context).created;
        for (uint32 dt = DISPEL_MAGIC; dt <= DISPEL_POISON; ++dt)
        {
            std::string const key = "party member to dispel::" + std::to_string(dt);
            auto const existing = createdValues.find(key);
            if (existing == createdValues.end() || !dynamic_cast<GuildPartyMemberToDispelValue*>(existing->second))
            {
                if (existing != createdValues.end() && existing->second)
                    RetiredValues().emplace_back(existing->second);
                createdValues[key] = new GuildPartyMemberToDispelValue(ai, dt);
            }
        }
    }
    if (bot->getClass() == CLASS_WARLOCK && !bot->IsInCombat())
        ApplySoloPet(ai, bot);
    // Attach the lightweight "ga dungeon" multiplier strategy while inside a dungeon/raid instance, and cleanly detach
    // it once back in open world so saved open-world strategy lists stay untouched.
    if (bot->GetMap() && bot->GetMap()->IsDungeon())
    {
        std::unordered_map<std::string, Strategy*>& createdStrategies = ContextAccess::Strategies(context).created;
        auto const it = createdStrategies.find("ga dungeon");
        if (it == createdStrategies.end() || !dynamic_cast<GuildDungeonStrategy*>(it->second))
            createdStrategies["ga dungeon"] = new GuildDungeonStrategy(ai);
        if (!ai->HasStrategy("ga dungeon", BOT_STATE_COMBAT))
            ai->ChangeStrategy("+ga dungeon", BOT_STATE_COMBAT);
        if (!ai->HasStrategy("ga dungeon", BOT_STATE_NON_COMBAT))
            ai->ChangeStrategy("+ga dungeon", BOT_STATE_NON_COMBAT);
    }
    else
    {
        if (ai->HasStrategy("ga dungeon", BOT_STATE_COMBAT))
            ai->ChangeStrategy("-ga dungeon", BOT_STATE_COMBAT);
        if (ai->HasStrategy("ga dungeon", BOT_STATE_NON_COMBAT))
            ai->ChangeStrategy("-ga dungeon", BOT_STATE_NON_COMBAT);
        ClearDungeonActionBackoff(bot->GetGUID());
    }
}

void BotDriver::CheckRaidChannel(Player* bot)
{
    // A patrol can enter the ground effect several seconds after the cast.
    // Recheck the actual destination, even if the primary target has moved.
    Spell* cast = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (!cast || !cast->m_targets.HasDst())
        return;
    uint32 const spell = cast->GetSpellInfo()->Id;
    uint32 const first = sSpellMgr->GetFirstSpellInChain(spell);
    if (first != 10 && first != 5740 && first != 16914 && first != 1510) // Blizzard, Rain of Fire, Hurricane, Volley
        return;
    WorldLocation const* dest = cast->m_targets.GetDstPos();
    DungeonAoeSpec const area = ClassifyDungeonAoe(bot, first, cast->GetSpellInfo(), nullptr, "");
    if (!area.isAoe || !dest)
        return;
    bool cc = false;
    if (Creature* hazard = DungeonAoeHazardTarget(bot, nullptr, dest->GetPositionX(), dest->GetPositionY(),
        dest->GetPositionZ(), area.spellRadius, area.spellRadius + 4.0f, cc))
    {
        sRunTrace.RaidEvent("channel_hazard", bot, hazard, spell, uint32(hazard->GetExactDist2d(dest) * 10), cc);
        bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
    }
}

void BotDriver::StopUnsafeDamage(Player* bot, DungeonCombatHold const& hold)
{
    if (!hold.unsafeTargets && !hold.holdPackAoe)
        return;
    // A tank can lose the margin between ticks of an existing aura.
    // Use normal player cancellation checks and leave the cooldown spent.
    if (hold.holdPackAoe && bot->GetSession() && bot->GetSession()->GetPlayer() == bot)
        // Bladestorm, Immolation Aura, Starfall, Sweeping Strikes and Blade Flurry.
        for (uint32 first : { 46924u, 50589u, 48505u, 12328u, 13877u })
            if (Aura const* aura = bot->GetAuraOfRankedSpell(first, bot->GetGUID()))
            {
                uint32 const spell = aura->GetId();
                WorldPacket cancel(CMSG_CANCEL_AURA, sizeof(uint32));
                cancel << spell;
                bot->GetSession()->HandleCancelAuraOpcode(cancel);
                if (!bot->HasAura(spell, bot->GetGUID()))
                    sRunTrace.RaidEvent("pack_cancel_aura", bot, bot, spell);
            }
    if (Unit* target = bot->GetVictim(); target && hold.WaitForThreat(target->GetGUID()))
        bot->AttackStop();
    for (CurrentSpellTypes slot : { CURRENT_AUTOREPEAT_SPELL, CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL })
        if (Spell* cast = bot->GetCurrentSpell(slot))
        {
            SpellInfo const* info = cast->GetSpellInfo();
            if (info->HasEffect(SPELL_EFFECT_INTERRUPT_CAST) || info->HasEffect(SPELL_EFFECT_DISPEL) ||
                IsHealingSpellInfo(info))
                continue;
            uint32 const first = sSpellMgr->GetFirstSpellInChain(info->Id);
            // An auto-repeat can outlive its target. Never follow the spell's
            // cached pointer from the planner between map updates.
            ObjectGuid const guid = cast->m_targets.GetUnitTargetGUID();
            bool unsafe = hold.holdPackAoe && ClassifyDungeonAoe(bot, first, info, nullptr, "").isAoe;
            if (!unsafe && hold.WaitForThreat(guid))
            {
                unsafe = !info->IsPositive();
                if (!unsafe && !guid.IsEmpty() && guid != bot->GetGUID())
                    if (Unit* target = ObjectAccessor::GetUnit(*bot, guid))
                        unsafe = bot->IsValidAttackTarget(target);
            }
            if (unsafe)
                bot->InterruptSpell(slot);
        }
}

void BotDriver::SetDungeonCombatHold(Player const* bot, DungeonCombatHold const& hold)
{
    if (!bot)
        return;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    dungeonHolds[bot->GetGUID()] = hold;
}

void BotDriver::ClearDungeonCombatHold(Player const* bot)
{
    if (!bot)
        return;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    dungeonHolds.erase(bot->GetGUID());
}

bool BotDriver::GetDungeonCombatHold(Player const* bot, DungeonCombatHold& out)
{
    if (!bot)
        return false;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    auto const it = dungeonHolds.find(bot->GetGUID());
    if (it == dungeonHolds.end())
        return false;
    if (it->second.expiresAt && int32(it->second.expiresAt - getMSTime()) <= 0)
    {
        dungeonHolds.erase(it);
        return false;
    }
    out = it->second;
    return true;
}

void BotDriver::SetDungeonBuffHold(Player const* bot, bool hold, uint32 ttlMs)
{
    if (!bot)
        return;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    if (!hold)
    {
        dungeonBuffHoldUntil.erase(bot->GetGUID());
        return;
    }
    uint32 const until = getMSTime() + std::max<uint32>(ttlMs, 500u);
    dungeonBuffHoldUntil[bot->GetGUID()] = until ? until : 1;
}

void BotDriver::ClearDungeonBuffHold(Player const* bot)
{
    if (!bot)
        return;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    dungeonBuffHoldUntil.erase(bot->GetGUID());
}

bool BotDriver::IsDungeonBuffHeld(Player const* bot)
{
    if (!bot)
        return false;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    auto const it = dungeonBuffHoldUntil.find(bot->GetGUID());
    if (it == dungeonBuffHoldUntil.end())
        return false;
    if (int32(it->second - getMSTime()) <= 0)
    {
        dungeonBuffHoldUntil.erase(it);
        return false;
    }
    return true;
}

void BotDriver::SetPullWalkInActive(Player const* bot, bool active)
{
    if (!bot)
        return;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    if (active)
        pullWalkInBrakes.insert(bot->GetGUID());
    else
        pullWalkInBrakes.erase(bot->GetGUID());
}

bool BotDriver::ConsumePullWalkInBrake(Player const* bot)
{
    if (!bot)
        return false;
    std::lock_guard<std::mutex> guard(dungeonHoldLock);
    return pullWalkInBrakes.erase(bot->GetGUID()) > 0;
}

void BotDriver::RecordCoordinationClaim(ObjectGuid targetGuid, uint32 key, ObjectGuid claimerGuid, uint32 durationMs)
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::lock_guard<std::mutex> guard(coordClaimLock);
    if (coordClaims.size() > 256)
    {
        for (auto it = coordClaims.begin(); it != coordClaims.end();)
            it = int32(it->second.expiresAt - now) <= 0 ? coordClaims.erase(it) : std::next(it);
    }
    coordClaims[CoordClaimKey{ targetGuid, key }] = CoordClaimEntry{ claimerGuid, now + durationMs };
}

bool BotDriver::IsClaimedByOther(ObjectGuid targetGuid, uint32 key, ObjectGuid selfGuid)
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::lock_guard<std::mutex> guard(coordClaimLock);
    auto const it = coordClaims.find(CoordClaimKey{ targetGuid, key });
    if (it == coordClaims.end())
        return false;
    if (int32(it->second.expiresAt - now) <= 0)
    {
        coordClaims.erase(it);
        return false;
    }
    return it->second.claimer != selfGuid;
}

void BotDriver::EquipUpgrades(Player* bot)
{
    if (bot)
        GearPlan::Equip(bot);
    if (PlayerbotAI* ai = GetAI(bot))
        ai->DoSpecificAction("equip upgrade", Event(), true);
}

bool BotDriver::VoteOnRolls(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    Group* group = bot->GetGroup();
    if (!ai || !group)
        return false;
    bool open = false;
    for (Roll const* roll : group->GetRolls())
    {
        auto vote = roll->playerVote.find(bot->GetGUID());
        open = open || (vote != roll->playerVote.end() && vote->second == NOT_EMITED_YET);
    }
    return open && ai->DoSpecificAction("loot roll", Event(), true);
}

namespace
{
    // nextAICheckDelay is protected; its pointer to member through a class derived from PlayerbotAIBase reads it.
    struct AIDelayPeek : PlayerbotAIBase
    {
        static uint32 Of(PlayerbotAIBase const* ai) { return ai->*(&AIDelayPeek::nextAICheckDelay); }
    };
}

// What may keep playerbots' AI of a character from acting: UpdateAI returns before its engines run while the session
// logs out, while an action's time or a pause of the module runs (nextAICheckDelay), while a spell is being cast, and
// while Playerbots.BotActiveAlone gives the bot no share (not a player's guild for playerbots, nobody near).
std::string BotDriver::AIState(Player* bot)
{
    if (!bot)
        return "-";
    if (GuildAdventure::IdleAI::IsSet(bot->GetGUID()))
        return "a placeholder (played by hand)";
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    if (!ai)
        return "none";
    std::string text;
    auto add = [&text](std::string const& part)
    {
        text += (text.empty() ? "" : ", ") + part;
    };
    if (WorldSession* session = bot->GetSession(); !session)
        add("no session");
    else if (session->IsLoggingOut())
        add("its session logs out");
    // After every update of its AI playerbots waits Playerbots.ReactDelay plus up to 200 ms (YieldThread), and a cast
    // holds it for the global cooldown (1.5 s), so a short delay is nearly always there; only a longer one holds the AI
    // (an action's time, a pause of the module).
    constexpr uint32 HeldFromMs = 2000;
    if (uint32 const delay = AIDelayPeek::Of(ai); delay > HeldFromMs)
    {
        // Whether the module set it: its last long pause, while that can still be running.
        std::string who = "mod-playerbots' own (an action's time)";
        {
            std::lock_guard<std::mutex> guard(longPauseLock);
            if (auto const found = longPauses.find(bot->GetGUID()); found != longPauses.end() &&
                getMSTimeDiff(found->second.at, getMSTime()) < found->second.ms + 500)
            {
                std::string file = found->second.file ? found->second.file : "?";
                if (std::size_t const slash = file.find_last_of("/\\"); slash != std::string::npos)
                    file = file.substr(slash + 1);
                who = Acore::StringFormat("the module's pause of {} ms from {}:{}", found->second.ms, file, found->second.line);
            }
        }
        if (who.starts_with("mod-playerbots"))
        {
            std::lock_guard<std::mutex> guard(holdSetterLock);
            if (auto const found = holdSetters.find(bot->GetGUID()); found != holdSetters.end() &&
                getMSTimeDiff(found->second.at, getMSTime()) < found->second.ms + 1000)
                who = Acore::StringFormat("mod-playerbots' {} of {} ms, {} ms ago", found->second.action.starts_with("set outside") ?
                    found->second.action : "action \"" + found->second.action + "\"",
                    found->second.ms, getMSTimeDiff(found->second.at, getMSTime()));
        }
        add(Acore::StringFormat("held for {} ms more ({})", delay, who));
    }
    Spell* spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!spell)
        spell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (spell && spell->GetSpellInfo())
        add(Acore::StringFormat("casting {} ({}, state {})", GuildAdventure::DbcText(spell->GetSpellInfo()->SpellName), spell->GetSpellInfo()->Id,
            uint32(spell->getState())));
    add(ai->IsInRealGuild() ? "in a player's guild for playerbots" : "not in a player's guild for playerbots");
    add(ai->AllowActivity(ALL_ACTIVITY) ? "active" : "inactive (Playerbots.BotActiveAlone)");
    add(ai->GetState() == BOT_STATE_COMBAT ? "combat engine" : ai->GetState() == BOT_STATE_DEAD ? "dead engine" :
        "non-combat engine");
    return text;
}

std::string BotDriver::DescribeAI(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return "no AI";

    Engine* engine = ai->GetCurrentEngine();
    std::string text = "ai: " + AIState(bot) + "; last action: ";
    text += engine ? engine->GetLastAction() : std::string("-");
    text += "; nc strategies: ";
    std::string strategies;
    for (std::string const& name : ai->GetStrategies(BOT_STATE_NON_COMBAT))
        strategies += (strategies.empty() ? "" : ",") + name;
    text += strategies;
    text += "; combat strategies: ";
    strategies.clear();
    for (std::string const& name : ai->GetStrategies(BOT_STATE_COMBAT))
        strategies += (strategies.empty() ? "" : ",") + name;
    text += strategies;
    return text;
}

uint8 BotDriver::SoloRole(Player* bot)
{
    if (!GetAI(bot))
        return 0;
    BotRoles const roles = AiFactory::GetPlayerRoles(bot);
    if (roles & BOT_ROLE_HEALER)
        return 2;
    return (roles & BOT_ROLE_TANK) && !(roles & BOT_ROLE_DPS) ? 1 : 0;
}

bool BotDriver::IsTank(Player* bot, bool bySpec)
{
    return bot && GetAI(bot) && PlayerbotAI::IsTank(bot, bySpec);
}

bool BotDriver::IsHeal(Player* bot, bool bySpec)
{
    return bot && GetAI(bot) && PlayerbotAI::IsHeal(bot, bySpec);
}

bool BotDriver::RedirectEnemyPetTarget(Player* bot)
{
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->IsInCombat())
        return false;
    // Never interrupt a queued next-swing melee spell (Heroic Strike / Cleave / Maul / Raptor Strike).
    if (bot->GetCurrentSpell(CURRENT_MELEE_SPELL))
        if (Unit* victim = bot->GetVictim(); victim && victim->IsAlive() && bot->IsWithinMeleeRange(victim))
            return false;
    PlayerbotAI* ai = GetAI(bot);
    AiObjectContext* ctx = ai ? ai->GetAiObjectContext() : nullptr;
    if (!ctx)
        return false;
    Unit* cur = ctx->GetValue<Unit*>("current target")->Get();
    if (!cur)
        cur = bot->GetVictim();
    Unit* owner = ResolveEnemyPetOwner(bot, cur);
    if (!owner || owner == cur)
        return false;
    ctx->GetValue<Unit*>("current target")->Set(owner);
    bot->SetTarget(owner->GetGUID());
    if (bot->GetVictim() == cur)
        bot->Attack(owner, true);
    return true;
}

uint32 BotDriver::TraceCheatMask(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    return sPlayerbotAIConfig.BotCheatMask | (ai ? uint32(ai->GetCheat()) : 0u);
}

std::string BotDriver::LastAction(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    Engine* engine = ai ? ai->GetCurrentEngine() : nullptr;
    return engine ? engine->GetLastAction() : std::string();
}

std::string BotDriver::CurrentStrategies(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return {};
    std::string out;
    for (std::string const& name : ai->GetStrategies(ai->GetState()))
        out += (out.empty() ? "" : ",") + name;
    return out;
}

char BotDriver::EngineStateChar(Player* bot)
{
    PlayerbotAI* ai = GetAI(bot);
    if (!ai)
        return (bot && !bot->IsAlive()) ? 'd' : ((bot && bot->IsInCombat()) ? 'c' : 'n');
    switch (ai->GetState())
    {
        case BOT_STATE_COMBAT: return 'c';
        case BOT_STATE_DEAD:   return 'd';
        default:               return 'n';
    }
}

namespace
{
    struct ViscidusPhaseEntry
    {
        uint8 phase = 0;
        uint32 expiresAt = 0;
    };
    std::mutex sViscidusPhaseLock;
    std::unordered_map<uint32, ViscidusPhaseEntry> sViscidusPhases;
}

void BotDriver::SetViscidusPhase(uint32 instanceId, uint8 phase, uint32 ttlMs)
{
    std::lock_guard<std::mutex> guard(sViscidusPhaseLock);
    if (!phase || !ttlMs)
    {
        sViscidusPhases.erase(instanceId);
        return;
    }
    sViscidusPhases[instanceId] = { phase, getMSTime() + ttlMs };
}

uint8 BotDriver::GetViscidusPhase(uint32 instanceId)
{
    uint32 const now = getMSTime();
    std::lock_guard<std::mutex> guard(sViscidusPhaseLock);
    auto const itr = sViscidusPhases.find(instanceId);
    if (itr == sViscidusPhases.end())
        return 0;
    if (now >= itr->second.expiresAt)
    {
        sViscidusPhases.erase(itr);
        return 0;
    }
    return itr->second.phase;
}
