/*
 * BotDriver: the one place where the order planner touches mod-playerbots internals (docs/orders.md "Executor").
 *
 * The module decides what a guild bot does; mod-playerbots carries it out. Three levers, all used on the world
 * thread outside map updates (the bot AI runs in map updates, so nothing here races it):
 *   - Strategy profiles of the bot's non-combat engine (adventure / follow / hold).
 *   - The NewRpg status of the bot (botAI->rpgInfo): "go to a position" (GO_GRIND / GO_CAMP), "work this quest"
 *     (DO_QUEST), "visit this NPC" (WANDER_NPC with a fixed target), "rest". NewRpg's actions do the movement,
 *     talk to quest givers, sell, repair and buy; the "grind" strategy fights. On this server NewRpg never picks a
 *     status by itself: every Playerbots.RpgStatusProbWeight.* is 0, so an idle NewRpg falls back to REST until the
 *     planner gives it the next status.
 *   - Master and group: only bots that follow have a master and sit in the owner's party.
 */

#ifndef MOD_GUILD_ADVENTURE_BOT_DRIVER_H
#define MOD_GUILD_ADVENTURE_BOT_DRIVER_H

#include "ObjectGuid.h"
#include <initializer_list>
#include <list>
#include <memory>
#include <source_location>
#include <string>
#include <unordered_set>
#include <vector>

class Creature;
class DynamicObject;
class Item;
class PathGenerator;
class Player;
class SpellInfo;
class PlayerbotAI;
class Quest;
class Unit;
class WorldObject;
struct ItemTemplate;

namespace GuildAdventure
{
    enum class StrategyProfile : uint8
    {
        None,
        Adventure, // quest, grind, travel through NewRpg; no master
        Travel,    // NewRpg without "grind": walks and talks, fights only what attacks it
        Follow,    // follow the master
        Hold       // stand still, fight back when attacked
    };

    char const* ToString(StrategyProfile profile);

    // NewRpg statuses the planner uses, mirrored so callers need no playerbots header.
    enum class RpgState : uint8
    {
        Idle,
        GoGrind,
        GoCamp,
        WanderRandom,
        WanderNpc,
        DoQuest,
        TravelFlight,
        Rest,
        Other
    };

    char const* ToString(RpgState state);

    namespace BotDriver
    {
        PlayerbotAI* GetAI(Player* bot);

        // Whether mod-playerbots fights with this character in melee (its class and talents), and the distance it
        // keeps to its target when it does not.
        bool FightsInMelee(Player* bot);
        float StandRange(Player* bot);
        // A strategy of the bot's combat engine on or off; true when that changed something.
        bool SetCombatStrategy(Player* bot, char const* name, bool on);
        bool HasCombatStrategy(Player* bot, char const* name);
        // A strategy of mod-playerbots in and out of a fight (a paladin's or priest's "rshadow": shadow resistance
        // aura, shadow protection); true when it changed.
        bool SetStrategyEverywhere(Player* bot, char const* name, bool on);
        // The blessing mod-playerbots' plan of the group leaves to this paladin next (its spell; 0: none, or not yet).
        // Also for a character its owner plays by hand (its placeholder AI never casts, and the bots of its group
        // leave its share of the blessings to it).
        uint32 BlessingLeftTo(Player* paladin, ObjectGuid& target);
        // A second shaman of a group: of each element the other totem than the first shaman's, where it knows it.
        // The changes for the log ("stoneskin for strength of earth, ..."); empty: nothing changed.
        std::string ComplementTotems(Player* first, Player* second);
        // The spell mod-playerbots knows by a name for this bot ("throw", "shoot bow"), 0: none.
        uint32 SpellIdByName(Player* bot, std::string const& name);
        // It knows that spell and could cast it at the target now, once its own cast under way is broken off: ready, in its
        // range and sight, with the mana for it. (To ask before a heal is broken off for it.)
        bool CouldCast(Player* bot, Unit* target, std::string const& name);
        // Casts the first of these it knows, that is ready and that reaches the target. True when one was cast.
        bool CastFirst(Player* bot, Unit* target, std::initializer_list<char const*> names);

        // True if the bot's non-combat engine matches the profile (cheap; checked every planner tick).
        bool HasProfile(Player* bot, StrategyProfile profile);
        void ApplyProfile(Player* bot, StrategyProfile profile);

        // The bot's playerbots master (nullptr if none).
        Player* GetMaster(Player* bot);
        void SetMaster(Player* bot, Player* master);

        // Group policy: an autonomous bot leaves a normal party or raid (never a battleground or dungeon-finder
        // group); a following bot joins its master's party (no summon).
        void LeaveNormalGroup(Player* bot);
        bool JoinGroupOf(Player* bot, Player* master);

        RpgState GetRpgState(Player* bot);
        // Seconds the current NewRpg status has lasted.
        uint32 GetRpgStateSeconds(Player* bot);
        // The quest of a DO_QUEST status (0 otherwise).
        uint32 GetRpgQuest(Player* bot);

        // Walk to a position. grindOnArrival: GO_GRIND (fights around the spot afterwards) instead of GO_CAMP
        // (visits NPCs around the spot afterwards). Only quest mobs and attackers are fought on the way.
        void GoTo(Player* bot, uint32 mapId, float x, float y, float z, bool grindOnArrival);
        // Work one objective of a quest in the log at a known spot (objectiveIndex: 0-3 creature/GO, 4-9 item);
        // without a spot NewRpg picks one from the quest's POIs.
        void DoQuest(Player* bot, Quest const* quest, int32 objectiveIndex, bool hasSpot, float x, float y, float z);
        // Walk to and interact with a creature or game object in sight: quest accept / reward, sell, repair, buy.
        void Visit(Player* bot, ObjectGuid target);
        // True while NewRpg's visit goes to this target (after a while at one it picks the next NPC by itself).
        bool IsVisiting(Player* bot, ObjectGuid target);
        // True once NewRpg stood at the visit target (it has talked, sold, repaired and bought by then).
        bool HasReachedVisitTarget(Player* bot, ObjectGuid target);
        void Rest(Player* bot);
        // playerbots' list of "real" guilds (a guild whose leader plays on an account of a person): their bots run their
        // whole AI, every other bot alone gets the share Playerbots.BotActiveAlone gives (10 %). playerbots reads the list
        // at startup and once an hour, so a guild founded since is not on it (RosterService::Update reads it again).
        bool IsRealGuild(uint32 guildId);
        void ReloadRealGuilds();
        // Walk to a flight master, learn its flight path and fly the route (nodes the bot knows; NewRpg pays).
        void Fly(Player* bot, uint32 flightMasterEntry, uint32 mapId, float x, float y, float z, std::vector<uint32> const& route);

        // Boarding and leaving a ship: the bot cannot path onto a moving model, so it steps the last yards with a
        // short same-map teleport (from the pier onto the deck, from the deck onto the pier). Never used for travel.
        void Hop(Player* bot, float x, float y, float z);
        void LeaveTransport(Player* bot);

        // NewRpg gave up on the quest (no progress at its spot for 5 minutes, or it could not be turned in).
        bool HasAIGivenUp(Player* bot, uint32 questId);
        void ForgetAIGivenUp(Player* bot, uint32 questId);
        // Removes a quest from the bot's quest log like the client's "abandon quest".
        void AbandonQuest(Player* bot, uint32 questId);

        // playerbots counts deaths since the last repair and, for a bot without a client master, revives it after five
        // and teleports it to a random grinding spot for its level (RandomPlayerbotMgr::Revive), after ten it picks a
        // start-zone graveyard. Guild bots never get that teleport-for-level: their count is reset while they live.
        void ResetDeathCount(Player* bot);
        uint32 GetDeathCount(Player* bot);

        // NewRpg's long-distance walk teleports a bot straight to its destination when it has not come 5 yd closer for
        // 90 s (NewRpgBaseAction::MoveFarTo, stuck recovery). For a guild bot that is a teleport by order; the planner
        // has its own stuck rules (OrderService::UpdateStuck) and gives such a target up instead, so the counter's clock
        // is held back here (the progress it measures is kept).
        void HoldOffStuckTeleport(Player* bot);
        // The quest giver NewRpg is walking to "in passing" stands at (x, y, z) and cannot be reached: NewRpg skips it
        // from now on (as it does by itself after a minute at a giver, which never happens while its walk is cancelled
        // over and over). The bot's map thread, or the world thread outside map updates. True when there was one.
        bool GiveUpQuestGiverAt(Player* bot, float x, float y, float z);

        // playerbots mounts a bot for long walks. A bot that leads a follower on foot must not ride ahead of it: the
        // "mount" strategy is taken out while it does, and the bot gets off its mount.
        void SetMountAllowed(Player* bot, bool allowed);
        // Keep the formation from cancelling a real mount cast while following a mounted raid leader.
        bool FollowRaidMount(Player* bot, bool retry);
        // Proactively summons the bot's best ground mount before/during an outdoor walk (>= 45 yd) instead of waiting
        // for mod-playerbots' low-priority timer. Checks the next 20 yd along the route first and skips mounting if
        // the bot would enter an indoor/cave area, deep water, or a hostile creature's aggro radius within 20 yd.
        // Returns true if a mount cast was started on this call.
        bool TryMountForTravel(Player* bot, float nextX, float nextY, float nextZ, float totalDist);
        // Most recent reason TryMountForTravel skipped mounting for this bot (empty if mounted or none recorded).
        [[nodiscard]] std::string LastMountBlockReason(ObjectGuid guid);
        // Clears stale MOVEMENTFLAG_FALLING / MOVEMENTFLAG_FALLING_FAR trapped by continuous server splines once the
        // bot is grounded or moving along a non-falling spline (returns true when a stale flag was cleared).
        bool ClearStaleFallingFlag(Player* bot);
        // playerbots' loot strategy has a target within `range` of the bot that it can loot (a chest, a pumpkin, a
        // corpse). It gets the bot off its mount for that; SetMountAllowed(false) keeps the bot off it meanwhile.
        [[nodiscard]] bool HasLootTarget(Player* bot, float range, std::string* name = nullptr, WorldObject** found = nullptr);
        // That target is put off: playerbots turns to it again later, if at all.
        void DeferLootTarget(Player* bot);

        // Makes the bot attack a unit it would not pick by itself (what attacks the NPC of a quest event): playerbots'
        // "attack" action without its chat answers. False when the target cannot be attacked from where the bot stands.
        // Without requireSight a target behind a corner is taken too: the bot's own movement goes to it (a dungeon
        // group that goes to help one of its members).
        bool Attack(Player* bot, Unit* target, bool requireSight = true);
        // What the bot's AI is about to attack or attacks (its "current target", else its victim); nullptr = nothing.
        Unit* IntendedTarget(Player* bot);
        // The AI lets go of its target: no attack, no cast, no walk towards it (the planner decides what comes next).
        void DropTarget(Player* bot);
        // The raid target icon the bot's AI takes as its damage target first ("skull", "cross", ...; mod-playerbots' "rti"
        // value, "skull" unless somebody changed it).
        void SetRti(Player* bot, std::string const& icon);
        // Lets go of a target the AI picked that the module does not want fought, without stopping the bot's walk: only
        // a chase of that target and a cast at it end. (DropTarget stops every movement: called four times a second
        // for a creature mod-playerbots picks again at every look, it held two bots in Stranglethorn on the spot for
        // two minutes, "movement 0; rpg do quest", their NewRpg walk to the quest's spot cleared at every look.)
        void LetGo(Player* bot, Unit* target);
        // Whether the bot let go of that creature in the last 30 s (mod-playerbots' "attack anything" leaves it alone).
        bool IsLetGo(Player const* bot, Unit const* target);

        // Proactive pull filter for mod-playerbots' "grind target" / "attack anything" (read on map threads, written
        // on the world thread by OrderService). Filters out bystanders, holiday spawns, off-work creatures, and
        // undying/let-go targets BEFORE AttackAnythingAction selects them and clears MotionMaster (eliminating
        // stop-and-go halts beside neutral/non-quest mobs), and lets objective bots skip closer non-quest mobs to
        // pick their actual quest target immediately.
        struct PullFilter
        {
            bool enabled = false;
            bool holdAll = false;
            bool restrictToWork = false;
            bool allowHoliday = false;
            uint32 workEntry = 0;
            std::unordered_set<uint32> wantedEntries;
            std::unordered_set<ObjectGuid> undying;
            std::unordered_set<uint64> avoidedSpawns;
        };
        void SetPullFilter(Player const* bot, PullFilter filter);
        void SetPullFilterHold(ObjectGuid guid, bool holdAll);
        void ClearPullFilter(ObjectGuid guid);

        // Lets a ghost accept the spirit healer's resurrection the way a client does (CMSG_SPIRIT_HEALER_ACTIVATE): back
        // to life at the graveyard with half health and mana, resurrection sickness and the durability loss. False
        // when the healer is out of interaction range.
        bool ResurrectAtSpiritHealer(Player* bot, Creature* healer);

        // At a vendor: playerbots' "buy" (ammo, reagents and consumables the bot uses, within its money). NewRpg only buys
        // when the bot also has something to sell. One call buys only one kind of consumable (food and drink share an
        // inventory type), so food and drink are bought by the planner itself (OrderService, BuyProvisions).
        void BuyFromVendor(Player* bot);

        // Rest (OrderService::StepRest): the AI does nothing for that long, so it does not stand up from its food or
        // drink to buff or loot. An attack wakes it at once (PlayerbotAI::UpdateAI resets the delay when the combat
        // state changes).
        // (The caller's place is kept for a pause of 3 s or more, so AIState can name who holds the AI.)
        void PauseAI(Player* bot, uint32 ms, std::source_location where = std::source_location::current());
        // The bot's own rotation spends no stun for a while: its raid needs them at a moment of its own.
        void HoldStuns(Player const* bot, uint32 durationMs);
        bool StunsHeld(Player const* bot);
        // True while the module itself holds this bot's AI paused (PauseAI).
        bool IsAIPaused(Player const* bot);
        // True while Bloodlord Mandokir (11382, Zul'Gurub) is actively watching this bot with Threatening Gaze (24314),
        // including the 2.0 s SPELL_WATCH cast windup before the aura lands (AzerothCore boss_mandokir tracks threat
        // starting at cast begin, not aura apply).
        bool IsMandokirWatched(Player const* bot);
        // Clamp mod-playerbots' GetReactDelay() idle sleep (2-20 s in cities/inns where PLAYER_FLAGS_RESTING is set,
        // 1-3 s outdoors) while the planner is actively moving a character on a task, without interrupting casts,
        // drinking/sitting, loot, or module-requested PauseAI holds.
        void WakeFromIdleYield(Player* bot, bool watched);
        // Ground effects (the owner, 2026-11-14: [quote left out]):
        // mod-playerbots' strategy "avoid aoe" steps out of a hostile cloud, fire or trap, in and out of combat. Its
        // switch Playerbots.AutoAvoidAoe is read by nothing in our pin, so no bot had it: KeepAvoidAoe puts it on.
        void KeepAvoidAoe(Player* bot);
        // The hostile ground effect the bot stands in (an area aura of a dynamic object: a cloud, a puddle, a fire), its
        // spell's name; empty when it stands in none.
        std::string GroundEffectOn(Player* bot);
        // The dynamic object of that effect (its middle, radius and time left), or none.
        DynamicObject const* GroundEffectObject(Player* bot);
        // The spell id of the hostile ground/area effect the bot stands in (0 when none), for RunTrace.
        uint32 GroundEffectSpellId(Player* bot);
        // Steps out of it now with mod-playerbots' own action, also while the module holds the AI (a rest, a hold).
        bool StepOutOfGroundEffect(Player* bot);
        void MoveClearOfHazard(Player* player, float x, float y, float z, bool insideHazard);
        void FaceHeldPack(Player* tank);

        // Unified combat ground-hazard descriptor (hostile DynamicObjects, damage Traps, pulsing trigger NPCs like
        // Viscidus's Toxic Slime, active channeled self-AoEs, plus short-term 2.5 s memory across repulse gaps).
        // An exploding Anubisath (Defender, Guardian): its fire reaches 20 yd and the target's own reach, its Shadow Storm
        // whoever is 25 yd off or more.
        constexpr float ExplodeYards = 21.3f;
        constexpr float ShadowStormFrom = 25.0f;
        // How far a member still gets before that burst (6 s into an aura of 7 s that everybody sees), a second kept in
        // hand.
        float ExplodeRunYards(Player* member, Unit* burster);

        struct CombatHazard
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
            float radius = 0.0f;
            bool persistent = false; // persistent ground AoE / trap / pulsing slime (tank should drag boss away)
            bool fromPlayer = false; // cast by a player / MC'd raid member (step out personally, never drag a boss for it)
            float outer = 0.0f;              // > 0: farther off than this something else reaches (an Anubisath's Shadow Storm)
        };
        bool CrossesLiveHazard(Player* bot, PathGenerator const& path, bool usesPath, float x, float y, float z);
        std::vector<CombatHazard> CollectCombatHazards(Player* bot, float range = 35.0f);
        bool CrossesCombatHazard(Player const* bot, float x, float y, std::vector<CombatHazard> const& hazards);
        bool IsPointInCombatHazard(float x, float y, float z, std::vector<CombatHazard> const& hazards, float margin = 1.5f);
        bool FindSafeSpotFromHazards(Player* bot, std::vector<CombatHazard> const& hazards,
            float& outX, float& outY, float& outZ, float margin = 2.0f, bool tankDrag = false, Unit const* dragTarget = nullptr);
        // For who is cornered (FindSafeSpotFromHazards finds no clean way): the free spot with the fewest yards through the
        // hazards on the way to it.
        bool FindWayThroughHazards(Player* bot, std::vector<CombatHazard> const& hazards, float& outX, float& outY, float& outZ);
        bool FindSafeMeleeSpot(Player* bot, Unit const* target, std::vector<CombatHazard> const& hazards,
            float& outX, float& outY, float& outZ, float margin = 1.5f);
        void SetTankHazardDrag(ObjectGuid botGuid, uint32 durationMs);
        bool IsTankHazardDragging(ObjectGuid botGuid);
        void ClearCombatHazardState(ObjectGuid botGuid);
        // Closest live hostile attacker currently within melee threat reach (meleeRange + 7.5 yd) of `tank`, preferring
        // `preferredThreat` when it is in reach. Used to ensure tanks never turn their backs while being struck.
        Unit const* ActiveMeleeThreat(Player const* tank, Unit const* preferredThreat = nullptr);
        // Moves `tank` toward (x, y, z) without ever exposing its back to an attacker within melee reach: runs forward
        // when no attacker is in melee range or the destination keeps the boss in the front arc; backpedals via
        // MovePointBackwards (OrientationInversed) when retreating away from the boss; strafes via MoveSplineInit with
        // OrientationFixed when moving laterally. Returns true when a facing-protected move (backpedal/strafe) ran.
        bool MoveTankFacing(Player* tank, Unit const* preferredThreat, float x, float y, float z, bool generatePath = true);

        // Talents changed (SpecService): mod-playerbots chooses its strategies (damage, tank, healer) from the talent
        // tree with the most points again. The planner puts its strategy profile back on its next tick.
        void ResetStrategies(Player* bot);
        // A shaman's totems follow the place: in the open world one Searing Totem per fight, in a dungeon what its
        // talents give (mod-playerbots sets four totems for every fight: Strength of Earth, Magma, Healing Stream
        // and Windfury for an enhancement shaman, about a third of its mana each time it has walked 30 yards; a
        // level-37 shaman that led a squad spent 20 to 48 % of its mana per creature and rested after every second
        // one). 0: nothing changed, 1: the one totem is set, 2: the full set is back.
        uint8 KeepTotems(Player* bot);
        // A shaman's water, air, and/or earth totems for a fight that wants them (AQ40 poison: Cleansing + Nature
        // Resistance; Magmadar/Onyxia/Nefarian/Gluth fear: Tremor). Null or empty slots leave that element unchanged.
        // True when it changed something.
        bool SetTotems(Player* bot, char const* water, char const* air, char const* earth = nullptr);
        // A healer's focus heal targets (mod-playerbots heals only them while the list is set; empty: everybody again).
        void SetFocusHeal(Player* bot, std::list<ObjectGuid> const& targets);

        // Loot filter (docs/storage.md): true if the bot will use this looted item itself, by playerbots' item usage:
        // an equipment upgrade, a quest starter it can take, food, drink or potions it keeps, ammunition, a class
        // reagent it needs. Such an item stays in its bags instead of going to the guild storage.
        bool WantsItem(Player* bot, Item* item);
        // Guild storage (StorageSupply): true if playerbots rates this kind of item as equipment the bot should wear
        // instead of (or in addition to) what it wears now; EquipUpgrades makes it put on the upgrades in its bags.
        bool IsUpgrade(Player* bot, uint32 itemEntry, int32 randomProperty);
        // A necklace, ring, trinket, relic, or (for mages, priests, warlocks and druids) something held in the off
        // hand, that the bot can use and has a bare place for. The module's own rule: mod-playerbots never rates
        // such a piece as worth putting on where the bot wears nothing (its armour rule wants the armour kind of the
        // class for everything but cloaks, and these have none). Part of IsUpgrade and WantsItem.
        bool FillsEmptyPlace(Player* bot, ItemTemplate const* proto);
        bool IsJewellery(ItemTemplate const* proto);
        // True when the bot may not wear one more of this kind beside what it wears outside exceptSlot: a unique-
        // equipped piece it wears already, a limit category it has filled, an item it may carry only so many of
        // (MaxCount) that are all worn. mod-playerbots' own check counts wrong (its "equipped" count tells only the
        // bank apart) and rates such a piece as an upgrade for the other finger or trinket place; 13 of the owner's bots
        // took a second jewelcrafted ring out of the guild storage after every restart and put it back
        // (2026-11-14). Part of IsUpgrade, WantsItem and FillsEmptyPlace.
        bool WearsUniqueAlready(Player const* bot, ItemTemplate const* proto, uint8 exceptSlot = 255 /* NULL_SLOT */);
        // A piece only for the off hand (held in it, a shield, an off-hand weapon) while the bot holds a two-hand weapon
        // (without Titan's Grip): mod-playerbots calls it an upgrade for the empty off hand and tries to put it on at
        // every loot ("Equipping Antipodean Rod", a mage with its staff, the owner 2026-11-25). No upgrade (IsUpgrade, WantsItem).
        bool OffHandUnderTwoHand(Player const* bot, ItemTemplate const* proto);
        // A caster's hands as a whole (the owner, 2026-11-26: [quote left out]): mod-playerbots compares a two-hand weapon with the main hand alone, a staff counting half and a
        // caster's one-hand weapon 65 % of their stats, so a staff could take the place of a one-hander and an orb worth
        // more together. For a caster (mage, priest, warlock, a druid but a feral one, a shaman that cannot dual wield):
        // a two-hand weapon is an upgrade only when its stats are worth more than those of the main and off hand it would
        // replace, and a one-hand weapon in place of a two-hander only when it alone is worth more than the two-hander
        // (an off-hand piece then comes on top). Part of IsUpgrade and WantsItem.
        bool CasterHandsNoBetter(Player* bot, ItemTemplate const* proto, int32 randomProperty);
        // playerbots' score of that kind of item for this bot's class and spec (higher is better).
        float ItemScore(Player* bot, uint32 itemEntry, int32 randomProperty);
        // The same score for many kinds of item at once: one calculator, whose weights for the bot are made once
        // (scores[i] for items[i]: entry and random property). World thread only.
        void ItemScores(Player* bot, std::vector<std::pair<uint32, int32>> const& items, std::vector<float>& scores);
        // The scores of pieces of gear (no random property) beside that of what the bot wears in the place each would
        // take: of two fingers, trinkets or weapon hands the weaker one, both hands for a two-hand weapon. World thread.
        struct PieceScore
        {
            float piece = 0.0f;
            float worn = 0.0f;
        };
        void PieceScores(Player* bot, std::vector<ItemTemplate const*> const& pieces, std::vector<PieceScore>& scores);
        // The talent tree the scores follow (mod-playerbots' spec tab of the bot).
        uint8 SpecTab(Player* bot);
        // The stat weights the scores follow are those of the owner's wowbot335 research (ga_stat_weight, generated by
        // tools/gen_stat_weights.py; docs/orders.md "Stat weights from wowbot335"): mod-playerbots patch 0002 lets the
        // module fill them in place of mod-playerbots' own, for its own item choices (loot, "equip upgrade") and the
        // module's alike. Startup (world thread): loads the table and puts the hook in (GuildAdventure.StatWeights.Enable).
        void LoadStatWeights();
        // Configures mod-playerbots' NewRpg hooks for planner-driven walks (patch 0003: GoCamp skips in-passing
        // quest-giver detours and 360-degree random fallback nudges on MoveFarTo failure).
        void ConfigureNewRpg();
        // The bot's dungeon set is on for a role (1 tank, 2 healer) or off (0): a Blood death knight and a Feral druid
        // are rated by their tree's tank profile while it is on. World thread (RoleService); read by the hook on any thread.
        void SetRoleMode(ObjectGuid bot, uint8 role);
        void EquipUpgrades(Player* bot);
        // mod-playerbots' own "drink" and "food" actions of this bot keep to the leader's thresholds (Rest.BelowMana,
        // Rest.BelowHealth): its grind strategy drinks below 85 % mana whatever the settings say. Puts the module's
        // versions of the two actions into the bot's AI context; cheap when they are there already (the context is
        // made anew now and then). And a paladin's "consecration" only against Fight.ConsecrationMinFoes foes (the owner:
        // no Consecration against a single target). World thread only.
        void GuardConsumables(Player* bot);
        // Dungeon roles (DungeonRoles.h): the worth of that kind of item for a role the bot does not play right now
        // (1 tank, 2 healer), from playerbots' reading of the item's stats and its stat weights for the tank or
        // healer tree of the class. ItemScore rates by the talents the bot has at the moment, so it cannot say what
        // a levelling warrior's tank set should hold. 0 = no use for the role.
        float RoleScore(Player const* bot, uint8 role, uint32 itemEntry, int32 randomProperty);
        // The worth of a permanent enchantment on `item` for the bot (0 for none): role 1 tank, 2 healer by the weights of
        // RoleScore, any other role by mod-playerbots' weights of the bot's talents (it needs an AI then). A weapon's
        // speed counts for weapon damage, a proc for those who strike (playerbots' reading of an enchantment).
        float EnchantScore(Player* bot, int8 role, uint32 enchantId, Item const* item);
        // The worth of a lasting buff (the use spell of an elixir, a flask or a scroll) for the bot: the stats the
        // buff gives, by the stat weights its gear is rated with. role 1 tank, 2 healer: the weights of RoleScore;
        // any other role: mod-playerbots' weights of the bot's talents (it needs an AI then; itemEntry is the item
        // that carries the buff). ItemScore and RoleScore say 0 for every elixir: mod-playerbots' reading of an
        // item's spells leaves out spells of another spell family than the class's, and elixirs are of the potion
        // family. 0 = no use.
        float BuffScore(Player* bot, int8 role, uint32 itemEntry, SpellInfo const* buff);
        // The bot votes on the loot rolls of its group it has not voted on yet (playerbots' "loot roll": need or
        // greed for what is an upgrade for it by the server's playerbots settings, pass on the rest). The module
        // calls it because playerbots only votes from its own tick, which a resting bot does not have (its AI is
        // paused), and a roll then waits a minute for it. True when it voted.
        bool VoteOnRolls(Player* bot);
        // Test aid (.ga admin boost): bags, uncommon gear for the bot's level and ammunition from playerbots' factory, as a
        // character has them that levelled there. Never used for a guild bot in play.
        // Gear of the bot's level (test aid): uncommon by default, rare for a test raid at the level of what dungeons give.
        bool EquipForLevel(Player* bot, uint32 quality = 2);
        // Debugging (.ga bot plan): the last action of the bot's current engine and its non-combat strategies.
        std::string DescribeAI(Player* bot);
        // Why playerbots' AI may not act now (held, casting, BotActiveAlone's share, its engine), for the logs.
        std::string AIState(Player* bot);
        // playerbots stores a bot's strategies when it logs out and loads them at every login
        // (PlayerbotRepository), after it has chosen them from the talents. So a bot keeps the combat strategies it
        // was first stored with (a priest that was holy then heals with shadow talents now; a druid stored before
        // its first talent point plays balance whatever its talents). This takes the strategies from the talents
        // again, stores them, and returns what changed ("holy heal, healer dps -> shadow, shadow aoe"; "" = nothing).
        // The planner's own non-combat profile comes back with its next tick (HasProfile / ApplyProfile).
        std::string SyncStrategies(Player* bot);
        // What the bot's talents make of it for playerbots: 2 a healer, 1 a tank (and nothing else), 0 anything else.
        uint8 SoloRole(Player* bot);
        // Thin playerbots role checks so callers outside BotDriver.cpp need no PlayerbotAI header.
        bool IsTank(Player* bot, bool bySpec = false);
        bool IsHeal(Player* bot, bool bySpec = false);
        // Enemy-pet -> owner redirect (Phase 4): when fighting an enemy pet whose alive, attackable, in-LOS owner
        // is nearby, switch target straight to the owner. Returns true if redirected.
        bool RedirectEnemyPetTarget(Player* bot);
        // The last action of the engine that runs now (combat or non-combat), for diagnostics.
        uint32 TraceCheatMask(Player* bot);
        std::string LastAction(Player* bot);
        // Comma-joined strategy list of the bot's active engine, for RunTrace diff frames.
        std::string CurrentStrategies(Player* bot);
        // Single-character active engine state ('c' combat, 'd' dead, 'n' non-combat), for RunTrace.
        char EngineStateChar(Player* bot);

        // Per-bot dungeon/raid combat policy state consumed by GuildDungeonCombatMultiplier (BotDriver.cpp) and
        // populated each tick by OrderDungeons.cpp. Auto-expires after expiresAt so a bot leaving a dungeon or
        // returning to player control is never left held.
        struct DungeonCombatHold
        {
            bool holdBreathPosition = false;
            bool holdLabDoor = false;
            bool holdLabRamp = false;
            bool keepsWarder = false;        // a tank with one foe of its own (an Anubisath Warder, one of the Skerams) and nothing else
            bool holdLine = false;           // a raid line (the Qiraji packs): the member keeps the place it is given
            bool standClose = false;         // its place is within its foe's reach: it does not back away
            bool givenPlace = false;         // the raid's step has a place for everybody, out of every ground effect
            bool givenTarget = false;        // and says whom everybody fights
            bool keepTaunt = false;          // Gothik: this tank takes him the moment he comes down, its taunt is for him
            bool noSacrifice = false;        // Gluth: no share of the tank's Decimate for a paladin
            bool keepShieldWall = false;     // Patchwerk: the tanks need it in his frenzy, the step casts it
            bool noAreaTaunt = false;        // a Qiraji pack is dealt to the raid's tanks: none of them takes all of it
            bool keepInterrupts = false;     // C'Thun's second phase: the long interrupts are for the Giant Eye Tentacles
            bool holdRaidFlank = false;
            bool leadSuppression = false;
            bool holdBroodlordGate = false;
            bool holdThroneRoom = false;
            bool holdDeepFreeze = false;
            bool avoidWarStomp = false;
            bool separateWyrmguards = false;
            bool holdOnyxiaDamage = false;
            bool holdBossAdds = false;
            bool avoidFriendlyFire = false;
            bool avoidOhgan = false;
            bool holdPackAoe = false;
            bool mindTaker = false;          // a foe of the fight takes minds: no Immolation Aura, nobody can break it off
            // Immutable across the world planner and the map AI. A new
            // attacker can require a hold even after the initial pull.
            bool waitForPack = false;
            std::shared_ptr<std::unordered_set<ObjectGuid> const> unsafeTargets;
            bool WaitForThreat(ObjectGuid target) const
            {
                return waitForPack || (unsafeTargets && unsafeTargets->count(target));
            }
            bool holdDps = false;            // suppress offensive DPS actions during tank-lead / careful pull
            bool holdHeals = false;          // suppress non-emergency heals during raid careful-pull drags
            bool suppressDropTarget = false; // suppress "drop target" while pulling around LOS corners
            bool suppressTaunts = false;     // suppress AI-driven taunts/grips for non-tanks while group has an alive tank
            bool avoidBossSphere = false;    // clearingRoom: block melee/charge paths into sleeping boss aggro sphere
            float bossX = 0.0f;
            float bossY = 0.0f;
            float bossZ = 0.0f;
            float bossSafeRadius = 0.0f;
            float emergencyHealPct = 50.0f;
            uint32 expiresAt = 0;            // getMSTime()
        };

        void StopUnsafeDamage(Player* bot, DungeonCombatHold const& hold);
        void CheckRaidChannel(Player* bot);
        void SetDungeonCombatHold(Player const* bot, DungeonCombatHold const& hold);
        void ClearDungeonCombatHold(Player const* bot);
        bool GetDungeonCombatHold(Player const* bot, DungeonCombatHold& out);

        // Post-wipe / dead-member OOC raid/group buff hold: suppresses out-of-combat group/raid/party rebuffing
        // while any dungeon/raid member is dead or regrouping at the entrance, without blocking resurrection,
        // heals, dispels, eating/drinking, or combat casts. Auto-expires after ttlMs so a bot can never stall.
        void SetDungeonBuffHold(Player const* bot, bool hold, uint32 ttlMs = 3500);
        void ClearDungeonBuffHold(Player const* bot);
        bool IsDungeonBuffHeld(Player const* bot);

        // Instant pull-brake flag for OnPlayerEnterCombat: armed during PullWalkIn / dungeon walk-in pulls so a
        // body-pull stops its forward spline on the exact 0 -> 1 combat transition tick.
        void SetPullWalkInActive(Player const* bot, bool active);
        bool ConsumePullWalkInBrake(Player const* bot);

        // Soft-claim registry (default 4 s) preventing multiple raid healers/buffers from duplicating dispels or buffs
        // on the same target in the same window.
        void RecordCoordinationClaim(ObjectGuid targetGuid, uint32 key, ObjectGuid claimerGuid, uint32 durationMs = 4000);
        bool IsClaimedByOther(ObjectGuid targetGuid, uint32 key, ObjectGuid selfGuid);

        // Active AQ40 Viscidus (15299) encounter phase per instance (1 = Frost build-up, 2 = Frozen 15 s Shatter,
        // 3 = Globs, 0 = none) with auto-expiry so combat multipliers enforce Rank-1 Frostbolt cadence in Phase 1
        // and pure white DIRECT_DAMAGE swings (vetoing ON_NEXT_MELEE yellow swings) during the 15 s Shatter window.
        void SetViscidusPhase(uint32 instanceId, uint8 phase, uint32 ttlMs = 3000);
        uint8 GetViscidusPhase(uint32 instanceId);
    }
}

#endif
