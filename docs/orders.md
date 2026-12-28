# Orders: what guild bots do

Design and as-built notes of milestone M4: the guild bots act on the orders the leader gives them. Code:
`modules/mod-guild-adventure/src/OrderService.*` (the planner), `WorldIndex.*` (world data), `BotDriver.*` (the only
place that touches mod-playerbots internals).

## Orders v1

| Order | What the bot does |
|---|---|
| `AUTO` (default for recruits, D16) | Picks its zone like a player would: it stays in its current zone while that fits its level and has work (eligible quests to pick up, or quests in the log the planner has a task for: a turn-in it can reach, an objective with a spot in the zone); otherwise it moves to a fitting zone with at least three eligible quests whose givers stand in it, however far: the nearest, with more quests weighing against a longer way, and zones it is two levels into before zones it has just grown into (a ship leg counts as 6000 yd). Without such a zone it stays and grinds. It keeps itself supplied (vendor/repair, class trainer), walks there and runs the quest planner; grinds when no quest is left. Re-evaluates the zone every minute and after each level-up. Limits: level cap (stops at the nearest inn), continent. `nd` (no dungeons) and `gcap` (gold per trip) have nothing to limit yet: the planner never enters dungeons and spends gold only on repairs, food and class spells. |
| `LEVEL_ZONE <zone>` | Same as `AUTO`, but in the ordered zone. When the bot out-levels the zone (level above the zone's maximum) it records `ZONE_DONE`; with auto-advance (`aa`, default on) the order moves to the zone `AUTO` would pick next (`ORDER` event "moves on to …"). Without auto-advance it stays and grinds. |
| `IDLE` | Walks to the nearest inn of its region and holds there (fights back when attacked). |
| `FOLLOW` | Follows the character the owner plays (leader or a controlled bot) and joins its party. While the owner is offline it holds its position. |

Orders the server does not accept yet stay listed as `later` in `docs/protocol.md` §8.1.

## Architecture

```
 OrderService (world thread, every second, every AI-driven guild bot)
   ├─ Reconcile        strategy profile, playerbots master, party        ─┐
   ├─ RunAdventure     AUTO / LEVEL_ZONE: zone, upkeep, travel, quests    │  BotDriver  ──>  mod-playerbots
   ├─ RunIdle          inn, hold                                          │   - non-combat strategies
   ├─ RunFollow        follow the owner's character                       │   - NewRpg status (rpgInfo)
   └─ why line, events, xp/h and copper/h samples                         │   - master, group
 WorldIndex (built at startup and on .ga reload)                           ─┘
   spawns by entry, quest starters/enders, zone quests, quest-item sources, service NPCs, mob spawns, zone hubs
```

**Responsibilities**: the module decides *what* a bot does; mod-playerbots carries it out. No mod-playerbots patch is
needed (D13 stays untouched): everything goes through public members of `PlayerbotAI` (`ChangeStrategy`, `SetMaster`,
`rpgInfo`, `lowPriorityQuest`).

### Executor: NewRpg as a remote-controlled body

mod-playerbots' NewRpg strategy is a state machine (`RPG_GO_GRIND`, `RPG_GO_CAMP`, `RPG_WANDER_NPC`, `RPG_DO_QUEST`,
`RPG_REST`, …) whose actions do the real work: long-distance movement with mmaps (`MoveFarTo`), talking to quest givers
on the way (accept/reward everything worth doing), working a quest objective at its spot for up to five minutes,
selling/repairing/buying at vendors. The "grind" strategy fights: quest mobs and attackers always, other mobs only while
wandering.

On a random-bot server NewRpg picks its next status at random. Here the module picks it: **every
`Playerbots.RpgStatusProbWeight.*` is 0** (written by `tools\configure-server.ps1`, the module warns at startup
otherwise), so an idle NewRpg falls back to `RPG_REST` until the planner sets the next status:

| Planner task | NewRpg status | Done when |
|---|---|---|
| Travel to a zone | `GO_CAMP` at the zone hub | the bot is in the zone (or at the hub) → `ZONE_CHANGE` event |
| Voyage (other region) | `GO_CAMP` at the dock, then hold on the pier, board, ride, go ashore (§ Travel) | ashore in the next region → `ZONE_CHANGE` event |
| Pick up quests | `GO_CAMP` at the giver's spawn, then `WANDER_NPC` with the giver as target | the quest is in the log |
| Work an objective | `DO_QUEST` with the planner's spot (nearest spawn of the target / item source in the zone, else NewRpg uses the quest POI) | objective complete, or NewRpg gives up (no progress for 5 min → failure rule) |
| Turn in | like a pickup, at the ender | the quest is no longer complete (rewarded) |
| Grind | `GO_GRIND` at the densest fitting mob cluster in the zone (then `WANDER_RANDOM`, 5 min) | NewRpg's wander phase ends |
| Vendor | like a pickup, at the nearest repairer/vendor | 10 s at the vendor (NewRpg sells junk, buys food/water, repairs) |
| Train | only with `GuildAdventure.AutoLearnClassSpells = 0`: like a pickup, at the nearest class trainer; by default the bot learns the nearest class trainer's spells where it is and for free, on every new level and on its first plan after a login, and no Train task is planned | the module teaches every affordable spell through the core's `Trainer::TeachSpell` (real cost) |
| IDLE: safe spot | `GO_CAMP` at the nearest innkeeper | within 15 yd → hold |
| Hold | `REST`, strategy profile *hold* | re-planned every 30 s |

### Strategy profiles, master and party

| Profile | Non-combat strategies changed | Used by |
|---|---|---|
| adventure | `+new rpg,+grind`, `-follow,-stay,-rpg,-travel,-move random` | `AUTO`, `LEVEL_ZONE` while working quests or grinding |
| travel | `+new rpg`, `-grind,-follow,…` | walking to a zone, an NPC or the inn (no detours after quest mobs; fights back when attacked) |
| follow | `+follow`, `-new rpg,-grind,…` | `FOLLOW` with the owner online; a squad member that follows its squad leader (§ Squads) |
| hold | `-new rpg,-grind,-follow,…` | holds |

Everything else of playerbots' defaults stays (food, loot, gather, buff, mount, quest packets). The profile is checked
every tick and re-applied when it differs (playerbots resets strategies when a master leaves).

Only `FOLLOW` bots have a playerbots master (the character the owner plays) and sit in its party. Every other bot has
**no master and no party**: `GuildBotHolder` asks the order service's master policy before it makes the owner's
character a bot's master (at login and on every swap), so autonomous bots are never invited into the owner's party.
Before M4 every guild bot followed the leader and sat in its party; a party of six or more turns into a raid, in which
normal quests give no credit.

The leader is not a guild bot and keeps the take-control policy: master = the controlled bot, "stay" — unless it has
an order (next section).

### The leader

*Since 2026-11-28* the leader is the first row of the addon's Roster tab and has a bot's detail: orders, a talent
template (follows the active template — including *Class default* — while AI-played, unless switched to *Manual*;
pre-existing hand-picked leader talents are never auto-reset on first sight), a profession plan, a dungeon role and
fight profiles, applied while the AI plays him; no bench and no dismissal. The paragraphs below describe the rest as
first built.

The owner: the guild master shall level and quest in auto mode too. The leader can take an order like a guild bot:
`AUTO`, `LEVEL_ZONE`, `IDLE` or `FOLLOW`, or `HOLD`, its default (no order). It has no roster row (no slot, no
`ga_bot` row), so its plan lives beside the roster (`AdventureGuild::leaderPlan`, `leaderPlanned`); its order is a
`ga_bot_order` row with its guid, its quest blocks are `ga_bot_quest_block` rows with its guid, and `HOLD` deletes
both.

| Leader's order | While the owner plays a bot | While the owner plays the leader | When the owner logs out |
|---|---|---|---|
| `HOLD` (default) | holds its position, the owner's character as master ("stay"), as before | The owner plays it; watch mode is refused (`NO_ORDER`) | logs out with the owner |
| `AUTO`, `LEVEL_ZONE`, `IDLE`, `FOLLOW` | the order planner plays it like a guild bot (master per order: only `FOLLOW` follows the owner's character; party as for bots, O2) | The owner plays it; watch mode lets the AI play it with its order (docs/take-control.md §5.12) | plays on in the offline window like the bots and logs out when the window ends; after a worldserver restart inside the window it logs in again with the bots; the owner's login takes it over (below). `GuildAdventure.Leader.OfflinePlay = 0`: logs out with the owner as with `HOLD` |

How it fits in:
- `OrderService::Update` plans `guild.leaderPlan` after the roster bots while `leaderPlanned` is set, through the same
  `Step` (AI-driven or watched, `GuildBotHolder::GetPlannedPlayer`); without an order the leader's runtime is dropped.
- `GuildBotHolder`'s leader policy (master = the owner's character, "stay") applies only to a leader without an order
  (`SetLeaderPlanPolicy`); a planned leader goes through the master policy like a bot. `OrderService::SetLeaderOrder`
  persists a change; back to `HOLD` it stops NewRpg and re-applies the leader policy (`ReapplyLeaderPolicy`), and the
  protocol / command ends watch mode of the leader (`ControlSwapService::EndWatchOf`).
- Offline (`ControlSwapService::SetLeaderStaysPolicy`): `OnLogoutDetach` hands a planned leader to the AI when the
  owner leaves while playing it (instead of the normal logout), and the D12 leader logout (`ProcessLeaderLogouts`)
  skips it; `OfflineService::EndWindow` logs it out with the bots. Without an order nothing changes.
- After a restart: a window that was running goes on (`OfflineService::BeginWindow`), its active bots log in again,
  and `RosterService::LoginPlannedLeader` logs a leader with an order in on a home session of the owner's account,
  also with `.ga admin login <leader>`. It does that only while the owner's account has no session at all (in the
  world, at the character screen or on the offline session of a closed connection), checked on the world thread where
  the core adds sessions, so the module and the owner never load the leader at the same time.
- The owner's own login always wins: picking the leader at the character screen attaches the running leader (Path R
  attach; while the module still loads it the attach waits for the load, `GuildBotHolder::IsLoggingIn`), and logging
  into another character of the account logs the AI-played leader out in the next update
  (`ControlSwapService::ProcessLeaderLogouts`, line "its leader ... stops playing on its own and logs out").
- A login does not interrupt the auto mode: logging into a leader with an order starts in watch mode, the AI plays it
  on and the client watches, until the owner presses *Take over* on the control bar (or `/ga watch`, `.ga watch off`).
  `GuildAdventure.Leader.WatchOnLogin`: 1 (default) when the AI was playing the leader at the login (the offline
  window, after a restart: the Path R attach), 2 at every login into a leader with an order, 0 never. A reconnect
  within two minutes of a connection lost while the owner played the leader by hand is no return to the auto mode (the
  controls stay with the owner). `ControlSwapService::QueueWatchOnLogin` waits until the owner's session plays the
  leader in the world and then calls `RequestWatch`; a refusal (GM mode, a vehicle ...) is told in the chat and the
  owner plays the leader by hand.
- `GuildAdventure.Leader.OfflinePlay` (default 1) switches the offline part off: the leader then logs out with its
  owner whatever its order and plays its order only while the owner is online.
- A level-up of a planned leader makes the planner look at the zones again (as for a bot); the leader still earns no
  renown and no `LEVEL_UP` event (the roster's progress is the guild's, the leader's own is not counted, as before).
- The leader keeps auto-advance on (it has no `ga_bot` row for the flag).
- Protocol: `ORDER_SET^g=<leader>` with `o=HOLD` or any order, the `LEADER` record (docs/protocol.md §7.17); the addon's
  Overview tab has the leader panel (order, why line, Watch / Take over).

### Travel and regions

Travel is on foot (NewRpg's `MoveFarTo`, mmap paths in steps of ~300 yd) inside a **region**, a walkable land mass:
Eastern Kingdoms, Kalimdor, Teldrassil (the top of the world tree with Darnassus), Rut'theran Village (its foot, with
the docks; Darnassus' portal leads down), Sardor Isle (Feathermoon Stronghold off the Feralas coast; the Feathermoon
Ferry), Azuremyst Isles (Azuremyst, Bloodmyst, the Exodar), Eversong Isles (Eversong,
Ghostlands, Silvermoon, Quel'Danas), Outland, Northrend. Regions come from positions, not zones (`GetRegionAt` in
`WorldIndex.cpp`): a bot on a beach of the Veiled Sea belongs to the island next to it, Rut'theran Village is told
from the tree top by height; a zone template's region is its hub's.

**Between regions bots take ships and zeppelins** (`ga_transport_route` in `GA_world`: the transport entry, the
faction that may use it, the ship's name). The docks are not hand-written: they are the stop frames of the transport's
path (`TransportMgr`), so a route is one leg per pair of consecutive stops; the region of each dock is looked up in the
terrain. The planner searches the shortest chain of legs the team may take (Alliance boats, Horde zeppelins, the
neutral Booty Bay-Ratchet boat) and, among equally short ones, the leg with the least walking (to the dock, and from the
arrival dock to the destination's hub). A voyage task then runs through five phases:

*Regions beyond the level cap; the walk to the next dock* (2026-11-24). The teleporters
players click are travel links too, Dalaran's and Shattrath's portals to the capitals among them, so Northrend and
Outland were ways through: a level-16 orc in the Barrens on its way to Ghostlands took The Mighty Wind to the Borean
Tundra (two legs over Dalaran's portal to Silvermoon, as many as the zeppelin to Tirisfal and Undercity's orb, and its
tower was nearer), and stood there until its hearthstone took it home. A region no zone within the level cap lies in
(`WorldIndex::IsRegionBeyondCap`: Outland and Northrend at a cap of 60) is a destination of a route, never a way
through it. And for a first leg of two or more the walk from its arrival dock to the dock of the next leg counts: the
ship from Ratchet lands in Booty Bay, the zeppelin from Orgrimmar beside Undercity's orb.

| Phase | What the bot does |
|---|---|
| to dock | walks to the dock (profile *travel*; done within 60 yd, where the path ends at the pier) |
| wait | holds on the pier until the ship is docked (within 12 yd of its stop) and the bot is within 45 yd of it |
| board | steps on board: a short same-map hop onto the deck next to a crew member (the bot cannot path onto a moving model), then becomes the ship's passenger |
| ride | holds on deck; cross-map ships (Stormwind ↔ Auberdine) carry the bot to the other map |
| disembark | when the ship is docked at the other stop: leaves the ship and hops onto the pier (the first solid ground towards the nearest friendly harbour NPC), records `ZONE_CHANGE` |

A ship that leaves while the bot is still on the pier means waiting for the next one; a voyage that has not boarded
after 30 minutes is given up (5-minute pause).

**Teleporters players click** are travel links too: a game object whose spell teleports, at once or through the
spell's DB script, to a spot 300 yd or more away on an open-world map (`WorldIndex::IndexTransports`). The Orb of
Translocation in Silvermoon casts Translocate (35376), whose `spell_scripts` row casts 25649 to the Undercity, and the
Undercity's orb casts 35727, whose row casts 35730 back. The bot walks to the object like to a portal's trigger and is
teleported to the spell's target (`StepVoyage`, the portal branch). Without them the Eversong Isles had no way out: a
blood elf levels to 20 in Eversong Woods and Ghostlands, and the zones of its next levels lie behind the orb.

**Flight paths.** A walk of more than 1500 yd (to a zone hub or a dock) becomes a flight when the bot knows a flight
path whose door-to-door travel time (walk to departure FM + actual taxi leg time + walk from landing FM, priced at the
bot's real riding/walking speed via `SKILL_RIDING`) beats walking directly and saves meaningful time: the nearest
friendly flight master (same-zone departure walk capped at `MaxSameZoneDepartureWalkYards = 2400` yd), a route over
nodes the bot knows (breadth-first over the taxi paths), the landing node nearest to the destination, and enough money
for the fare. A flight master more than 120 yd away is reached by the task's own walk first (a route; live, NewRpg's
single straight move to a flight master 2351 yd away was what the ground guard had to stop); next to it the flight is
booked: NewRpg talks to the flight master, pays and flies; the walk continues from the landing spot. Bots learn flight
paths like players: a bot proactively detours to an unknown friendly flight master within 250 yd (task *discover*,
checked while planning and en route) and also learns any flight master it passes within close reach (including as a
squad follower), sharing discoveries guild-wide when the *Shared Maps* perk is unlocked. With the worldserver's
`AllFlightPaths = 1` the core lets every character fly to every node of its team; the planner then plans over all of
them and discovers none (before 2026-11-12 it planned only over learned nodes, so the setting had no effect on bots).

**Landing.** NewRpg ends its flight status when the taxi lands. With instant flight paths (worldserver
`InstantFlightPaths = 1`, the owner's setting, with `AllFlightPaths = 1`) the core puts the character at the last node
at once: it is never "in flight", NewRpg would walk it back to the flight master it left, and the planner used to log
the hop as a jump and plan again. The planner now remembers the flight master of a flight it booked (`TryFlight`) and
treats "stood within 30 yd of that flight master, and is now on the ground more than 120 yd from it (or on another
map)" as the landing: NewRpg's status ends, the walk goes on from the landing spot (activity log: `landed in <zone>
... after its flight`), and no jump is counted. The check does not look at NewRpg's flight status, because with
instant flights NewRpg drops it in the tick it books the taxi. A normal, timed flight ends the same way.

**Portals** are travel links too: every area trigger that teleports from one open-world map to another, or more than
300 yd on the same map (in 3.3.5a the Dark Portal to Hellfire Peninsula and back, Darnassus down to Rut'theran Village
and back; triggers inside one region fall out). The bot walks into the
trigger and gets the teleport the client's area-trigger message would give it. `AUTO` considers zones in other regions too, each ship leg counted as 6000 yd
of walking, so a bot crosses the sea only when nothing at home fits (a Night Elf at level
11 moves on to Darkshore). The
Silvermoon-Undercity orb, the Dark Portal and portals in general are not used yet (§ Open points).

**Deaths.** Bots release, run back to their corpse and resurrect like players (playerbots' dead strategy). playerbots
also counts deaths since the last repair and, for a bot without a client master, revives it after five and teleports it
to a random grinding spot for its level (`RandomPlayerbotMgr::Revive`), after ten it takes a start-zone graveyard: a
random-bot convenience that is a teleport-for-level cheat for guild bots. The planner resets that count every second
while a bot lives, so it never gets there (seen before the fix: a Draenei, a Night Elf and the dwarf hunter, all forced
to higher levels with starting gear, dying often and ending up far away).

NewRpg has a built-in fallback for long walks: if `MoveFarTo` has not come 5 yd closer for 90 s, it teleports the bot
straight to its destination (stuck recovery). For a guild bot that is a teleport by order, so `BotDriver::HoldOffStuckTeleport`
holds that counter's clock back every second (the progress it measures stays), and the planner's own stuck tracker
decides instead (wowbot335 A20, extended): stuck means no 10-yard move in two minutes **or no 5 yards closer to the
target in three minutes** (a bot walking back and forth in front of an obstacle moves, but never arrives); fights and
death do not count (both clocks stand still meanwhile; before, every fight restarted them, so a bot attacked every
two or three minutes never counted as stuck; review M2). What happens then depends on the task: an NPC (giver, ender, vendor, trainer, flight master) is
skipped for 20 minutes, an objective or grind spot is avoided (100 yd around it) for 20 minutes and the planner picks
another spawn, a travel retries after 30 s, and three stuck travels in a row towards the same zone set the zone aside
for 30 minutes (AUTO picks another one, `LEVEL_ZONE` waits with "Cannot find a way to …"; a new order clears it). Seen
before the fix: a level-58 hunter teleported 1100 yd to Honor Hold, a Draenei 900 yd across Bloodmyst Isle.

The planner also notices every jump it did not cause (more than 120 yd in a second, or another map, outside a voyage,
while alive), logs it, counts it (`.ga bot plan`: "jumps") and plans again from the new place; a ghost's release to the
graveyard is no jump. A wrong region once sent a Draenei bot 14000 yd towards the Dark Portal this way before regions
came from positions.

**Zone hubs** come from the world database, not from hand-written coordinates: per zone and team, the quest giver (of
that zone's quests, not hostile to the team, **standing inside the zone**) with the most other quest givers within 80 yd.
For Elwynn Forest that is Northshire Abbey, for Westfall Sentinel Hill. Givers in a neighbour zone do not count: a
travel ends on entering the zone, and a hub outside it sent the bot there again and again (review H1: the Alterac
Mountains' quests start in Hillsbrad, Azshara's at the pier in Tanaris, the Horde's Western Plaguelands quests at the
Bulwark in Tirisfal). A zone without a giver inside is marked by its densest cluster of grind mobs instead (the Alterac
Mountains for the Alliance); pickups are not limited to the zone, so its quests are still picked up next door. A travel
that reaches the hub without being in the zone counts as a stuck travel. `.ga admin hub <zone id>` prints both teams'
hubs with the zone and region their spot lies in. The region of a zone is the region of the **team's own** hub
(review H2: Feralas has Feathermoon on Sardor Isle for the Alliance and Camp Mojache on the mainland for the Horde; the
Alliance's hub used to decide for both, so Horde bots could not reach Feralas).

**On board without a voyage.** A bot that finds itself on a ship or zeppelin with no voyage task (its order changed
during the crossing, or the owner played it on board and handed it back) rides to whichever dock of that ship comes
first and goes ashore there (review H3); a following bot stays with whoever it follows. Before, it rode back and forth
for good, because planning waits while a bot is on a transport.

### Paths through the ground

The owner watched a bot above the Fargodeep Mine walk straight down through the hill to a kobold in the tunnel under
it. The cause is in the core, not in playerbots' route choice:

- playerbots takes a grind target up to 5 yd above or below the bot, and the line of sight check knows buildings but
  not the terrain; a mob that attacks the bot from the tunnel is a target at any depth.
- `PathGenerator` gets as near as the navmesh allows. When that is the bot's own polygon (the spot right above the
  mob), the path has one point and the generator appends the real destination: a path of two points, typed
  "incomplete", that ends at the mob itself.
- `PointMovementGenerator` does not follow a path of two points; `MoveSplineInit::MoveTo` computes it again and runs
  it, because only "no path" makes it think twice: a straight spline through the rock. A player as the path's source
  also gets a straight "normal" path when no polygon is found at the start or the end.

`.ga admin path <character> <x> <y> <z> [<from x> <from y> [<from z>]]` prints what the core would do between two
points (`PathProbe`). Around the Fargodeep Mine, from the surface straight above each of the 61 kobold spawns: for six
of them a straight line through 20 to 36 yd of rock.

**The guard.** Core patch CP-10 asks a script before a point movement of a player starts
(`PlayerScript::OnPlayerCanStartPointMovement`, also when the start was put off because the unit was casting). For a
character the AI plays, `GroundGuard` probes the movement from where the character really stands: a sample every yard
and a floor looked for under each (terrain, buildings and caves; water counts). A stretch without a floor, a step from
one level to another without a slope, and a drop steeper than about 68 degrees count as off the ground, and each such
yard is either **through solid ground** (more than 6 yd below the surface or a roof: the hill over a mine, a tower) or
**through the air** (off a ledge, down a slope the navmesh does not cover). A movement is cancelled when more than 3
yd of it run through solid ground or more than 25 yd through the air; a jump off a ledge passes, as it does for a
player. A plain navmesh path is trusted (the floor lookup misjudges stairs and upper storeys inside buildings); only
the step onto it is probed when the character stands more than 3 yd off the mesh. Anything else is probed along its
whole length. Not checked: ships and zeppelins, flying, swimming, ghosts, vehicles, moves under 3 yd, and characters
their owner plays. `GuildAdventure.Paths.StayOnGround = 0` switches it off. Other code that moves a bot with
`MotionMaster::MovePoint` (a flight from a fight) can ask first: `sGroundGuard.WouldCancel(player, x, y, z)`.

In dungeons it also keeps a bot out of a **crack of the floor** (`GroundGuard::InCrack`): a gap of the collision model no wider than a
step, where the core takes what lies under the floor for the floor. The step ends beside it instead. `.ga admin slime <character> <x> <y>
<z> [yards]` draws the floor round a place and marks such points with `C`. In Loatheb's room there are two of them, at the rims of the lids over the pits.

**What the bot does then.** It stays where it is. A walk to a quest giver NewRpg wanted to visit in passing makes
NewRpg skip that giver (it would try again for ever: its own one-minute give-up never comes while the walk is
cancelled). Three cancelled movements within 45 s towards the planner's own task (an NPC within 80 yd of the cancelled
destination, an objective or grind spot within 200 yd) set the target aside for 20 minutes and the planner picks
something else. Activity log: `does not walk from (..) to (..): the way leaves the ground (...)`, `cannot get to (..)
on the ground`.

**The way out.** NewRpg's long-distance walk follows the navmesh towards the destination as far as the search gets
and then runs into dead ends (a city wall, a root of the world tree): from there the core only offers the straight
line. So that the guard does not leave bots standing, a bot whose *travel* is cancelled three times, or that is stuck
on any task where the guard cancelled something, gets a way out: a teleporter within 40 yd is taken (the sanctum of
Stormwind's wizard tower has no other exit), else the guard is off for that bot for a minute and it walks the
straight line as it did before the guard (once per task when stuck). Any other movement that keeps being cancelled
(NewRpg's own approach to a target) gets the same way out after three rounds of three within three minutes, and a bot
in a fight after three cancelled movements within 45 s (the planner does not plan during a fight; live, a bot stood
16 yd above an enemy it was fighting): the guard never stops a bot for long. Routes (below) remove most of the dead
ends of long walks. A quest giver NewRpg gave up this way is tried again when the planner itself sends the bot there. Since 2026-11-12 "off" is limited: while it is off the guard still cancels a movement that runs more than 12 yd through solid ground or more than 40 yd through the air (a short cut through a wall's corner or off a ledge passes, a walk through a hill does not: those ended under the map), and a bot that stands off the navmesh is rescued instead (§ Rescue). The rescue's log line names the last walk the guard let through for that bot ("last walk the ground check let through 12 s ago from (..) to (..): ..."), so a bot found under the ground shows how it got there.

### Rescue: under the ground, stranded

Every task of theirs ended "stuck" after two minutes and the next one started at the same place. How they got there is
not known (both before the ground guard was installed; a straight spline through a hill that was cut short is the
likely way). No task can get a bot out of such a place, so the planner checks for it itself
(`OrderService::CheckStranded`), whatever the task:

- **Under the ground:** no floor within 15 yd below the feet and the surface more than 10 yd above, for ten seconds
  (not while falling, swimming, flying or on a ship).
- **Stranded:** not moved 15 yd in five minutes although the tasks of that time walk (travel, the way to an NPC, an
  objective, a grind spot, a dock); time between tasks and while waiting does not count, fights and flights start the
  clock again.
- **Water is not "off the ground"** (live: a hunter working "Buzzbox 827" on the sea floor off Auberdine was pulled
  out twice, the second time by hearthstone, and a walk to threshers under water was "no way on the ground"). A
  swimmer is neither under the ground nor off the navmesh, its movements are not judged by the ground guard, and a
  stretch straight down through water is a dive, not a drop.
- **Air**: playerbots does not watch a diving bot's breath (180 s, then it drowns; a live death "63 % to 0 % in 4 s,
  no fight"). After 75 s under water the bot swims straight up, breathes for 8 s at the surface and goes back to work
  (`OrderService::CheckBreath`; activity log `comes up for air at (..) after N s under water`).
- **Off the walkable ground** (a bot on a slope above Loch Modan, 2026-11-12): the bot stands where the navmesh does
  not reach (it slid there in a fight, or a straight line left it there). The path finder then answers every target
  with a straight line, NewRpg does not even start to walk, and each task ends "stuck" after two minutes. Checked
  after 30 seconds of standing with a task that walks, and whenever the ground guard has cancelled three movements in
  a row: when the way to each of the two nearest road map nodes is a straight line, the bot is off the navmesh
  (`OrderService::IsOffNavmesh`) and is rescued at once. The ground guard's way out (the straight line for a minute)
  is not given to such a bot: walking it through the hill is how bots end up under the map.

The bot is then put back on the ground at the nearest node of the road map within 1500 yd (a spot with walking
links; not the far side of a teleporter), and when that happened less than half an hour ago, or no node is in reach,
it uses its hearthstone (the planner sets the hour's cooldown and moves it to its bind point). Activity log: `is
under the ground at (..) ... it is put back on the ground at <node>`, `has not moved for 5 min ... it uses its
hearthstone`. Both lines, and the line of every stuck walk (`is stuck at (..), N yd from its target (task ..)`),
carry what the bot looked like: its height, the floor and surface there, what holds it (stunned, rooted, casting,
falling, ...), its movement type and NewRpg's status.

A route the bot does not get going on (not moved 10 yd within 40 s of taking it) is dropped for the straight walk.

### Routes

A walk of a task used to be one NewRpg "go camp" to the destination: the navmesh search towards it, step by step,
across whatever lies in between.

**The road map** (`RoadMap`). mod-playerbots ships a travel node graph in its playerbots database
(`playerbots_travelnode`, `_link`, `_path`): towns, inns, flight masters and every named area as nodes, walking links
between neighbours, and for each link the walked path as points about five yards apart. The module loads the
open-world part at startup (2585 nodes, 10866 walking links, 1.24 million points, three seconds) and adds what the
graph lacks: for every link and team the **danger**, the highest level of creatures hostile to that team within their
reach of its path (elites count four levels higher, three until 2026-11-14; bosses ten), from the world's spawns. A creature's reach is how
near a walker has to come to be attacked: 20 yd times the server's `Rate.Creature.Aggro`, half of what the creature
wanders, and 4 yd of slack (14 yd for a standing creature at a rate of 0.5, 19 yd for one that wanders 10 yd); beyond
it the creature counts a level less for every 4 yd, for four levels.

**A route** is the cheapest chain of links from a node within 800 yd of the start to one within 800 yd of the
destination (Dijkstra). (Before: 1.5 from one level above, then since the level sweep 2 from one level above and 6
from two; § After the sweep.) So a way through a zone far above the bot is taken only when the way around is many
times longer. Examples at level 11 (`.ga admin route`): from the east of Elwynn Forest to Sentinel Hill over
Goldshire, Mirror Lake and the Jansen Stead (2876 yd, creatures up to level 15) instead of the straight 1853 yd
through Duskwood (level 29); from Stormwind's wizard tower to Westfall through the city gate.

**Walking it** (`OrderService::WalkTo`, `OrderRoutes.cpp`). Every walk of a task (travel to a zone or to an errand's
ender, the walk to a dock, to a flight master, to an NPC, to the inn, and the way to an objective's spot until 150 yd
before it, where NewRpg takes over) longer than `GuildAdventure.Roads.MinDistance` (350 yd) asks for a route. The planner hands NewRpg a route point about 80 yd ahead of the bot and moves it on as the bot gets there, so
each step is a walk the navmesh search covers; past the last node the rest is a plain walk. A bot more than 250 yd off
its route (a death, a fight that led away) plans again. No route (no node near, a route four times the straight line),
or a walk under 1000 yd whose straight line is safe and much shorter: straight, as before. Activity log: `takes the
route <nodes> (<n> yd, <m> yd straight; strongest hostile creatures on it level <l>)`.

**Too dangerous.** A travel whose safest route still passes hostile creatures more than eight levels above the bot is
not walked (a flight was tried first): the errand is given up, the zone set aside for 30 minutes ("The way to ... is
too dangerous at level ..."), and AUTO picks another zone. Elwynn Forest to Loch Modan on foot is such a way (through
the Burning Steppes, level 58); with flight paths it is a flight. A bot that already stands among such creatures
walks any way out.

**Road links from the navmesh** (2026-11-24). The graph has parts that no walking link
joins to the rest of their map. The start mesa of the Tauren (Camp Narache, Red Cloud Mesa, Kodo Rock, Brambleblade
Ravine) has links among its seven nodes and none down to the plains, so the road map had no route off it; and the
worldserver's path finder cannot see the way down either: it only knows the navmesh tiles of loaded grids, and a walk
into a grid nobody stands in is a straight line ("not using a path", `PathGenerator::HaveTile`), which the ground
guard refuses. Now `tools/navpath` (the core's Detour on the mmaps folder, all tiles it needs loaded, the filter the
core gives bots: ground and water, no steep ground, lava or slime) finds walks offline, and `tools/gen_road_links.py`
asks it, for every part of a map that no walking link joins to the rest, for walks between the part's nodes and the
other parts' nodes (the 16 nearest pairs within 1800 yd), keeps the shortest that is at most three times the straight
line and 2600 yd long, one per pair of parts, and writes them to the world table `ga_road_link`
(`data/sql/db-world/base/ga_road_link.sql`, generated). `RoadMap::Load` reads each row as two walking links with the
navmesh's points every 5 yd, which get their danger, groups and camps like every other link. On the server's data of
2026-11-24 it found three: Camp Narache's inn to Bloodhoof Village's (1442 yd for 535 straight, the path down at the
mesa's north end), Moonglade to Timbermaw Hold, Winterspring to Felwood's Talonbranch Glade. Parts it leaves alone are
not joined on the ground: Acherus floats, Thunder Bluff and Freewind Post stand on mesas a lift joins (now a ride,
below), the islands of Blade's Edge are in the air, Teldrassil is a tree. Run the script again after a new playerbots
or mmaps version.

*Links whose path jumps* (2026-11-24). Some walking links of the graph were recorded by a character that
fell or was carried: their walked path rises or falls 40 yd and more within a few points. `tools/gen_road_links.py`
now looks at the walked path of every walking link first: where it jumps 40 yd or more and the navmesh has no walk
between the two points of at most four times their distance (200 yd at least), the link goes into the world table
`ga_road_unlink` (same generated file), which `RoadMap::Load` leaves out, and the navmesh's walk between the link's
two nodes takes its place in `ga_road_link` when it is at most four times their distance (400 yd more at least). On
the server's data of 2026-11-24: 111 links left out (37 in the old world: Undercity's Royal Quarter, Swamp of Sorrows'
Pool of Tears, the Caverns of Time, the Thandol Span, Darrow Hill to the Dalaran crater, Demon Fall in Ashenvale,
Naxxramas' and Acherus' floating nodes) and 33 walks in their place (the Royal Quarter to Cold Hearth Manor 1402 yd,
to Tirisfal 1605 yd, to the Shining Strand 1452 yd; Waterspring Field to the Caverns of Time 1511 yd; Darrow Hill to
the Dalaran crater 1028 yd); the three bridges between parts are unchanged. `RoadMap::Load` gives back the blocks of
nodes within 60 yd and 15 yd of height of an end of a link it leaves out (4 of the server's 5 blocks: those two and
two at the Caverns of Time); a node that is no way on the ground is blocked again when a bot is refused at it.

**Rides on lifts** (2026-11-24). The road map knew no lifts: Thunder Bluff and Freewind Post stand on
mesas only lifts lead up to, Undercity's lifts join the city to the Ruins of Lordaeron, the Great Lift joins the
Barrens to Thousand Needles, and NewRpg rides none of them (mod-playerbots leaves static transports alone).
`RoadMap::Load` now reads the travel node graph's transport links (type 3) whose object is a static transport
(`GAMEOBJECT_TYPE_TRANSPORT`) and whose two stops stand one above the other (within 10 yd, 12 yd or more of height;
not the doors of Undercity's lifts, which the graph joins by their object too): 80 rides, each costing its height and
60 yd for the wait (`Link::lift`, `RoadRoute::lifts`; the route's `via` names them "(lift)"). `OrderService::WalkTo`
does not let a route's point be passed or walked to beyond the boarding stop of its next ride; at the stop (8 yd, 12
yd of height: the stops are the platform's own positions, which for Thunder Bluff's lifts lie 8 yd above its floor)
`OrderService::StepLift` takes over: the AI is held, the platform is looked up among the map's transports (static
transports are not stored in the grid), and when it stands at the stop the bot hops onto it and becomes its passenger
(`Transport::AddPassenger`; the server's static transport carries its passengers), the planner does nothing else
during the ride, and at the other stop the bot hops onto the landing, a point of the route 5 to 20 yd beyond the stop
(the platform hangs beside the landing, off the walkable ground). It gives up after 150 s without a platform or 90 s
on it, and the rest of the walk goes without the road map; the stuck rules do not count the wait. Lines: `steps onto
the lift`, `rode the lift ... in N s`, `gives up its ride on the lift`.

**The landing beside a lift's stop**. Its route went down the lift, but the walk to the upper stop went to the stop
itself, which is the platform's place over the shaft: with the platform at the bottom the path finder's only ground
there is the shaft's floor 130 yd below, the ground guard refused the walk, the bot stood 15 yd from the lift, and the
refusal took both lower stops of the mesa's lifts out of the road map (`BlockNodesNear` blocks the nodes near a
refused step). From then on no route led down, and every task ended "objective spot not reached" until a restart gave
the stops back. Yesterday's ride had worked because the platform stood at the top. Now the walk to a lift's boarding
stop goes to its landing (`OrderService::LiftLanding`: ground of the map and the world's models, not the platform, at
the stop's height 4 to 14 yd from it, the nearest with a path from the bot), the bot boards from there (within 3 yd of
the landing, or 8 yd of the stop as before) and waits there for the platform; and `BlockNodesNear` leaves a lift's
stops alone (`Node::liftStop`: a step to one is refused while the platform is away). An objective whose spot lies 20
yd or more above or below the bot with no path of the path finder to it is walked by the planner at once (its route
takes the lift), where NewRpg had walked the mesa round for three minutes before each task ended "no progress at this
spawn". Lines: `walks to the landing at (..) beside the lift's stop at (..), N yd from it`, `has the spot of quest ..
N yd away and N yd below it, where no path leads: the planner walks it there itself`. In a test the leader put on the
mesa with quest 4841 "walks to the landing at (-5382, -2483, 89) beside the lift's stop at (-5382, -2489, 89), 6 yd
from it", waited 31 s for the platform, "steps onto the lift", "rode the lift ... to (-5382, -2489, -40) in 14 s" and
fought the centaurs below. A squad member does not follow its leader onto a lift: mod-playerbots' follow does not
board one, and a warlock that followed its leader off the Mesa Elevator's top at Freewind Post walked out over the
canyon, stood 54 yd above its floor and was rescued. While its leader waits for a lift or rides it the member stays
where it is (`waits while its squad leader .. rides the lift (it does not follow onto it)`), and catches up by its own
way afterwards.

**A ride is not cut short, and a passenger without a ride gets off**. Bot A (26) went up the Mesa Elevator to its
leader on top of Freewind Post (`walks to it along the roads`); 13 s into the 14-s ride it was within 20 yd of its
leader on its level, the walk counted as done (`is back beside its squad leader`), its task was cleared and the ride
with it. It stayed the platform's passenger, the next ride took it back down into the mesa, and it was rescued by
hearthstone to Tranquillien. A member's walk back to its leader does not end while a lift of its route carries it or
it waits at the stop, nor while it stands on any transport, and none begins then; the walk ends after the ride
(`OrderService::UpdateSquad`). And a passenger of a lift without a ride of its own was waited out for good: the
planner waits out anything a bot rides, before its rescue checks, so the rule that took a passenger off when it stood
away from its platform never ran. Bot B entered the world on the Mesa Elevator after a restart during its ride and
stood on it from 18:28 to past 19:22 (`task none`, `moved 0 yd`); bot A stood on it half an hour after it had followed
its leader onto it, and entered the world on it after the next restart. Such a passenger now gets off at the
platform's next stop (its height unchanged for 1.5 s) onto the landing beside it, at the height the platform carries
it at or else the platform's own; one far from its platform, or with no stop in two minutes, is taken off where it
stands as before (`OrderService::StepStrayLiftPassenger`, before the planner's wait). Lines: `is a passenger of the
lift .. without a ride of its own .. it gets off at the platform's next stop`, `gets off the lift .. at its stop at
height N after N s: onto the landing beside it at (..)`.

**A service is chosen by its walk** (2026-11-24). A vendor, trainer, innkeeper or flight master was the
nearest as the crow flies that the risk rules let through (`NearestService`). Now a service's walk counts: the path
finder's walk (`WalkReaches`, its length), else the road map's route; one whose walk is at most twice the straight
line plus 100 yd is taken at once, else the shortest walk of the first four with a good way; one with no way at all is
none.

*Bots were found under the map with the ground guard on. Since then:

- nodes at instance portals and teleporters (names ending in "entrance" or "exit", or with "portal") are not part of
  routes or rescues;
- a walk off the graph, to the first node and from the last, costs 1.3 times its length for the first 150 yd and three
  times beyond, so a route ends at the node next to the destination when there is one (from the inn to the docks:
  "Stormwind City > Ship (The Bravery)", 1230 yd down the ramp, instead of 815 yd straight to the cliff above them);
- the rule "a short safe walk goes straight" applies only when the core's path finder has a whole path for that walk;
- a step of a route the guard cancels three times takes the nodes within 25 yd of it out of the graph (until the next
  restart or `.ga reload`) and the task walks on without a route: `leaves its route at (..): no way on the ground to
  its next point (..); out of the road map: <nodes>`. The guard stays on.
- when a route is given up, NewRpg is sent to the destination at once (it kept walking to the route's last point).

*Every Alliance bot that wanted to fly from Stormwind stood below the flight master, who stands on the wall 27 yd
above the gate, for five minutes until the rescue:

- **The walk to a flight master ends at the flight master**: a flight is booked (handed to NewRpg, whose own walk to
  the master is one straight move) only when the bot stands within 20 yd of it on its level (6 yd); until then the
  task walks there (`WalkTo`). It was booked from 120 yd on the map.
- **Short walks get a route when the path finder has no whole path for them** (the destination is on another level):
  `WalkTo` probes walks under `Roads.MinDistance` once per destination.
- **The ends of a route are checked with the path finder**: a node is the first or last node of a route only when
  the walk between it and the start or destination is one the path finder has (not "no path", not a straight line,
  not a path that ends where it starts). The flight master's own node is 37 yd from the gate below and no walk; the
  route from there is "Stormwind City innkeeper" (313 yd for 32 yd as the crow flies) and the flight leaves two
  minutes later. This replaces the rule about the share of walks off the graph.
- **The next step of a route is about 80 yd ahead, by distance**: it was 16 points ahead, and the points of a link
  lie 5 to 60 yd apart, so one step could be 280 yd (the cancelled step above Loch Modan that took "Stonesplinter
  Valley" out of the graph).
- **Nodes taken out are remembered** in `ga_road_block` (world database; delete a row to give a node another chance).

`GuildAdventure.Roads.Enable = 0` switches routes off. Fights on the way, and whether a single mob is fought or
avoided, stay with playerbots and the behaviour work.

### Professions: the plan acts

The plan itself (two primaries with a target, secondaries) is set in the addon's Professions tab and stored in
`ga_bot_profession_plan`; until now it was only shown. `Professions.h/.cpp` and three hooks in the planner make a bot
follow it:

- **Learning** (`GuildAdventure.Professions.LearnInPlace`, once a minute): what the trainer of a planned profession
  would teach the bot now is learned where it stands, free, like class spells: the profession itself (level 5 for
  primaries), the next rank when level and skill allow, the recipes. The list is that of the trainer of the
  profession with the most to teach (14 professions on the 3.3.5a world database); trainers with a requirement
  (specialisations) are left out. A profession that is not in the plan is never learned. With the profession the bot
  gets its tools (Mining Pick, Skinning Knife, Blacksmith Hammer, Arclight Spanner; the fishing pole comes with a
  fishing trip): without the pick
  the mining spell fails at every vein.
- **Gathering.** Skinning its kills and gathering nodes within the auto loot range existed (`AutoLoot`), for a bot
  that had the skill; now it has it. New: a mining or herb node the bot's skill opens within
  `Professions.GatherDetour` (40 yd) of a walking bot is fetched: the bot leaves its walk for up to 30 s, walks to
  the node, auto loot gathers it, and the task sets its walk again (`OrderService::GatherDetour`; activity log
  `makes a detour of N yd for <node>`). Only while a task walks (travel, the way to an NPC, an objective, a grind
  spot), never in a fight, an event or an escort. What it gathers goes to the guild storage through the loot filter.
- **Crafting at a hub** (`Professions.CraftAtHub`, `Professions.CraftBatch`): in the three minutes after a hand-in
  (the window vendor trips use) the bot crafts what still gives skill in a planned profession from its bags and the
  guild storage: among the recipes it knows that are not grey and that it has the materials for, the one whose
  skill point costs the least (the materials' vendor worth over the chance of a point), at most five casts, then
  again at the next hub ten minutes later or more. The casts are `CraftService`'s (the bot stands still, the
  reagents come out of the storage through core patch CP-7); a primary profession is not taken past its plan's
  target. Products stay in the bags until the bag sweep puts them into the storage, except what the bot uses itself
  (bandages).

Not in this package: fishing, the profession mode as an order, trainer visits at the real price (the open question
C1), recipes that are not a trainer's (drops, vendors), a campfire for Cooking.

### Craft orders

A craft order is "make N x item" of a guild (`CraftOrders.h/.cpp`, table `ga_craft_order`). The guild leader places it
in the addon's Storage tab, view *Craft orders*: the lower list shows what the guild's characters that are in the
world can make (every recipe they know that creates an item, with who knows it), he picks one, sets a count and
presses *Order*; the upper list shows the orders with what was made and a note: who makes it on its next town trip, or
what it waits for ("waits for materials: 1 x Lesser Magic Essence (a bot would make it)", "nobody of the guild who is
in the world knows a recipe for it (Enchanting)").

- **Who makes it, and when.** A bot that knows a recipe for an open order starts on it on a town trip: at a vendor
  visit, in the minutes after a hand-in at a hub (before crafting for skill), and in the profession mode. It makes up
  to `Professions.CraftBatch` casts per visit; the planner leaves it alone until the casts are done.
- **Materials** come from its bags and the guild storage, as for any craft (each use from the storage is logged).
  What a vendor sells of the missing materials is bought at a vendor visit, at most 20 a visit, paid from the
  guild's budget (`GuildBudget`). Nothing is gathered for an order.
- **The tool.** A recipe that asks for a tool the bot lacks (an enchanter's Runed Copper Rod for wands) makes the bot
  craft the tool first when it knows how and has what that takes; the tool stays with it. A material that binds to its
  maker (the lesser rod in a better one) counts from the maker's bags.
- **The result** leaves the bot's bags for the guild storage when the crafting ends, the order counts it, and when
  the order is full it is closed with an event `CRAFT` in the guild's feed. Casters then take a wand from the storage
  as they take any better gear (docs/storage.md §9).
- **Disenchanting** for an order's dust, essences, shards and crystals: when an open craft order lacks disenchant
  materials, the guild's best enchanter in the world (`CraftOrders::BestEnchanter`) disenchants eligible gear from the
  guild storage on demand—even when the order's crafter is not an enchanter itself. Green and blue pieces that nobody
  in the world would equip come first (surplus crafted gear first); spare non-upgrade epics (always keeping at least
  `max(wearers, 1)` copy, preferring BoE world epics before BoP raid drops) are only considered when a wanted crystal
  (e.g. Nexus Crystal) requires them.
- **Automatic supply chain** (`CraftOrders::ResolveSupply`, controlled by guild setting `Professions.CraftOrderAutoSupply`
  for automatic sub-craft/farm/shopping orders; called every 30 s per guild and right after a new craft order
  is added; testable with `.ga admin craftorder resolve <character>`):
  1. Missing disenchant materials trigger on-demand guild disenchanting (up to 5 items per pass until the order's demand
     is met); reversible essence conversions (e.g. Greater -> Lesser) are only ordered when the source essence is already in storage.
  2. Missing inscription pigments trigger on-demand guild milling (`Professions::MillStored`) by the guild's best scribe.
  3. Missing craftable materials that a guild member in the world knows how to make automatically create a sub-craft order
     of exactly what is short, and its own reagents are looked at below it (up to five steps deep; a material is never
     made from one of the materials above it in the chain; long-cooldown transmutes are skipped for directly farmable
     items like Essences).
  4. Missing vendor-only materials are added to (or raised on) the guild's Shopping List (its minimum at most 500).
  5. Missing non-craftable materials that drop/skin in the open world automatically create a guild farm order of exactly
     what is short (respecting elite suggested bot counts). Manually removed orders are remembered as dismissed until a
     new craft order is placed.

  *The need tree.* The roots of the tree are the guild's own open craft orders (the leader's and those for quest
  items) and, with `Professions.CraftPlanned`, the planned gear a crafter can make, never an order the resolver made.
  Each root's remaining casts ask for reagents; what the guild storage holds
  is handed to one need only (the plan keeps its own count of the storage), and what is short is classified once: a
  material a guild character in the world can make is a craft order (never a farm order), a disenchant product is
  converted or disenchanted, a pigment milled, a vendor-only material goes on the shopping list, and only a material
  creatures drop and nobody makes is a farm order. The craft and farm orders the resolver makes are its own
  (`ga_supply_order`, db-characters): at every pass they follow the remaining demand (a craft order asks for what it
  made plus what is still short, a farm order ends at what its workers got plus what is still short) and are taken
  away when no root needs them any more (a craft order not while a bot works on it). While the crafter of a root is
  not in the world, nothing is lowered or taken away (what that root needs is not known then).
- **What a bot makes goes into the guild storage**. Whatever a character the AI plays makes with a recipe (crafting
  for skill at a hub, the profession mode, the bot detail's Crafting sub-tab, a quest item for another member,
  smelting) leaves its bags for the guild storage when its crafting has ended (`CraftOrders::StoreCrafted`, fed by
  `OnPlayerCreateItem`): `<bot> put what it made into the guild storage: 5 x Linen Bandage`. It keeps a tool and an
  item an open quest of its own asks for; the line names those ("; it keeps 1 x Runed Copper Rod (a tool)"). A weapon,
  armour piece or ring it made and would wear is put on at once, and every copy that is still in its bags after that
  goes into the storage with the rest ("; it keeps 1 x Ring of Silver Might (it put it on)"). Not through the loot
  filter: nothing a bot made is sold as junk on the way. What the owner makes with a character he plays himself stays
  his. Before, a product stayed in the crafter's bags until a bag sweep. Besides the rule above,
  `CraftOrders::StoreUnworn` looks once a minute at what a bot carries: weapons, armour and jewellery it made itself
  and does not wear go into the storage after it has put on what it wants of them (`put gear it made and does not wear
  into the guild storage: 11 x Ring of Silver Might`), and of a tool it made one stays. Not what a quest of its own
  asks for, what its dungeon set wants, or what is bound to it. In the storage the surplus rule takes over ("Surplus
  crafted gear is disenchanted").
- **Wands.** The bot detail's Character sub-tab has a line *Wand*: a mage, priest or warlock with nothing in its
  ranged slot shows "none" and who of the guild could make the best wand it can use ("a bot can make Lesser Magic
  Wand"), or that nobody can yet (`BOT^nw`, `BOT^wm`).

Bot settings: `Professions.CraftOrders` (on: a bot works on the guild's orders), `Professions.DisenchantForOrders`
(on). Commands: `.ga craftorders <character>` (the guild's orders with their notes, and the casters without a
wand); administrator, also console and SOAP: `.ga admin craftorder add <character> <item> <count>`, `.ga admin
craftorder del <character> <order id>`, `.ga admin craftorder work <bot>` (test aid: the bot looks at the orders now,
as on a town trip).

```
activity: <bot> makes Runed Copper Rod for itself: the guild's order of 3 x Lesser Magic Wand needs it
activity: <bot> works on the guild's craft order: 3 x Lesser Magic Wand (0 of 3 made so far)
activity: <bot> used 1 x Lesser Magic Essence from the guild storage as a reagent for Lesser Magic Wand (spell 14293)
activity: <bot> made 3 x Lesser Magic Wand for the guild's craft order (3 of 3): into the guild storage
activity: <bot> took from the guild storage: Lesser Magic Wand
```

To make a bot an enchanter: its Professions sub-tab, Enchanting as a main profession. It learns the profession and the
recipes its skill allows where it stands; the Lesser Magic Wand needs skill 10, the Greater Magic Wand 70.

### Profession mode

The order is `CRAFT` (the token the protocol had reserved; in the addon's Orders tab it is called "Professions"; `.ga
admin order <bot> CRAFT`). It takes no argument: the bot works on every profession of its plan that is below its
target (300 when the plan names none), `OrderService::RunProfessions`. It does not quest and does not level on
purpose; it keeps itself supplied like any bot (vendor, repair, rest).

What it does, in this order, whenever it has no task:

1. **Stores its goods.** Below twelve free bag slots everything it gathered (materials) and made (the products of
   recipes, unless it uses them itself) goes into the guild storage, whatever the guild's perks: the recipes take
   their materials from there (CP-7), and auto loot gathers nothing into nearly full bags.
2. **Crafts** what gives the most skill for the least material (`Professions::CraftForSkill`, up to 20 casts; every
   30 s). A recipe that is made at an anvil, a forge or a fire only counts where one stands (the core's own check).
   When nothing can be made where the bot stands, the best recipe that lacks only what the bot can get by itself is
   helped along: a **material vendors sell** is bought (the nearest vendor that has it, through the guild's budget;
   `bought N of N x Coarse Thread for a recipe of its profession from ..`), and the bot **walks to the nearest anvil,
   forge or fire** (`Professions::GetFocusSpawns`: 4279 such places; `on the way to .. to craft there`).
3. **Gathers.** Mining and Herbalism: a round over the places where nodes spawn that its skill opens and that still
   teach it something (a node is grey 100 points above what it asks), nearest first (a node far above or below counts
   as farther: caves). A place is visited once in ten minutes (nodes are pooled: not every place has its node); the
   node itself is the gather detour's (below). Skinning: a hunt for the nearest beasts its skill is enough for and
   still learns from, whatever their level is to the bot's own (`hunting .. for skins`); the planner picks the
   targets (only skinnable ones), the corpse is the detour's. The lower skill goes first.
   Farther than 2500 yd the walk is a travel with flights; places in a zone that starts above the bot, at a place it
   keeps away from, or where the risk model's spot verdict says no (`Risk::JudgeSpot`), are left out. Other
   continents are not looked at.
4. Nothing to do: it waits at an inn (`nothing to craft or gather right now`).

**The gather detour** (also for bots on the autopilot, package K1) now covers corpses: a corpse the bot killed and can
skin within `Professions.GatherDetour` yards is walked to (auto loot takes its loot on the way and skins it from
3 yd); hunters and casters, who kill from a distance, never came close enough before. No detour with fewer than four
free bag slots (auto loot does nothing then), none for a node in a camp, and none for a quest object that opens with a
herb or mining lock (a Plant Bundle, a Tear of Tilloa: 1715 such places were counted as nodes; auto loot opened them
too, and despawned them).

Open: materials that are neither gathered nor sold (cloth, the drops of creatures) are not farmed; a recipe that
needs both a bought material and a walk gets the purchase first and the walk on its next look; the
autopilot does not hand a level-60 bot without quests this mode yet; the skill a profession stops at for the bot's
level (a rank it cannot learn yet) is not told apart from "nothing to do".

### Prepare a raid

The guild leader names a dungeon or raid and a number of runs (Dungeons tab, **Prepare the guild**; `.ga raidprep start
<character> <dungeon> [runs]`), and the guild gets ready for it by itself (`RaidPreparation`). Once a minute the service
works out what the members in the world would use there and what the guild storage lacks of it:

- **Elixirs, scrolls and coats:** for every member the best battle elixir, guardian elixir and scroll and the best coat for
  each weapon that the guild's recipes make, rated for its role as a run rates them; two of each per run (the start and
  one wipe), and of the elixirs three for Molten Core and Blackwing Lair, four for the Temple of Ahn'Qiraj and Naxxramas,
  because a raid renews them (below, "From the guild storage"). A scroll that does nothing beside a long buff the members give each other (Scroll of Intellect and Arcane
  Brilliance) is left out.
- **Potions:** healing potions for everybody, mana potions for healers and casters, armour potions for the tanks, protection
  potions of the raid's school.
- **Enchantments:** the materials of the enchantments the members' gear still lacks. When dust or essences are short the
  guild crafts the cheapest green pieces that give them, for the disenchanter.
- **Shoulders:** no profession makes an enchantment for them. A member that is exalted with the Zandalar Tribe and whose
  shoulders (rare or better, item level 60 or more) have none travels to Yojamba Isle, exchanges coins of Zul'Gurub from the
  guild storage for 15 Zandalar Honor Tokens, takes the signet that does most for its role, and puts it on
  (`OrderEnchants.cpp`). After three failed tries it goes without.
- **Ammunition:** hunters stock 8000 rounds for a raid (`Ammo.HunterStockRaid`). One with less than three quarters of them
  walks to a vendor for the rest while the guild prepares, wherever it is, unless the guild storage holds as good ones. The
  preparation waits for them, but no longer than two hours after its start.

Every shortfall is a craft order of the guild (above); its materials follow from the same supply chain (the storage,
sub-orders, disenchanting, the shopping list, farm orders). Only what the guild can get is ordered: nothing whose
materials come from beyond the level cap, and no flasks (a Black Lotus is luck; flasks in the storage are used).
Bots on the autopilot whose order can be made now, and who carry the tools for it, go into the profession mode, one per
order and several orders at once, and return to the autopilot by themselves.

The enchantments for **head and legs** come from Zanza the Restless in Zul'Gurub: when a raid is through with it, it passes
by him before it leaves. Every member the Zandalar Tribe is friendly to and that lacks one hands in a Primal Hakkari Idol and
its class's Punctured Voodoo Doll from the guild storage, the tanks first, then the healers.

The preparation survives a restart (`ga_raid_preparation`). It ends with an event when nothing is short any more and no enchanter can write
another enchantment for the members' gear, or when the leader stops it; its orders that nobody has begun are then taken back. An order the leader takes back by hand is
not made again. Nothing is given for free: all of it is gathered, bought and crafted by the bots.

### Farm orders

The owner: the guild leader picks an item and a bot farms it on and on (cloth, a rare bind-on-equip piece). For an
item with many sources the bot looks for groups of creatures in an area it covers on foot, not for single creatures in
the middle of nowhere; only creatures at least four levels below the bot; and when there are no valid targets the
leader is told. The order is `FARM <item> [<target stock>]`; `Farming.h/.cpp` holds the knowledge, `OrderFarm.cpp`
(part of `OrderService`) the behaviour.

**Sources.** `Farming::Load` reads `creature_loot_template` and `reference_loot_template` once at startup (loot mode
1, about 117,000 rows) and takes the creatures the planner grinds from the world index (`WorldIndex::GetMobSpawns`: no
elites, no NPCs, with loot). `Farming::Yields(item)` computes, once per item, what one kill of each kind of creature
brings of it on average, as the core rolls its loot (`LootTemplate::Process`): rows without a group each by their own
chance, each group one of its rows (the rows with a chance first, the rest share what is left), a reference row the
table it names times its count, nested up to four deep. So a world drop counts too: a green of a level band sits in a
reference table that hundreds of kinds of creature roll on with a small chance. Rows that drop only for a quest do not
count. Other sources than creature loot (skinning, mining and herb nodes, fishing, chests, vendors, recipes) are not
looked at: an item only they give is refused when the order is set (`FARM_INVALID`).

**Targets.** A target is a spawn of a kind of creature that drops the item, that the planner grinds, that the bot's
side may attack, and whose highest level lies at least `Farm.LevelsBelow` (4) under the bot's. At a ground the hunt
fights only such creatures (`PickGrindTarget` with the item; the level limit again on the creature in front of it).

**Hunting grounds** (`Farming::FindGrounds`). Every target on the bot's map is the middle of a possible ground: all
targets within `Farm.GroundRadius` (80) yards of it, found with a grid of that cell size. A ground needs
`Farm.MinSpawns` (4) targets; only when no place on the map has that many (an item few creatures drop) smaller groups
count. Grounds are ranked by what a round over them yields (the sum of the yields per kill; more than twelve spawns add
nothing: the first are back before the bot has killed the rest) divided by `1 + distance / 3000 yd`. The best twelve
places are judged one by one, a ground per place: not in a zone that begins above the bot's level, and usable by the
risk model's spot verdict (`Risk::JudgeSpot`, as for every place the planner sends a bot to). Only targets on the bot's
land mass count (or within 2500 yards: an island off the coast is a land mass of its own). Places the bot has set
aside (deaths, a fight it left, a pull it called off) and grounds it has emptied are left out. `Farm.MaxDistance`
(0 = no limit) bounds the search.

**Another continent.** With no target at all on the bot's land mass, `FindGrounds` ranks the grounds of every other
land mass the same way (without the risk verdict, which needs the bot there) and names the best one its side can
travel to, by the yield of its ground divided by the legs of the way (`WorldIndex::CountTravelLegs`: ships, zeppelins,
portals). The planner then takes the next leg (`NextTravelLink`, a `Voyage` task as for any travel across the sea) and
picks the ground anew when the bot has gone ashore. A bot only crosses when it must: grounds on its own land mass
that the risk model refuses do not send it away. With `Farm.MaxDistance` set it stays on its side.

**The loop** (`OrderService::RunFarm`):

1. no task: the upkeep first (`PlanUpkeep`: vendor trips for full bags, repairs, ammunition, as under any order), then
   `PlanFarm` asks for a ground;
2. a ground farther than 300 yards is travelled to (a `Travel` task: flights, a route over the road map and the
   checks of what lives on it, as for any journey; a way the planner refuses sets the ground aside for twenty minutes)
   until it is that near; then the hunt begins (a `Grind` task with the item, levels 1 to the limit, targets within
   the ground's radius of its middle);
3. after each fight the bot walks to the corpse of its kill before it takes the next target (`StepFarmLoot`: within 45
   yards, for at most twelve seconds), so that auto loot takes what is in reach;
4. the loot goes through the guild's loot filter as always; the ordered item itself goes into the guild storage with the
   note "its farm order" in the loot log (it is never junk and the bot does not
   keep it for itself; a rule of the guild that names the item still decides, and a bot with `Storage.Access` off keeps
   it and is not assigned guild farm orders);
5. a ground with nothing left to fight (the hunt idles for twenty seconds) counts as emptied for three minutes: the
   next look takes the next best ground, or, with none, the bot waits where it is ("waiting for the creatures to come
   back") and looks again every thirty seconds;
6. a hunt ends after ten minutes at the latest and is planned anew, so a level-up, a changed setting or a better
   ground is picked up.

The why line names the item, the kind of creature most of the ground is made of, the zone and how many of the item the
bot has looted under this order (with a target stock: how many of it the guild storage holds).

**Target stock.** The order may carry a target stock (`ga_bot_farm`, `BotOrder::farmTarget`; 0 = none: the bot farms
until the leader gives another order). The stock is the item in the guild storage, every random property of it
together, plus what the bot carries; it is counted every five seconds out of combat. At the target the leader gets a
`FARM` event ("<bot> has farmed <item> up to the target stock (N of M in the guild storage) and is back on the
autopilot."), and the bot's order is `AUTO` again, as after the profession mode.

**Nothing to farm.** When `FindGrounds` has no ground, it says why, and the leader gets an event of the type `FARM`
("<bot> cannot farm <item>: <reason>."), a line in the activity log, and the why line "Farm order for <item>: nothing
to farm: <reason>". The bot walks to the nearest inn and waits (as under `IDLE`), looks again every five minutes, and
the notice is repeated only when the cause or the bot's level changes, or after an hour. The causes:

| Cause | Text |
|---|---|
| no creature drops the item | refused when the order is set: "No creature drops <item> (a farm order hunts creatures; it does not gather, fish, skin, buy or craft)" |
| only elites, dungeon creatures or creatures of its own side | refused when the order is set |
| every source is above the level limit | "every creature that drops <item> is above level N (4 below its own level M); the lowest is <creature> (level L), so from level L+4 on" |
| the sources live on another land mass and no ship, zeppelin or portal for its side leads there | "the creatures it could farm <item> from live in <land mass>, and no ship, zeppelin or portal for its side leads there" (with a way there the bot travels, see above) |
| every ground in reach is set aside or refused by the risk model | "the risk rules keep it from every place where it could farm <item> right now" |
| every source is farther than `Farm.MaxDistance` | "... are farther away than its farm orders reach" |

**Settings** (bot settings, category "Farm orders", per guild and per bot; docs/bot-settings.md): `Farm.LevelsBelow` (4),
`Farm.GroundRadius` (80 yd), `Farm.MinSpawns` (4), `Farm.MaxDistance` (0, advanced).

**Commands.** `.ga admin order <bot> FARM <item id> [<target stock>]`; `.ga admin farm <character> <item id>` (reads only): how many
kinds of creature drop the item, how many of them a bot of that side can grind, how many lie at or below the
character's level limit, the five kinds with the best yield, and the five best grounds with place, size, yield and
the risk model's verdict, or why there is none.

**Addon.** The Orders sub-tab offers *Farm item*: a search box (a name, an item id, or a shift-clicked item) and
*Search*; the answers fill the list below it, each in its quality colour and with "(from level N)" when the bot is too
low for it; below it the field *Target stock (0 = no limit)*; *Apply order* sends `ORDER_SET` with `o = FARM`, `zone` =
the item and `n` = the target stock (docs/protocol.md section 7.23). The line "Current order" shows what the guild
storage holds of the item.

**The material hunt** (profession mode: a material a recipe lacks and creatures drop) is a different
thing built at the same time: it takes the nearest creature that drops the material, also at the bot's level, until
the recipe has what it needs. `Farming::FindGrounds` is there for it to call if it wants groups instead.

#### Guild-wide farm orders, elite groups, skinning, vendors & dungeon jump

In addition to per-bot `FARM` orders, the guild leader can create **guild-wide farm orders** (`ga_guild_farm_order`,
Storage → *Farm orders* sub-tab):

- **Expanded item sources (`Farming::Load` / `InspectItem` / `Search`):** Indexes normal open-world drops
  (`creature_loot_template` + `reference_loot_template`), **skinning drops** (`skinning_loot_template`), **open-world
  elite drops & elite skins** (`WorldIndex::GetStrongSpawns`, `CREATURE_ELITE_ELITE` / `CREATURE_ELITE_RAREELITE`,
  no world bosses or NPCs), **open-world vendor items** sold for gold, and **dungeon/raid drops** (mapped lazily
  against `Dungeons::GetPlans()` so multi-wing instances resolve to the nearest wing/boss).
- **Auto-assignment, per-order progress & specific bot selection (`Farming::UpdateGuildOrders`):** Each order specifies
  its own target count (`target_stock`, `0` = continuous) and tracks its own independent persisted `progress` (items
  looted, skinned, or bought specifically by this order's workers — multiple concurrent orders for the same item count
  and complete separately, independent of existing guild storage stock). Orders pick either `bot_count` (`1..5`, free
  `AUTO`/`IDLE` roster bots not in a dungeon run, manual order, or permanent/partner squad) or explicit `assigned_bots`.
  Workers temporarily pause their saved order without overwriting `ga_bot_order` and resume `AUTO`/`IDLE` automatically
  once `progress >= target_stock` or the order is removed. Skinning-only orders prioritize bots with sufficient
  `SKILL_SKINNING`; vendor items assign 1 bot.
- **Who works an order (2026-12-03, `Farming::UpdateGuildOrders`, `Farming::SourceDistance`):** the bots are weighed by
  the way to the nearest source of the item they may farm (the level rules of the ground search: ordinary creatures
  `Farm.LevelsBelow` below the bot, elites as for a group; on the continent it stands on by the straight line, on
  another one 20000 yd): a tenth of a point per yard, up to 20000 yd. A bot that does not level (at the level cap, or on another
  order than the autopilot) gets 2000 points more; a bot that levels on the autopilot is taken only for a source within
  `Farm.GuildLevellingReach` (1500 yd, guild-wide; 0 = never), so no levelling bot is pulled across a continent for a
  farm order. Outland and Northrend are no sources while the level cap keeps them closed.
- **Giving an order back (2026-12-03, `Farming::GiveBack`):** a worker whose farm tasks end for what stood in their way
  (a pack, a pull it cannot afford, a fight it left, a refused or missing way, stuck, no fight from its targets)
  `Farm.GuildGiveBackFailures` times in a row (3, guild-wide; a looted piece starts the count anew) gives the order
  back and goes back to its own order; so does a worker that finds nothing it may farm the item from, or no vendor or
  source it can get to. Each such ground or vendor is set aside for the bot for 20 minutes, so its next look takes
  another one. The order does not take that bot again for 30 minutes and waits 1 minute before it takes the next bot,
  15 minutes after three give-backs without a looted piece; its status line names who gave it back and why. A guild
  order sends no `FARM` event per bot that tried it.
- **Emptied spots:** a farm worker leaves a spot it emptied 8 s after its last fight once its corpses are looted (was
  20 s at every spot).
- **Temporary elite farm squads (`SquadService` `farmOrder`):** When `>= 2` bots work an elite open-world item (the UI
  auto-suggests `3` bots for elite-only items), they automatically form a temporary in-memory farm squad (never stored
  in `ga_bot_squad`, up to 5 bots, no level-gap cap). Followers travel by road/flight/voyage (`StepRejoinTravel`) to
  meet the leader, assist in combat, and skin looted skinnable corpses (`LootService::TrySkinCorpse`); the leader
  waits at the hunting ground until at least one partner arrives before pulling elites. A solo bot (`1` bot) only
  hunts elites at least 10 levels below its own level.
- **Source selection (`source_mode`):** When an item has multiple sources (e.g., *Felcloth*: open-world mobs/elites,
  vendor, and Dire Maul East), each search row shows inline action buttons for every available source (*Farm*, *Buy*,
  *Open Run* / *Open Raid*) and the *Source* dropdown lets the player choose explicitly:
  - *Vendor* → *To shopping list* adds/updates a passive entry in Storage → *Shopping list* (`SHOP_SET`, no extra
    bot trips), while the row *Buy* button dispatches the nearest free `AUTO`/`IDLE` bot immediately once.
  - *Dungeon / Raid* → jumps directly to the Dungeons run window (`UI.OpenDungeonRun`). Active guild farm orders in
    the top list never show *Open Run* (only *Remove*).
- **Live vendor stock tooltip & max-stock cap (`Farming::QueryVendorStock` / `ShoppingList::BuyItemForFarm`):**
  Hovering a *Buy* button displays the vendor name/zone, price, and live available vendor stock (`Unlimited`,
  `available / max`, or `Sold out`). Both client and server cap immediate vendor purchases to at most the vendor's
  live available stock (refusing purchases when sold out), and automatic vendor buying picks the free `AUTO`/`IDLE`
  bot nearest to a reachable faction-friendly vendor.
- **Targeted Dungeon / Raid Item Farming (`UI.OpenDungeonRun` + `DUNGEON_START^fi`):** Clicking *Open Run* / *Open
  Raid* on an item in Storage → *Farm orders* or BotDetail → *Orders → Farm item* opens the Dungeons tab with both the
  instance and the target item pre-selected (defaulting to *Until I stop it*, with a *Full run* button to clear the
  target). Inside the instance (`OrderService::InitDungeonFarmPlan` / `StepDungeonFarmMobs`), the group targets only the
  bosses (plus required prerequisite stops) and/or wing trash mobs that drop or skin `farmItem`, loots/skins them into
  guild storage (`Farming::IsOrderItem`), and immediately exits and resets the dungeon for the next run as soon as all
  target mobs in the wing are down.
- **Admin commands:** `.ga admin gfarm <char> <list|search|add|del> ...` (supports optional `world`/`mobs`/`nodes`/`fish`/`vendor` source mode),
  `.ga admin dungeonfarm <dungeonId> <itemId>` (previews target bosses and wing trash spawns), and
  `.ga admin dungeonrun <dungeonId> <runs> <bots...> [farm=<itemId>]`.

#### Patrols, pools, gathering nodes, fishing & containers

Following a live audit of Devilsaur Leather / guild farm orders:

- **Patrolling quarries & pool-aware hunting (FA-0):** `Farming::FindGrounds` skips creature spawns that are currently
  dead or pooled-out (`OrderService::IsSpawnDown`), keeping at least one ground when all are down. For patrolling
  targets (`WorldIndex::GetPatrolExtent > 0`), `OrderEvents::FindPatrolQuarry` spots living targets outside the static
  spawn radius and `PatrolSweepPoint` (`WorldIndex::GetPatrolSweepPoints`: 1/4, 1/2, 3/4 waypoints on paths `> 160 yd`)
  walks out along the patrol loop when the spawn spot is empty. `FightEscape::TaskFights` lets farm-group bots engage
  their quarry during travel/grind within `task.grindMax` without fleeing from the elite they came to hunt.
- **Guild order visibility & events (FA-1):** `ga_guild_farm_order` persists display-only `workers`, `elite_group`, and
  `status_note` columns (`ga_farm.sql` plus seamless startup `ALTER TABLE`). `Farming::UpdateGuildOrders` records
  throttled `FARM` events in `ga_event_log` when a bot picks up an order (10 min cooldown), gives an order back,
  completes it, or when an open-world order has no eligible worker (30 min cooldown).
- **Unified source model, pool-adjusted hourly yields, FQ3/FQ4 & overrides (FA-2):** `Farming::Load` also indexes
  `gameobject_loot_template` (gathering veins/herbs and `GAMEOBJECT_TYPE_FISHINGHOLE` schools), `fishing_loot_template`,
  `item_loot_template`, `spell_loot_template`, and `pool_template`/`pool_gameobject`/`pool_pool` occupancy ratios.
  `EstimateYields` compares open-world normal mobs, elite groups, pool-adjusted gathering nodes, open water, and
  fishing schools in expected items/hour. Under `FQ3` reading B (`SourceFloor`), creature sources below
  `Farm.MinDropChance` (default 1 %) are ignored whenever a better source exists, while items whose only sources are
  rare drops remain selectable and are tagged `low` (*low yield*). Under `FQ4`, Mining, Herbalism, and Fishing are never
  auto-taught for farm orders: a node or water counts only for bots that already have the profession (`skill > 0`,
  clamping skill-0 locks such as Copper Vein to skill 1) and enough skill, and `status_note` names the missing
  profession/skill. `FarmSource` adds explicit `Mobs` (`mobs`), `Nodes` (`nodes`), and `Fish` (`fish`) overrides
  alongside `Auto`/`World`/`Vendor` (exposed in Storage → *Farm orders* when an item has ≥2 open-world source kinds).
  `UpdateGuildOrders` ranks eligible workers by `BestSourceForBot` hourly yield and distance (never forming elite squads
  for node/fish workers); `CraftOrders::ResolveSupply` auto-farms nodes and fish when an active guild bot has the skill.
  `.ga admin farm <char> <item>` prints every source, pool occupancy (`active of total spawns`), hourly yield estimates,
  low-yield warnings, and `choice for <bot>`.
- **Gathering node farm rounds (FA-3):** `OrderService::PlanFarmNode` / `StepFarmNode` sends miners and herbalists on
  safe node rounds for `task.farmItem` (including by-products like *Arcane Crystal*), bypassing grey-node and indoor
  skips (`Professions::FindNode(..., farmItem)` and `AutoLoot::GatherSpellFor`), skipping pooled-out nodes
  (`IsSpawnDown`), separating multiple workers by 150 yd, and crossing continents when needed.
- **Fishing farm orders & school loot fix (FA-4):** `OrderService::PlanFarmFish` prefers live
  `GAMEOBJECT_TYPE_FISHINGHOLE` schools (`Fishing::FindLiveSchool` + `FindShoreForSchool`, dry quiet spot 12–18 yd away
  aimed into the school), falls back to open water (`FishZoneYields`) and cross-continent voyages, and separates
  workers. `Fishing::StepFishing` reads `player->GetLootGUID()` when looting and releasing a bite (in AzerothCore,
  `bobber->Use(player)` opens loot on the `fishingHole`'s GUID rather than the bobber's), so `DoLootRelease` properly
  decrements `MaxOpens` and despawns fished-out schools.
- **Openable containers (FA-5):** Creature-dropped and fished containers (clams, fished trunks/wreckage) flow through
  `ContainerYields` into `FarmYields`, `FishZoneYields`, `FarmSchoolYields`, and `InspectItem`. Grind/patrol/escape
  checks use `FarmYieldOf`; `AutoLoot` always opens `Farming::IsOrderContainer` containers even if
  `LootFilter.OpenContainers` or the loot filter is off; `OnPlayerLootItem` forwards the exact looted stack count into
  `Farming::OnFarmLoot` so multi-item loots credit accurately.

### Dungeon runs

The order `DUNGEON <dungeon>` is given to a guild bot by its owner and never chosen by the autopilot. The bot leads
its squad (Squads: its members follow it as their playerbots master in its party; `GuildAdventure.Squads.MaxSize` up
to 5). `Dungeons.cpp` holds what a run needs to know, `OrderDungeons.cpp` runs it.

- **Which dungeons.** Of the 29 five-player dungeons of the readiness list (the dungeon finder's holiday bosses
  are left out since 2026-11-13), those with an entrance from the open world (the area trigger that leads onto their
  map), at least one spawned boss (the dungeon's encounters, in their order) and a map of their own: 13 today, the
  Deadmines, Ragefire Chasm, the Wailing Caverns and Shadowfang Keep among them. A map that
  holds several dungeons (the wings of the Scarlet Monastery, Dire Maul, Maraudon, and maps a holiday boss shares) waits.
  `.ga admin dungeon [<id>]` lists them, or one with its entrance and bosses.
- **Who may go.** Every character of the group needs a readiness of at least 50 % for the dungeon (Readiness, package
  K5); else the run ends at once and says who is not ready. The order is refused for the guild leader, for a squad
  member (it goes to the group's leader) and for the dungeon in the other side's capital.
- **To the entrance.** The group gathers at the road map's node nearest to the entrance (the entrance itself lies on
  the dungeon's own ground: the tunnels before the Deadmines' portal are full of elites) and is put inside from there,
  as a meeting stone would bring it. The way there is a travel like any other: routes, flights, and ships between
  land masses. At the entrance the leader waits until every member is there, alive and out of combat.
- **Inside.** The leader walks from boss to boss; what stands on the way is fought by the group with playerbots'
  group play. At a boss's place it attacks the boss; when no living boss is there, that one is done. A boss the
  group gets no nearer to for eight minutes (a door that an event opens, a way the path finder does not have) is
  passed over. Leaving a lost fight, the pull check and the rescue of stranded bots are off inside a dungeon; the
  rest between fights and the leader's waiting for its members are not.
- **Deaths.** A dead character is brought back by its group ten seconds after the fight. When nobody is left, the
  group starts again from the entrance after twenty seconds, and the second time the run is over.
- **The end.** After the last boss the group can get to (or a run that fails, or two hours), everybody is put back
  at the gathering place, the dungeon is reset for the next run, an event `DUNGEON` goes to the guild's feed and the
  leader's order is `AUTO` again. The last boss of the dungeon counts as a run of the tiered guild achievements
  (their own kill hook).

```
activity: <bot> starts a dungeon run: Deadmines with 5 characters (readiness: <bot> 100%, <bot> 100%, ...)
activity: <bot> goes into Deadmines with 5 characters
activity: <bot>'s group is done with Rhahk'Zor in Deadmines (1 of 6)
activity: <bot>'s group is done with Gilnid in Deadmines (2 of 6)
```

Stage 1 is the server side, started with `.ga admin order <bot> DUNGEON <dungeon id>`.

**Stage 2: the order in the addon.** The Orders sub-tab of a bot offers *Dungeon*: the picker lists the five-player
dungeons in the bot's reach that a run can be ordered into, each with the bot's readiness, and the text below says how
big the squad is that it leads ("no squad: it would go alone"). *Apply order* sends `ORDER_SET` with the dungeon's id
as `zone`; the server refuses with `DUNGEON_INVALID` and the reason when the dungeon cannot be run, when the bot
follows a squad leader (the order goes to the leader) and, at once, when somebody of the group is not ready
(`CheckDungeonReady`: "not everyone is ready for it (at least 50% each: bot A 100%, bot B 38%)"). The group is the
bot's squad, formed in the same sub-tab ("Squad: follow ..."); a squad may have five characters now
(`GuildAdventure.Squads.MaxSize` 5, was 3). `STATE^orders` lists `DUNGEON` and `CRAFT` (the profession mode) now: both
were accepted by `ORDER_SET` but not listed, so the addon showed them greyed out. A bot found inside a dungeon without
a run (its order was changed in the middle of one) is put back at the dungeon's gathering place
(`LeaveDungeonWithoutRun`: "is inside Deadmines without a dungeon run: back to its entrance"); before, it looked for a
way out on foot and ended every attempt "stuck". No party builder yet: the squad row is the group. The text under the
picker names the group's roles by its talent templates ("1 tank, 1 healer, 3 damage", with "no tank" / "no healer" in
orange); a group without one is not refused. The run's first log line names them too (`roles: ...`).

*While its leader is on a dungeon run a squad's party loots by *group loot* from uncommon up (`KeepSquadGroup`; free
for all again when the run ends), and the module's auto loot starts the rolls in a dungeon or raid as a loot window
would (`StartGroupRolls` in `Storage/AutoLoot.cpp`: the core starts them in `Player::SendLoot`, which the auto loot
does not go through). mod-playerbots votes for each bot ("loot roll"): with its settings `Playerbots.LootNeedRollLevel
= 1` and `LootGreedRollLevel = 0` a bot rolls (greed) for a weapon or armour piece that is an upgrade for it and
passes on everything else, so an upgrade goes to one of the bots that would wear it. The winner gets it at once
(`activity: <bot> won 1 x <item> in its group's roll (greed)`), the loot filter sees it like any loot (what the bot
wears stays with it) and playerbots puts it on. The planner casts each bot's votes every step
(`BotDriver::VoteOnRolls`, playerbots' own action): playerbots votes from its own tick only, a resting bot's AI is
paused, and a roll would wait a minute for it. What everybody passed on is free again: the member whose auto loot
reaches the corpse takes it and the loot filter sends it on (junk sold, the rest into the guild storage when
`Storage.Access` is on, else it stays in its bags). An item a roll runs for stays in the corpse until it is decided.
After a boss the group stays for the rest of the fight and for its loot: while the leader fights, a roll runs or a
corpse of the group's within 40 yd of the leader still holds something, the leader walks to it and waits, at most 20 s
(70 s while it fights or when a character its owner plays is in the group: his roll window is open for a minute); then
`is through with the fight and the loot at <boss> after N s`, or `leaves loot behind at <boss>` with what was left. A
soulbound piece everybody passed on stays in the bags of the bot that took it: the guild storage takes no soulbound
item. A character the owner plays in the group gets the game's roll window like in any party. In the open world
nothing changes: no rolls, whoever of the party stands there takes it. The module warns at startup when
`Playerbots.LootNeedRollLevel` is 0 (bots would pass on everything).

**Roles (2026-11-13, docs/dungeon-roles.md).** The guild leader gives a bot the dungeon role tank or healer. At the
entrance, when the group is together, every member with a role changes to the talents of the role (its second talent
spec) and puts on its dungeon set (`RoleService::EnterDungeonMode`); when the run ends everybody changes back
(`LeaveDungeonMode`, or the planner's step at the member's next quiet moment). The roles in the run's first log line
and in the addon count the dungeon role first, else the role of the levelling talents; a member with a role is named
with the readiness of its dungeon set (`<bot> 100% (as tank in its dungeon set 86%)`), which does not refuse the
order. The dungeon finder's holiday bosses are no longer in the dungeon list, so Shadowfang Keep can be ordered (13 of
29 dungeons).

**A run at the dungeon's level.** The first run with a group at level (20-21 in the Deadmines) showed what the runs
with over-levelled test groups had not:

- **Patience.** "No nearer to the boss for eight minutes" passed Gilnid over while the group was clearing the mast
  room before him: a group at level fights for minutes between two bosses. The clock now only runs while the group
  could walk: not while one of its characters fights, rests or is dead, and not while the leader waits for its
  members. A gap of more than five seconds between two steps of the run counts as such time in full (the step does
  not run while the leader waits for its squad, rests or fights; the first build counted every two-minute wait as
  five seconds and passed Gilnid over once more).
- **Doors** (`GuildAdventure.Dungeons.OpenDoors`, on). A bot walks through a closed door (the server's movement does
  not know doors), but a door blocks the line of sight: whoever stands behind it is not healed and not shot at. Every
  closed door the leader comes within 14 yd of is opened by the group, also in a fight (`opens Heavy Door in its way`,
  `opens Iron Clad Door in its way`): the boss that opens it in the game (Rhahk'Zor, Sneed and Gilnid in the
  Deadmines), the cannon of the Deadmines, a key, a lever on the far side or a small event is skipped that way.
- **The boss that ends a dungeon comes last** in the list, whatever its encounter id says (the Stockade listed
  Dextren Ward after Bazil Thredd, Razorfen Kraul Agathelos after Charlga).
- **Recovered at the entrance.** The group goes in when every character has 80 % health and, with mana, 70 % of
  it (they rest by themselves), or after three minutes.
- **Something to drink.** A paladin that went in without a drink rested 37 of the 80 minutes of two runs (39 rests, up
  to three minutes each, the leader waiting two of them). The log names who goes in with neither a drink in its bags
  nor one in the guild storage for it (`StorageSupply::HasDrink`): `goes into Deadmines with 5 characters (nothing to
  drink: <bot>)`. No trip to a vendor is planned for it. (Until 2026-11-14 a mana user without a drink waited at the
  entrance for its next supply step; since bots take a drink out of the storage one piece at the moment they rest,
  DQ11, nothing comes into the bags to wait for, and every start stood there for three minutes.)

*A dungeon order can ask for several runs (`ORDER_SET^runs`, the Orders sub-tab's *Runs*, `.ga admin order <bot>
DUNGEON <id> <runs>`; at most `GuildAdventure.Dungeons.MaxRuns`, 10; table `ga_bot_dungeon_runs`). When a run ends
that got somewhere (a boss down, no second wipe), the group stands at the gathering place and the next run starts from
there: the order stays, and so do the dungeon sets and the talents of the tanks and healers. Before it goes in again,
each character has its gear repaired where it stands when its worst piece is below 90 % durability, for what a vendor
would charge and from its own money (`GuildAdventure.Dungeons.FieldRepair`; DG4), and bags with fewer than eight free
slots go the loot filter's way (`MakeBagSpace`: junk by the junk rule is sold, materials into the guild storage). Food
and drink come out of the guild storage as always. A run that fails (no boss, two wipes, no way) ends the order with
its remaining runs.

**A fresh dungeon before every run.** At the entrance, with everybody outside, the leader looks whether a character
of the group is still bound to an instance of the dungeon, resets it (`Player::ResetInstances`) and goes in when
nobody is bound any more (given up after a minute: "its old instance could not be reset"). The reset at the end of a
run does not do that: the characters are still on the instance's map while their teleports out are on the way, and
the core resets no instance with a player in it. The first double run showed it: the second run went in one second
after the first, found the old instance with every boss dead and "finished" it in five minutes.

**The hourly limit.** The core lets a character into `AccountInstancesPerHour` (5) different dungeon instances
within an hour. A group that farms a short dungeon waits at the entrance until its oldest visit is an hour ago
(`waits at the entrance of ...`, the why line says so); the wait is not counted as time of the run.

```
activity: <bot> ends its dungeon run in Deadmines after 40 min: every boss it could get to is down (6 of 6 bosses, 0 wipes)
activity: <bot>'s order has 1 more run of Deadmines
activity: <bot> starts a dungeon run: Deadmines with 5 characters (readiness: ...; roles: 1 tank, 1 healer, 3 damage)
activity: <bot> reset Deadmines for its run (the group's old instance is gone)
activity: <bot> goes into Deadmines with 5 characters
```

(Between two runs, when something was repaired or bags were emptied: `<bot>'s group between two runs: <bot> (repairs
for ...c); <bot> (6 bag slots freed)`.)

### How a dungeon group fights

Three rules of the owner for the groups in dungeons (`OrderService::StepDungeonFight`, `TryCarefulPull` in
`OrderDungeons.cpp`; stepped once a second by the bot that leads the run, inside the dungeon; the settings are
`GuildAdventure.Dungeons.*`):

- **While the tank pulls and takes the creatures, the others hold back**. The tank is the first character of the group
  that tanks (its dungeon role, else its talents). The pull and the opening `TankLeadSeconds` (default 4) restrict
  attacks through `DungeonCombatHold`. With a tank on a normal raid trash pack, a new enemy gets its own opening
  interval. Off-tanks help establish threat. Damage dealers check the tank holding each enemy and their own threat. If
  no safe target is in reach, the extra wait lasts up to one more lead interval, capped at four extra seconds. With a
  safe alternative in reach, keep attacking that enemy until the tank has a margin on the others. Area damage still
  needs a margin on each enemy while multiple targets remain. Healing in an emergency, dispels and interrupts stay
  available. Set the lead to zero to disable the threat check. See [raid telemetry](raid-telemetry.md) for
  measurements and exceptions.
- **The careful pull only where it is needed**. Before the leader walks on, with the group able, beside it (30 yd, 60
  % health) and out of combat: the nearest creature within 34 yd in its sight that is not in a fight, and those within
  10 yd of it (what comes with it). After a wipe of this run, after a death of the tank in this run (it counts like
  the wipe: a Gnomeregan tank died twelve times in a row in a pack of six two levels below it, and the group never
  wiped), or when that group has `CarefulPullPack` creatures or more and one of them is at the tank's level or above,
  the tank brings the creature to where the group stands (`Escape::BeginPull` of the behaviour work: the opener from a
  distance, or into its sight and back). Only a tank that leads the group pulls (the run window makes the first tank
  the leader). A creature that cannot be pulled is left for 20 seconds and the group walks on as before.
- **A creature that runs away is everybody's target**. When a creature of the fight flees, every damage dealer turns
  to it: a ranged character within 36 yd in its sight from where it stands, a melee character by following it. It is
  followed only while no creature outside the fight stands within its aggro reach (plus 6 yd) of the runner; else a
  melee character lets it go, takes another creature of the fight (or stops), and the ranged ones finish it.
- **The healer holds back only before contact**: its emergency-only rule holds while no creature of the fight is on
  anybody of the group; from the first blow it heals as always.
- **A fight in which nothing happens is ended** (`StepDungeonFight`): no creature is on anybody of the group and
  nobody casts or has a living target within 40 yd, for 45 s, while the boss the group is after is in no fight: the
  module ends the fight for everybody of the group, with a line that names who held it. (A group stood "in combat"
  so for 25 minutes before Mograine's room, its leader waiting for a member that "fights". The planner's own rule for
  this is off in dungeons, for a boss that talks.)

```
activity: the group of <bot> holds back while its tank <bot> takes the creatures (at most 4 s per fight; the healer heals below 50% health)
activity: <bot> pulls Defias Overseer (level 18) carefully to its group in Deadmines: the group was wiped out in this run (3 creatures would come, the highest level 18)
activity: the group of <bot> turns to Defias Miner that runs away (3 characters turned to it; it is followed: nothing else stands where it runs to)
activity: <bot> ends its dungeon run in Deadmines after 36 min: ... (6 of 6 bosses, 0 wipes; the group held back for its tank in 41 fights, 2 careful pulls, 5 fleeing creatures focused)
```

The first hold of a run is logged, the rest is counted in the run's last line.

**No way on foot to a boss** (`GuildAdventure.Dungeons.HopWhenNoWay`, on). In Blackfathom Deeps the group stood
before the pools behind Lady Sarevess for eight minutes and then passed Gelihast over: players swim and jump there,
and the path finder has no way ("its step would run 354 yd through the air"). When the group gets no nearer to a boss
for 90 seconds (the same clock as below, which stands still while the group is busy), is more than 60 yd from it
(or more than 12 yd above or below it: Lord Serpentis stands on a ledge 29 yd above the way in the Wailing Caverns) and
the path finder has no path from the leader to the boss's place (`WalkReaches`), the group is put on walkable ground
before that boss, once per boss (`OrderService::FindHopSpot`): a point 25 yd (else 35 yd) from the boss, tried from
the side the group comes from round the boss in steps of 30 degrees, with a floor within 15 yd of the boss's height
and a path to the boss no longer than three times the distance; among those the one with the fewest creatures within
18 yd. Everybody of the group that is alive in the dungeon is put there (`NearTeleportTo`); the creatures between are
left standing. Where no such point is found, the boss is passed over after eight minutes as before.

```
activity: <bot>'s group finds no way on foot to Gelihast in Blackfathom Deeps (258 yd away; a way players swim or jump): it is put 25 yd before it
```

*Sooner where the leader stands, a door before a hop, fights far below*. The group walked into that corner and stood
there two minutes until the 90 seconds of no progress were over, and stood four minutes before Warder Stilgiss because
its members were "in a fight" with creatures on the floor below that nobody could get to; and once the hop that puts
the group before a boss's room put it from inside the Grim Guzzler beyond the closed Bar Door. Since then:
- the hop comes after 30 seconds when the leader has stood still within 4 yd all that time (the corner) and the path
  finder has no way (`HopStillMs`; the 90 seconds hold while it walks);
- a fight holds the clock only when its creature (the member's target or one attacking it) is within 40 yd and 8 yd
  of the member's height;
- before either hop puts the group somewhere, a closed door between the leader and where it goes (within 25 yd of the
  straight line, a walk to it from the leader) is walked to, opened and stepped through, and the walk goes on from
  there (`OrderService::StepThroughDoor`; given up after 90 seconds, then the hop).

```
activity: <bot>'s group finds no way on foot to Ambassador Flamelash in Blackrock Depths - Upper City (84 yd away; a way players swim or jump): it is put 25 yd before it
```

Where the two levels join (stairs the navmesh does not have) the group is still put across: from the balcony down to
Lord Incendius' floor, from the corner of the Hall of Crafting up to Flamelash.

*A patch of ground that leads nowhere*. The group came to stand on a wall top 7 yd above Odo the Blindwatcher, 10 yd
from him, where the navmesh has a few square yards that no path leaves (read with `tools/navpath`: from there to Odo
and to the room's place "the walk ends short of the end"). Every walk of the leader was refused for ten minutes (the
room's) and eight more (the boss's), and then Odo was passed over. Two holes let it stand: the walk check counts 12 yd
as there (NPCs stand a few yards off the navmesh), so a boss on another level that near "could be walked to" and the
hop never came; and while the room is cleared the boss's clock does not run at all. Now:
- a boss or a room's creature within 12 yd and more than 4 yd up or down counts as reachable only when the core's path
  ends at it (`NoWayOnFoot`, `PathEndsAt`): the hops before a boss, onto a boss's floor and to a room's creature ask
  that;
- the leader that has stood still 30 seconds out of a fight, more than 8 yd from the place its group clears a room from
  and with no way on foot there, is put at that place with its group, once per boss (`roomPlaceHopFor`):

```
activity: <bot>'s group stands where no way on foot leads to the place it clears the room of Odo the Blindwatcher from in Shadowfang Keep (45 yd away, 10 yd up or down): it is put there
```

*How it got up there: the hop put it on a roof*. The "wall top" is the roof over the prison and Odo's room: read with
`tools/navpath`, a navmesh of about 50 by 50 yd at z 108 (x -270 to -230, y 2107 to 2157), 8 yd above Odo's floor and
joined to nothing. The group's first step in the dungeon is the hop onto the boss's floor ("stands 23 yd below Odo
...: it is put on its floor, 30 yd from it"), and `FindHopSpot` took the first ground under 8 yd above the boss, which
there is the roof, and let it through because the path from it ended right above Odo, within the 12 yd the walk check
counts as there. The Shadowfang Whitescalp that held the live group in a fight for 14 minutes (14:23 to 14:37, "cannot
reach its target", at full health) went for the healer, which most likely stood on the roof (its place in its status
lines, (-248, 2143), lies within the roof's outline; those lines have no height), and the creature's chase in the core
finds no way up there, so it stood beside the others and healed (the core lets a creature in a dungeon that cannot
reach its target regenerate). Now `FindHopSpot` looks at the ground at the boss's height first and takes a spot only
when the core's path from it ends at the boss (within 8 yd across and 4 yd up or down; a spot on a ledge the navmesh
does not reach is taken only when no other passes). A fight a creature holds that cannot reach its target names both
places and the creature's path in its line now (`UnreachableDetail`), so the next case shows where its way ends. The
prisoners' cells that the group opens on its way (Cell Doors, lock 85, which no player opens) are not changed here.

**Walks of a dungeon group on the whole navmesh**. Counted in the live activity log since 2026-11-12 with
`tools/analysis/dungeon_moves.py` (every line a run writes when it puts its group or a member somewhere): 120
relocations, 92 of them hops before a boss ("finds no way on foot to ... it is put 25 yd before it"), 12 hops onto a
boss's floor, 12 members caught up with their leader by teleport; Blackrock Depths' Upper City 60 in five runs, the
Sunken Temple 24, the Wailing Caverns 10, Maraudon 10, Shadowfang Keep 4. The cause, read with `tools/navpath` (the
whole navmesh of a map, the core's filter for bots) from each dungeon's entrance to each of its bosses: every boss of
the Upper City, the Sunken Temple, Maraudon's Pristine Waters and Shadowfang Keep has a way on foot, 300 to 2400 yd
long (Odo the Blindwatcher 620 yd for 51 yd as the crow flies). The core's path finder stops after 148 polygons and
sees only the tiles of loaded grids, and the module's walk check (`WalkReaches`) wants every leg 15 yd nearer to the
end; on such a way both said "no way", and the group was put there. Now `DungeonNav` (`DungeonNav.h/.cpp`) loads the
whole navmesh of a dungeon or raid map from the mmaps folder once and finds walks of any length on it (Detour, 8192
polygons, the bots' filter). Inside a dungeon (`OrderService::ViaDungeonPath`, used by `WalkTo` and by the run's own
walks, `DungeonGoTo`) a walk goes to a point 35 yd along that way, so the core's path finder walks it a stretch at a
time; "no way on foot" (`NoWayOnFoot`, the room's and the floor's hops, a member's catch-up in `OrderSquads.cpp`)
means that this finds no way; the "no nearer to the boss" clock measures the way that is left, not the line (Odo's way
leads away from him through the stables first). A line `walks the navmesh's way to (x, y, z) in <dungeon>: N yd (M yd
straight)` names a walk that winds. **Drops: a jump down a ledge** (2026-11-24, the same order of the owner's). The
navmesh of a dungeon falls into parts no walk joins: the plateau of Lord Serpentis and Verdan the Everliving in the
Wailing Caverns is reached only by a jump of 6 yd from a passage above it, and left by a jump of 28 yd into the pool
below. `DungeonNav` finds such drops when it loads a map: from every border edge of a part's polygons a fall of 2 to
12 yd onto a polygon of another part no more than 6 yd away, or, where there is none, a fall of up to 30 yd onto
ground or 50 yd into water within 15 yd (a player jumps from higher up where nothing else leads down, into water
without harm), at most 24 per pair of parts 8 yd apart (the Wailing Caverns: 173 parts, about 800 drops). A drop
counts when its fall is clear of walls (`DropClear`, looked at once: a line out over the edge at its height to a
landing 2.5, 5, 8 or 12 yd out from the cliff, then straight down to it) and a fall of more than 30 yd lands in water
(the map's liquid: the navmesh marks no polygon as water in the caves). A way may lead over drops (Dijkstra over the
parts); at the edge the leader, and a member that walks the way to its tank, jumps (`OrderService::DropDown`: a
straight move without a path; the ground guard lets such a fall of up to 30 yd onto ground and 55 yd into water
through inside a dungeon). Log line `activity: <bot> jumps down N yd from (x, y, z) to (x, y, z) in <dungeon>: no walk
leads there, a drop does`; `.ga admin navway <character> <x> <y> <z> [<from x> <from y> <from z>]` gives the way on
the whole navmesh with its drops, or why there is none (each drop off the start's part with what stood in its way:
`out` the line over the edge, `down` the fall, `dry` no water under a deep one).

**The stretches and the near-boss phases follow the way** (2026-11-24, the Wailing Caverns). The group's walk in
stretches of 35 yd (package P3, `StepDungeonWay`) took each stretch from the core's path finder, which ends below a
plateau after 148 polygons: the tank turned back to the foot of Verdan's plateau every few seconds, 60 yd from him and
1950 yd by the way, and gave him up after eight minutes. The stretch is the point 35 yd along the navmesh's way now, and
a boss whose way is much longer than the straight line (more than 1.5 times it and 40 yd) is not "near": no room to
clear, no gate, no pull until the way left is short. In a test the tank walked the 1950 yd through the caves, jumped the
6 yd onto the plateau and its group after it, and Lord Serpentis fell without a teleport onto his ledge.

What the whole navmesh still has no way to: off the Wailing Caverns' plateau none of its 36 drops is clear (the rock
of the cave under the ledges, or 40 yd onto dry ground below Serpentis's ledge), so the group is put down before Lord
Pythas after Verdan and Serpentis (once per run). For it the hop stays.

**Swims** (2026-11-25, Blackfathom Deeps). Lady Sarevess and Old Serra'kis lie in deep water off the walkable
ground: the navmesh's parts there are islands in pools. `DungeonNav` also joins an edge of a part to a part at about
the same height (5 yd up or down) 4 to 60 yd across, outward from the edge, when the line between them is water
(`Drop::swim`: `DropClear` samples the water every 3 yd a little, two and four yards below the lower shore, one dry
sample in five allowed, and looks for a line of sight through plants and small rocks a little above the shores or 1.5
or 3 yd under the lower one: across the pools every line over the shores was stopped by the dungeon's model, lines
under the surface were not, and without them none of the swims to Lady Sarevess's island counted). The leader and a
member that walks the way to its tank swim it (`DropDown(.., swim)`, a straight move; the ground guard lets a swim
inside a dungeon through), log line `swims N yd from (..) to (..) in <dungeon>: no walk leads there, the water does`.
A swimmer floats between two parts, the pool's floor and the shore it swims to: in the water the way's start is the
part with the shortest way (its distance from the swimmer counted), looked for 25 yd up and down (the group, back on
the surface for air 20 yd over the pool's floor, had been put near Lady Sarevess for having no way). On foot the start
is the part under the feet, not one a few yards above (after a jump of 6 yd down beside Lorgus Jett's ledge every way
began with that jump again, and the group stood below it for eight minutes). A drop or swim under way is not planned
anew until its landing (`BotRuntime::dropUntil`: a member caught half way across had its way planned from the water,
began at the edge behind it, turned back and swam the same 9 yd every two seconds for a minute), and a cast is broken
off for it (a warlock that began Create Soulstone at the shore again and again did not move a yard). A character in a
fight with a creature 8 yd or more below or above it that the path finder has no way to walks the navmesh's way to it
when there is one within 120 yd, down a drop or across water (`WalkToFight`). A missing path never authorizes a combat
teleport beside the creature. A swimmer is also one floating at the surface with its feet less than half a yard under
it (the water checked at its feet and half a yard below them): the leader that had swum to the shore before Ghamoo-ra
floated 2.5 yd above that shore's part and 0.5 yd above a ledge's part, was taken for a walker on the ledge, every way
began with the swim from the ledge again, and it stood for eight minutes and gave Ghamoo-ra up (`does not get to
Ghamoo-ra (43 yd away)`). The point some yards along the way (`DungeonNav::PointAlong`) lies on the navmesh: where it
falls between two corners of the straight path it is moved along the navmesh's surface from the corner before it
(`moveAlongSurface`). The line between two corners does not follow the ground: on the way down from Lethtendris's
platform in Dire Maul East the point hung 14 yd over the floor below the ramp, the core's path to it ended on that
floor, the ground guard refused the walk as one through solid ground, and the tank tried it every 25 s for five
minutes. **A next point nothing brings the bot to** (2026-11-25, Blackfathom Deeps). The leader stood eight
minutes each, without a line, at Lady Sarevess, Old Serra'kis and once more at Sarevess, 6 to 7 yd from the next point
of its way (a drop's top at the pool's edge): NewRpg's walk from where it floated had no path, and `WalkTo`'s rule for
a walk that does not get going looks only at points more than 8 yd away. A next point within 12 yd and 8 yd up or down
that the bot has not come a yard nearer to in 6 s is walked to straight (the AI held 3 s, a cast broken off), log line
`does not get to the next point of its way at (..) in <dungeon>, N yd away, in N s: it goes there straight`; the same
for a destination of a walk this near (the run's stretches give the edge of a drop 4.7 yd off as theirs: `does not get
to (..) in <dungeon>, N yd away, in N s: it goes there straight`), not in a rest. A leader 6 yd or less from the edge
of a drop or swim of its way that gets no nearer to it in 5 s takes the drop from where it stands (`does not get to
the edge at (..) in <dungeon>, N yd away: it jumps / swims from where it stands`; the walk to the edge had taken it up
onto the part a yard above, whose way began with the swim back). A first drop or swim the character has as good as
done (its landing nearer than its top and within 3.5 yd) is left out of the next way (a swim of 5 yd had ended 2 yd
short of its landing, and every way began with it again); the run's stretch is not planned anew while a drop or swim
is under way (it was planned from half way down a jump, `StepDungeonWay`). Over water, the polygon right under a
character goes before the nearest one beside it. **After a drop or swim into a pool** the character floats at the
surface, yards above the pool's floor, the way's part: for half a minute the way is planned from the landing
(`NavFrom`), and the next point is swum to straight (`SwimAlong`, log line `swims along its way in <dungeon>, N yd
above the way's ground under the water: on to (..)` every 30 s at most); the path finder started on the ledge beside
the pool and had no way. A drop whose character comes down 2.5 yd or more above its landing, not over water, stopped
on something the navmesh does not show: it no longer counts until the server restarts (`DungeonNav::BlockDrop`, log
line `came down at (..) in <dungeon>, N yd above the landing at (..): the N drops of the navmesh there no longer
count`). **A drop or swim is held to its end** (2026-11-25, `OrderService::KeepDropMoving`). The leader of Blackfathom
Deeps swam from the ledge towards Ghamoo-ra and stood on the ledge again 18 s later, for 13 minutes: the drop's hold
kept the planner from planning anew, but the bot's AI was held for 2 s of a swim of 11 s and walked it back. Now the
AI is held and the straight move to the landing set again for as long as the drop or swim runs (`is off its way down
or through the water in <dungeon> at (..) (moving elsewhere, movement N): on again to (..)`). **A room's place both
ways on the navmesh; the tank comes back for a member with no way up**. In Twilight Lord Kelris's room of Blackfathom
Deeps the group's place was moved up to a Twilight Shadowmage on the raised floor 5 yd above the walkway; the tank got
up there in a fight, a warlock stayed on the walkway with no way up, and the group waited for it for over five minutes
(the member's catch-up looked only from 60 yd, or 20 yd with 8 yd of height). A room's new place must have a way on
the navmesh from the leader and back (`DungeonNav::FindWay` both ways); a member 20 yd or more away with 3 yd of
height is looked at, and when it has no way to its leader but its leader has one to it, the leader walks back to it
(`goes back to <member> in <dungeon>: <member> has no way up to it`, then `is back with`) and the room is fought from
there; only after a minute and a half of that is the member put beside its leader. A drop whose landing lies under
another part of the navmesh below its edge is not taken (the fall would end on that part). In a test the leader got out
of the pocket before Ghamoo-ra (an hour of standing and going to and fro on the builds before) and went on through the
instance to Twilight Lord Kelris, past the places of Lady Sarevess and Old Serra'kis where it had stood eight minutes
each (those bosses lay dead from the morning's run).

**The open world's navmesh for a long walk to another level**. The Document Chests of "Grimtotem Spying" (5064) stand
on the mesas of Thousand Needles, 120 yd from the canyon floor below them as the crow flies and 1470 yd by the ramps
that lead up; the core's path finder stops after 148 polygons and sees only loaded grids, so the planner set the chest
aside as "on another level" (`SetAsideOtherLevel`) and the leader rode back to Freewind Post for its other quest.
`DungeonNav` now also answers for the four open-world maps (`IsOpenWorld`: Eastern Kingdoms, Kalimdor, Outland,
Northrend): it indexes the map's tiles once (`the navmesh of map N for long walks in the open world: N tiles, loaded
where a way is asked for`) and loads the tiles of a box 800 yd around both ends of a way when one is asked for (at
most 200, then a fresh mesh), without drops or swims. Before a target on another level is set aside the walk asks it
once (`BotTask::openTried`); a way of up to 2500 yd is walked like a dungeon's (`BotTask::openWay`: `ViaDungeonPath`,
35 yd at a time), log line `walks to (..) with the path finder from where it stands: the navmesh has a way of N yd
there (M yd straight), and it walks that way`. The stuck rule measures such a walk by the yards left along its way
(`BotTask::navLeft`), not by the straight line, which does not shrink while the bot rides round a mesa. Off the mesas
the same: a walk whose route's start is a guess, and a character the path finder cannot bring to any road node
(`CutOffWayOut`), ask the navmesh for a way of up to 4000 yd to the task's spot first and walk it (`finds no walk from
where it stands to the road (..) towards ..: the navmesh has a way of N yd there`; `is cut off from every road on its
way to ..: the navmesh has a way ..`), before the way it came and the rescue. An exploration's spot is the ground
inside its area trigger nearest to the trigger's middle when the middle has no navmesh (`DungeonNav::NearestOnMesh`;
the middle of "Test of Faith"'s trigger hangs beside a pillar, 118 yd above the canyon floor). "Test of Faith" itself
stays open: no ground lies inside its trigger, which a player reaches by a jump off the pillar beside it.

**No level limits for a dungeon group**. The guild leader sends whom he wants: the squad rule "at most three levels
apart" does not hold for the group of a dungeon run (neither when it is formed nor while it runs;
`SquadService::AllowAnyLevel`, and no `LevelGap` state under a leader whose order is `DUNGEON`), and readiness is
shown, not asked for (`GuildAdventure.Dungeons.MinReadiness`, 0; it was a fixed 50 %). What stays is the game's own
door: a character below the level the core asks for to enter the dungeon's map is refused with that level.

**The tank goes in front** (`OrderService::PutTankInFront`). The run window makes the first tank of a group its
leader. A dungeon order given to a squad whose leader does not tank while a member does (the Orders sub-tab,
`.ga admin order <bot> DUNGEON`) gets the same when its run starts: the squad becomes a group of the run window that
its first tank leads (`StartDungeonGroup`), so the tank walks ahead and pulls; when the order is over the squad is
what it was before, and its leader is on the autopilot (what a dungeon order ends with). When that is not possible
(a member is not in the world or not ready), the squad's leader leads as before and the log says why.

```
activity: the tank goes in front: it leads the dungeon run of <bot>'s squad (the squad is what it was before when the run is over; <bot> is on the autopilot then)
```

**Bosses that an event brings** (world table `ga_dungeon_event_template`; `OrderService::StepDungeonEvent`). Mutanus
the Devourer (Wailing Caverns) and Grubbis (Gnomeregan) are not spawned: an NPC brings them when a player picks its
gossip option. Such a boss is a stop of its own in the dungeon's order (`DungeonBoss::talkEntry`; `before_boss` says
before which boss, 0 = after the last): the group walks to the NPC's place like to a boss; when the group is
together and able, the leader walks right up to the NPC and picks the option (the client's gossip packets; an NPC
that does not offer it is asked five times, six seconds apart, then the stop is given up). **Before the talk the
group walks the way the NPC will walk** (its SmartAI waypoints, every third point and the last; a point it does not
get to in 40 steps is one players jump or swim to, and the group is put there): the NPC walks ahead of the group,
and what stands on its way kills it (the Disciple of Naralex died five minutes into its walk in the run before
this rule). From the talk on the group
stays with the NPC, walks with it when it walks off (`follow`: the Disciple of Naralex walks to Naralex's chamber),
fights what attacks it, and when the boss is there the leader goes up to it and attacks. The stop is done when the
boss was seen and is not alive any more (the rest of the fight and the loot first); it is given up when the boss has
not come after `timeout_s`, or when the NPC has been gone for 45 seconds. A boss that an event brings does not count
for "the dungeon is finished": a run that has the dungeon's own bosses down opens the guild's next dungeon also when
an event did not start.

| Dungeon | NPC, option | Boss | Where in the order |
|---|---|---|---|
| Wailing Caverns | Disciple of Naralex, "Let the event begin!" (offered once the four fanglords are dead); it walks off | Mutanus the Devourer | after the last boss |
| Gnomeregan | Blastmaster Emi Shortfuse, "I am ready to begin."; she walks from tunnel to tunnel | Grubbis | before Viscous Fallout |

```
activity: <bot> starts the event of Mutanus the Devourer in Wailing Caverns: it talks to Disciple of Naralex (the group stays with it on its way)
activity: <bot>'s group is done with Mutanus the Devourer in Wailing Caverns (8 of 8)
```

**A boss that is a friend.** Baelog and his brothers in Uldaman are the Alliance's friends. A boss the group sees
that is friendly to its side and cannot be attacked is left out at once (a neutral one is not: Witch Doctor Zum'rah
in Zul'Farrak turns on whoever comes near; the first build of the rule left him out) (the first Uldaman run stood before them
until the eight minutes of "no nearer to the boss" were over).

**A boss that sleeps until something is used** (`DungeonBoss::useObjects`; a row of `ga_dungeon_event_template`
without an NPC and with `go_entries`). Archaedas in Uldaman is spawned, but stoned until the Altar of Archaedas is
used; the Altar of the Keepers before it opens the way. While such a boss "sleeps" (stunned, not a valid target, not
attackable, or out of sight), the leader does not attack it: it walks to the listed objects one after the other, uses
each (the client's use of a game object; twelve seconds for a ritual to work), skips one it cannot get to in 60
seconds, and fights the boss once it is awake. After four rounds without a waking boss the group goes on. They work in
their order only, so an object it does not get to is tried again (not the next one), and the way's clock stands still
while the group fights, rests or waits (the owner's second Uldaman run walked back to the first altar once). The boss
is given up only after the last use has had its twelve seconds: the sixth statue woke Atal'alarion one second after
its use, and the group had given him up in that second.

```
activity: <bot> uses Altar of The Keepers in Uldaman: Archaedas sleeps or stands behind a door until it is used
activity: <bot> uses Altar of Archaedas in Uldaman: Archaedas sleeps or stands behind a door until it is used
activity: <bot>'s group is done with Archaedas in Uldaman (6 of 6)
```

**A boss that is not at its place.** A boss that walks or flies a round (the dragons of the Sunken Temple) is found by
its spawn wherever it is on the map (`DungeonBoss::spawnId`, the map's creatures by spawn id): while it lives it is
not "done", and the group walks to where it is now. (The first Temple run counted Dreamscythe and Weaver as done
without having seen them: nothing of their kind was within 150 yd of their place.) A boss that fell in this instance
away from its place (pulled to the group) or before a restart of the server is done at once: the map holds a respawn
time for its spawn, and the group does not walk to its place to see it is gone. (The owner's group killed Highlord
Omokk in Lower Blackrock Spire 90 yd from his place five seconds before its run began anew after a restart; the tank
set out for his place every 17 s for twelve minutes, and its walk there had no way: the path finder's way from the
group's spot down the ramp ended "shortcut + no path" while the dungeon's navmesh had one, 2026-11-25.) **When the
core's path finder has no way where the dungeon's navmesh has one** (the same ramp: the core's query of that instance
found no polygon for the walk's start or end, while a fresh instance's path finder walked the ramp in 24 points and
`DungeonNav` had its 91 yd): after a walk the ground guard refused within 30 s, `ViaDungeonPath` walks the straight
leg to the next point of the way along the navmesh's surface itself (`DungeonNav::SurfaceLine`: a point every 6 yd on
the surface, a spline over them, no path finder), when that line lies on the navmesh to within 3 yd of the point;
activity line `walks the navmesh's surface to (..) in <dungeon>, N yd: the path finder had no way there`. Why the live
instance's query had no polygon there is not known. *(Also when it gets no nearer, 2026-11-25.)* One refused walk and
then mod-playerbots' long walk: where the core's path finder has no way, NewRpg's `MoveFarTo` samples points in a cone
towards the goal and then walks to a random point near by, again and again. The owner's group in Scholomance: its tank
walked 1611 yd in five minutes with 19 turns back and came 35 yd on, then 1770 yd with 34 (the activity counters of
the status line), on its walk to its place in Jandice Barov's room, until the room's ten minutes ran out. Now the
surface walk follows too when the bot gets no nearer to its next point by 3 yd in 8 s, refused or not, as often as it
takes (`BotTask::navBestDist`, `navBestAt`; activity line `... N yd: it got no nearer in 8 s`).

**A dead character stays with its body.** mod-playerbots releases a dead bot's spirit to the graveyard outside; the
way back in is a change of map, and while it lasts the group takes its leader for gone, plays its own orders inside
the dungeon, dies and walks to an inn. A dead character of a run has its AI held while it lies inside the dungeon
(`StepDungeonDead`), so its group revives it where it fell. (An Uldaman group fell apart that way after its tank's
sixth death.)

**A member under attack**. What his server's log showed: the mage and the healer fought three Stonevault Oracles 55 yd
behind the tank, the mage died, and the tank stood "waiting for its squad: a bot is dead" for two minutes while the
healer fought on alone for three minutes; a leader helped only a member within 40 yd, only when it was not fighting
itself, and a dead member came before one that fights. Now, every second of a fight: the creatures that attack a
member who is not the tank are the group's first targets, the healer's first, then those on the member with the least
health. The tank goes to them at once, up to 100 yd and also out of its sight (its own movement walks there; the
creatures on the tank follow it), and leaves a creature on itself for them; a tank already on such a creature changes
only for one on the healer. The damage dealers within 60 yd turn to them too (a ranged one from where it sees it; out
of its sight it walks there when it has no fight of its own), unless they are on such a creature already (and the
healer is not attacked by another); they keep holding back for the tank as long as the hold of a pull lasts. In a
dungeon run the leader's wait counts a member that fights within 100 yd before everything else, a dead member
included. One log line per member and fight, and a count in the run's last line:

```
activity: <bot>'s group goes to help <bot> (its healer) (62% health) against Stonevault Oracle (level 37, 48 yd from <bot>): the tank goes to it (out of its sight: it walks there), 2 damage dealers turned to it
```

**Not brought back into its killers**. A dead character in another instance of the map than its leader is not revived
there (it is taken to its group, above). A death within 30 s of its last revival makes the next one wait longer (10,
30, 50 ... s, at most 110 s); creatures alive at its body (within 25 yd, those walking home included) bring it up
beside the character that stands, and only when nothing hostile is near that one either: `brought back by its group in
Uldaman (beside <bot>: creatures stand at its body)`.

**The dead always come back** (the dungeon rework's baseline runs of 2026-11-14: a Deadmines group's mage and rogue
stood beside three corpses and nobody was brought back; a Cathedral and a Zul'Farrak group wiped out at their first
pull and their tank lay dead for over an hour). "The group fights" is a fight that is one: something is on a living
member or it has a living target within 40 yd (the game's "in combat" also holds for a creature that keeps a combat
reference and does nothing). After three minutes dead a character comes back beside the one that stands, whatever
stands about it: `Gnomwar is brought back by its group in Lower Blackrock Spire (beside <bot>: dead for 260 s)`. And a
character that lies dead in the dungeon belongs to the run whatever the run's phase, so a group wiped out before the
run counted as inside is a wipe too (back to the entrance, all alive). Nobody comes back while hostile creatures
within 40 yd of a living member or 30 yd of the body are still in a fight (not evading), for 90 s after the death (the
owner's Molten Core raid, 2026-11-27: its two healers stood apart with nothing on them while the Flame Imps were still
in their fight, the dead came back among them, died again, and no wipe was ever counted). When all are dead the wipe
is evaluated after 10 s. In a dungeon the group revives at the entrance. A single surviving bot after a confirmed raid
boss reset also counts as a wipe when at least two members died and no manual guest remains alive. Keep the survivor
alive at regroup. A raid goes on from the boss it defeated last (`WipeCheckpoint`): where its tank stood when the raid
was done with that boss, else the last place on the walk from the entrance to that boss, at most 150 yd back from it.
The place needs ground under it and no living hostile creature, nor the home of one, within 45 yd. Without a defeated
boss, or without a safe place, the raid starts at the entrance. The last boss is the farthest dead one in the run's
order, so it also counts after a restart of the server and in a saved instance.
In a raid the dead come back by a resurrection spell of a priest, paladin, shaman or druid once the fight is over. Whom
nobody reached for two minutes releases its spirit and comes in again at the entrance.
The trace identifies this out-of-combat recovery separately from combat actions. The wipe and deaths still count.

On long raid walks the conductor keeps its row assignments through short stops (1.6 s). The leader gives
moving members on the same floor extra room on a clear approach more than 85 yd from its destination.
Pulls, enemies within 55 yd and the final approach keep the normal spread check. Keep mount casts
intact, including when a separate catch-up path was requested. Followers of a mounted leader can run
the standard mount check again after 1.8 s when the route is safe. At the start of a walk, place rear rows no farther
back than the first trail sample. On a clear route the leader waits in the saddle if a member on
foot falls over 30 yd behind. It resumes at 21 yd or when the rider is back in formation. A missed mount
cast never forces a dismount. The leader walks for 15 s after combat. At a spread halt only lagging rows need correction for up to 10 seconds. A surface spline
with at most 650 ms left can wake the planner so that the usual safety checks run before arrival.
A new screened segment of a clear march may replace the last 1.45 seconds of a fallback surface path
while moving forward. The planner still checks the path and the floor.

When a raid stops for a member more than 18 yards behind, an idle follower starts back
towards the tank before another buff or pet action. A cast, a rest or an open loot window
can finish. After a refused move the planner checks a path around the obstacle.
Before assigning a sideways position in a raid it checks the route from the position back
to the trail. A solid floor and clear line of sight can still leave a bot on a disconnected
strip. If the path is incomplete, misses the trail by over one yard or adds more than
two yards to the return, the follower uses the trail. In the Ruins
this includes the first courtyard bend, the wall by the patrol stop and the terrace
before Andorov. At the wall the ordinary follow action could put a member into a pocket
when the leader stopped. The raid planner now keeps control of that approach.
Outside combat an AI raid follower skips a new walk to a trash corpse
over 25 yards from the AI leader if the trip would add more than two
yards to the gap. This leaves pickups in reach, active loot windows,
rolls, objects and boss corpses available. Distant trash can remain
unlooted after the raid moves on.
For the [measurement procedure](raid-telemetry.md#followers-on-the-road) compare waits
while both members stand still with the time spent closing a gap.

While the party's leader or a member near it lies dead and nobody near it fights, a member rests by itself (the group's
rest is its leader's step): the shaman that had brought the tank back stood at 7 % mana with no drink in its bags for a
minute and a half and only ate, since mod-playerbots' drink finds nothing there and the one piece out of the guild
storage comes with a rest.

**A member with no way to the group.** In a dungeon the planner checks for a path to the leader every
10 seconds when a member falls far behind. A long fight on a ledge can look like an isolated fight.
Neither situation permits a catch-up teleport. The party must leave combat before the squad's
15-second wait can start. The check covers the leader, followers, a hand-played guest, other party
members and their pets, even on different maps. Walking and combat movement remain available.
The same rule applies to dungeon entry for late arrivals, escort catch-up, pre-pull gates,
group movement across path gaps and recovering a separated character to the dungeon floor.

**One instance for the whole group**. His group stood in three instances of Uldaman: the tank, the druid and his own
character in instance 5, the dead mage alone in 3, the healer fighting alone in 6, at almost the same coordinates. The
core sends a character into the instance it is bound to, else into its party leader's (once that leader is bound to
one), else into a new one; the start sent all five in in the same second, and the members whose way in came before the
leader's got instances of their own. And the squad's catch-up made it worse: a teleport on the same map stays in its
instance, so it put the two "beside" their leader in their own instances. A character in a party goes into the
instance of its party's leader only (else into a new one, whatever it is bound to), and the core lets nobody in who is
not in the party of those inside (the healer of a test group stood outside Razorfen Downs: its leader's party was full
with a bot of an earlier group, who also led it). Now the leader goes in first; the run's leader leads the party, the
group's characters are put into it (a character of an old party that is no part of this group makes room); each member
is bound to the leader's instance (`OrderService::BindToLeaderInstance`) and taken in beside it once the leader is
inside (`StepDungeonEnter`, every two seconds of the leader's ticks, also while it fights); a member that stands in
another instance of the map is taken out to the entrance (a dead one brought back first) and in to its group; the
catch-up of a squad does the same for a member in another instance; a dead member in another instance is no wipe of
the group, and a member there is not counted as beside its leader. After a restart of the server, which puts the dead
of an instance at a graveyard outside and starts the run's state anew, the group's dead are brought back to it. When
the group ends, the guild leader's own character leaves its party also when it had an order of its own (a bot, watched
on the autopilot, stayed in a party of three with a squad's two bots after his Uldaman run). And the members take what
the run uses out of the storage once they are inside: they leave the leader's squad for a few seconds while its
teleport runs (it is "not in the world"), and the list dropped every member not found then, so only the leaders used
anything. At the entrance a member with nothing to drink (bags, storage) is not waited for to get its mana back,
unless it is the healer.

```
activity: <bot> stands in another instance of Uldaman than its group (instance 6, <bot>'s is 5): it is taken out to the entrance and in to its group
```

**The room before the boss**. The creatures within 30 yd of a boss that is not in a fight yet (hostile, attackable, in
no fight, no critter or civilian, no boss of the dungeon) are fought before the boss. The room is fought from a place
out of the boss's reach: at least 45 yd from it (its aggro range plus 15 yd, if more), where the leader stands when
the group comes within that distance plus the room plus 20 yd of the boss, else walkable ground on the side the group
comes from (`FindHopSpot` with rings of that size); the group turns to the room before it comes near the boss. It goes
to that place first (within 12 yd); from there the leader pulls the creature nearest to the place to it
(`Escape::BeginPull`: it opens from a distance and the group fights where it waits), one beside the group is fought
where it is, one that cannot be pulled is walked to when it stands out of the boss's reach or within 20 yd of the
place, and left for a minute when it does not. At most ten minutes per boss, twenty for a room as big as Mograine's.
Why so far: a creature in a fight calls those of its side within 10 yd every few seconds and one that flees runs to a
helper within 30 yd; the group that fought the cathedral from beside Mograine (within 40 yd of him) had him and 21
creatures on it, the one that came within 40 yd of him after Fairbanks had a monk flee to him, and the one that took
Whitemane for a creature of his room walked to her. Lines: `<bot>'s group clears the room of Scarlet Commander
Mograine in Scarlet Monastery - Cathedral first: 33 creatures stand within 80 yd of it (the nearest: Scarlet Monk
level 34); it fights them at (1163, 1342), 58 yd from it`, `... is through with the room of ... after 1310 s (6
creatures left: the time is up, or the boss is in a fight)`, `... cannot pull ... out of the room of ...: it stands 36
yd from it; left for a minute`. Open: the six left were wizards, champions and monks 36-45 yd from Mograine that
`BeginPull` found no pull for (the cathedral is crowded: every way passes another creature's sight) and that stand
inside the 45 yd.

**The cathedral's order**. Scarlet Commander Mograine has no encounter of his own in the core's data, so the
Cathedral's list was Fairbanks and Whitemane, and the door rule opened the High Inquisitor's Door on the way: the
group went in to Whitemane while Mograine lived. Now the wing's hand list names Fairbanks, Mograine and Whitemane, a
hand-listed boss without an encounter is put before the boss that ends the dungeon, and the door rule never opens the
High Inquisitor's Door (Mograine's death opens it).

**A boss that a gong or an object brings** (a row of `ga_dungeon_event_template` with no NPC to talk to and with
`go_entries` for a boss that is not in the dungeon's list: `DungeonBoss::summonObject`,
`OrderService::StepObjectEvent`). Tuten'kash in Razorfen Downs comes after three waves that the gong (game object
148917) brings, one per use; the gong cannot be used while a wave lives. Such a boss is a stop of its own before
`before_boss`: the group walks to the object, waits there until it is together and able, the leader uses it, the group
stays within 10 yd and fights what comes, the leader uses it again whenever it can be used (every 8 s at most, at most
six times), and the stop is done when the boss was seen and is dead (its loot first), or given up after `timeout_s`. A
boss that comes this way does not count for "the dungeon is finished".

**The statues of the Sunken Temple** (a row with `go_entries` for a boss that is in the list: the six Atal'ai statues
148830 to 148835 for Atal'alarion). The statues are used in that order (the Altar of Hakkar shows it in the game);
Atal'alarion stands in another phase until the sixth is used, so to the group it "sleeps" and the rule of a boss that
sleeps (above) walks the group to the statues one after the other.

**Jammal'an's force field** (a boss inventory of the classic dungeons: six
balcony defenders, `DATA_DEFENDER_KILLED`; Jammal'an the Prophet is immune to players until all six are dead). The
six (Zolo 5712, Gasher 5713, Loro 5714, Hukku 5715, Zul'Lor 5716, Mijan 5717) are hand-listed bosses of the temple
that come before Jammal'an: `ga_dungeon_wing_template.before_boss` names the boss a listed boss without an encounter
comes before (0: before the last, as for Mograine). Each has its room (30 yd) like any boss.

**The Shade of Eranikus after a restart** (the owner's runs of 2026-11-22: "does not get to Shade of Eranikus (0 yd away)" in
four runs). The instance script frees the Shade (unit flag not selectable) at Jammal'an's death only, and sets the flag
again whenever the Shade is created: after a restart of the server, or when his grid was not loaded at that death, he
stays unselectable for good. The run frees him when the map holds a respawn time for Jammal'an (he is dead). And a
group that stands at the Shade while his room (every dragonkin within 250 yd, the nearest 102 yd from him) has nobody
within 45 yd walks towards the room's nearest creature, not on towards the Shade (it stood "on the way to the room"
beside him for eight minutes).

**Wings** (`Dungeons::Load`). A map that holds several dungeons of the dungeon finder (the Scarlet Monastery's
Graveyard, Library, Armory and Cathedral; Maraudon; Dire Maul; Blackrock Depths and Spire; Stratholme) has an entrance
per wing. Every area trigger from the open world onto the map is an entrance; a dungeon's wing is named by the boss
that ends it for the dungeon finder: its entrance is the one whose inside lies nearest to that boss, and its bosses
are those that lie nearest to that entrance. Each wing is a dungeon of its own for orders, the run window and the
guild's unlock order; the instance itself is one (a run resets it before it goes in, as always). A wing whose end boss
is not spawned can be run only with a hand list that names its entrance (Stratholme's Main Gate: Balnazzar comes out
of Grand Crusader Dathrohan); every boss of its list counts for "finished". Where the rule is wrong, the world table
`ga_dungeon_wing_template` lists a wing's bosses and the area trigger of its entrance by hand (Maraudon: the purple
wing's Lord Vyletongue lies nearer to the orange entrance). Checked against the dungeon finder on 2026-11-14:
Maraudon's Purple Crystals are Lord Vyletongue alone (Celebras the Cursed had been listed there, before him, and the
group went past him into the inner part), Pristine Waters Celebras, Landslide, Tinkerer Gizlock, Rotgrip and Princess
Theradras; Dire Maul East Zevrim Thornhoof, Hydrospawn, Lethtendris and Alzzin (the rule had kept Alzzin alone: the
other three lie nearer to the wing's southern entrance), Dire Maul West Illyanna Ravenoak, Magister Kalendris, Tendris
Warpwood and Prince Tortheldrin (not Immol'thar, behind the force field of the five pylons); Stratholme's Main Gate
the living side (The Unforgiven, Hearthsinger Forresten, Timmy the Cruel, Cannon Master Willey, Malor the Zealous,
Archivist Galford, Grand Crusader Dathrohan), its Service Entrance the undead side (Magistrate Barthilas, Baroness
Anastari, Nerub'enkan, Maleki the Pallid, Baron Rivendare; Ramstein comes from the slaughterhouse's event; the rule
had given it The Unforgiven and Hearthsinger Forresten). The Scarlet Monastery's four wings and Dire Maul North were
right. A dungeon that is no wing can have such a list too, to leave a boss out: Uldaman is listed without Ironaya, who
stands behind a sealed door that an event with a staff opens and who killed the tank through it, run after run. Since
2026-11-14 also by hand: Blackrock Depths' Prison (Lord Roccor, Houndmaster Grebmar, High Interrogator Gerstahn) and
Upper City (Pyromancer Loregrain to Emperor Dagran Thaurissan, ten bosses), Lower Blackrock Spire (Highlord Omokk to
Overlord Wyrmthalak, seven), Upper Blackrock Spire (Pyroguard Emberseer, Warchief Rend Blackhand, The Beast, General
Drakkisath) and the Sunken Temple (Atal'alarion, Jammal'an, Morphaz, Hazzas, Eranikus; not Dreamscythe and Weaver,
which fly their rounds and are not walked to): the nearest-entrance rule gave the wings of Blackrock mountain each
other's bosses.

```
18 Scarlet Monastery - Graveyard (map 189): can be run
  entrance at (2924, -798, 162) map 0, leads to (1689, 1053, 19)
  boss Interrogator Vishas (3983) at (1787, 1124, 8)
  boss Bloodmage Thalnos (4543) at (1820, 1417, -8), the last
```

### The acceptance numbers of a run

Package P7 of the plan of the dungeon rework: what each later package is judged by, counted
by the run itself instead of from the log afterwards (`OrderService::StepDungeonMetrics`, four times a second for the
bot that leads the run, inside, from `OrderService::Update`; `BotRuntime::DungeonRun::Metrics`; once a second missed
the short fights of a group far above its creatures, and a boss of three). The line that ends a run gets them:

```
<bot> ends its dungeon run in Deadmines after 41 min: every boss it could get to is down (6 of 6 bosses, 0 wipes; ...;
metrics: 58 fights, a member in a fight before the tank in 2 (3%); 5 s or more after the tank: melee 9 of 55 (16%),
healer 3 of 54 (6%), others 6 of 100 (6%); bosses pulled with the whole group ready at the tank: 2 of 6; waits for a
member over 60 yd behind: 4; went on without a resting member: 1; walked 2840 yd)
```

- **A fight** of the group runs from the first character of it in combat until nobody of it has been in combat for
  3 s; it counts once it is over (a run stopped in a fight leaves that fight out). The character its owner plays by
  hand counts as a member.
- **A member before the tank:** the tank (the run's leader: the first tank of the group leads it) came into the fight
  after another member, or not at all. Target: under 10 % (32 % in the owner's runs of 2026-11-14).
- **5 s or more after the tank**, by role: the healer (its dungeon role), melee (`BotDriver::FightsInMelee`), the
  others. Members that did not come into a fight are not counted (only who came, and when). Target: under 10 %
  (rogue 49 %, healer 30 % in the owner's runs).
- **15 yd or more from the tank 5 s into a fight:** where the members stand five seconds after a fight began. The
  members hold back while the tank pulls (DP3, up to 4 s), so they come into a fight late by design; this counts
  whether they are with the tank.
- **Bosses pulled ready:** when a boss of the run's plan is in combat within 80 yd of the leader, once per boss and
  entry, the group is judged: everybody alive and within 15 yd of the tank, health 90 % or more, a healer's mana 80 %
  or more, a damage dealer's 60 % or more (the owner's thresholds for bosses, E2); for the character its owner plays
  by hand only its place counts. A line per boss names what was missing: `<bot>'s group pulls Rhahk'Zor in Deadmines:
  not ready: <bot> mana 54%, Dmhunt 38 yd away`. Target: every boss.
- **Waits for a member over 60 yd behind:** the squad's "catches up" waits of the leader during the run.
- **Went on without a resting member:** the leader waited for a resting member until `Squads.MaxWaitSeconds` ran out
  and went on (target: none, P6b).
- **Bosses that fell before they were judged:** a boss the group was done with whose pull the run never saw (already
  dead when the group came, or dead within a quarter of a second).
- **Walked:** the leader's way inside (steps of 40 yd or more in a second, teleports and hops, are left out).
  The Doc's target is at most 1.3 times the shortest way from boss to boss; that way comes with P4 (the boss order
  by the length of the way), until then the yards stand alone.

### The gate before a boss and a big pull

Package P1 of the plan: no boss and no big pull before the whole group stands at its tank with its health and mana up
(`OrderService::DungeonGate` in `OrderDungeons.cpp`, called by the run's leader before it walks up to a boss and
before a careful pull).

- **What is asked:** every living member within 12 yd of the tank, nobody in a fight, health 90 % or more, a healer's
  mana 80 % or more, a damage dealer's (and a tank's, if it uses mana) 60 % or more. For the character its owner plays
  by hand only its place counts: the group waits until it stands at the tank, and he is told so once in chat; his
  health and mana are his own business. A damage dealer that has nothing to drink anywhere (bags, guild storage, a
  mage of its group) does not hold the group for its mana; it is named once per run.
- **Where:** before a boss, after its room is cleared, at the place the room was fought from (out of the boss's reach),
  or, with an empty room, where the group is when the room would have begun (about 95 yd from the boss); before a careful
  pull (the big pull of today's rules: a pack of `CarefulPullPack` at the tank's level or above, or any pull after a
  wipe or the tank's death in the run) where the tank stands. A fight after the gate opened (a patrol) closes it again
  before the boss.
- **How the members get there:** a member below a threshold is asked to rest up to it (the rest raises its own start
  and end values to the gate's while the gate asks: `BotRuntime::gateHealth / gateMana / gateUntil`, read by
  `StepRest`); it eats and drinks for it. A member farther than 12 yd that does not come is walked to the tank after
  3 s (a point 3 yd behind the tank, its AI held for the walk) and put beside it after a minute (a ledge, a wall the path finder sends it around; a log line names it). There is no
  "120 s, then on" at a gate: it waits until the group is ready.
- **Lines:** `<bot>'s group gathers at its tank before Rhahk'Zor in Deadmines: <bot> mana 54%, Dmhunt is 38 yd from
  the tank` (when what it waits for changes, at most every 20 s), `<bot>'s group is ready for Rhahk'Zor in Deadmines
  after 31 s at its tank`, and the end line's metrics count the gates and their time (`gathered at the tank before a
  boss or a big pull N times (M s)`). The why line reads `In Deadmines: gathering before Rhahk'Zor (...)`.
- The thresholds and the 12 yd are constants for now; they become settings of the run window with package PW.

### The bosses in the order of the way

Package P4 of the plan: the bosses of a run come in the order of the way, not of the dungeon finder's encounter ids
(Zul'Farrak's first target had been Hydromancer Velratha 609 yd away, then Antu'sul 534 yd back the other way).
`OrderService::BossOrder` (`OrderDungeons.cpp`) computes it once per dungeon, the first time a group of it stands
inside (the core's path finder needs the instance's map). The ways between the entrance and the bosses are walks on
the whole navmesh with its drops and swims (`DungeonNav::FindWay`; without one the path finder's, with none three
times the straight line), and the order is the shortest from the entrance (Held-Karp over those ways, up to 14 bosses;
the way on to the boss that ends the dungeon counted; more bosses: the nearest each time). A boss the way to the next
passes is taken on the way (it is nearer, and the way through it at most a tenth and 20 yd longer). With the path
finder's 148 polygons Blackfathom Deeps went Gelihast, Lorgus Jett, Twilight Lord Kelris, Old Serra'kis and then back
past the entrance to Ghamoo-ra and Lady Sarevess; the nearest each time went Lorgus before Gelihast, whose cave lies
on the way up to him; the shortest order went to Lady Sarevess past Ghamoo-ra's pool. Now: Ghamoo-ra, Lady Sarevess,
Gelihast, Lorgus Jett, Old Serra'kis, Twilight Lord Kelris, Aku'mai, the order players take. What has to stay where it
is stays: a stop that must come right before a boss (a hand-listed boss with its `before_boss`, an event stop:
`DungeonBoss::before`) goes with that boss, and the boss that ends the dungeon and event stops that come after every
boss (Mutanus) stay last. The run keeps its order in `DungeonRun::order` (`OrderService::RunBoss`, `RunBossCount`); a
boss once chosen stays the target until it is down or passed over, and one passed over ("does not get to ...") is
tried once more before the boss that ends the dungeon. Doors are opened by the door rule, so the way comes to no door
the group cannot open but the one Mograine's death opens, which lies before the last boss anyway.

Within a boss's room the creature the group chose stays its next until it is dead or left (`DungeonRun::roomTarget`);
before, the nearest to the room's place was taken anew every second.

The order is one line in the activity log: `the bosses of Zul'Farrak in the order of the way: Antu'sul (...), ... The
list's order was: ...`.

### The conductor: the group walks behind its tank

Package P2 of the plan: the group stays together and walks the tank's way instead of a line to it.

- **The way:** four times a second (`OrderService::StepDungeonConductor`, from `OrderService::Update`) the bot that
  leads a run inside records where it walks, a point every 1.5 yd (`DungeonRun::trail`, the newest first; a teleport or
  hop starts it anew).
- **The places:** while the tank walks out of any fight, every AI-played member that does not rest walks that way
  behind it to its place: melee 3 yd, ranged 6 yd, the healer 8 yd behind the tank along the way, two or more of a kind
  side by side (1.6 yd apart, where the ground and the line of sight allow). Its AI is held for those moments (it walks;
  mod-playerbots' follow aims at a point beside the leader and cuts corners through the next pack). A member farther
  than 30 yd runs to the tank first. When the tank stands (a gate, a rest, a wait), the members are left to their own
  AI: buffs, drinks, pets. Not while the tank pulls carefully: the group waits where it is.
- **The spread limit:** the tank stands while a member of its group is farther than 15 yd from it (was 60 yd), and goes
  on when all are back (`OrderService::StepDungeonSpread`, in its once-a-second step); a member that has not come for a
  minute is put beside the tank (a ledge, a wall the path finder sends it around; a log line names it). Not for a member
  that is dead, in a fight, in another instance or played by hand (other rules see to those), and not while an event's
  NPC walks.
- **No "120 s, then on" in a dungeon run:** the leader's wait for a member (it rests, fights, is dead, catches up) lasts
  until the member is with it; ten minutes are the last word.
- **Lines:** `<bot> stands for its group in Deadmines: <bot> is 22 yd behind`, `... did not come to its tank <bot> in
  Deadmines for 60 s (41 yd away): it is put beside it`; the end line's metrics count both (`the tank stood for its
  group N times, M members put beside it`).

### Threat on raid packs

With a nonzero tank lead, check the tank actually holding each eligible enemy on ordinary raid pulls
of two or more and the guards of Lucifron, Gehennas and Majordomo. Off-tanks help immediately once
the deliberate pull ends. The opening delay ends when
every tank has 12% of its target's maximum health in threat, up to 1,500, or the configured lead expires.
A running add far from all tanks can spend up to twice the configured lead (at most eight seconds)
approaching before this timer starts. A knockback cannot restart it. While linked enemies are untagged,
healers can still answer emergencies and stop delaying routine healing as soon as anyone drops below 80%.

Compare the attacker's threat plus the reserve to 105% of the tank's in melee or 115% at range.
If a target fails this check, prefer a safe enemy within melee reach or within 30 yd for ranged damage.
Check line of sight. Favor the skull or the healthiest safe Core Hound. Only if no safe option remains
does the extra wait expire after another lead interval, capped at four seconds.
As long as multiple enemies remain, area attacks need that margin on all eligible targets. Recheck
channeled ground effects against nearby bystanders and breakable crowd control. Use normal cancellation
for a damage aura when the caster loses the area margin. The faster raid check can pause damage
between planner ticks when another visible enemy joins within 45 yd and lacks the tank reserve.
Healthy, unattacked non-tanks defer maintenance buffs during the hold, including an Ice Barrier (in
combat too while the pack has not reached the tanks: with nobody else on their lists, three Anubisath Sentinels
went for the mage that cast it). While a creature that takes minds is in the fight (a Qiraji Brainwasher or Mindslayer), no warlock
lights an Immolation Aura: nobody can break it off, and four of them burnt a hunter whose mind was taken. Emergency shields, healing and dispels remain available. See [raid telemetry](raid-telemetry.md) for
the observed casts, measurement windows and which changes still need live validation.

At Garr the tanks spend 7.5 s establishing threat and allowing Banish. Healers can use up to
seven more seconds to reach the wall from their own side of the room. On each pull the tanks select a
wall on the cleared approach if it is reachable, stops a projected knockback, has two healers in
range and sight and has no idle hostile within 18 yd. The off-tanks back toward it while the
main tank brings Garr partway across. They check the tether, path and healer coverage on each leg.
The damage dealers focus Garr during the drag. They switch to the Firesworn once an active add
is within 6 yd of the wall, the tanks choose the open room or 26 s have elapsed since the pull.
A tank beside the wall stays there through a neighbouring explosion even after a taunt or kill.
If the wall is unavailable, the off-tanks try to land toward Garr by crossing a low-health add.

At Geddon the carrier of Living Bomb moves clear of the group and holds position. A priest
healer can shield the carrier before the explosion. The planner tests the route for lava and
leaves space at the edge for the knockback. A swimmer looks for a short path back to dry land.

At Sulfuron, the main tank builds threat on the boss while damage dealers focus the marked
Flamewaker Priest. The pack threat check includes Sulfuron. Challenging Shout can keep his
attention for a few seconds even when a mage or hunter has already overtaken the tank.

Squad catch-up stays off inside the same raid instance, even between fights. Combat movement
and raid regrouping handle knockbacks. A fight resets the walking allowance at the gate and
the timers for retrieving stragglers, even if the main planner skips that step during combat.

At Golemagg, the Core Ragers heal at half health. The tanks keep them occupied while damage
dealers focus single attacks on Golemagg and avoid area damage until he dies.

### Fight rules: one target, taunts, to the tank

Package P5 of the plan, in the fights of a dungeon group (`OrderService::StepDungeonSkull`, `StepDungeonRescue`):

- **One target for all:** the run marks the group's target with the skull (raid target icon 7). mod-playerbots' damage
  dealers and tank take the creature with their icon first (their "rti" value is the skull), so our target choice and
  theirs no longer pull against each other. The skull goes on a creature that attacks the healer (the owner's DP6: the
  group's first concern), else on the tank's own target when it is a creature of the fight; it is taken off when the
  fight is over. The damage dealers are turned by hand only to the healer's attackers; otherwise they follow the skull.
- **Strays:** a creature on another member is the tank's to take back: with two or more such creatures within 8 yd of
  the tank it uses its area threat (Thunder Clap, Consecration, Swipe, Death and Decay, Challenging Shout or Roar; one
  every 6 s), else it taunts the most pressing one in reach (Taunt, Hand of Reckoning, Growl, Dark Command; one every
  1.5 s). It walks there for its healer, for a creature within 15 yd, and (since 2026-11-25) for a creature that
  stays off: one that has been on a member for 3 s and is still more than 15 yd from the tank (a caster shoots from
  where it stands; a member more than 40 yd away does not run to the tank), up to 100 yd, 30 yd while it holds a boss.
  Dire Maul East, 2026-11-25: a Satyr patrol caught the owner's hunter, mage and paladin 60 yd behind the tank, its
  Felsworn cast from there, and the tank stood "in a fight against 0 foes" for 25 s while the mage died with three on it.
- **Aggro means: to the tank.** A healer or a ranged member with a creature on it runs to a point 2.5 yd in front of
  the tank (its AI held for the few seconds of the run), where the tank takes the creature; a melee member only when its
  creature is not the skull. Once per member every 4 s.
- **Lines and numbers:** the help lines name `the tank X taunts it` and `Y runs to the tank`; the end line counts
  `N taunts, M area threats, K runs to the tank`.

### The healer of a dungeon group

Package P6a of the plan, four times a second for the group's healer (`OrderService::StepDungeonHealer`, from
`OrderService::Update`):

- **No damage spells in a dungeon:** mod-playerbots' strategy "healer dps" is taken from the healer for the run, looked
  at every step (a level-up inside a run resets the strategies by the talents and gave it back once: a priest cast Smite,
  Holy Fire and Shadow Word: Pain for the rest of a Scarlet Monastery run, 2026-11-25; "save mana" likewise while it heals
  through), with a line `had "healer dps" back in <dungeon> (its strategies were reset): it is taken off again`. While
  nobody of the group is below 85 % health it shoots its wand at the group's target (the skull, else the tank's
  target); a healer without a wand (druid, paladin, shaman) does no damage.
- **Healing through** while the fight is heavy: the tank below 70 % and 15 % gone within 3 s, four or more creatures
  on the tank, a boss fight, or anybody below 40 %. Then mod-playerbots' "save mana" is off, and the module casts the
  strongest heal the healer knows (Greater Heal, Heal, Flash Heal, Lesser Heal; Holy Light, Flash of Light; Healing
  Touch, Regrowth; Healing Wave, Lesser Healing Wave) on the tank while it falls, else on the lowest member, whenever
  the healer is not casting. "Save mana" comes back when the fight is over. One line per fight: `<bot> heals through
  in the fight (a boss fight): ...`; the end line counts the fights.

### The group rests together; the healer keeps the tank in sight

Package P6b of the plan (the owner's E2 for the rest):

- **Together, not each for itself:** in a dungeon run a member does not start a rest on its own thresholds any more
  (`StepRest`); the group goes on until a member falls below its trigger (health 50 %, a healer's mana 40 %, a damage
  dealer's 20 %; a damage dealer with nothing to drink anywhere does not count for its mana), and then all of it rests
  up together to 95 % health and mana (`OrderService::StepDungeonGroupRest`, in the run's step; what each rests to is
  asked through the gate's fields). The tank waits up to three minutes. Lines include `<bot>'s group rests together in
  Deadmines: Dmmage mana 18%`, `... is rested in Deadmines after 24 s`. A healer with nothing to drink is waited for
  too (2026-11-24: its low mana began the rest, and the rest ended in the same second because only members with a
  drink counted; Ragefire Chasm's group did that three times in a second after Jergosh).
- **Resting after a fight in water.** When the tank cannot sit down in the water, it looks for reachable dry ground
  clear of enemies and known traps. The group follows it ashore before the drink request. If there is no safe group
  destination, individual shore and air handling still applies. A member starting a drink keeps the requested 95%
  target while the tank waits. After the first request the tank asks for another drink only below 85% mana. When
  readiness for the next pull asks for a drink in water before the group threshold is reached, the tank calls the same
  group rest. Pull checks still apply afterwards.
- **Up when the group fights:** a member that rests stands up as soon as another member of its group within 40 yd is
  attacked.
- **The healer keeps the tank in sight:** in a fight, a healer that does not see its tank or stands farther than 36 yd
  from it walks to a place 10 yd from the tank on its own side (or 4 yd behind the tank), once every 3 s
  (`StepDungeonHealer`).
- The end line counts the group's rests and the healer's walks.

### The way in stretches; walk in or pull to a camp

Package P3 of the plan, in the run's step while the group walks to its next boss (`OrderService::StepDungeonWay`; the
old look 34 yd around the tank, `TryCarefulPull`, is gone):

- **Stretches:** the tank walks to a point at most 35 yd along the path finder's way to the boss and looks again
  there, once a second.
- **What stands on the stretch:** every hostile creature out of a fight whose reach touches the stretch: the core's
  aggro range for the group's lowest member (the character its owner plays included) plus 8 yd, at least 15 yd. The
  nearest one to the tank is engaged before anybody walks past it.
- **Walk in or camp**: its pack (out of a fight within 10 yd of it) is a big pull from 4 creatures, from 6 when the
  group's lowest member is five or more levels above the highest of them, and whenever a caster is among them; after a
  wipe or the tank's death in the run every pull is. A small pack: the owner's release for normal pulls first (health
  70 %, a healer's mana 50 %, a damage dealer's 30 %, everybody within 15 yd: the gate's normal form), then the tank
  attacks it and the group comes up behind it. A big one: the gate, then the tank pulls the creature nearest to it to
  a camp 25 yd back on the way it came (the conductor's trail), with its ranged opener or by walking into its sight
  (`Escape::BeginPull`); with no pull possible from there it walks in.
- **Lines:** `Zftank walks into Sandfury Blood Drinker (level 45) on its way in Zul'Farrak: 2 creatures with it, the
  reach of its lowest member Zfheal is 15 yd`, `Zftank pulls ... carefully to its group in Zul'Farrak: 5 creatures (the
  camp 25 yd back on its way; ...)`; the end line counts both.
- Not built yet: patrols crossing a stretch (wait up to 8 s or pull), the run window's settings for the margin
  and the pull size (package PW), the Farm mode (every room cleared).

### The run's settings

Package PW of the plan: the numbers of E2 to E4 are bot settings of the category *Dungeon runs* (the Settings tab,
guild-wide; the value of the bot that leads the run counts): `Dungeons.EngageMargin` (8 yd beyond the lowest
member's aggro range), `Dungeons.BigPullAt` (4 creatures, two more five levels down), `Dungeons.GateHealth`,
`.GateHealerMana`, `.GateDamageMana` (90 / 80 / 60 % before a boss or a big pull), `Dungeons.RaidStartReady` (80 % of a
raid ready when it goes in, "Raid runs"). Not built: the choice Progress /
Farm (every room cleared), and the settings per run in the run window (the window's preparation step has the fight
rules of DP4; these are the guild's).

### The buff plan

`OrderService::StepDungeonBuffPlan` runs every 5 s inside a run:

- **Paladins:** mod-playerbots' own blessing plan already gives each kind of blessing to one paladin of the group by
  what it brings: the strongest Blessing of Might and Wisdom by the highest rank and the Improved talents, Kings and
  Sanctuary by the roles, a greater blessing per class. It counts a paladin its owner plays by hand as one of its
  providers (the placeholder AI), so the bots leave his share to him: he is told once per blessing and run (`Your
  group leaves Blessing of Kings to you: its paladins do not cast your share of the blessings.`).
- **Warriors** do not shout over a stronger Blessing of Might (mod-playerbots' trigger compares the two, Commanding
  Presence counted).
- **Shamans:** two or more played by the AI set the totems of their talents inside, the second the other totem of
  each element where it knows it (stoneskin for strength of earth, flametongue for magma or searing, healing stream
  for mana spring, wrath of air for windfury; `BotDriver::ComplementTotems`); in the open world each sets one Searing
  Totem as before.
- **The log** names who gives what once per run (`the buffs of ...'s group in ...: ...`).
- Levelling squads: mod-playerbots' plan works in every party, so the blessings of a squad follow the same rules; the
  totems there stay the one Searing Totem.

### A boss's room, a restart inside, ground effects on a body

- **No walk into a creature's sight in a boss's room:** a creature of a boss's room that no ranged opener of the tank
  reaches (no line of sight from 28 yd) is pulled by the tank alone only when nothing else out of a fight stands
  within 20 yd of it; else the whole group walks into it together after the gate's big form (`...'s group walks into
  ... in the room of ... together: no ranged opener reaches it, and N creatures stand within 20 yd of it`), and the
  tank's walk of the cancelled pull is stopped (in the first build it walked on into a Deadmines overseer's sight and
  eleven creatures came). One within the boss's own reach plus 10 yd is left for the boss fight (`... leaves ...
  beside ... for the boss fight`).
- **The creature the tank walks into stays its target until it fights** (P3's walk-in and the room's): the first round
  let the gate call the tank back when it was 15 yd from its group, and in again, each second. ** It is also walked
  to: mod-playerbots' AI sets off only for a target in its sight, and given one round a corner it holds it and stands.
  The owner's tank stood 24 to 28 yd from a Bloodaxe Worg Pup in Halycon's den in Lower Blackrock Spire with the pup
  as its target for four walk-ins of 20 s, its group beside it; the Cathedral's 14 minutes at one monk were the same.
  Now the tank walks the navmesh's way to a creature out of its sight itself until it is within 8 yd and sees it
  (`GoForWalkIn`, `WalkDungeonWay`; activity line `walks to <creature> (level N, M yd away, out of its sight) in
  <dungeon> to fight it: its AI does not set off for a creature it does not see`), and its AI fights from there; the
  group follows its tank. One in its sight is left to the AI, unless the tank still stands 3 s after the decision
  (`... its AI stood with it as its target`).
- **Beside a boss is measured on the ground:** a creature counts as beside the boss (left for the boss fight) by its
  distance on the ground, and on the way the tank does not turn to a creature within 25 yd of the boss it walks to (it
  belongs to the room, cleared or left when the group is there). Theka the Martyr stands raised above her room in
  Zul'Farrak; a creature 8 yd beside her on the ground was 20 yd from her in three dimensions, and its pull brought her.
- With `GuildAdventure.Debug` a line per fight names who came late and how far from the tank it stood (`dungeon fight
  N of ...'s group, N s: late: ...`).
- **The room's place moves up:** a room creature more than 35 yd from the place the group fights the room from moves
  that place up to 20-28 yd from it, on the group's side, as far from the boss as the room's first place (45 yd, or
  its reach plus 15) and out of the reach of what is left for the boss fight; with no such place it is left for a
  minute (in Zul'Farrak the pull walked the tank 50 yd ahead of its group past three creatures left beside Velratha;
  the first form of this rule moved the Cathedral's place into the chapel, 25 yd from Mograine, and the group was
  wiped out). A room creature the whole group walked into without a fight in 20 s is left for a minute.
- **The clock of "no nearer to the boss"** stands still while the gate waits and is never moved past now (moved past
  now, the time difference wrapped round and Zul'Farrak's group "did not get to" three bosses within seconds).
- **The healer measured by its reach:** since P6a the healer does no damage and is in a fight only once it heals, so
  "in a fight 5 s after the tank" says little about it; the end line also counts how often it stood out of heal reach
  of the tank (40 yd, line of sight) 5 s into a fight.
- **No way to an object that wakes a boss:** a group whose leader gets no 5 yd nearer such an object (a statue of the
  Sunken Temple) in a minute by the wall clock is put beside it, once per object (the 90 s of the object's own clock
  stand still while the group is busy, and the Sunken Temple's group stood 20 min on its way to the second statue).
- **The others wait while the tank pulls:** while the tank pulls carefully or walks into what stands on its way and is
  not in the fight yet, a member out of the fight and not attacked does nothing, its pet neither.
- **The last yards to a boss with the whole group:** after the gate before a boss the tank does not walk on while
  somebody of the group is more than 12 yd behind it.
- **A run that begins inside:** a server restart during a run puts the characters into the world where they stood, and
  the run begins anew; when they stand among creatures (40 yd, was 30) the group is taken to the entrance first
  (`...'s group stands inside ... as its run begins (N hostile creatures within 40 yd of ...): it starts at the
  entrance`). The live group of 20:50 entered the world in Mograine's hall and was wiped out 40 s later.
- **Out of the statues' flames** (`OrderService::StepDungeonFlames`, every dungeon and raid run): a hand list of
  creatures that burn everybody within their reach while they channel; Blackrock Depths' six Ironhand Guardians in
  Magmus' hall (Gout of Flame, 160 fire damage a second to all within 30 yd of each statue, every 13 to 19 s; the
  instance script leaves them on after Magmus falls). A member within 32 yd of one that channels goes to the nearest
  spot (rings of 6 to 40 yd, on its floor, with a path) out of the reach of all of them that channel.
- **No revival into a ground effect:** a dead character whose body lies in a hostile ground effect (a cloud, a puddle,
  a fire of a creature's spell) is brought back beside the one that stands, as one whose body lies among creatures.

#### Walking to a pack above the room floor

- **Who comes with a pull:** the room check and the pull planner ask `Escape::AssistingFormation`, which reads the row of
  the creature that is engaged, as the core does in `CreatureGroup::MemberEngagingTarget`: a leader calls its members
  with flag 1, a member calls its group with flag 2. The Shadowforge Senators of Blackrock Depths' throne room help the
  Emperor, but a pulled Senator calls neither him nor Princess Moira. When every assist flag of a formation counted for
  both sides, Moira was part of each Senator's pack and the whole balcony was left for the boss fight.
- **Up the stairs:** a Senator on the balcony stands 34 yd from the group's place on the floor, but the way there is 84 yd
  long, and on the first part of it the tank gets farther away from him in a straight line. In a five-player dungeon,
  when no pull from the group's place works and the group can walk there safely, the tank keeps this approach from one
  step of the planner to the next (`DungeonRun::roomApproachAt`, `roomApproachBest`). Every 2 yd the rest of the way gets
  shorter renew its time; after 20 s without that the room's usual rules for another try apply. A wait for the group or
  for a patrol does not use the time up. A fight, another target or a new place of the group ends the approach.
- The gate before each stretch, the packs on the way and the boss's safety distance count as before. Raids are left out.

### The guild leader in a dungeon run

The guild leader's own character can be a member of a dungeon group: the run window's group step lists it first
("(you)"), `DUNGEON_START` takes its guid among the group's characters. It never leads the group: the first tank among
the bots does, else the first bot, and a group needs at least one bot. The run stays the group's own, automatic run;
the leader's character is one of its five, and at every moment either the owner plays it by hand or the AI plays it
(watch mode, *Watch / Take over* on the leader panel and the control bar; also while the owner plays a bot of his, and
in the offline window).

**How the character is in the group.** It becomes a squad member of the bot that leads (`SquadService::Set` lets
the guild leader in only for a dungeon group). A leader without an order (it holds its position) gets the order
`IDLE` for the run, so that the planner plays it whenever its owner does not (`ga_dungeon_group_member.in_group` =
2 remembers that); when the group is over it holds again, and a watch mode that ran on that lent order ends. A
leader with an order of its own (`AUTO` ...) keeps it and goes on with it afterwards.

**Played by the AI** (watch mode, or the owner plays another character, or he is offline): it is a member like any
bot: it follows the tank, is taken along by every teleport of the run, holds back for the tank, is brought back by
the group and repaired between runs. It has no dungeon role (docs/dungeon-roles.md DR7), so nothing changes its
talents or gear.

**Played by hand.** The run does not steer it, does not use the guild storage's consumables on it and does not
count it as one of the characters it moves (`OrderService::DungeonGroup` holds only characters the AI plays; the
hand-played one is `DungeonGuest`). What the run does for it:

- *The party.* It joins the bots' party (group loot: its owner rolls himself; the group stays up to 70 s at a
  boss's loot while he is inside). It leaves its own party for that; bots on `FOLLOW` do not come into the dungeon
  group's party.
- *The group stays with it* (`StepDungeonGuest`): while the character is inside and more than 45 yd behind the
  tank, sits (eats or drinks), fights or is dead, the tank waits, for as long as a squad waits for a member
  (`GuildAdventure.Squads.MaxWaitSeconds`, 120 s); then the group goes on and waits again once the character is
  with it. What the character fights, the tank attacks. The stuck clock of the run stands still meanwhile.
- *A death.* Once the group's fight is over the character gets the request a resurrection spell sends (every 30 s
  while its spirit has not been released); accepted, it stands beside the tank. While the character lives, the
  group is not wiped out: the bots come back beside it.
- *Teleports* (`GuildAdventure.Dungeons.TakeOwnerAlong`, on): the character is taken along like the bots: into the
  dungeon at the start (the start waits for it as for a bot that is dead, in a fight or on a flight), ahead with
  the group where the run puts the group on (no way on foot, beside an event's NPC; only when it stands within
  60 yd of the tank, alive and out of a fight), to the group's recovery point after a wipe when it died with the group, out
  and in again between two runs, out at the end. Each with a line in the owner's chat. With
  the setting off the run never moves it: he walks in himself, stays inside at the end, and an order of several
  runs ends at its reset when he is still inside ("its old instance could not be reset").
- *The end of a run* (also *Stop*, and between two runs): the character leaves a moment after its group; when it is in
  a fight, as soon as the fight is over (the server looks every second and a half, for two minutes), and a character
  that lies dead inside, or dies in that fight, is brought back and taken out (`LeaveAfterGroup`).
- *The owner logs out, or the server restarts, during a run.* A leader that has an order (its own, or the `IDLE`
  the run lent it) is played on by the AI inside the offline window (`Leader.OfflinePlay`), so it stays a member
  of the group and leaves with the bots at the end. After a restart inside the window the module logs it in again
  with the bots and the group takes its order up anew from the start (in by teleport, or from where its bots
  stand). A leader that is offline when the run ends (no window, `Leader.OfflinePlay` off) keeps its place in the
  database; the core puts a character that logs in on a dungeon map without its instance at that dungeon's
  entrance outside.
- *Names in the party frame.* The client asks for the name of a party member it does not know the moment the party
  is formed, and the run teleports the character in that same moment; the core drops what a client sends while its
  character is between two maps, so the bot that leads stood as "Unknown" in its party frame for the rest of the
  session. The names of the group are sent to its client unasked, before the teleport and once more inside
  (`SendGroupNames`).

**The placeholder AI.** mod-playerbots makes a party member that has no playerbots AI the master of every bot in that
party whose master is a bot or nobody (`PlayerbotAI::UpdateAIGroupMaster` / `FindNewMaster`): with the owner's
character in the party the group would follow him and leave its tank. So a character its owner plays by hand inside a
dungeon group carries a playerbots AI that never runs (`GuildBotHolder::StartPlaceholder`, docs/take-control.md
§5.14): for mod-playerbots it is a bot among bots, for the module it is no AI-played character. The same holds for a
bot of a dungeon group that the owner takes over during a run, and for any character he plays by hand in a party that
a bot leads (a levelling squad).

Log lines: `the guild leader sends a group into ...: <tank> (leads), ..., <leader> (the guild leader's own
character)`, `<leader> is played by hand inside a group of bots: it carries a placeholder AI ...`, `<tank>'s group has
waited 120 s for <leader> (is 80 yd behind) in ...: it goes on`, `<leader> is out of the group of bots: its
placeholder AI is gone`.

### The dungeon run window

- **Bosses** (the default): only what would attack the group on its way, the reach of its lowest member (the core's
  aggro range) and 3 yd, at least 10 yd; one pack at a time (a small pack walked into, a big one pulled carefully to the
  group, as P3 has it).
- **Clear: every room on the way**: as well everything in the tank's sight on the way's level within 35 yd of the way;
  one pack at a time.
- **Clear in big pulls**: as *Clear*, but the tank gathers: the cluster is what stands within *Big pull: within* (15
  to 40 yd, default 25) of the first creature, in its sight and on its level, the nearest to it first, up to *up to*
  (4 to 12 creatures, default 6). After the gate before a big pull (the whole group at the tank, its thresholds) the
  tank's AI is held; it runs from creature to creature of the cluster (8 s at most for one, 30 s for all) until that
  many are on it, its health is below half, or the cluster is gathered, and back to where its group waits (15 s at
  most); the others wait there, the healer heals it. After a wipe or the tank's death in the run, one pack at a time.

`DungeonFightRules::mode`, `gatherYards`, `gatherCount` (the sixth to eighth field of `ga_dungeon_group_options.fight`),
GADV `DUNGEON_START^md/gr/gc` and `DPREP_BEGIN` the same, `OrderService::StepDungeonWay` (the band, the cluster) and
`StepDungeonGather` (the tank's walk); test aid `.ga admin dungeonrun <id> <runs> <bots> [bosses | rooms | bigpulls]`.
Log lines: `<tank> gathers a big pull in ...: N creatures within 25 yd of ..., until 6 are on it`, `<tank> brings its
big pull back to its group in ...: <why> (N creatures on it)`, `<tank> is back with its group in ... after N s: N
creatures on it at most`; the end line counts the big pulls and the most creatures in one. The Farm sweep of the same
morning is gone (it had cleared 50 creatures of the Deadmines in 21 minutes).

**After an event's boss.** The group stays beside the event's NPC for 20 s before it goes to the boss's corpse for its
loot: Blastmaster Emi Shortfuse blows up the cave Grubbis came out of 12 s after him, and the whole group of the level-34
acceptance run died at his corpse there.

*Four test groups (levels 56, 58, 60, 60; tank, healer, mage, rogue, hunter) ran them, and each failing spot was fixed
and run again:

- *What holds a boss back is cleared first* (`DungeonBoss::clearFirst`, from the SmartAI conditions "no living creature
  X within N yd" of the boss's own events and of the objects it is woken by): Timmy the Cruel comes when the Scarlets of
  his square are dead, Immol'thar's force field drops when the guardians of the five crystal generators are dead
  (`ga_dungeon_event_template` and `ga_dungeon_wing_template` list Immol'thar before Prince Tortheldrin). The group
  pulls the nearest of them as on the way, leaves one it gets no 5 yd nearer to in a minute, at most 20 minutes, and
  waits up to 30 s for the boss afterwards.
- *Put only where nothing sees it, rest out of sight*: a hop to clear a boss's room goes to a place no idle creature
  sees (rings out to 30 yd farther), and a group rest begins at the first place back along the tank's way that no idle
  creature sees, at most 80 yd (Lower Blackrock Spire's group was put into the ogres' hall; Stratholme's rested beside
  the ghouls of a street).
- *An elite counts three levels higher* when the tank decides how to pull a pack (the owner's E3 rule as it is: a pack is
  pulled to the camp from 4 creatures at the group's level, from 6 when the group is 5 levels above).
- *Traps*: a member that loses health out of a fight twice at one place within a minute (not by a fall or under water,
  not a warlock's Life Tap or a warrior's Bloodrage, not by a lower maximum health), or dies there out of a fight,
  marks a trap there for three minutes; when the group rests near it, it goes back out of it along the tank's way and
  rests there, and it brings nobody back within 25 yd of it (a body there comes back beside one that stands, and not
  while that one stands in it too). A trap beside the way is no reason to turn round: until 2026-11-25 the group went
  back out of it whenever its tank came within 25 yd, with nobody to rest. The Ironhand Guardians of Blackrock Depths'
  Iron Hall breathe fire on a timer while Magmus fights and, in this core, on after he is dead, without putting
  anybody in a fight: the group rested and brought its dead back in the hall and was wiped out there twice.
- *A boss on another level*: a group that stands 8 yd or more above or below its boss with no way on foot to it is put
  on the boss's floor out of its reach before the pull, once per boss (the way to Immol'thar ended on the top of his
  force field, 18 yd above him; the tank pulled from there and the others dropped down to him one by one and died); and
  inside a dungeon any bot that fights something 8 yd above or below it with no way to it for 8 s is put beside it.
  Not for a boss that cannot be fought yet (Rend Blackhand waits on a balcony over the stadium). A spot the group is put
  at must lie on the navmesh (its path to the boss does not start far from it): Blackrock Depths' group was put 50 yd
  before Lord Incendius on a spot off the navmesh and stood there for two hours; and the hop to clear a boss's room has
  its own once per boss, so the hop before the boss still comes after it.
- *Traps by damage over time*: a DoT counts for a trap unless its caster fights (ruling every DoT out let the group rest
  in the Iron Hall after Magmus and die to the guardians' flames).
- *An event an area trigger starts* (`ga_dungeon_event_template.area_trigger`): a client reports an area trigger when its
  player walks in; a bot has none, so the leader walks into it and reports it the client's way
  (`WorldSession::HandleAreaTriggerOpcode`), once, after the whole group is ready as before a boss. The walk counts only
  while the group walks. Until the boss can be fought the group holds the place where the event began and opens no gate
  (Upper Blackrock Spire: it opened the stadium's wave door, fought in the pen behind it with every wave and was wiped
  out twice; held, the waves, Gyth and Rend fell in eight minutes). The Blackrock Altar wakes Pyroguard Emberseer the way
  objects wake other bosses.
- *What a boss brings belongs to its room*: neutral creatures its script turns on the group, and what a C++ script
  calls for help (Emperor Dagran Thaurissan calls his whole throne room, 166 yd since 2026-12-08: below). A boss that
  is no enemy until it is attacked has no reach to keep away from (30 yd for splash). A room's place keeps away from
  the dungeon's other bosses (the place in Vectus's room lay 12 yd from Marduk) and 16 yd from the room's other
  creatures, counting the ones left for a minute (a creature in a fight calls those within 10 yd of it every 3 s,
  `CreatureFamilyAssistanceRadius / Period`); when none is found within 45 yd of the boss, one out of its sight only
  (the Emperor's throne room lies all within 45 yd of him). A far place is walked to along the way with its look
  ahead. When the room's time is up and six or more creatures the boss's script would bring are still there, the boss
  is passed over instead of pulled into a sure wipe.
- *Away from creatures that are in no fight yet*: the camp of a careful pull goes farther back along the tank's way (at
  most 60 yd) while a creature that is not pulled would come at it, a rest counts a walking creature's walk, and after
  a fight the group goes back to the first place none of them comes near, once per fight; a patrol is pulled only once
  nobody stands within 12 yd of it (a minute at most, then the careful pull judges its pack). On stairs a creature's
  height is judged against the way where it comes nearest, not against the tank's (Scholomance's hall at the foot of the
  entrance stairs lay 30 yd below the tank until it stood among its creatures).

| Dungeon | Level | Result |
|---|---|---|
| Blackrock Depths, Prison | 56 | 3 of 3, no wipe |
| Blackrock Depths, Upper City | 56-58 | 10 of 10 with the Emperor (the Iron Hall's traps, Lord Incendius's spot, the throne room cleared first) |
| Lower Blackrock Spire | 58 | 7 of 7, no wipe |
| Upper Blackrock Spire | 60 | 4 of 4, no wipe (Emberseer by the altar, Rend by the stadium's trigger) |
| Dire Maul East | 60 | 4 of 4, no wipe |
| Dire Maul North | 58 | 7 of 7, no wipe |
| Dire Maul West | 60 | 5 of 5 with Immol'thar and Prince Tortheldrin, no wipe, 43 min (a run from the entrance without a restart) |
| Stratholme, Main Gate | 60 | 7 of 7 with Timmy the Cruel, 1 wipe |
| Stratholme, Service Entrance | 58 | 5 of 5, no wipe |
| Scholomance | 60 | 12 of 12 with Darkmaster Gandling, no wipe |

**Dire Maul West passed.** The crystal generators that hold Immol'thar's force field stand on two levels: three on the
terraces, two below in the courtyard of his floor, which the terraces join only by drops the path finder has no way
down. Before, the tank stood with the walk to an Arcane Aberration below set and left one creature after the other, or
the group stood on top of the force field 18 yd above his floor with every step down refused. Built: a tank that gets
no 5 yd nearer to a creature that holds a boss back for 20 s walks the core's path itself; a creature it has no way on
foot to puts the group near it, once per creature (as before a boss, DG6); inside a dungeon the ground guard lets a
drop of up to 25 yd pass (its levels are joined that way, the run leads on from below); a member on another level 20
yd from its leader catches up; and a tank that holds a boss walks to help only within 30 yd (it had left Tendris
Warpwood and his treants for an Ironbark Protector 93 yd away on the healer, and the group was wiped out). The Ed
group (level 60) from the entrance, 12:04 to 12:48, no restart: "is done with Tendris Warpwood (1 of 5)", Magister
Kalendris, Illyanna Ravenoak, "clears what holds Immol'thar back ... first: 34 creatures (Arcane Aberration, Mana
Remnant)", "has cleared what held Immol'thar back", Immol'thar in a fight of 16 s (Vigilance Charm and Demon Howl
Wristguards from his loot), Prince Tortheldrin, "ends its dungeon run in Dire Maul - West after 43 min: every boss it
could get to is down (5 of 5 bosses, 0 wipes ...)"; one death (the mage, to an Ironbark Protector, brought back).

**Scholomance passed.** In eight runs before the group stopped in three places: (1) the hall at the foot of the
entrance stairs (43 creatures, most of them walking about their spawns and linked by the 10 yd calls for help), (2)
the Viewing Room, where Vectus and Marduk Blackpool turn the 32 students on the group, and (3) a hall of Necrofiends
and Risen Lackeys on the way to the Viewing Room's far side. What made the difference: the way counts a creature's
walk about its spawn (`engageOf`: its wander distance on top of its reach); a creature on a round of waypoints and one
in a formation behind its leader count as watching a place (`IdleSees`); the group rests away from patrol rounds, up
to 220 yd back along its trail where the fewest creatures watch (`restWalkLimit`); and in the room of a boss a neutral
creature that joins, 20 yd or more from every boss, is fought where it stands, the students one at a time or in their
small groups. Marduk Blackpool ... Ras Frostwhisper ... The Ravenian ... Lord Alexei Barov ... Lady Illucia Barov ...
Instructor Malicia ... Doctor Theolen Krastinov ... Lorekeeper Polkelt ... Rattlegore ... Jandice Barov ... Darkmaster
Gandling (12 of 12)", "ends its dungeon run in Scholomance ...: every boss it could get to is down (12 of 12 bosses, 0
wipes ...)". Deaths of single members to the Diseased Ghouls' disease and the Unstable Corpses, brought back by the
group. Not shown: a run from the entrance to Gandling without a restart in between.

*AzerothCore scripts all of it in the world database (SmartAI): the Broken Trap is the giver of quest 1193, whose
reward summons the fixed trap and has Slip'kik freeze when his round reaches it; Knot Thimblejack's quest 5518 gives
the Gordok Ogre Suit; Kromcrush's gossip option (menu 5738) makes him storm off; King Gordok's death turns Cho'Rush
friendly and summons Mizzle the Crafty, whose gossip crowns (King of the Gordok, 22799; the ogres are friendly then)
and summons the tribute (menu 5740), and the instance script gives the tribute a loot mode by how many of the six died
(`instance_dire_maul.cpp`). The guards' gossip gives their buffs to the new king. So the group does the steps a player
group does:

- The run window offers the mode *Tribute run: the guards live* for Dire Maul North only (`DUNGEON_START^md=3`,
  `.ga admin dungeonrun 38 1 <bots> tribute`). It starts only with the materials in the guild storage: 1 Frost Oil and 1
  Thorium Widget for the trap, 4 Bolts of Runecloth, 8 Rugged Leather and 2 Rune Thread for the suit (the owner's choice
  of the default: else it does not start, and what is missing goes on the shopping list when vendors sell it or becomes
  a craft order). The materials go into the leader's bags at the start, and the run's consumables leave the Frost Oil
  alone (the first test run put it on a weapon).
- The bosses of the run are King Gordok alone; the six are never pulled, are no blockers, patrols or packs of the way,
  no rescue goes for them, and no member keeps one as its target (another foe of the fight, else none; pets too).
  One that comes at the group before the throne room is fought after all, and the tribute is smaller by one.
- The steps, each checked against the world first (a door open, a key in the bags, Slip'kik frozen), so a wipe or a
  restart picks up where they are: the Gordok Courtyard Key out of Fengus's Chest while Fengus is 30 yd or more from it
  (waited for from 45 yd, his round passes the chest three times); the courtyard door with it; the Broken Trap repaired
  while Slip'kik is 22 yd or more from it; the Ogre Tannin out of its basket (a Gordok Bushwhacker comes); the suit at
  Knot; then the group waits by Knot for Slip'kik to walk into the trap (at most six minutes); the inner door; the
  leader puts on the suit 70 yd from Kromcrush, walks straight to him while the group stands, and talks to him; King
  Gordok by the boss loop. A guard on his round near the stretch the leader walks next (Fengus, Slip'kik) is waited
  for off his round (three minutes at most), and a leader that has not got on for half a minute out of a fight walks
  the core's path to the step's point itself for 25 s.
- The suit (quest 5518) is given once per character: the leader makes it when it never had the quest, else another bot
  of the group that never had it; that member opens the basket itself (the tannin binds when it is picked up), takes
  the runecloth, leather and thread of the guild storage, hands the quest in at Knot and gives the suit to the leader
  (it binds to nobody, as in a trade). A suit somebody carries from before is used as it is. With nobody left who
  could make one, Kromcrush is fought.
- The inner door (the owner's list): a rogue of the group with Lockpicking 300, else an engineer (Engineering 200) with a
  Large Seaforium Charge of the guild storage, else a blacksmith (Blacksmithing 200) with a Truesilver Skeleton Key of
  it (the charge and the key are used up), else Guard Mol'dar is killed first for the Gordok Inner Door Key.
- A step that cannot be done costs one ogre: it is put into the run's bosses before King Gordok (no trap: Slip'kik; no
  tannin or suit: Kromcrush). The normal run's door rule leaves the two Gordok doors to the tribute run.
- After King Gordok: every member is crowned by Mizzle (once his walk ends and he offers his gossip, at most three
  minutes), the leader asks for the tribute and opens it (the group's loot rolls as for a chest), and every member gets
  the buff of a guard that lives within 60 yd of the throne (two hours). The walks across the halls to Fengus and
  Mol'dar are left out: in the sixth test run both came at the group although every member wore the crown, and two
  members died. Then the run ends.

Tests on `dclear` (the Ef group, level 60; its rogue given Lockpicking 300 for the test, so Mol'dar lives), nine runs
on 2026-11-21. The first eight found what is built above: the Frost Oil used up by the run's own consumables, the
leader 9 yd short of Fengus's Chest for 25 minutes, Fengus and Slip'kik walking into the group on their rounds, the
tannin basket not found after a wipe, Kromcrush pulled by a trash fight next to him and attacking a member that
followed the leader, Knot's quest refused to a leader that had made the suit in an earlier run (the sixth run: 5 of 6
alive, Kromcrush fought), the leader standing 20 minutes with a whole path to the basket, the maker without the quest
getting no tannin, and Fengus and Mol'dar coming at the crowned group on the walk to their buffs. The ninth run (fresh
instance, 21 minutes from the entrance to the tribute, no death): "the inner door by Efrogue's lockpicking", "bot A
makes the Gordok Ogre Suit (it never had Knot's quest)", "opens Fengus's Chest ... it has the key", "repairs the
Broken Trap ... Guard Slip'kik freezes when he walks into it", "bot B has not got on for 30 s ... it walks the core's
path there itself for a while", "bot A opens the Ogre Tannin Basket ... it has the Ogre Tannin", "bot A gets the
Gordok Ogre Suit from Knot Thimblejack", "bot A hands the Gordok Ogre Suit to bot B", "bot B in the Gordok Ogre Suit
tells Captain Kromcrush ... he storms off", "Mizzle the Crafty crowns 5 of bot B's group King of the Gordok ... 6 of 6
named ogres live", "bot B opens the Gordok Tribute ...: 8 items taken by it, the rest goes to the group's rolls". The
server was stopped for a stress test before the run's end (no guard stood within 60 yd of the throne for a buff).

It is built in stages. **Stage A (this section): the choice of the dungeon, the group, the number of runs, the start
with the teleport, the way out and the reset between runs, the stop.** Stage B: the dungeons unlock one after the
other. Stage C: the preparation (talents for the run, consumables out of the guild storage, how the group fights).

**The addon** (the main window's *Dungeons* tab, `UI/Extras.lua`; no modal window, the rest of the UI stays usable).
Four steps on the left, the runs that are going on the right:

1. *Dungeon*: the five-player dungeons, by level, each with its level range and how many of the guild's bots are
   ready for it; a dungeon a run cannot be ordered into yet is grey.
2. *Group*: the guild's bots with class, level, role (their dungeon role, else the role of their talents), their
   readiness for the dungeon and, for a tank or healer, the readiness in its dungeon set. A click puts a bot into
   the group or takes it out (up to the dungeon's size). Bots that are benched, offline, played by the owner or on
   a run already cannot be picked. The line below says who tanks and who heals, and who is not ready.
3. *Preparation* (stage C, below): what each bot goes as, what the group may use out of the guild storage, how it
   fights. Nothing there has to be changed.
4. *Start*: how often (1, 2, 3, 5, 10 runs, or until it is stopped), and *Start*.

The list on the right shows every run of the guild: the dungeon, who leads and how many follow, where the group is
(getting ready; inside with the bosses down and the next one), which run of how many, wipes, minutes; *Last run*
makes the run that is going the order's last, *Stop* ends it at once.

**The server** (`OrderService::StartDungeonGroup`, `StopDungeonRun`, `DisbandDungeonGroup`, `GetDungeonRunStatus`,
all in `OrderDungeons.cpp`; GADV `DUNGEON_START`, `DUNGEON_STOP`, block `DRUNS`, docs/protocol.md section 7.24).

- **The group.** The chosen bots become the squad of one of them for the run: the first tank (dungeon role, else
  talents), else the first bot; that bot gets the order `DUNGEON` with its runs, and everything a dungeon order
  does applies (roles, loot rolls, the readiness rule of 50 %). What they were before is written down
  (`ga_dungeon_group`: the leader's order and zone; `ga_dungeon_group_member`: the squad leader each bot followed,
  also for followers of a chosen bot that stay outside and play their own order meanwhile) and comes back when the
  order is over, also after a restart of the server, and also when the owner gives the leading bot another order.
- **In.** `GuildAdventure.Dungeons.Teleport` (on; it holds for every dungeon order, also `.ga admin order ...
  DUNGEON`): nobody walks to the entrance. The leader waits until every character of the group is alive, out of
  combat, not on a flight and not inside the dungeon any more (six minutes at most, then the start is given up and
  the log says who was not free; a raid does not wait for its last few, "Raid runs"), then come the steps that were at the entrance before (tanks and healers change
  talents and set where they stand, the dungeon is reset when
  somebody is still bound to an old instance, the hourly limit), and everybody is teleported to the dungeon's
  entrance inside.
- **Out.** `GuildAdventure.Dungeons.LingerSeconds` (30) after the last boss the run ends: every character is
  teleported to its hearthstone place (`m_homebind...`), also after a run that failed. With more runs the next one
  starts there: repairs and bag space as before, the reset (nobody is inside any more), the hourly limit, in again.
- **How often.** 1 to `GuildAdventure.Dungeons.MaxRuns`, or until it is stopped (`runs` 0 in the protocol and in
  `.ga admin order <bot> DUNGEON <id> 0`; 255 in `ga_bot_dungeon_runs` and in `BOT^druns`). A run that fails ends
  the order, as before.

```
activity: the guild leader sends a group into Deadmines: <bot> (leads), <bot>, <bot>; run after run until it is stopped
activity: <bot> goes into Deadmines with 3 characters
activity: <bot>'s group is through with Deadmines: it leaves in 30 s
activity: <bot>'s order goes on with another run of Deadmines (1 done; until it is stopped)
activity: the dungeon group of <bot> is over: its bots are what they were before (1 squad link back); <bot> has the order AUTO again
```

Test aids without a client: `.ga admin dungeonrun <dungeon id> <runs> <bot> [<bot> ...]` (the guild leader's own
character may be named among the bots), `.ga admin dungeonstop
<bot that leads> [now]`.

**Stage B: the dungeons in their order**. The order (`OrderService::DungeonOrder`) is the list of the five-player
dungeons of the guild's side that a run can be ordered into, by lowest level, then target level, then id; dungeons
that cannot be run yet (the wings on shared maps) are not in it, so they do not block the ones behind them, and come
into the order where their level puts them once they can be run. The first dungeon is open. A run that brings the end
boss down (the boss the dungeon finder names as the last; where it names none, every boss of the list) counts as
finished for the guild (`ga_guild_dungeon`: runs, first and last time) and opens the next dungeon, for good; a run
that passes the end boss over, or fails, does not. The run window and the Orders sub-tab refuse a dungeon that is not
open yet and name the one to finish first; the test aids of `.ga admin` are not bound. For the Alliance at level cap
60 today: Deadmines, Wailing Caverns, Shadowfang Keep, Blackfathom Deeps, Stormwind Stockade, Razorfen Kraul,
Gnomeregan, Razorfen Downs, Uldaman, Zul'Farrak, Sunken Temple, Scholomance (`.ga admin dungeondone <character>` lists
it for a guild with what is finished and open; with a dungeon and a number it sets what the guild has finished, a test
aid).

```
activity: the guild of <bot> has finished Deadmines for the first time: Wailing Caverns is open now
```

The addon's dungeon list follows the order (`DUNGEON^ord`), shows how often each was finished (`fin`) and what is
locked and why (`lock`, `need`); the server sends the dungeons again when the guild finishes one.

**Stage C: the preparation**. The window's third step has three parts:

- **Talents for the run.** One line per bot of the group with a choice: *As it levels* (no dungeon role: it keeps
  its levelling talents and gear), or *Tank* / *Healer* with one of the role's talent templates, for the roles its
  class can fill. The choice is the bot's dungeon role (`ROLE_SET`, docs/dungeon-roles.md): it is set at once, the
  talents and the dungeon set change at the start of the run and change back after it, and the role stays with the
  bot for later runs (and for what it collects while it levels).
- **From the guild storage.** The kinds of items in the guild storage that a run can use (`DungeonSupplies::List`):
  elixirs and flasks, scrolls that leave a buff of five minutes or more, stones and oils for a weapon (a temporary
  enchantment), scopes. **Every kind is ticked** and the leader takes out what he does not want used. What he took out
  stays out for the next runs of his session. **Once at the start of a run and once after a wipe**, at its first quiet
  moment inside (alive, out of a fight), each character of the group uses **what fits it best** out of the storage
  (`DungeonSupplies::Use` with the character's role; nothing is used again when it runs out during the run, but see
  "Before a hard boss of a raid"): of the
  elixirs one battle and one guardian elixir (a flask is both), of the scrolls one, each rated like gear
  (`BotDriver::BuffScore`: the stats the buff gives, times the stat weights the character's gear is rated with: a
  tank's or a healer's by its dungeon role, a damage dealer's mod-playerbots' weights of its talents); what rates
  nothing for the character, or does nothing for how it fights, is left alone, a kind whose effect it has already is
  not used, and neither is a piece that would not stack with something on the character or with a piece chosen before
  it (the core's spell groups: no scroll of spirit under a priest's Divine Spirit, no scroll of stamina under Power
  Word: Fortitude, and on this core no second scroll at all, group "Scrolls"; the next best piece is taken instead),
  nor a weaker rank of a buff that is on the character (a Scroll of Stamina II would take a Scroll of Stamina III's
  place). (The first build rated buffs with mod-playerbots' item rating; that reads no spell of the potion family, so
  no elixir was ever chosen. A scroll used before the group's priest has cast its buff may be replaced by that buff.)
  Then, the strongest first: a stone on the main or off hand weapon of a melee character, a poison for a rogue, an oil
  for a caster, when the weapon has no temporary enchantment; a scope on a hunter's bow, gun or crossbow that has no
  enchantment (a scope stays on the weapon). A piece that did nothing (a stronger effect was on the bot) goes back
  into the storage and is not tried again for ten minutes. Every piece is a line of the activity log with what is
  left. The choice holds for that order (`ga_dungeon_group_options.items`), through every run of it and through a
  restart.
- **Before a hard boss of a raid** (`RenewRaidElixirs`): an elixir lasts an hour, a clear of the Temple of Ahn'Qiraj about two and
  Naxxramas close to three. Where the raid gathers for the pull, each character whose elixir or flask has **less than 15 minutes** left,
  or who has none, uses the next one that fits it. Hard bosses are all of Blackwing Lair, the Temple of Ahn'Qiraj and Naxxramas,
  and Majordomo Executus, Ragnaros, Onyxia, Hakkar and Ossirian. Scrolls, stones and oils are not renewed. The selection of the
  run window and the reserves of the storage hold here too. Line: `40 of <leader>'s raid renew their elixirs before C'Thun in
  Ahn'Qiraj Temple (less than 15 minutes left)`.
- **How the group fights.** The four rules of "How a dungeon group fights" for this order: how long the others wait
  for the tank (off, 2 to 8 s), below which health the healer heals while they wait (30 to 70 %), careful pulls (off,
  or from 2 to 5 creatures), and whether creatures that run away are focused. Untouched they are the server's
  (`GuildAdventure.Dungeons.TankLeadSeconds / EmergencyHealth / CarefulPulls / CarefulPullPack / FocusFleeing`);
  changed they hold for that order (`ga_dungeon_group_options.fight`, `OrderService::GetFightRules`).

```
activity: the guild leader sends a group into Deadmines: <bot> (leads), <bot>, <bot>; 2 runs; it may use 3 kinds of items of the guild storage; fight rules: wait for the tank 6 s, emergency heals below 50%, careful pulls off, fleeing creatures focused
activity: <bot> used 1 x Coarse Sharpening Stone out of the guild storage for its dungeon run (on its Heavy Mace) (19 left there)
activity: <bot> used 1 x Elixir of Wisdom out of the guild storage for its dungeon run (4 left there)
```

GADV: `GET^what=dungeonprep` (block `DPREP`: the server's fight rules and one `DITEM` per kind), `DUNGEON_START`
with `items` and `tl / em / cp / cpon / ff` (docs/protocol.md section 7.24). Test aid without a client: `.ga admin
dungeonitems <character> [<item> [clear]]` (what the storage holds for a run; with an item the character uses that kind now,
as a run's group does).

Open: a group without a tank or a healer is not refused, dungeons on shared maps (the wings of the Scarlet
Monastery), a vendor trip between runs instead of the repairs on the spot, elite and group quests in the open
world.

### Raid runs

The classic raids are dungeon runs of a bigger group. Everything of a dungeon run holds for them (the run window,
roles and dungeon sets, consumables, the three modes, event stops, wipes, the guild leader as a member); this section
is what is different.

**When it goes in.** A raid of 40 rarely has everybody free at the same moment: one is on a flight across the
continent, one in a fight, one runs back to its corpse. The raid therefore goes in as soon as its leader, **all its tanks
and healers** and `GuildAdventure.Dungeons.RaidStartReady` percent of its members (80, a bot setting of the category
*Dungeon runs*; 100: the raid waits for everybody) are ready: alive, in no fight, on no flight, health and mana up
(`FindRaidLatecomers`, `RaidStart.h`). Who is free eats and drinks while the others come. The guild leader's own character,
played by hand, is always waited for. This needs `Dungeons.Teleport`; a dungeon group waits for everybody.

- **Those that come after it** (`DungeonRun::latecomers`) finish their flight, fight or walk back to their corpse, stay where they
  are, and rest. When they are ready and the raid inside is in no fight, they are repaired and go in the way every member goes
  in (`StepRaidLatecomers`, then `StepDungeonEnter`); inside they change to their dungeon role at the first quiet moment.
  Until then they are no part of the run's group: nobody waits for them, their deaths are none of the raid's.
- **Creatures on the way** are fought without them. **A boss waits** (`DungeonGate`): 15 minutes at most after the raid went in,
  six minutes for one that is dead or in a fight; then the raid goes on, and the member still goes in when it is free.

```
activity: <tank> goes into Molten Core with 37 characters; 3 of 40 come after it: <bot> (on a flight), <bot> (it recovers), <bot> (in a fight)
activity: <bot> follows its raid into Molten Core (154 s after it went in)
activity: <tank>'s raid in Molten Core waits for <bot> at its bosses no longer (on a flight, 900 s after it went in): it goes in when it is free
```

**Which raids.** The readiness list's raids of the level cap 60 (ordered by gear tier): Molten Core (LFG id 48, gear 58),
Onyxia's Lair (46, gear 59 — restored to Classic Level 60 / 40-player via `ClassicOnyxia.h/.cpp` & `ga_classic_onyxia.sql`
when `GuildAdventure.ClassicOnyxia.Enable = 1` and `MaxPlayerLevel <= 60`), Zul'Gurub (42, gear 60), the Ruins of
Ahn'Qiraj (160, gear 60), Blackwing Lair (50, gear 64), the Temple of Ahn'Qiraj (161, gear 68), and Naxxramas (159, gear
72 — restored to Classic Level 60 / 40-player via `ClassicNaxx.h/.cpp` & `ga_classic_naxx40.sql` when
`GuildAdventure.ClassicNaxx40.Enable = 1` and `MaxPlayerLevel <= 60`).
`Dungeons::Load` makes a plan of each (`DungeonPlan::raid`, `size` 20 or 40): its entrance in the open world (Molten
Core's window in Blackrock Mountain, area trigger 3528; Onyxia's Lair in Dustwallow Marsh, trigger 2848; Classic
Naxxramas at the Plaguewood Ziggurat clearing in Eastern Plaguelands, GO `915900`), or, for
Blackwing Lair, whose only trigger lies in Upper Blackrock Spire, that trigger's inside with Upper Blackrock Spire's own
entrance as the place outside (the run takes the raid in by teleport). Its bosses are the spawned encounters, in the
order of the way, like a dungeon's (Blackwing Lair, AQ40, and Naxxramas keep canonical list/wing order).

**Classic Level-60 Onyxia's Lair (`ClassicOnyxia.h/.cpp`, `ga_classic_onyxia.sql`, 2026-12-17).** Active only when
`GuildAdventure.ClassicOnyxia.Enable = 1` and `MaxPlayerLevel <= 60` (so TBC/WotLK servers stay stock Level-80).
Restores the 40-player raid cap and 5-day reset on Map 249 via `sMapDifficultyMap`, allows Level-50+ entry via
`OnPlayerNotAvoidSatisfy`, sets authentic Vanilla Level-60 creature stats (`Onyxia 10184` Lv 63 / 1,099,230 HP,
`Onyxian Warder 12129` Lv 61–62 / 100,608 HP, `Onyxian Whelp 11262` Lv 56–57 / 2,750 HP; removes WotLK
`Onyxian Lair Guard 36561`), scales WotLK-inflated Onyxia/Warder spells down to Vanilla Level-60 damage in
`UnitScript`, and populates Onyxia's corpse in `JustDied` from non-destructive `creature_loot_template` entry `910184`
(2× Tier 2 Helms, 1–2× Classic Epics, `Onyxia Hide Backpack 17966`, 2–4× `Scale of Onyxia 15410` plus bonus 315
skinning, faction-gated Lv-60 `Head of Onyxia 18422/18423`, `Mature Black Dragon Sinew 18705`, `Draconic for Dummies
21108`, 100–150g). Also restores `PrevQuestID` on `7493`/`7497` (*The Journey Has Just Begun*) and teaches spell `19093`
(`Onyxia Scale Cloak`) at Artisan Leatherworking trainers (skill 300) so guilds craft real `Onyxia Scale Cloak (15138)`
for Blackwing Lair instead of relying on stock `mod-playerbots` aura cheats.

**Classic Level-60 Naxxramas (`ClassicNaxx.h/.cpp`, `ga_classic_naxx40.sql`, 2026-12-17).** Active only when
`GuildAdventure.ClassicNaxx40.Enable = 1` and `MaxPlayerLevel <= 60` (so TBC/WotLK servers stay 100% stock Level-80).
Restores the 40-player raid cap and 7-day reset on Map 533 via `sMapDifficultyMap`, allows Level-55+ entry via
`OnPlayerNotAvoidSatisfy`, places a clickable Eastern Plaguelands Plaguewood entrance portal (`GO 915900`, automatically
hidden on `MaxPlayerLevel > 60`), and redirects Naxxramas exit teleports from Northrend Dragonblight (`map 571`) back
to Eastern Plaguelands (`map 0`) via `OnPlayerBeforeTeleport`. Scales all 15 bosses, sub-bosses, summoned adds, and
trash to authentic Vanilla Level-60 40-man stats (`creature_classlevelstats exp=0`) and `Spell.dbc`-verified spell
damage in `UnitScript` while keeping AzerothCore's 15 boss scripts and `mod-playerbots`'s `RaidNaxxStrategy` intact.
Replaces boss, Four Horsemen Chest (`GO 181366`), and trash loot inside `Loot::FillLoot` via
`MiscScript::OnAfterLootTemplateProcess` from non-destructive Entries `915900..916063` (Tier 3 Desecrated tokens,
Wartorn scraps, Frozen Runes, Splinter of Atiesh, Corrupted Ashbringer, Sapphiron shoulder enchants, Phylactery of
Kel'Thuzad, and Classic Naxx40 weapons/armor/trinkets/rings), restores all 72 Light's Hope Chapel Tier 3 exchange
quests (`9034..9118`, gated by `CONDITION_ITEM` on the matching Desecrated token) plus `9120` (*The Fall of Kel'Thuzad*)
on Father Inigo Montoy (`16113`).

**Bosses the instance brings.** `ga_dungeon_event_template` has a place now (`x`, `y`, `z`) and `gossip_steps`:
- a row with no NPC, no object and a place is a boss the raid waits for there (`DungeonBoss::summoned`): Molten Core's
  Majordomo Executus, whom the instance summons when the seven rune bosses are dead. The group walks to his place after
  the bosses he comes before and waits up to the row's timeout (180 s) for him; when he does not come (he fell this week,
  or a rune boss lives) it goes on. After his defeat he is the raid's friend and the run leaves him;
- a talk NPC without a spawn takes the row's place: Majordomo in the lair of Ragnaros, where the leader picks option 0
  three times (menus 4093, 4109, 4108) and Majordomo summons Ragnaros, who emerges after the intro (the row's timeout 420 s).
  An event stop whose boss is the raid's end encounter (`instance_encounters.lastEncounterDungeon`) is `last`: its kill
  finishes the raid (a dungeon's event bosses do not, DE2).

**The raid group.** A squad holds five and a party five; the core lets nobody onto a raid map who is not in a raid group
(`MapMgr::PlayerCannotEnter`). So:
- the dungeon group of a raid run is one squad of up to 40 (the squads' size rule does not hold while the run window forms
  a dungeon group, `SquadService::AllowAnyLevel`);
- the leader's party becomes a raid group as soon as it is full (`KeepSquadGroup`) and at every step of the run
  (`OrderService::KeepRaidGroup`): the first tank by its dungeon role (the leader when it tanks) carries the main tank
  flag, the other tanks the assistant flag, which is what mod-playerbots' main and assist tanks are made of
  (`PlayerbotAI::GetMainTankGuid`, `IsAssistTank`);
- before the leader goes in, the raid group forms: the leader waits until it leads a raid group and the whole group is
  in it (two minutes at most for those still on their way into it; a raid group that does not form in three minutes ends
  the run).

**Raid rules in the run.** No reset at the entrance: a raid's lockout holds for the week, the raid goes into its saved
instance, and what fell there stays dead and is counted when the raid comes to its place. Five wipes end a raid run
(two a dungeon run), and a raid run may take five hours. One run per order (`ga_bot_dungeon_runs` gets 1 whatever the
window asked for). The formation has rows: five places a row, each next row 2.5 yd farther back; the spread halt waits
for members 25 yd away (15 in a dungeon).

**Boss mechanics.** mod-playerbots has boss strategies for Molten Core, Blackwing Lair, Zul'Gurub, Onyxia, and the Ruins,
and puts them on by itself on the raid's map (`PlayerbotAI::ApplyInstanceStrategies`, also after every strategy reset of
the module, `Playerbots.ApplyInstanceStrategies = 1`). `GuildDungeonCombatMultiplier` blocks stock `mod-playerbots` BWL
shortcuts (`bwl turn off suppression device` and `bwl check onyxia scale cloak`) as well as Onyxia's tank-spinning
`ony move to side`/`ony avoid eggs move` actions so all mechanics are played legitimately by the module:
- *Classic Raid Mechanics Package (2026-12-17, `StepRaidMechanics`, `StepRaidSuppression`, `StepRaidBuru`, `StepRaidOnyxia`, `StepDungeonSkull`, `StepRaidTankSwap`, `StepRaidBursts`)*:
  - **Cross-raid:** Level-60 Hunters automatically learn `Tranquilizing Shot (19801)` from `Tome of Tranquilizing Shot (16665)` and dispel Frenzy on Magmadar (`19451`), Flamegor (`23342`), Chromaggus (`23128`), and Princess Huhuran (`26051`); critical interrupts (`Kick`/`Pummel`/`Shield Bash`/`Wind Shear`/`Counterspell`/`Mind Freeze`) on Jeklik (`23954`), Lor'Khan (`24208`), Flamewaker Priests (`19775`), Skeram (`26192`), and Yauj (`25807`); simultaneous-kill HP-balanced skull rotation (`>= 8%` spread) on MC `Core Hounds (11671)` and ZG `Thekal`/`Lor'Khan`/`Zath` Phase 1; `KilledFirst` + proactive totem skull scanning for `Brain Wash Totem`, `Powerful Healing Ward`, `Spawn of Mar'li`, `Hive'Zara Larva`, `Mana Fiend`, `Flamewaker Priest`, `Son of Flame`, `Corrupted Shaman Totems`, `Bone Construct`, `Princess Yauj`, and `Onyxian Whelp`.
  - **Onyxia's Lair (Classic 60):** Approach spot at cavern west floor `(-66, -215, -84.2)`; Phase 1/3 flank discipline avoiding Flame Breath, Tail Sweep, and both north/south Whelp Egg alcoves (`y > -186` / `y < -244`); Phase-2 deterministic Deep Breath corridor dodge (all 8 directions, overriding healer emergency) + Fireball splash spread; Phase-3 anti-fear (Tremor Totem & Fear Ward on main tank).
  - **Zul'Gurub & AQ20:** Mandokir `Threatening Gaze (24314)` total zero-threat freeze (`StepRaidMechanics` + `GuildDungeonCombatMultiplier` full veto); Buru the Gorger Phase-1 (`Thorns 25640`) fixate-kite over nearest `Buru Egg (15514)` + ranged hold/pop within `9 yd`.
  - **Molten Core:** Magmadar `Lava Bomb (GO 177704)` trap dodge; Baron Geddon `Living Bomb (20475)` in `Sicknesses[]` and `Inferno (19695)` in `Whirls[]` (overriding healer `ACTION_EMERGENCY`); Majordomo `Magic Reflection (20619)` / `Damage Shield (21075)` spell/melee veto & target swap; Ragnaros melee-range tank guard when emerged.
  - **Blackwing Lair:** Authentic Rogue `Disarm Trap (1842)` on active `Suppression Devices (GO 179784)` (`StepRaidSuppression`; without a Rogue the raid fights through the slow legitimately); Vaelastrasz `Burning Adrenaline (18173)` non-MT run-out in `Sicknesses[]`; Ebonroc `Shadow of Ebonroc (23340)` 1-stack taunt swap + BWL drake `Wing Buffet (23339)` assist-tank taunt soak; Firemaw `Flame Buffet (23341)` LoS stack-reset; Chromaggus all 5 Breaths (`23308/23310/23313/23315/23187`) in `CastLosBursts[]` + `Hourglass Sand (19183)` bag protection & cleanse on `23170`; authentic `Onyxia Scale Cloak (15138)` equip from bags/guild storage before Shadow Flame dragons and swap-back on `EndDungeonRun`.
  - **Naxxramas (Classic 60, `StepRaidNaxx`, `StepNaxxTravel`):** the wings in the order Arachnid, Plague, Military, Construct,
    Frostwyrm Lair; the portals at the wings' ends (`181575`-`181578`) and the one to the lair (area trigger 4156); the 21.5 s
    until Sapphiron is there. Tremor totems, Fear Ward, Tranquilizing Shot on Gluth and the interrupts for Kel'Thuzad's
    Frostbolt (28478) come from the general lists. The fights: [Naxxramas](#naxxramas).
- *creatures that burst at their death* (`OrderService::StepRaidBursts`, a hand list): while one is below its health line,
  every member but its own tank steps out of its reach for 1.5 s (Garr's Firesworn: Eruption at their death, 15 yd, below
  30 %; the first Molten Core raid lost 30 characters in four seconds to eight of them);
- *creatures whose fire pulses round them all through a fight* (`OrderService::StepDungeonPulsers`, a hand list in
  `PulserOf`; Molten Core's Flame Imps: Fire Nova, 10 yd, every 4 to 7 s, about 500 a nova): only a tank stands among
  them. A melee damage dealer with nothing on it holds back while they fight (its attack on one stops, its walk into
  their reach stops at the edge), who stands in a pulse without one of them on it steps to the nearest place out of
  the reach of all of them, nobody runs "to the tank" while the tank stands among them, and a melee member does not
  turn to one that is on the healer. Garr's Firesworn are on the list too (Eruption at their death, 15 yd, about 2000
  fire): with the raid among them at its tank, its area spells took several from above 30 % to dead at once and 19
  died in one second, where the burst rule below steps out only from one below 30 %. The line: `the group in Molten
  Core keeps out of the reach of Firesworn (only its tanks stand among them; melee damage dealers hold back while they
  fight)`;
- *the adds of a boss over the raid's tanks* (`OrderService::StepRaidAddTanks`): in a boss fight an add on a member
  who is not a tank, the first add on the boss's tank or the third on another tank is taunted off by the tank (dungeon
  role) with the fewest adds that does not hold the boss, every 2 s per tank, within 30 yd (Garr's eight Firesworn
  killed a healer in three seconds, and on the second pull all eight stood on the main tank, which died in five). The
  line: `the raid in Molten Core spreads the adds of Garr over its tanks: <bot> taunts Firesworn (level 60) off
  <bot>`;
- *a boss that wiped the raid twice is left for that run* and the raid goes on to the next (`DungeonRun::bossWipes`), as a
  guild raid does with a boss beyond it: the five wipes are for the whole raid, not five tries at its first wall;
- *repairs* at the start of a raid run and after each wipe, where the raid stands (the dungeon run's field repair);
- *Hakkar's Blood Siphon* (`OrderService::StepRaidHakkar`): every 90 s from 90 s into the fight it heals Hakkar from each
  character in 100 yd that has no Poisonous Blood and hurts him from each that has it. The poison (90 s) comes from the
  cloud a Son of Hakkar leaves where it dies (8 yd, 10 s); the core casts the cloud's spell (24320) but does not apply its
  effect, so the module's spell script `spell_ga_poisonous_blood` gives the poison (a `spell_script_names` row in
  `ga_dungeon_events.sql`). In the 60 s before a siphon the raid's assist tanks and ranged kill a Son within 60 yd of
  Hakkar and everybody without the poison but Hakkar's own tank steps into its cloud (one line per siphon each);
- *in a raid the ranged open on a room creature* the group walks into (`rangedOpen`): where no way on foot leads to it
  (Hakkar's platform) it comes to them;
- *a boss an object brings* (Arlokk: the Gong of Bethekk, a `ga_dungeon_event_template` row before Hakkar): a group
  that gets no 3 yd nearer to the object in a minute is put beside it, but only where the navmesh has no way on foot
  there (since 2026-11-27: the owner's raid walked on to the gong and was put beside it 31 yd short of it, the minute having
  run from where it first came within 30 yd; the navmesh has a flat walk of 80 yd from the east), and a boss that was
  seen and is not found alive any more counts as done only with its corpse there (Arlokk vanishes in her fight);
- *out of a trap* (`StepRaidBursts`' trap list: Kurinnaxx's Sand Trap, 9 yd): everybody steps to 13 yd from it;
- *a tank swap by debuff stacks* (`OrderService::StepRaidTankSwap`, a hand list: Kurinnaxx's Mortal Wound at 5 stacks):
  an assist tank of the raid (its assistant flag) with at most one stack within 25 yd taunts the boss, and the raid's
  main tank flag goes to it;
- *Ossirian's crystals* (`OrderService::StepRaidOssirian`): while his Strength is on or his weakness ends within 10 s his
  tank walks him to the crystal nearest to where its raid stands, and a member uses a crystal within 28 yd of him
  (`GameObjectAI::GossipHello(player, true)`: the crystal's trigger casts a weakness within 30 yd); while his Strength
  is on and no crystal is near him the raid holds where it stands and nobody goes to help. His first crystal stands
  126 yd from his terrace: the raid waits there (*a boss pulled to a place*, a hand list in `PullPlaceOf`, also the
  place a group with no way on foot is put at), its tank walks up alone on foot, taunts him from 29 yd (Shield Wall or
  the like with it) and runs back. What stands within 70 yd of that place is fought first, and a pull that meets a fight
  on its way stops and is made again from the place (an Anubisath Guardian 57 yd from the crystal). Healers heal through
  the hold. Eight tries failed (2026-11-22: his Strength killed the tank on those 100 yd, his War Stomp at 30 s twelve
  of the raid, the healers' threat on a tank that deals no damage on the way back took him off it); the ninth killed him
  2 min after the pull with 31 deaths: a threat list written once a second showed his victim going from the tank to a
  hunter's pet, rogues, the second tank, warlocks and priests, a member's crystal use 15 s in that took his Strength
  off, and the raid's damage on him from then on;
- *Razorgore's eggs* (`OrderService::StepRaidRazorgore`): while eggs are left (the instance's egg event) the run does not
  pull him (damage that kills him in that phase kills the raid); Grethok and his guards at the Orb of Domination are
  fought first, then a mage, rogue, warrior or priest without a dungeon role uses the orb (`GameObject::Use`: he is
  possessed for 90 s, Mind Exhaustion 60 s after, the next member takes over) and the module walks him from egg to egg
  and casts Destroy Egg (a bot has no client to steer him); with the 30th egg his second phase begins and the run
  fights him as any boss;
- *a boss that is its own NPC* (Vaelastrasz the Corrupt: a `ga_dungeon_event_template` row with two gossip menus, 21333
  and 21334): it is not taken for there already while it is friendly; after the talk he turns hostile;
- *the list's order* for Blackwing Lair and the Temple of Ahn'Qiraj (`BossOrder`): their levels lie over each other, and
  the way's order sent the raid to Firemaw first, through the suppression room before Broodlord Lashlayer;
- *the way players come to a boss* (`ApproachPlaceOf`, a hand list): a group with no way on foot to Broodlord Lashlayer
  is put in the suppression room 45 yd west of him on his floor, and his room is fought from there. The hop round him
  from Vaelastrasz's room (the side the group came from) had put the raid of 40 behind his portcullis beside Firemaw,
  who came with his room and wiped it;
- *a formation that comes whole*: the pack the tank walks into or pulls counts every member of the blocker's formation
  whose members assist each other (`creature_formations` with an assist flag), however far apart they stand; Blackwing
  Lair's formations of 14 (a Death Talon Overseer with technicians, warlocks and spellbinders) were "an Overseer with 2
  creatures" before and wiped the raid; counted whole they are big pulls to the camp;
- *Chromaggus's lever* (a `ga_dungeon_event_template` row with the lever 179148 as the object to use): he is immune to
  everything behind his door until it is used; the object is used as a client uses it, `GameObject::Use` and then the
  report of the use (`GameObjectAI::GossipHello(player, true)`, on which the lever alone acts), and a group that gets no
  nearer to an object on another floor in a minute is put beside it;
- *Nefarian's talk* (a row: Lord Victor Nefarius, three menus 21330, 21331, 21332, option 0 each): 42 drakonids from the
  two spawners, then Nefarian flies in and lands at the end of his path; Victor Nefarius dies with him, so a body of the
  event's boss after the talk counts as its kill.
- *Viscidus's globs*: shattered, he comes back with 5 % of his health for each glob that reaches him, so the globs get
  the skull first, the one nearest to him (they attack nobody and were no creatures of the fight);
- *spreading out* (`StepRaidBursts`, a hand list: Princess Huhuran): her Noxious Poison lands on a random member and
  hits everybody within 15 yd of it (750 nature damage every 2 s and a silence), her Poison Bolt the 15 nearest; a
  healer and who fights from afar keep 23 to 34 yd from her and 10 yd from each other while she lives (the nearest
  such place in her sight, on her floor, with a path), so a poison hits few of them, the healers are not silenced
  together, and the bolts fall on the melee. The raid of 40 that stood within 20 yd of her was wiped out 80 s after
  the pull; spread out, she fell 72 s after it with 18 deaths, nearly all melee in her berserk below 30 %; High Priest
  Venoxis (Zul'Gurub) in his troll form casts Holy Wrath at the one he hits, and it jumps to the nearest other within
  10 yd and both their sizes, up to 50 times, half as much again at each jump: the owner's raid of 20 stood together
  at its tank and lost seven at once to the sixth to thirteenth jump (3085 to 55304 damage, 2026-11-26). While he is
  above 50 % (his snake form casts it no more) everybody but the one he hits keeps 22 to 34 yd from him and 16 yd from
  the others, the melee too: their AI is held out there and they do not attack (one that something else attacks fights
  it); below 50 % they come in;
- *Gurubashi Bat Riders* (Zul'Gurub, the trash round Jeklik): below 30 % one casts Unstable Concoction (3 s, 4375 fire
  within 10 yd); a row of the burst list with the spell: from 38 % down to 30 % everybody but its tank keeps 13 yd
  from it, while it casts its tank too, and below 30 % without the cast it has cast it. The owner's raid of 20 fought
  ten creatures (two bat patrols, a witch doctor, the riders) at its tank and lost 15 members in one second. Each
  member looks at every rider in its reach, the one that casts first, its AI is held a second longer than the next
  look (a melee member whose AI woke in between ran back into the fire), and a spell it casts or channels is broken
  off first (the core lets no point movement go while a cast runs: a warlock channelling Rain of Fire 8 yd from a
  rider stayed and died). A melee member farther off whose target is a rider in that window does not go to it (a fury
  warrior 31 yd from a rider at 26 % came to it with Intercept and died);
- *High Priestess Jeklik* (Zul'Gurub) is pulled down, not walked up to: the navmesh has no way onto her platform (a
  part of 53 polygons 12 yd above the floor round it, no chain of steps under 9 yd; `tools/navpath` ISLAND), and
  players do not climb it either: pulled, she flies her intro path (`boss_jeklik`, PATH_JEKLIK_INTRO) to (-12274,
  -1408) on the floor and fights there. She is a row of the pull place list with a place to pull from: the raid walks
  to her landing (the boss walk, its clock and the hop ask the way to the place, not to her), clears what stands
  within 70 yd of it that it can walk to (not the bats on her platform), and her tank walks to a point under her
  flight 26 yd from her and taunts her. The owner's raid was put up to her by a teleport, "a way players swim or
  jump". Until 2026-12-06 only the clock, the hop and the travel task's spot asked for the place; the walk itself
  still went to her spawn on the platform, so a raid farther than 150 yd from her place never came to the pull (a
  player's report);
- *Bloodlord Mandokir* (Zul'Gurub): the Vilebranch Speaker's death starts him (he rides down 6 s later and puts the
  whole instance in his fight), so the speaker is a hand-listed boss before him (`ga_dungeon_wing_template`) and the
  raid gathers and gets ready before it; a member he watches with Threatening Gaze stops attacking and casting until
  the gaze is gone (`OrderService::StepFast`: any threat on him meanwhile ends in his charge and Guillotine, and every
  kill raises his Level Up); his Whirlwind is a row of the whirl list (everybody within 12 yd steps out). The owner's
  raid of 20 killed the speaker as a creature on its way, scattered and low on mana, lost three members to Guillotine
  and four to the Whirlwind, and was wiped;
- *the Twin Emperors' marks* (`StepDungeonSkull`): Vek'nilash takes no magic damage, Vek'lor no physical damage, and
  what one takes the other takes too (Twin Empathy, by the share of its health); the skull marks Vek'nilash, the cross
  Vek'lor, and each member's own "rti" value of mod-playerbots (`BotDriver::SetRti`) is the cross when it deals magic
  damage (a mage, warlock or priest, a druid or shaman that fights from afar), else the skull; back to the skull after
  the fight. Everybody keeps out of Vek'lor's Arcane Burst (10 yd, a whirlwind row with aura 0: always while he
  fights). The bugs of their room (Qiraji Scarabs and Scorpions, neutral until Vek'lor makes one explode, 2813 fire
  damage within 15 yd, or Vek'nilash mutates one) belong to his room within 100 yd (`BossScriptJoiners`), and the room
  is cleared from the floor between the thrones (`ApproachPlaceOf`). **Not enough to kill them:** in four tries the
  raid of 40 was wiped out with the twins at 82 to 100 %: they fight within 60 yd of each other, so each heals the
  other 30000 every 3.6 s, and after every swap (30 to 40 s) each attacks the member nearest to where it appears. What
  they want is a fight on two sides (see the open list below);
- *an Anubisath Defender's Plague and Explode* (`StepRaidBursts`): a member that carries the Plague (1008 nature
  damage every 3 s to all within 5 yd of it) goes where nobody stands within 8 yd of it, and everybody but its tank
  keeps 20 yd from a Defender below 11 % (it explodes for 4688 fire damage within 20 yd); one Defender with the Plague
  killed 27 of the raid on the way from Huhuran to the twins. While it explodes all stand in a ring of 21 to 25 yd around
  it (`BotDriver::ExplodeYards`, `ShadowStormFrom`): its Shadow Storm goes on and hits who is 25 yd off or more, up to 3100
  each. The melee go there together, to where the ranged stand: it still throws its Meteor at a tank meanwhile, and one
  that had run off alone took the whole of it (8635). Who stands on its wrong side with rock behind goes past it as long
  as the way there and out again fits into the time it has left (`BotDriver::ExplodeRunYards`). A place that is clear is kept until
  it has exploded, and directions are tried every nine degrees;
  a place the way to which is refused is replaced by the next one at once. The Meteor (11000 to
  15000 fire damage, shared by all within 8 yd of whom it hits) finds the raid in one bunch, the tanks that hold nothing
  among them;
- *the Vekniss Hive Crawlers* (`FightEscape::StepPull`): from the seventh second on each throws a Poison Bolt (up to 3750) at
  anybody it has threat for. The raid therefore goes in when the tank has them within thirty yards of the camp: dragged all the way back
  they knew only the tank and the first healers, and both bolts met one of them in the same second;
- *Hand of Sacrifice* (`StepRaidNurse`): who has it on takes it off when its paladin is below 45 %, else the paladin dies for the
  other. None is cast at Patchwerk;
- *Healthstones* (`StepRaidStones`, `OrderStrays.cpp`): between the fights the warlocks make one for every member without
  one, a soul shard each (five are kept), and hand it over within the reach of a trade. A fight uses it before a potion;
- *a heal for who is left with a wound* (`StepRaidNurse`, `OrderStrays.cpp`): a member that goes on losing health to a
  hostile effect (75 % and less) or has 40 % and less, and whom nobody's heal is on its way to, gets the nearest free
  healer, which comes into reach first. A tank with the Plague ran 38 yd off from the others, as it should, the fight
  ended, the healers sat down to drink, and it died of the Plague 22 s later. Not in the fights with positions of
  their own.

**Raid buffs.** mod-playerbots casts a raid-wide buff only with its reagent in the caster's bags, else the single buff on
each of the 40 characters (its priests went to 0 % mana buffing during the first raid's rests). `KeepRaidGroup` takes the
reagents out of the guild storage, up to 20 for a caster that carries fewer than 5: Sacred or Holy Candles (Prayer of
Fortitude and Spirit), Wild Thornroot or Wild Berries (Gift of the Wild), Arcane Powder (Arcane Brilliance), Symbols of
Kings (the greater blessings); a line per take. A guild that raids keeps them on its shopping list. The long buffs are given
again on the way while a quarter of their time is left, by whoever gave them (`RenewLongBuffs`): mod-playerbots gives a buff only once it
is gone, and in a fight hardly at all, so they ran out in the middle of a boss.

**Drink in a raid.** Each rest of a dungeon or raid holds the whole group, so a kind out of the guild storage at least 20
levels better than what a bot carries comes first there (`StorageSupply::TakeOne`): raid healers of level 60 drank level-1
water for minutes before.

| Raid | Group | Result | What stopped it |
|---|---|---|---|
| Molten Core | 40 | 10 of 10 in 53 min, 0 wipes (rooms; the instance had Gehennas and Garr dead from a bosses-mode try); then **a fresh instance (the 40 unbound): 10 of 10 in 140 min, 0 wipes**, 115 deaths all brought back, 7 of 10 bosses pulled with the whole raid ready, Ragnaros 4 min after the talk | — |
| Zul'Gurub | 20 | 6 of 7 in 122 min, 2 wipes; on 2026-11-22 with the Hakkar rules, four more tries at Hakkar in rare gear (14 to 45 %), then **Hakkar down in epic gear** (3.5 min, 1 death) | Arlokk's gong is struck, but her arena below the gong's pyramid has no way on foot from it and she is never fought |
| Ruins of Ahn'Qiraj | 20 | rare gear: 3 of 6 (Rajaxx, Buru, Moam) in 71 min, 5 wipes; on 2026-11-22 in epic gear (`.ga admin boost <bot> 60 epic`) with the trap and swap rules: Kurinnaxx with 0 deaths, then Rajaxx, Buru, Ayamiss, Moam, and in the evening **Ossirian** (the ninth try: the pull from his crystal, a weakness 15 s in, he fell 2 min after the pull with 31 deaths and no wipe): **6 of 6** in one saved instance | Ossirian costs the raid most of its members: his victim changes between tanks, warlocks and priests by threat (the healers' threat on a tank that deals no damage on the way back), and his Strength is on until the first crystal is used; at rare gear Kurinnaxx wiped the raid in his Sand Traps |
| Blackwing Lair | 20, then 40 | **all 8 encounters** in one saved instance over the day (epic gear): Razorgore (30 eggs under the orb in 3.5 min, 0 wipes) and Vaelastrasz (by his talk) with 20; with 40 and the approach place the suppression room in 3 min without a death and Firemaw (6 deaths, no wipe); Broodlord in a try before (put beside Firemaw); Flamegor and Ebonroc (1 death) after the formations were counted whole; Chromaggus by his lever (3 deaths); Nefarian after Victor Nefarius's talk and the drakonids (17 deaths, no wipe; the instance's encounters all done) | the formations of 14 on the way to Ebonroc wiped the raid twice before they were counted whole; the run counted Nefarian as an event given up (fixed after it: his body counts) |
| Temple of Ahn'Qiraj | 20, then 40 | 2026-11-21, 20 in rare gear: in, 0 bosses (the Obsidian Eradicators at the entrance killed 13 of 20); 2026-11-22, **40 in epic gear: the Eradicators in 10-13 s each without a death, The Prophet Skeram down without a wipe** (12 deaths, all brought back); 2026-11-22/23 in one saved instance: the Bug Trio, **Sartura** (3 deaths, with the whirlwind rules), **Fankriss** (0 deaths, the tank swap), **Huhuran** (18 deaths, spread out; the raid was wiped out at the first try); the Twin Emperors four times, wiped with them at 82-100 %; 2026-11-23/24, each from a fresh instance with `.ga admin dungeonskip`: **Ouro down** (3.5 min after he came, 12 deaths), the Twin Emperors on two sides 16 tries (the last with every member at its place and a clean pull: both to 57 %, wiped after 2 min), Viscidus 3 tries (frozen once after 53 s, wiped at 87-92 %), C'Thun 1 try (the Eye's phase, wiped after 3 min); 2026-11-24/25: C'Thun's Eye phase passed, his body at best to 14 %; **the Twin Emperors down** (Vek'lor's five Defender guards first, then the floor's bugs; 18 min); 2026-12-28, 40 in epic gear: **cleared completely three times, all nine bosses with the trash, without a death** (about two hours each) | most tries still end with a death somewhere on the way: Skeram, the Bug Trio, Huhuran, the Twins and the packs of an Anubisath Warder forgive the least |

### The Temple of Ahn'Qiraj

What the raid does there beyond the general rules above. Every step needs the whole raid played by the AI or the owner on
one of its characters; a value in yards or seconds is the one in the code.

**The Prophet Skeram** (`OrderSkeram.cpp`, `StepRaidSkeram`). He blinks to one of three places and forgets all threat, and at
75, 50 and 25 % of his health he makes two images; each of the three then stands at a place of its own and shocks whom it is
on for some 2000 every 1.2 s until it stands in melee. So

- a tank waits at each place and taunts what comes out there, a fourth waits in the middle for one whose mind is taken. A
  tank keeps the one it has and does not change to another tank's. It stands right at him, nearer than anybody else: it is the
  second nearest player whose mind he takes;
- the two side places lie 7 yd above the middle, and nobody there sees the tank on them. So two healers, a paladin and another
  one, stand up at each, in sight of the whole place, and heal its tank first;
- the others hit the weakest one that a tank has had for 1.2 s, and only while their threat with one more blow stays below
  what turns him (110 % of the tank's in melee, 130 % from afar); else they wait;
- a member whose mind he has taken (True Fulfillment, 20 s, three times its damage) is held at once and until it is free: Hammer of
  Justice, Polymorph, Fear, Repentance, Blind or Scatter Shot, first a kind that has not worn off on it yet (each lasts half as long the
  second time), and one that has to be cast is begun so that it lands as the last one ends; nobody dispels that;
- nobody uses area damage in this fight (Immolation Aura, Blade Flurry, the Felguard's Cleave, ...): it would hit those members;
- when no taunt takes hold (one in six misses, and he blinks with bolts in the air), whom he is on gets out of his sight: Ice Block,
  Divine Shield, Deterrence, Fade, or a paladin's Hand of Protection;
- a priest shields whom a Skeram is on until a tank has it back. That member strikes him when it stands within his reach, so
  that he throws no Earth Shock;
- an image that no tank is coming for, or that has less than 40000 health left, is brought down by everybody at once.

**A foe with thorns** (`OrderStrays.cpp`, `StepRaidThorns`). An Anubisath Sentinel's Thorns cost 500 for every blow. A damage dealer in
melee stops at 60 % of its health, strikes another foe of the fight within 14 yd that has none, and goes on at 90 %. Nobody uses Killing Spree or
Blade Flurry within 14 yd of such a foe: they strike it too.

**Four Anubisath Sentinels** (`SentinelFocus`). Each has a power of its own, seen on it as an aura, and a dying one leaves its power to
all that still stand. The raid kills them in the order of what their power does to it, the worst last, so that it is there only once:
Knock Away, Thorns, Mortal Strike, Thunderclap, Shadow Storm, the two reflects, and Mana Burn at the end (it strikes everybody with mana
within 40 yd for up to 1000, and three of them together kill a mage).

**A foe that breaks a totem or a pet** counts as loose in a raid like one on a member: it has left its tank, and what it goes for next is
whoever healed or burnt it most. A free tank takes it back. And a tank does not taunt what another tank of the raid holds, unless its boss
step says so: with three tanks on one Sentinel the three others were free.

**Who fights out of every healer's reach** (`OrderStrays.cpp`, `StepRaidStrays`). A raid's member with a creature on it, thrown or gone
more than 45 yd from the nearest healer for 3 s, takes the creature along to that healer and fights on 25 yd from it. Boss fights that
give everybody a place see to it themselves.

**Who stands on a ledge high above the raid** (`StepRaidLedges`; a Vekniss Guardian's Impale throws a character 50 yd up, onto
the top of a wall). A member more than 12 yd above the group's leader with no way to it on the navmesh looks for a jump
down: the shallowest of sixteen directions whose landing has a way to the leader (`FindJumpDown` follows a player's
jump, 7 yd/s ahead). It jumps when the fall leaves it 5 % of its health, 30 % while the raid fights (10 % when a foe is up
there with it or no healer reaches it), and takes the fall's damage like anybody (core patch CP-20); until then it waits
for its health.

**Who is about to walk, or stands, a floor too low** (`StartsOnFloorBelow` in `GroundGuard.cpp`, `StepRaidFloors`). At the edge of a
floor the path finder may take the polygon right below a character for the one it stands on, so a "normal" path to a place 24 yd
away begins 11 yd lower and runs 380 yd round. The ground guard refuses such a path inside an instance (`it stands at the edge of
its floor, and the way begins on the floor below`), and the member steps a yard back onto its own floor's mesh first (`steps back
from the edge of its floor`). One that stands 8 yd or more below its tank outside a fight takes the dungeon's way round (`stands on
the floor below its raid`), and the full rest before a boss counts height too: it waits for such a member.

**A member whose mind is taken** (`StepRaidCharmed`) is an enemy, and every area spell strikes it. While one is, nobody within 50 yd of it
casts any, and who channels one stops at once. The member's own AI pauses and the core plays it, as it does with a player who has lost
control; it does not use Every Man for Himself against its raid's holds either. A warrior loses its stance to the charm, so a tank takes Defensive Stance again the moment it is free: without it no taunt works.

**The Bug Trio** (`OrderTrio.cpp`, `StepRaidTrio`). The two packs of Guardians and Brainwashers that stand in their room are drawn
out to the raid before it goes in (`StepQirajiPatrols`), wherever Vem is on his round. 
Vem charges somebody out of his reach every 15 to 27 s for 2000 to 3400,
twice that once he is the last one. Yauj makes everybody within 45 yd run in fear every 20 s and heals the others. Kri's
Cleave hits two more in front of him. Whoever is left eats the one that dies, is at full health again and forgets all threat. So

- each of the three has a tank of its own. Vem is held some 20 yd from the two others, and healers and casters stand within
  his reach: he charges only who is not, which leaves the melee fighters, who live through it;
- the melee fighters stand behind Kri. Whom fear drove before him leaves sideways, not through him, and a priest shields it. He dies first, then Yauj, beside the cloud he leaves, then Vem;
- while Kri's tank flees or brings him back to his place, the melee fighters stay 13 yd off him: he turns right about when his tank
  passes him;
- nobody but its tank hits one of them until that tank has stood at it for 2.5 s, since each forgets its threat when it
  has eaten. That goes for the pets too, which are called back; the healers go on healing meanwhile. A tank that leads its bug
  to its place strikes it on the way, or it goes back when the taunt ends. Whom one strikes while no tank can take it shields
  itself, or a paladin does;
- Yauj gets her last blows only when nine in ten of the healers and casters stand with Vem and her next fear is at least
  5 s off (for at most 25 s): from her death on Vem's charge kills whoever is not at him;
- her brood, ten at once in one heap, has threat for nobody and runs to the first who hits or heals: a tank calls them all with
  Challenging Shout as soon as they are in its reach and keeps them. Until then only tanks and healers do anything, and whoever has three
  or more of them on it shields itself, or a paladin does;
- Tremor Totem frees only the party of its shaman, so priests and paladins are put into the shamans' parties when the fight
  begins. Whoever of them is free takes the fear off the others, first off those who can do the same, then off the weakest.
  A fear lasts some 2 s that way instead of 8;
- healers on the way to their places heal the three tanks from where they are; the tanks do not wait for them;
- a priest shields who is out of Vem's reach with little health, for example while running in fear; nobody backs away from him
  to cast, and only this fight's own step keeps them out of Kri's cloud;
- the whole raid walks up to the three together; none of them is pulled away to a camp on its own;
- Kri's volleys leave a poison that grows with each one: paladins and druids take it off those first who have the most of it;
- who has Kri's cloud between itself and its target goes round it;
- when Vem is the last one, the whole raid stands within his reach. As soon as he knocks his tank away, the next tank takes
  him, and he stays where he is.

**Vekniss Warriors** burst when they die into 13 to 19 Borers, which go for whoever is near. The raid holds its line against
them like against Vekniss Guardians: the melee fighters stay out while a Warrior lives, healers and casters stand 18 yd behind,
a tank with several loose Borers around it uses Challenging Shout, and the other tanks taunt what is left.
One Warrior dies at a time: below 35 % of its health the others are spared, and the next one too while eight Borers live.

**Patrols between the Twin Emperors and Ouro, and the packs in the halls** (`StepQirajiPatrols`, `StepQirajiDraw`,
`HoldQirajiLine`). Packs of a Qiraji Champion with four Slayers or Mindslayers walk rounds that overlap; they see a
player at 40 yd and run twice as fast as one. So the raid stops at the last place that no round can see, rests, and one tank
walks to one pack while the others are far off, taunts it and brings it back. The raid stands behind a line: tanks at
its front in the healers' sight, melee behind the tanks' targets, healers and casters 21 yd and more behind them. While a Slayer or a Champion lives, the melee stay 15 yd behind the line. They strike
the small bugs there, but none that a tank holds and none whose way leads past the pack or the line. From the first moment of the line nobody
follows the leader any more, and who finds its place out of reach gets another one at once. In a narrow
tunnel the places behind the line lie along the way the leader came, its loops left out (`DungeonRun::wayIn`). The tank
turns back when a second pack comes near before the pull. When something else comes to it on its way, the pull is over as soon
as the tank is back at the raid, which fights what it brought. The same is done with

- the packs of a **Vekniss Stinger** with its Wasps and Lashers behind Viscidus, whose rounds cross at the tunnel's
  mouth. A Stinger charges somebody within 20 yd every six seconds, for four times the damage at whom the Vekniss
  Catalyst is on. The Catalyst (the poison a Wasp's itch turns into) comes off before every other poison, and the melee stay
  away from the Stinger. A tank with a Lasher on it
  stands still in its Whirlwind: stepping out of it only leads it into the raid. The rounds of these packs lead through Princess
  Huhuran's room and see the whole tunnel before it: where no place on the way back is out of their sight, the raid takes them where it
  stands, and it does not pull her before the last of the six packs is dead;
- packs of **Vekniss Guardians** with others within the reach of their Impale: it throws a tank up to 50 yd, so they are
  fought far away from the others. The melee pets stay with their masters while a Guardian lives: they fly up to 120 yd.
  The melee fighters stay out of its reach while two Guardians live, and to the last one as
  long as bosses wait near: whom it throws lands among them;
- the standing packs of an **Anubisath Warder** and two Obsidian Nullifiers before C'Thun.

**Anubisath Warder** (`AssignWarderKeeper`, `KeepWarder`, `HealWarderKeeper`). Its fear, roots, silence and Fire Nova reach
45 yd. One tank waits 50 yd ahead of the camp, takes the Warder as it comes and holds it there; two healers stand up to 36
yd behind that tank and heal only it. A paladin and a priest wait out of its reach in sight of those two, take the silence and the
fear off them and heal in their stead; the healers' place is chosen so that there is one for this second pair. The healers of the
raid do the same from where they stand. Where no such place exists from the camp, the raid moves its line up to 18 yd back on the
way it came, to one from which it does. The raid kills the Nullifiers at its line, then the Warder from outside its reach: where
it is held, or at the raid's line where there are no places for that; the hall may fall 24 yd on the way to them. On its way to
the line its healers go with the tank until it stands there. The
tank gets Fear Ward and uses its Berserker Rage when a fear is due. Melee whom nobody attacks stand outside the front half of
a Nullifier and of its like: they cleave. Pets are called back before the fight. A Nullifier's
Nullify at full mana leaves everybody with one point of health, so mana is drained and it is killed first.

**Battleguard Sartura** (`OrderSartura.cpp`). She and her three Royal Guards whirl for 15 and 8 s, hit everybody within
10 yd once a second and run after a random member. Healers and casters stand apart on a ring round the tanks' place. A
whirlwind that runs to a member who is no tank is taunted back at once and its victim gets a shield; the lane it runs
along counts as its reach. The stuns are kept for the moments a whirlwind is due, one after the other. The guards'
Knockback throws the tanks up the ramp: a tank that still stands in the middle takes the foe, and a thrown one walks back
over the dungeon's way.

**Fankriss the Unyielding** (`OrderFankriss.cpp`). Every 25 to 55 s twelve Vekniss Hatchlings come out of three webs and run to
whom they hate most, which is a healer; all twelve on one bring it down in two seconds. As soon as they are there, a tank that
holds neither him nor a Spawn runs to where most healers stand, a second one to the member most of them run to. They shout one
after the other, clap and taunt. Whom two or more have gets a Power Word: Shield or a Hand of Protection and goes to the tank when
it is near; a mage that has them on itself freezes them to the ground. The Vekniss Drones of the room come back every 25 s and are
no reason to hold the area spells while he fights.
Each Spawn of Fankriss, up to three every 22 to 70 s, gets a tank of its own the moment it leaves its web. That tank keeps its taunt for
it, meets it and holds it; until it has done so for a second and a half nobody else strikes the Spawn, whose blow kills cloth. Whom it
has all the same gets a paladin's hand or a priest's shield. In this fight no tank taunts anything else.
Half a minute after it came a Spawn goes berserk and strikes for six times as much. So a damage dealer in reach strikes a Spawn that a
tank has before Fankriss, all of them the weakest one, and after 15 s before the hatchlings too. 28.5 s after it came its tank uses Shield Wall, else Last
Stand and Shield Block, and gets Hand of Sacrifice, Pain Suppression or a shield.

**Viscidus** (`StepRaidViscidus`). 200 frost hits freeze him, 150 physical hits shatter him; shattered at 5 % of his health
or less he dies. Mages hit him with Blizzard and the first rank
of Frostbolt, death knights with Icy Touch, shamans with Frost Shock while the raid is healthy; frozen, everybody but the healers hits
him in melee. His volley's poison comes off at once: druids, paladins and shamans do only that until nobody in reach has it
left, each on another member, while the priests cast Prayer of Healing, each on another raid group. Who heals or fights from
afar has a place out of every Toxic Slime and keeps it; who stands in one leaves it for any place outside, close to others if need
be, and so does a melee fighter after three seconds. Between 14 and 7 % of his health the raid holds its frost, so
that the next freeze kills him. Everybody drinks a nature protection potion who has one.

**Princess Huhuran** (`StepRaidHuhuran`). Healers and casters stand 23 to 34 yd from her and 10 yd from each other (Noxious
Poison). Hunters take her frenzy off. Below 30 % a Poison Bolt hits the fifteen nearest every two seconds: the priests
cast Prayer of Healing on the raid groups. She cannot be taunted, so nobody strikes her before a tank has 1500 threat, and
everybody stays that much below it. A raid of 20 or more puts its melee into the same groups, the last ones: spread over
all groups there were never three hurt members in one. Her Wyvern Sting costs whom it is taken off 3000 nature damage: it comes off
only above 40 % of her health and from a member that survives it, otherwise the member sleeps its twelve seconds.

**Princess Huhuran's bolts** (`StepHuhuranBolts`, `OrderHuhuran.cpp`, four times a second below 35 %). When a Noxious Poison lands among the
melee just before the bolts, both together take up to 2750 in two seconds. So four warlocks or mages in good health step up to 8.5 yd
from her: more than fifteen stand beside her then. Whoever would not live through the next bolt takes its Healthstone or its potion at once
(`BotRuntime::drinkBelow`, an amount of health instead of the usual share). A damage dealer who has none left steps back to 18 yd, as long as
fifteen others stay nearer, and comes in again when it can take two bolts.

**The Twin Emperors** (`StepTwinGuards`, `StepTwinsPull`, `StepRaidTwins`). The five Anubisath Defenders of the hall walk in
Vek'lor's formation and come with him, so they are killed first, one at a time, each when no other is within 45 yd. A
Defender explodes at its death: below 11 % only its tank stays near. Then the bugs of the room, as far as they do not stand
at a throne. Then the raid splits: a warrior tank, melee and hunters at Vek'nilash, a warlock with Searing Pain and the
casters at Vek'lor, healers in both halves, the halves so far apart that the twins do not heal each other. Vek'lor's first
victim is his brother's tank, so all casters of his half open on him until one of them has him: with the warlock's spell
alone a single miss let him run across the hall to his brother. After each swap
every half fights the twin that has come to it: the next warrior stands near enough to Vek'lor to be the nearest when
his brother appears, the melee step back shortly before the swap. The twin that appears takes the nearest one, totems
included, and cannot be taunted, so the shamans take in their totems near the twins before every swap. Summoned
guardians (a mage's elemental, a shaman's wolves) are called off both twins from shortly before a swap until three seconds after it: a
bolt that lands after the swap is the first threat on the new twin. When Vek'lor has come to his brother's side all the same, whoever
tanks him walks back to its own place and he follows: within 60 yd the brothers heal each other.
Mutated bugs are killed
first; whoever stands near a bug that is about to explode steps away. Everybody but the two receivers waits 20 yd and more
from the place of the swap, as the core's search for the nearest player can prefer one within 6 yd behind the nearest. A
warlock that tanks leaves a Blizzard only to a place its healers reach, and who finds no clean way out of the ground effects
takes the way that hurts least.

**Ouro** (`OrderOuro.cpp`; needs core patch CP-19). The raid gathers out of his sight, rests, and the tanks wake him. One tank
holds him on the front side; the others stand at his flanks, so a Sand Blast takes the threat of one of them only, and
the one he turns to next goes to the front. Healers and casters stand beyond his Sweep and out of the front, the melee
behind him, and only while a tank holds him. From the Dirt Mounds everybody runs, first of all whom one of them follows; the way is chosen by where
all the mounds that follow the same member will be three seconds later, and a healer with nobody to heal goes to a hurt
runner that no other healer reaches. Before he comes out a tank stays near each of four mounds; all others stay out of his reach until a tank has him.
He strikes in the moment he appears, before any taunt. So whoever will be within his 22 yd then and is no tank is shielded in the last
seconds: mages by Ice Block, hunters by Deterrence, paladins by Divine Shield, the others by a paladin's Hand of Protection; each
paladin goes with one of them until then. Rogues vanish, also a few seconds earlier when a mound follows them: it turns to somebody
else then. His rupture ends the vanish in the moment he strikes, so they use Evasion with it, and a paladin's hand that nobody else
needs goes to a rogue. The priests put a Power Word: Shield on everybody else in the last eight seconds, who is nearest to a mound first. A tank a mound follows then uses Shield Wall. While the mounds run the hunters give everybody Aspect of the Pack, and who has nothing of its own against his first blow
keeps within reach of one of the paladins from the dive on. Late in the dive it also keeps 35 yd from every mound instead of 27: a
mound turns in a moment when the one it followed becomes immune. In the last three seconds a place is judged only by where he may
come out: each mound on its way to the one it follows now, and, as it turns every five to ten seconds, with the odds of that also on its
way to anybody else. The best place is often behind a mound that runs past.
His Sweep throws the tanks up, and there are rocks over the floor of his cave: once a second the raid looks who stands on one, with
the floor below and no way to him, and that one jumps down at once. Nobody is sent anywhere while it flies.

**C'Thun** (`StepCthunPull`, `StepRaidCthun`, `StepRaidCthunFast`).
- *The pull.* The Eye takes whoever comes within 90 yd in its sight and beams that one 3, 6 and 9 s into the fight, somebody
  else for the first time after 17 s. The raid waits on the terrace before the door in the order of its ways; a tank goes in
  alone behind its Shield Wall, and until the fourth beam the raid walks to its places with Aspect of the Pack.
- *The Eye's phase.* The beam jumps to whoever stands within 13 yd of its last victim, half as much again at each jump: 40
  places on three rings at 17, 31 and 44.5 yd, no two nearer than 13.5 yd. A Claw Tentacle throws somebody among its
  neighbours now and then: in the 2 s of a beam's cast its target and whoever stands or will land too near to it step
  apart and stay there until the beam is through; a target that stands alone does not set off for anything meanwhile. When
  somebody comes down between the target and others, those others step away from where it lands. The Dark Glare hits a band of 16.5 yd on both
  sides of the line the Eye looks along, turned by half a circle in 35 s. Who stands in it at the start steps out on
  the nearer side; then the whole raid turns with it.
- *The body.* A tank holds each Giant Claw Tentacle, nobody else stands in a claw's reach. The beam of a Giant Eye Tentacle
  takes 2 s: one member interrupts it, else the victim gets a shield. Eye Tentacles die by marks that share the raid out, and
  whoever has an interrupt free breaks off their Mind Flay.
  Whoever is swallowed kills the flesh tentacles from its place in the stomach and leaves it with too much acid on it; while
  C'Thun is weakened everybody attacks him.

**Where a step out of a ground effect leads** (`BotDriver::StepOutOfGroundEffect`): never to within reach of a foe that
strikes everybody round it (a Qiraji Slayer), and a caster's splash spell is not cast where it would put a foe outside the
fight into it.

**The run window** lists the raids after the dungeons (no unlock order: a raid is open; `IsDungeonUnlocked` is true for a
plan outside the order); the group step takes up to the raid's size, names the tanks and healers by their number, and asks
for several tanks and a healer for every four or five others.

### Naxxramas

The level-60 version (`ClassicNaxx.cpp`) runs the instance's ten-man scripts with 40 players and numbers of its own. Each fight
below has a step in a file of its own, called four times a second. While such a step gives everybody a place
(`DungeonCombatHold::givenPlace`), the general rules stay out: no step out of ground effects, no "avoid aoe", no rescue run, no
adds dealt to the tanks, no following of the leader.

**Before every fight** the raid rests at a place out of the boss's sight until everybody has 90 % of health and mana (`AskFullRest`),
at most two and a half minutes.

**A hole in the navmesh** (`BridgeDungeonGap`, `ga_path_bridge`). In the entrance hall the navmesh is torn although the floor is whole.
A member whose leader is on the other side walks to the near end of the bridge row and straight over the floor to the far end. The path
finder is asked whether there is a hole, not the dungeon's navmesh, which snaps across it.

**Slime** (`StepRaidSlime`; the channels between the halls: 500 damage every 2 s and a tenth of all attributes left). Nobody rests
or waits in it; the raid rests on this side of a crossing and crosses together. Nor does it rest where
Patchwerk turns round. Nobody follows a foe into it either
(`OrderSlimeFight.cpp`): the tank stands beside the channel and calls the foe out of it, the melee waits next to the tank.

**Maexxna** (`StepRaidWebs`). Who hangs in a web on the wall is freed by the three nearest from afar and healed until then. The
throw to the wall and the web's damage are scaled like her other spells.

**Heigan the Unclean** (`OrderHeigan.cpp`). The raid gathers inside the room, where the first section is spared. While he fights, his
tank leads him from section to section, with those who fight in melee; healers and casters stand on his platform, which no
eruption reaches, just beyond the 30 yd of his aura. For the dance everybody goes to the places where the sections meet: from one to
the next it is nine yards, and all are out of his cloud.

**Loatheb** (`OrderLoatheb.cpp`). His Necrotic Aura leaves three seconds in twenty for healing. Each healer has its great heal under way
when the aura ends, then a quick one and one without a cast time, all on different members. A priest shields those whom the next
Inevitable Doom could kill.
Whoever stands within ten yards of a dying spore, five at most, has Fungal Creep for 90 seconds: more critical hits and no threat.
So the five nearest damage dealers without it go to meet each spore, and two of them kill it when all five are beside it and no tank
is. Damage dealers without Fungal Creep hold back when they come near the threat of his tank.

**Grand Widow Faerlina** (`WantsWidowsEmbrace`). Each Worshipper that dies within 15 yd of her keeps her from Poison Bolt Volley and
Frenzy for 30 s. The first dies at once, the next when what is left of the embrace is as long as
killing it takes (2 s and 1 s per 10000 health). Until then no damage dealer strikes one, not even with Rend, and its tank stops at half of its
health. Whoever holds one stays beside her with it for the whole fight, and one that is more than 12 yd from her is left alone: there are
four of them, and a death out of reach is one embrace too few. While one stands nobody casts area spells.

**Instructor Razuvious** (`OrderRazuvious.cpp`). The raid rests on the landing above his room, out of his sight. When his round
brings him to that side one tank goes down the ramp and calls him (`StepRazuviousPull`), and two damage dealers, mages if there are
any, run to the two Obedience Crystals and lead a Death Knight Understudy each for the whole fight. The two take turns: Bone Barrier,
then Taunt, whenever the barrier of the other one runs out. A crystal holds an Understudy for 90 seconds; the one that was just
relieved is taken anew when its time would end during its next turn, so the two never go free together. The damage dealers strike when
an Understudy has him for the first time, four to five seconds after the pull, and the healers do nothing in the first two unless
somebody is hurt.

**Gothik the Harvester** (`OrderGothik.cpp`). No walk leads up to his balcony and none is needed: the raid rests before it, a tank
challenges him from below, and the recruits come to where the raid stands. The whole raid stands on the living side, so two minutes
after the pull the gate opens and every dead recruit behind it, some ten by then, runs to whoever stands nearest to him. Eight of them
strike everybody within 20 yd at once, 4000 every 2.5 s. From 12 s before that a tank stands right below him, takes them all with
Challenging Shout, and nobody else goes within 30 yd of it until fewer than three of those eight live; the casters bring them down from
afar (`StepGothikGate`). When he comes down he goes for whoever healed the most, and
every 20 s he changes to the other half of the room and forgets all threat. So two tanks keep their taunt for him from 12 s before his
descent (`DungeonCombatHold::keepTaunt`), one waits where he arrives, and whenever he goes for a member who is no tank the nearest
tank takes him back at once.
Afterwards the raid rests until nobody carries his Harvest Soul any more (a tenth of all attributes per stack, for a minute).

**The Four Horsemen** (`OrderHorsemen.cpp`). One tank waits at Thane Korth'azz's corner, one at Baron Rivendare's, a caster each where
Lady Blaumeux and Sir Zeliek come by: with nobody within 45 yd those two strike the whole raid. The raid kills them in this
order. Nobody takes a fourth mark of the same horseman when it can be helped: tanks, healers and the two casters take turns, and
the one that is relieved goes only when the other is there, 44.5 yd from the horseman or nearer. The raised round in the middle of the room is out of reach of all marks;
the healers of the two casters stand on it, for from its foot they do not see them.
Who has three marks of the Lady goes on to the Sir, but not before two of the three healers that go along stand there.
Only four in melee stand beside Sir Zeliek, his Holy Wrath leaps from one to the next and hits harder each time; the others that
fight hand to hand wait 76 yd away while the casters kill him. It begins with whoever is nearest to him, so the four go first and alone;
casters and healers follow when one of them stands at him.
A tank whose taunt missed takes its horseman again itself: a Mocking Blow holds him for six seconds only. Below 35 % of a horseman's
health everybody stays for a fourth mark, so that he dies before the next change.
The Thane's Meteor is shared by everybody within eight yards of his tank, so his tank never stands alone: before the pull a third tank waits at
his corner and taunts when the first two miss, the four sturdiest of the melee stay for his fourth mark, and his healers stand with
the tank while the others are away.

**The Embalming Slimes** (`OrderEmbalming.cpp`). Sixteen in one pack, each strikes everything within 8 yd every two seconds, and they
creep. Nobody goes to them: casters and hunters shoot them as they come, everybody walks back before the nearest one. When all that are left
have stood still for five seconds, casters and hunters go within 31 yd of them and shoot. The raid does not go on past Patchwerk when it does not
get to him in time: it tries once more, for the way to the other bosses of his wing is his corridor.

**Patchwerk** (`OrderPatchwerk.cpp`). His pull calls every living creature of his wing, so the raid clears the whole wing first
(`PatchwerkSweepTarget`), a Bile Retcher that stands beside a pack before the pack. When he comes back to this end of his round, everybody there makes room for him on the side where the raid is,
in a fight too, and the tanks take their foes along (`StepPatchwerkRound`). The raid goes into his corridor when he has just left this end of it and stands ready when he comes
back; healers and casters wait 25 yd behind the tank and stay there until he is on it: nobody is waited for or called up to the tank in his
corridor (`StepDungeonSpread`), for a healer beside the tank gets the second strike. The tanks he does not look at stay at his feet and at the top of his threat, so his Hateful Strikes go round among them; each has
healers of its own. A strike comes every 1.2 s, so each of these healers always has a great heal under way for its tank and breaks it
off in its last moment when nobody needs it: only a tank that is as good as full needs none (`HealPatchwerkTanks`). Damage dealers in melee stay below the last of these tanks. The strikes go to the healthiest of three, so two tanks take nearly all in turn: healers whose own tank is
full and has not been struck for seven seconds heal those. Healers and casters keep 17 yd from him and more: whoever stands in his reach with more threat than the last
tank takes that one's place among the three. The tanks drink Greater Stoneshield Potions before he
comes and when that wears off, and keep their one potion of the fight for that. They keep Shield Wall for his frenzy at 5 % (`DungeonCombatHold::keepShieldWall`) and use Last Stand
after it, a second before the wall falls; from 8 % on the damage dealers use every cooldown they have.

**The slime channels.** Naxxramas' slime takes nearly three thousand health a step. Nobody waits in it or within three yards of it while the
tank brings a pack to the raid, nor at a place the straight way to which leads through it (`StepDungeonConductor`); then it waits behind
the camp. No step out of a cloud, a trap or a foe's reach leads into it either (`IsSlimeSpot` in `BotDriver.cpp`), and who stands in
it leaves it, swords and tanks too, unless their foe stands in it itself (`StepRaidSlime`, `StepRaidSlimeFight`). A tank does not run from
the cloud its own foe carries, nor do the swords from a Sludge Belcher's: the foe would only bring it along.

**Bile Retchers** (`Escape::StepPull`). Their vomit hits all in front of them within 20 yd, and goes on for fifteen seconds. The tank that brings one
plants it 27 yd before the raid's place, so that only it stands in front.

**What a raid leaves behind, and who runs ahead.** A shaman takes its totems back when nobody fights beside the one that shoots and it is left
more than 25 yd behind, or something in no fight is within 45 yd of it (`TakeTotemsBack` in `OrderStrays.cpp`). To a foe more than 25 yd away a
member that fights hand to hand runs in legs of 15 yd, each to where the foe is now (`GuildReachMeleeAction::ChaseLeg`). The Four Horsemen are put
off while something else attacks a member (`OrderHorsemen.cpp`).

**The Living Poisons** (`OrderPoisonLanes.cpp`). Behind Patchwerk three rows of slimes walk across the corridor; one that is touched kills
everybody within five yards. Each member runs alone when the slimes leave a gap for its whole way, or to the floor between two rows.

**Pets at bosses** (`StepPetThreat` in `PetController.cpp`). In a raid a hunter's or warlock's pet is called back from a boss when it has
85 % of the threat of whom the boss strikes, and sent again below 70 %.

**Grobbulus** (`OrderGrobbulus.cpp`). The Stitched Giants that would join him die first; one that cannot be fought while his round
passes near it is taken when he has moved on, and he waits until all are dead. That holds from the entrance of his hall on, also while he is on
the upper half of his round and far by the way: nobody goes after him there. Then his tank leads him along the walls of the
hall, one step on with every cloud; healers and casters stand together on the inner side of his way, out of the clouds and never before him:
the clouds he leaves along the walls never close the middle. With clouds on both sides of his new place they take a spot with less room
rather than stay where his tank is out of their reach. The injected go 25 yd away from everybody, behind him or to the other wall, not
where he or the raid comes to while the cloud lasts (`InTheWay`); the other tanks take the slimes. Every way over the hall goes round the clouds (a grid of five yards), and
nobody stands inside him, where his spray hits as well. His clouds outlive him by a minute and a quarter: until the last one is gone the
raid stands together on free ground and heals. When the next open place of the round is far, the tank stays where it is or takes a shorter
step to one with less room. Who is closed in by clouds goes at once through the thinnest of them while that costs no more than half of its
health (`Clouds::Through`), else it waits on the clear place nearest to its goal and heals and casts from there. Nobody injected goes to a
place it cannot reach round the clouds in its ten seconds, nor beside the way the raid is about to take, and the raid does not go where
somebody is about to burst. A cure sets the burst off, so it is given only to an injected member with nobody within 22 yd and the health for the burst (3400); Abolish Disease,
which goes on curing, is cancelled as soon as it has worked.
His Slime Spray hits all before him within 45 yd and leaves a slime for each, so he takes no step that he would spray on; on his way the swords
run at his side towards the middle of the hall. Three and more slimes are dragged 21 yd away from everybody. When something other than a tank has
him, every tank whose taunt is ready takes him back; but nobody takes him off a tank in the four seconds before his spray, as he would turn to the raid; and no pet touches a boss in a raid before its tank has 2500 threat (`StepPetThreat`).

**The way to Gluth** (`StepGluthPipe`, `StepRaidPipe`). His room's door opens when he is dead, so the raid takes the pipe behind Grobbulus'
balcony: through four clouds of gas, a short halt in the ten yards before the fifth to heal, then down into his room, the tank first. Nobody heals from the leap on until his tank has him: everybody loses a little health by the fall, and the healing of that drew
him to a healer before the tank had struck him twice. (mod-playerbots ends every pause of an AI when a fight begins, so `StepRaidPipe` renews
it four times a second for whoever is in the air.)

**Gluth** (`StepRaidGluth`). Two tanks hold him in the north-east corner and take turns at four Mortal Wounds. The other two keep the
Zombie Chows in the opposite corner, 55 yd from him, for he eats whoever of them comes within 6.5 yd and heals a twentieth with
each. Healers and casters stand between, so that after a Decimate everybody but his tanks can kill the chows on their slow way to him.
Nobody but his tanks strikes him before they have held him in that corner for three seconds, and then only below their threat; nobody
heals at the foot of the pipe before his tank has his attention, unless somebody is below a third of its health. The
step alone says whom everybody fights (`DungeonCombatHold::givenTarget`). No paladin casts Hand of Sacrifice there
(`DungeonCombatHold::noSacrifice`): a Decimate leaves everybody a twentieth of its health, and the tank's share would come on top.

**Thaddius** (`OrderThaddius.cpp`). The raid goes up to Stalagg and Feugen in two halves of the same composition, begins on both at
once, when all but two are up, and holds back where one falls too fast: they must fall within five seconds. While the two throw
their tanks across, nobody taunts, and each tank keeps its twin within nine yards of its coil. The raid leaps down from the platforms' edges and
stands on either side of Thaddius by its charge, the tank too.

**Anub'Rekhan's Locust Swarm** (`OrderAnubrekhan.cpp`). From its cast on, whoever he is after leads him out of the
middle of the room, away from the others, and then round it (44 yd from the middle), 28 to 32 yd ahead of him: he is slower than a
running player in the swarm, and it reaches 25 yd. He cuts the round short, though, so the hunters turn on their Aspect of the Pack for
that time. It goes round the room to the side that leads away from him. All others go to the nearest place that is out of its reach, off that way and not past him, a healer rather to one from which
it reaches the tank, and change it only when he comes near.

**Sapphiron** (`OrderSapphiron.cpp`). On the ground (`StepSapphironGround`): his aura takes 300 health from everybody in his room
every two seconds, so nobody may be out of the healers' reach. He can be struck from 23 yd off his middle. One tank stands 17 yd before
him and stays there; everybody else has a place on his two flanks, melee and healers 15 to 21 yd from his middle and the others 18 to
27 yd, clear of his cleave and his tail, with as many healers on the one as on the other. The places are taken while he rises, before
he can be fought, and go with him when he stands somewhere else after a flight. Ice is each blizzard and each patch it leaves on the
ground (ten seconds, 5 yd round it). Only those the ice reaches go to another place, 2.5 yd clear of all of it; his tank goes round
him no farther than it must. The other tanks taunt only when he strikes somebody who is no tank, one at a time.

The blizzards are the step's alone: the general rule against walking into a ground effect
(`CollectCombatHazards`) leaves his out, or it holds whoever is on the way out of one.

In his flight: while he walks to the middle to lift off, the raid spreads out over 40 places, eleven yards
from one to the next, the healers in the middle and the casters outside, so that an Icebolt (10 yd round whom it is for) hits one.
The block hides the frozen one from every heal, and his aura goes on hurting it for twelve seconds: while the bolt is still cast
(two seconds, whom it is for is known) each healer in reach gives that one a shield, a heal over time or a shock. During the cast of
the second bolt whoever is not near its target sets out behind the first block; when it stands the rest goes behind the nearer one,
round the blizzards on the way, a healer when it is time to, and until then it heals with its cheap spells. Somebody the bolt kills
leaves a block as well. Behind the block nobody moves or fights until the breath is over, but the healers go on healing there; the
rule that walks a fighter without a blow for five seconds to its enemy (`TrackFight`) leaves out whoever a boss's step holds in place. A
paladin whose aura the raid does not need turns to the Frost Resistance Aura. From his second flight on everybody but the healers drinks a potion against Frost, if the guild has any.

A healer that walks to the place a boss's step gave it is not stopped for a heal (`StepRaidNurse`): it casts what goes without
standing still.

**Everybody hurt at once** (`StepRaidHots` in `OrderStrays.cpp`). When five or more members of a raid are below 88 %, a druid that
heals and has nothing else to do puts a Rejuvenation on one after the other, each to the most hurt one without it. Its rotation
looks at the single most hurt member only and waits when that one has a Rejuvenation. Not at Loatheb, who lets heals through only in
his windows. The same step has a hunter whose kind of ammunition ran out in the fight take the next kind it carries, and says so in
the activity log when there is none: Auto Shot is a third of its damage, and the other shots go on without a word.

**Kel'Thuzad** (`OrderKelthuzad.cpp`). In the first part the raid stands in the middle: three casters take each Soldier of the Frozen
Wastes while it still walks, the tanks take the Abominations and the melee kills them one by one; nobody goes to the corners, where
more servants wait. Six casters stay on the nearest Soul Weaver from the moment it is in reach, for its wail throws half the raid
into those corners. The wail comes with the Weaver's own stroke, and it is slower than anybody walks: the one it hunts keeps sixteen yards
from it, and no tank taunts it. When Kel'Thuzad comes himself, healers and casters stay in the middle until the last Soldiers and Weavers are
dead, 22 seconds at most, for his first Shadow Fissure comes after 25. Everybody leaves his last one too, which bursts after his
death. In the second part he stands in the middle, his tank and the melee around him in five places and the others in two rings,
each place twelve yards or more from the next, for his Frost Blast jumps ten. When a Shadow Fissure under his tank has drawn him more than
four yards off the middle, the tank leads him back, or the melee's places come too near to the healers'. The ice takes about a quarter of a
raider's health every second for four or five seconds: healers are dealt out to the frozen by what each will lack, and heal nobody else;
everybody leaves a Shadow Fissure. Detonate Mana (27819) bursts after five seconds for all the mana of the raider it marks and strikes
everybody within ten yards but the marked one: that one and those around it make thirteen yards of room, and nobody goes back to a place
beside one that is about to burst.

**Numbers changed for level 60** (`ClassicNaxx.cpp`): the Plague Fissures' Eruption (29371), Hateful Strike's choice of its target and its
pace (41926), Loatheb's Deathbloom (29865, 55594) and a spore every 12 s, Heigan's Decrepit Fever (29998, 500 per tick), Feugen's Static
Field (28135, 250 every 3 s), Sapphiron's Frost Aura (28531, 300 every 2 s, as the raid wears no resistance gear). What a boss
makes a raider do to the raid is scaled like the boss's own spells: Web Wrap (28622), Mutagen Explosion (28206), Thaddius' charges
(28062, 28085).

### Gear made for the guild, readiness

Gear out of the guild storage is the behaviour work's `StorageSupply`: an AI-played character takes the weapon or
armour piece mod-playerbots rates best for it per place on the body (docs/storage.md §9). Package K5 adds what puts
such gear there on purpose, and a number that says how far a character is.

**Gear made for the guild** (`Professions::CraftGearFor`, `OrderService::CraftGearForGuild`, bot setting
`Professions.CraftGear`, **off by default**: the guild leader switches it on for the guild or for single crafters).
What it draws: the reagents of the one recipe it casts, from the crafter's bags first and then from the guild
storage (as every recipe does, core patch CP-7), for one piece per look; nothing else leaves the storage. In the
three minutes after a hand-in at a hub, when nothing gives skill, and in the
profession mode, a bot looks through the recipes of its planned professions that make a weapon or a piece of armour
and that it can make now: the materials in its bags and the guild storage, the anvil or forge where it stands. The
piece with the highest item level that one of the guild's AI-played characters in the world would put on, by
mod-playerbots' rating, is made once; the crafter itself comes first, and a piece that binds when it is made is only
made for the crafter. Not while such a piece already lies in the storage or in the wearer's bags. One look every
five minutes per crafter. When the cast is done the crafter puts the piece on, or puts it into the guild storage,
where its wearer takes it at its next look (within a minute):

```
activity: <bot> crafts gear for the guild: Gray Woolen Robe (item level 21) for <bot>
activity: <bot> made Gray Woolen Robe for <bot>: it lies in the guild storage for it
activity: <bot> took from the guild storage: 12 Melon Juice, Gray Woolen Robe
```

The storage handed a piece to whoever looked first and rated it an upgrade, which need not have been the character it
was made for. Since the pieces are made by who gains most ("Gear by stats and by plan" below) that character has ten
minutes for it.

**Second version.** The option was on for his guild and made 25 pieces in 14 hours, item level 10 to 35, for
characters that wear 28 to 37 on average. What is built for it:

- **Whose piece.** Of all the pieces the crafter can get to (below), the one whose wearer gains most: the item
  levels above what that character has in the piece's place (a bare place: all of them). At the same gain a piece
  that can be made now comes first, then the higher item level. The log line names the gain. (Since then by stats and by
  gear plan: "Gear by stats and by plan" below.)
- **What a piece lacks comes first**, as far as the crafter can get it by itself (`WayToCast` in Professions.cpp,
  two steps deep): a material it has a recipe for is made out of the storage (`makes a material first for gear for
  the guild: .. crafts 6 x Bronze Bar`: bars out of ore, bolts out of cloth, cured hides, a jeweller's wire and
  settings; any profession it has, a smith smelts with its Mining); a material a vendor sells is bought at a vendor
  within 300 yd of the hub, from the guild's budget like the materials of crafting for skill (`buys 4 x Fine Thread
  from .. for gear for the guild`); a piece or material made at an anvil or forge takes the bot to one within 200 yd
  of the hub (`walks to Anvil for gear for the guild`). A material nobody sells and the crafter cannot make, or a
  tool it does not carry, takes the piece out of the choice. The steps follow one another a few seconds apart, six
  per hand-in at most (three purchases, two walks); the piece itself still once in five minutes per crafter.
- **A cast that fails** (nothing more of the piece afterwards than before) is noted; the second time the piece is
  not chosen again until the server restarts.
- **Before what only gives skill.** The look for gear comes first now, at a hub and in the profession mode (still one
  piece in five minutes per crafter). It used to come after every recipe that gives skill, and something always
  gives skill.
- **The anvil or forge next to a hub, also for skill.** Crafting for skill at a hub walks to one within 200 yd as
  well, twice per hand-in at most, and the hub's three minutes begin anew when the bot stands at it.

What this does not change: a crafter makes what its skill allows. With skills around 100 at level 35 to 47 most
crafters cannot make an upgrade; their skill rises with crafting for skill at the hubs (now also the smiths') and
in the profession mode.

**Dungeon sets count too**. When nobody would level in anything the crafter can make, the piece with the highest item
level that improves the dungeon set of a tank or healer among those characters is made (`RoleService::IsRoleUpgrade`:
rated for the role, against what the set has for that place; docs/dungeon-roles.md). Levelling pieces come first, as
everywhere with the roles. A piece for the crafter's own set goes from its bags into its role store at its next look;
a piece for another character goes into the guild storage, and that character's supply step takes it into its role
store (`RoleService::TakeFromStorage`, within a minute; a character that would level in it takes it first).

```
activity: <bot> crafts gear for the guild: Silvered Bronze Breastplate (item level 26) for <bot>: for its dungeon set as tank
activity: <bot> used 10 x Bronze Bar from the guild storage as a reagent for Silvered Bronze Breastplate (spell 2673)
activity: <bot> made Silvered Bronze Breastplate for <bot>'s dungeon set: it lies in the guild storage for it
activity: <bot> took from the guild storage: for its dungeon set (into its role store): Silvered Bronze Breastplate
```

**Gear by stats and by plan.** The stat weights said whether a piece was an upgrade, but of all upgrades the one with the
most item levels above the worn piece was made: a Felcloth Robe (61, +32 % for a warlock) before a Dreamweave Vest (45,
+56 %). A gear plan had no say in what was made. `Professions::RankGear` puts the pieces in this order
(`GearRanking.h`, tested by `tests/test_gear_ranking.cpp`):

1. what a **fixed slot** of the wearer's gear plan still waits for (`GearPlan::PinsMissing`), whatever its stats: a plan is
   how the leader says that a proc or a set is worth more than the weights know. Both plans count, so a piece of the
   dungeon plan is made while its wearer levels. Flexible set goals do not count here;
2. the pieces somebody would level in, by **how much better** the piece is than what the wearer has in that place, by the
   score its gear is chosen with (`BotDriver::PieceScores`; weapon damage is part of that score). It is a share of the worn
   piece's score: by the plain difference a weapon would always come first. Of two fingers, trinkets or weapon hands the
   weaker one is compared, a two-hand weapon with both hands. A bare place gains most;
3. the pieces for a dungeon set, by the same share of the role's score against what the set has there
   (`RoleService::IsRoleUpgrade`).

The better score, then the higher item level settle a draw. The first piece the crafter can get to is made. When a material
cannot be bought here, every piece whose next step is to buy it is passed over for that look, not only the one. The log
line gives the reason: `crafts gear for the guild: Dreamweave Vest (item level 45) for Magefrost (+48 % by its stat
weights)`, `(in its gear plan)`, `(nothing of worth there now)`. `.ga admin craftorder gear <crafter>` lists what a crafter
would make, best first, with what each piece lacks.

The piece then lies in the storage **for that wearer** (`Professions::KeepMadeFor`): for ten minutes no other bot takes it by
itself, as long as the wearer is in the world and has none yet. The storage used to hand it to whoever looked first: on a
test server a breastplate made for one warrior (+75 %) was taken by a paladin twelve seconds later.

A crafter keeps what it made for its own plan. A piece for its dungeon plan is not worn while it levels: as unworn gear it
would go into the storage, and come back at the crafter's next look there.

**Materials for planned gear** (bot setting `Professions.CraftPlanned`, per guild, off by default). A piece whose materials
nobody sells or makes is no choice for a crafter, so a planned piece could wait for ever. With the setting on the fixed
slots that a crafter in the world can fill (`CraftOrders::PlannedNeeds`) are roots of the need tree beside the open craft
orders ("Craft orders", *The need tree*): what they lack becomes sub-craft orders, guild farm orders and shopping list
entries, and those go when the piece is made or the slot is cleared. No craft order is made for the piece itself, because
one that binds when it is made cannot go through the guild storage; its crafter makes it as in 1. above. It needs
`Professions.CraftGear` for that crafter and `Professions.CraftOrderAutoSupply`. The leader's own character has no gear
plan; for it the order by stats applies.

**The best craftable gear by itself** (`GearGoals.h`, guild setting `Professions.CraftBest`, off by default). A gear plan has to
be filled in by the leader. With this setting the guild does it for every character at the level cap, the leader's own too:

- **What can be made** (`ListProducts`, every ten minutes): every green or better piece a character in the world with
  `Professions.CraftGear` knows a recipe for, if the guild can get all it takes: from the storage, another recipe, a
  vendor, creatures at `Farm.MinDropChance`, or nodes and waters somebody has the skill for. Not what only a dungeon or raid
  gives, not more than 60 of one farmed material for a piece, no more than four casts that take a day.
- **For whom** (`Rate`, three characters per look): each piece the character would put on, by the score its gear is chosen
  with, at least 5 % better than what it has; for a tank or healer the same for the dungeon set.
- **Which** (`Choose`): the best score for each place on the body. When that cannot be had, the next best. At most 15 pieces
  and 6 farmed materials are under way at once, the greatest gain first; what was begun stays, unless another piece is more
  than 10 % better. Two fingers are one place: the second ring follows when the first is worn. A trinket is no goal
  while both places hold one and the weaker scores nothing: it is worn for an effect the weights do not know.
- **The orders** (`CraftOrders::OrderGoals`): a craft order per piece, marked in `ga_supply_order` with kind 3, so it follows
  the goals and the leader's own orders are left alone. It is a root of the need tree. A piece that binds when it is made
  gets no order; its materials are asked for and its wearer makes it (`RankGear`). Fixed slots of gear plans get orders the
  same way. An order the leader removes does not come back until he asks for the item again.
- **When a farm order brings nothing for two hours** its material counts as out of reach for a day (`NoteFarm`).

A **Salt Shaker** has no recipe the resolver could follow: Refined Deeprock Salt (for Cured Rugged Hide) is made of Deeprock
Salt from the storage when a leatherworker of 250 is in the world and the guild has the tool. An engineer who knows the
recipe makes it first.

**To the anvil for an order** (`CraftOrders::FocusWanted`, `OrderService::WalkForCraftOrder`): a craft order whose recipe needs an
anvil, forge or fire was made only when the crafter happened to stand at one. A crafter that has everything else walks there
now, in the profession mode and from a hub, once in five minutes at most.

`Farming` listed creatures and vendors of Outland and Northrend as sources although the level cap keeps everybody out (only
the choice of a hunting ground knew), so Knothide Leather Scraps became a farm order that waited for good. Those are left out
now.

**Readiness** (`Readiness.h`, `.ga readiness <character>`). One number per character and dungeon, 0 to 100, the
entry condition of the dungeon orders (package K6):

- The **dungeons** are the client's own list (`LFGDungeons.dbc`: lowest, highest and target level; a map can have
  several entries, the wings of the Scarlet Monastery), those of the content the level cap allows: 32 dungeons and 5
  raids at level 60. The Stockade is only listed for the Alliance, Ragefire Chasm only for the Horde.
- The **gear level** of a character is the average item level of what its fights depend on: chest, legs, feet,
  hands, waist, wrists; the back from level 10, the shoulders from 20, the head from 30 (as such pieces exist); the
  main hand (twice for those who strike with it), the bow or gun of a hunter twice, the wand of a caster. A bare
  place counts 0. Jewellery and trinkets are left out.
- A dungeon **asks for** a gear level of its target level minus 2 (a character that levelled in what quests gave it
  wears about its level); the classic raids ask for 58 (Molten Core), 60 (Zul'Gurub, Ruins of Ahn'Qiraj), 64
  (Blackwing Lair) and 68 (Temple of Ahn'Qiraj).
- **Readiness** = level part x gear part: the level part is 0 below the dungeon's lowest level, 60 at it and 100
  from its target level on; the gear part is the character's gear level over what the dungeon asks for, at most 100.

```
<bot> (level 30): gear level 21 (the average item level of its armour and weapons).
  dungeon Razorfen Kraul (id 16, level 22-32, 5 players, asks for gear level 24): 87% (gear level 21 of 24)
  dungeon Scarlet Monastery - Library (id 165, level 30-40, 5 players, asks for gear level 32): 39% (level 30 of 34, gear level 21 of 32)
```

The addon shows it in the bot detail's Character sub-tab: the gear level (red when eight item levels below the
character's level, yellow at three) and a bar per dungeon in the bot's reach (two levels ahead of a dungeon's lowest
level to five past its highest). On the wire: `BOT^gl`, `BOT^rdy`, block `DUNGEONS` (docs/protocol.md §7.20).

Open: roles (a group needs a tank and a healer: package K6 reads them from the talent template); the numbers the
raids ask for are estimates; a character that is not in the world has no gear level.

### Fishing

A bot with Fishing in its profession plan learns it where it stands (package K1); its pole comes with its first
fishing trip. `Fishing.cpp`:

- **The task** (`TaskKind::Fish`, `OrderService::StepFishing`): walk to a place at the water, find a spot to stand on
  (`Fishing::FindShore`: dry ground the path finder reaches, with water 11 to 19 yd ahead, where the bobber lands,
  and not more than 8 yd below the feet), put the pole into the main hand (the weapon it replaces goes back into the
  hand when the task is over, or at once when the bot is attacked), face the water, cast. When the bobber splashes
  the bot uses it (the core rolls the catch and the skill point), takes what is in it and releases the loot. A place
  where the cast does not start four times, or where no spot is found, is left alone for twenty minutes.
- **For the skill** (profession mode, `PlanFishing`): the water next to the bot when there is some within 45 yd (a
  dock, a canal, a pond by the inn), else the nearest school of fish within 2500 yd in a zone whose fishing skill the
  bot has (1822 schools of fish mark water; the spot verdict and the walk gate apply). 25 casts per trip. In the
  profession mode the lowest of the bot's gathering skills goes first, Fishing among them.
- **For a quest**: an item objective with no loot source that is fished (249 items are, by `fishing_loot_template`
  and one level of its references: "The Family and the Fishing Pole" wants six Darkshore Groupers) gets a fishing
  task in a zone or area where the item is fished: where the bot stands, else the nearest school of fish there,
  else the zone's hub. Only with the spell, a pole, and a chance of at least 25 % that a bite is a fish and not junk
  (the core's rule: the square of skill over the zone's skill plus 95; with skill 8 in Darkshore it is 1 %). Such a
  quest is left alone by a character that cannot fish (`QuestSupport::IsLeftAlone`), like the quests on the hand
  list, from which 1141 is gone. The "no progress" blocks bots collected on such quests before they could fish are
  dropped once by the module's SQL (`ga_quest_block_fishing.sql`: two of them had made 1141 a "learned" quest that
  every bot left alone); a bot that can fish and fails again is counted afresh.
- A fishing pole stays with the bot: the loot filter kept profession tools by their tool category, and a pole is a
  white weapon to the game (it was sold as junk within a minute; `LootService::Process`). mod-playerbots still sells
  it at a vendor (a weapon the bot does not fight with), so the pole is not handed out with the profession any more
  (a bot got a new one after every vendor visit) but when a fishing trip begins and the bot has none it can use: `got a
  fishing pole for its trip`.
- **Which pole** (`Fishing::FindPole`): of the poles in the hand and the bags that the bot can equip (skill, level, not
  broken), the one with the highest Fishing bonus (its equip spells plus its enchantments and lures); on a tie the pole in
  the hand stays. The choice is made at the water and again between two casts, so a better pole that comes into the bags is
  used at once: `equipped fishing pole 6365 (Fishing +5)`. Before, the first pole found was taken, and a bot whose first pole
  asked for more skill than it had stood at the water without a cast.

Open: the catch for Cooking is not asked for (fish go into the guild storage as materials and are cooked by what
`CraftForSkill` picks); no fishing in the schools themselves on purpose (a bobber that lands in one takes its catch,
the core's rule); a quest whose fish needs more skill than the bot has waits without raising the skill by itself
(the profession mode does that).

### Profession mode: back to the autopilot, a journey to water, recipes from the storage

The owner put eight bots into the profession mode and asked how it works; three rules came out of it.

- **Nothing left: the autopilot again**. A bot whose profession mode finds nothing to craft and nothing to gather for
  two minutes (the looks of the single ways come round in that time) gets the order AUTO: `has nothing left to craft
  or gather for its professions (Tailoring 75, First Aid 150): its order is the autopilot again`, with an event for
  the owner. It does not go back to its professions by itself.
- **A journey to water its Fishing reaches.** With no water its skill reaches next to it and no school of fish within
  a walk, a bot travels (flights) to the nearest school of fish on its land mass in a zone whose water its skill
  reaches, however far (`Fishing::WaterForSkill`), and fishes there; with no such school, to water within 70 yd of an
  inn or a flight master in such a zone. A character with Fishing 1 in the Wetlands goes to Loch Modan or Dun Morogh.
  Lava and slime are no water (the first build's journey went to the Great Forge of Ironforge).
- **Recipes out of the guild storage**. Once a minute per guild (`Professions::LearnStoredRecipes`): a recipe item in
  the storage is taken out and learned by an AI-played guild character in the world that can learn it now (it has the
  profession, the skill, the level, whatever else the item asks, and does not know it): the one with the highest skill
  in that profession, on a tie the one that knows more of its recipes. One copy per character; a second copy goes to
  the next one that can learn it; a recipe nobody can learn yet stays. `took 1 x Pattern: Red Linen Robe from the
  guild storage (a recipe it can learn) and learned it: Red Linen Robe (Tailoring 135)`. Only characters in the world
  at that moment take part; the character you play yourself does not.
- **Materials that creatures drop are hunted**. When the best recipe of a profession lacks a material that neither the
  bags nor the guild storage hold, that no vendor sells and that the bot cannot make, and creatures drop it, the
  profession mode hunts for it (`OrderService::PlanMaterialHunt`): `hunts Sea Crawler for 20 x Crawler Meat that a
  recipe of its profession lacks (694 yd; 9 of them and their like within 80 yd of each other)`. The hunt is a grind
  task at a hunting ground and ends when the bags and the storage hold that many more (`material gathered`) or nothing
  is left to fight there; then the recipe is looked at again. A look every two minutes; a journey first when the
  ground is far. `WorldIndex` knows the sources: the trade goods that profession recipes take are indexed like quest
  items (creature loot from a 10 % chance, one level of reference loot; 2615 to 2803 items with sources). **The
  hunting ground** is `OrderService::FindHuntGround(player, rt, item, maxLevel = 0, minGroup = 1)`, written so that
  other orders can use it (the FARM order): of the creatures that drop the item and that the character may fight (not
  elite, attackable, on its land mass, not in a zone above it, not at a place it keeps away from; `maxLevel` 0 = up to
  its own level and what the risk rules let it fight above it, else only kinds up to that level), the nearest 80
  spawns are looked at as the middle of a ground, the others within `GroundYards` (80) of each are counted, and the
  middle with the most for its way wins (300 yd of way count like one creature less, more than twelve count as
  twelve), when the risk rules let the character work there (`Risk::JudgeSpot`). `minGroup` leaves out grounds with
  fewer spawns. It returns the spot, the levels of the kinds there, the count and the distance;
  `OrderService::GetRuntime(guid)` hands callers outside the planner the character's planner state.

**A profession far behind first; materials it makes itself**. His smith a bot stood at Blacksmithing 123 and Mining
202 and walked from vein to vein: every recipe of its smithing wanted bars, the guild storage held 600 copper and 500
tin ore and no copper bar, and the look at a blocked recipe knew of vendors, pigments, disenchanting and hunting, not
of a material the bot makes itself, so it held the recipes impossible and gathered for its Mining.
- **The lagging profession alone** (`LaggingProfession`, bot setting `Professions.FocusBehind`, default 50, per guild
  and per bot; 0 = off). Of the professions of the plan the bot has learned and not taken to their targets, the
  lowest is worked on alone while it is more than that many points below the highest (`works on its Blacksmithing
  (60) alone in the profession mode: it is more than 50 points behind its Mining (118)`); within that again it has
  caught up and the professions take turns (`has caught up on its ..`). A crafting profession is worked on by
  crafting only (nothing is gathered for the others meanwhile); a gathering profession by gathering for it (a miner
  smelts while that gives it skill). Craft orders and gear for the guild still come first. When it can do nothing for
  the profession as things are (no recipe that gives skill and nothing its best recipe lacks that it can make, buy or
  fetch; nothing in reach to gather), its other professions have their turns for two minutes (`can do nothing for its
  .. now (..): its other professions for 2 min`). Not on a catch-up of the autopilot.
- **A material it makes itself comes first** (`Professions::CraftForSkill`, `CraftNeed::matSpell`): a reagent of the
  best blocked recipe that the bot makes with a recipe it knows (any profession: a smith smelts with its Mining; one
  step deeper too: bronze out of copper and tin bars out of ore) is made first, whatever that recipe's colour for its
  own skill, as many as the other materials let the recipe be made in a batch (`makes a material first for its
  Blacksmithing (profession mode): <bot> crafts 80 x Copper Bar. (Copper Bar for its recipes)`); its forge first when
  it is made elsewhere. At a hub after a hand-in the same, where the forge stands. Every ore taken leaves its line.
- **No half-made pieces.** In the profession mode the next look comes 3 s after a batch (it was 30 s): a smith that
  had smelted the bars for a piece of gear for the guild set off for a vein before the piece and came back five
  minutes later to smelt again (a bot, eight copper bars every five minutes).

**Across the water to a target**. A walk to a task's target that has no way on the ground (the ground guard refuses a
step to the target itself, or the planner's own steps find no path three times) now looks once per task for a swim
(`OrderService::StepSwim`): the landing is the nearest water within 60 yd of the target from which the path finder
leads to it; the way in is where the bot swims already, water within 40 yd it can see, or water up to 250 yd off that
a walk on the ground reaches, towards the landing (`walks first to the shore at ...`); the way through the water is a
search over cells of 6 yd that are at least 2 yd deep, within 300 yd of both ends, pulled into straight stretches; the
bot swims point by point with NewRpg resting, and gives the swim up after 40 s without getting 2 yd nearer. The ground
guard's reaction to cancelled movements stays out of a swim. Lines: `swims to (..) for its target at (..): no way on
the ground leads there; N yd through the water over N points, from (..)`, `has swum to (..)`, `gets no nearer to (..)
on its swim`, `finds no water to swim from ..`, `finds no way through the water ..`. No lava, no slime, no dungeon,
nothing nearer than 30 yd or farther than 1500 yd.

*A bot (60) was grinding in the Eastern Plaguelands. It fought a Cannibal Ghoul that wanders at the foot of a rock
beside Terrordale (its spawn at (3247, -3049, 158)) and ended on the rock's top, 7 to 15 yd above the ground around
it. The navmesh covers the top, but no polygon joins it to the slope below: every path from there is "incomplete" and
ends at the top's edge. The bot's walks were refused, a restart came 45 s later, and it entered the world on the top.
Its trail was 12 yd long after the login, short of the 50 yd a walk back needs, so the way out of a place cut off from
every road went straight to the rescue (`CutOffWayOut`). A walk back along the path finder's path would have ended at
the top's edge anyway. The trail is kept out of fights, so a fight that carries a bot somewhere leaves no way back in
it.

Two changes:
- **A step down off the ledge** (`OrderService::StepOffLedge`, the first thing `CutOffWayOut` tries). Around the bot, 6
  to 26 yd off in 16 directions, a point whose floor lies up to 5 yd below the bot and from which the path finder walks
  to one of the three nearest road nodes on the navmesh; the straight line there is probed for the ground (no rock, no
  drop of more than 6 yd: the ground guard's own drop rule). The bot walks that line, a step down any walker takes; the
  path finder's path would stop at the edge. Once per quarter of an hour; when it does not get down, the rescue as
  before. Lines: `steps down off the ledge it stands on at (..): N yd to (..), N yd lower, from where the path finder
  walks to a road; ...`, `ends its step down off the ledge after N s: down`. The top's south-west edge is 3 to 4 yd
  above the ground beyond it.
- **No climb without a way back down** (the ground guard, `GroundGuard::MayMove`, also for a fight's chase since core
  patch CP-13). A movement that ends 2.5 yd or more above the bot on ground from which the path finder leads no way back
  down to where the bot stands is refused, as a drop of 6 yd with no way back up has been. Not in dungeons, not for a
  plain navmesh path. Line: `does not walk from (..) to (..) (its chase in a fight): it would climb N yd onto ground
  from which no way leads back down`.

*A bot (60, hunter) made a gather detour to a Rich Thorium Vein in the Eastern Plaguelands for quest 9121 "The Dread
Citadel - Naxxramas". The walk there was a whole navmesh path to the vein at height 32. A Living Decay attacked it
there, and the fight's chase took it 17 yd up the slope beside the vein, off the navmesh, to (2004, -4370, 49). Its
step down to the floor below was refused ("the way drops 13 yd ... no way leads back up from there"), and three
seconds later the rescue put it on a road. Three causes and three changes:
- **The drop rule held it up there.** The ground guard refuses a drop of 6 yd or more when no way leads back up to
  where the bot stands; off the navmesh no path leads to where it stands at all, so every way down was refused, and
  the way down was its way out. The two "no way back" rules are asked only where the bot stands on walkable ground
  now.
- **The chase crept up the slope.** Steps under 3 yd pass the guard unprobed; a rising step onto ground without
  navmesh was refused only from walkable ground, so after the first step off the navmesh the next ones passed. A
  rising step (half a yard or more) that ends on ground without navmesh is refused wherever it starts.
- **The quest.** 9121, 9122, 9123 and 9378 are the attunement to Naxxramas, a level-80 raid in this client: they are on
  the list of quests the bots leave alone, quest items from the guild are not fetched for a quest left alone
  (`QuestSupply`), and what such a quest asks for is not kept in the bags against the guild storage (`QuestLogAsksFor`,
  `MakeBagSpace`, the loot filter's "for its quest" rule and mod-playerbots' quest usage in `BotDriver::WantsItem`, for
  characters the AI plays): Arcane Crystals taken or gathered for it go into the guild storage.

- **Held fast by a short stun.** A bot (60, warrior) ran from two Shadowmages at 56 % health. A Dark Adept's Snap Kick
  (a stun of two seconds) held it, and the run ended "held fast, fights on". Eight seconds later it ran again, was
  held again after one second and died. A stun, root, fear or confusion that ends within six seconds (every one of
  them on the bot) is now waited out, and the run goes on when it ends (`Escape::ShortHold`); the AI is not held
  meanwhile, so a rooted bot fights where it stands. The line says `(waited out Snap Kick)`. A longer hold ends the
  run as before.
- **Into the ground under a lake.** Shadow (60, priest) fought Blighted Surges in Lake Mereldar and was rescued 3.4 yd
  under the shore ("no floor under it (surface at 65)"). A swim may end a little under the lake's sloping floor, where
  the core counts no water; from there the bot is a walker, and a walker's steps under 3 yd were not looked at. The
  ground guard now refuses a walker's movement that ends inside the ground (under the terrain, no floor under it)
  deeper than it starts, and a swim that ends more than 1 yd under the floor (2 yd before). A plain navmesh path is
  not looked at (its mesh may lie a little under the terrain on a slope). Line: `does not walk from (..) to (..): the
  way ends N yd under the ground (..)`.
- **A lift's upper stop.** A bot (60, profession mode) went for a Truesilver Deposit on the floor of Thousand Needles
  from Dustwallow Marsh. Its route ended at the upper stop of the Great Lift's elevator, 129 yd above the deposit: the
  route's ends were the nodes nearest by the map alone, and the stops of a lift stand one above the other. The walk
  from there led along the Barrens' rim to a place the path finder joins to no road, and the bot walked back the way
  it came, set out on the same route again and was rescued. A node is no end of a route when it lies more than 10 yd
  further above or below than it lies away (`SteepNodeYards`), the 8-yd trusted walk to a node counts only on its own
  height, and the upper stops of lifts (nodes one above the other that a ride with an object joins, 44 on the map) are
  no ends of routes and no places to put a bot (`Node::liftTop`).
- **A sea cave under Faldir's Cove.** A bot (60) mined an Iron Deposit 65 yd down in a sea cave of Arathi; its next
  node lay 25 yd off, and it was "cut off from every road". A gather round's walk (and a fishing trip's) in the water
  counts as being at a target in the water, like an objective's (`IsAtWaterTarget`): the swim leads on.
- **Inside Hive'Zora.** A bot (60) ground inside Hive'Zora; a target 208 yd off in the hive got a route whose start
  was a guess, and from under the surface that is a walk back the way it came: twice in two hours, the second time 91
  s among the hive's packs. A whole path of the path finder to the target is walked first.

- **Lake Mereldar.** The core counts a point in water down to 2 yd under the terrain, so a swim's way that ended under
  the floor "was in water" and passed. The swimmer's and the walker's rule now ask the terrain first: under it by more
  than 1 yd is no water. A bot that is found 1 to 8 yd inside the ground with no floor under it (the two off-navmesh
  checks, the under-the-ground check) is put on the terrain right above it first (`OrderService::LiftOutOfGround`,
  once in two minutes), not on a road 200 yd away; deeper down, the rescue as before. Line: `stands N yd inside the
  ground at (..): it is put on the ground right above it (..)`.
- **A run from one wasp.** A bot (60, mage) kept away from three Hive'Zora Wasps on its way; the one that came was in
  combat with it before it was "on" it, so the keep-away became a run at once, 36 s from one wasp through the hive (no
  open way: every direction led past other creatures), down to 22 % health, and a fight against five. A keep-away in
  combat with nothing on it yet goes on for 2 s until the attacker is known (then the usual rule: an ordinary foe at
  its health is fought), and a run that began as a keep-away looks again every 2 s: when the usual rule says it can
  take what is on it, it fights (`the foes on it are ones it can take, fights on`).
- **Churn.** A bot (60, profession mode) took Thorium Bars out of the guild storage for "That's Asking A Lot" three
  times in 80 s, its Engineering made Thorium Widgets out of them (the bags' reagents go first), and it smelted one
  more bar for the quest. Quest items from the guild are not fetched on an order that works on no quest (the
  profession mode, a farm order, a dungeon run).

*A bot (60, hunter) led a warlock as its squad's leader towards a Hive'Zora Wasp 129 yd away. The wasps stand in
clusters of four or five within 5 yd (106 of them around the hive, `.ga admin spot` calls such a cluster a camp the
bot alone cannot take). The warlock rested (55 s, no food or drink), the hunter waited where its walk had stopped, and
a cluster came at it alone. It cast Disengage and Feign Death on its run, ran on and died after 31 s at 83 % health
when it began.
- **Feign Death is lain in.** The run's leg began before the spells went out, and a Disengage went out after the Feign
  Death: both stood the hunter up again. Now nothing is cast after a Feign Death on a run, the hunter stops where it
  is, and it lies still while hostile creatures are within 25 yd (on their way home included), up to 20 s; still in the
  fight 1.5 s after it (resisted) it gets up and runs.
- **The squad's leader waits beside its member.** A leader that waits for a member that rests or catches up, with
  hostile creatures within 30 yd of where it stopped, walks to that member (`StepSquadWait`, `waits for its squad beside
  ..`).

*A bot (60, frost mage) pulled a creature on its way to quest 8323 in Silithus; four seconds later a Sand Skitterer
and Twilight Marauder Morna were on it, it left the fight 18 seconds after that at 73 % health ("used Blink, Frost
Nova": its Frost Nova had been spent in the fight and went out again only on the run) and died on the run 15 seconds
later. Morna is an elite of level 60 with 3.45 times the health and 4.6 times the damage (worth level 70 by the
look-outs' measure) on a 342-point round through Silithus, and she is flagged a civilian (`flags_extra` 2): the core
lets her start no fight and help nobody (`Creature::CanStartAttack`, `CanAssistTo`), so she came in only because
something of the bot hit her; with no "[... was near]" in its line, the look-out for strong creatures had let her be
the whole time, because it leaves civilians out ("a civilian never attacks", the rule of Gringer in Booty Bay). The
same mage had her in a fight at 02:08 already ("3 foes at once (Twilight Marauder Morna level 60)"), left by the count
at full health with its Blink ready and got away. Three changes:
- **A civilian in a fight with the bot counts.** The look-out leaves out a civilian only while it is not in a fight
  with the bot (`IsInCombatWith`); one that is gets the rule of every strong creature: in a fight the bot leaves at
  once, its getaway spells still ready.
- **A mage's area spells not beside a strong creature that is out of the fight.** Frost Nova and Cone of Cold (12 yd
  around the mage, the cone only in front of it) and Blizzard and Flamestrike (10 yd around their target) are not cast
  where they would hit a creature far above the mage (an elite by its health and damage) that is hostile, attackable
  and not in a fight with it, a civilian included (`Escape::StrongBystanderWithin`, mod-playerbots' four actions
  replaced in the mage's context as its "blink back" was). Line: `does not cast Frost Nova: Twilight Marauder Morna
  (level 60 elite) stands N yd from where it would land and is not in the fight; the spell would draw it in`, once
  per half minute.
- **No step back to beside one.** A step back in a fight (mod-playerbots' "flee", the "blink back", the run to range)
  is not taken to within 12 yd of such a civilian (`Escape::StepWakes`; ordinary hostile creatures already counted by
  their reach).

*A bot (60, shaman) ground in the Eastern Plaguelands. At 05:49:46 it kept away from four Cannibal Ghouls on its way;
two seconds later a Nerubian Overseer was on it, a rare elite of level 60 with six times the health and four times the
damage (worth level 72 by the look-outs' measure) on a round of 150 points whose way passes 4 yd from the place. Its
Enveloping Web held the shaman for 9 s ("left ... at 100% health (used Stoneclaw Totem, Earthbind Totem): held fast,
fights on"; a hold of up to 6 s is waited out), and it died. It died at 33 % durability, under the 40 % from which a
ghost takes the spirit healer, so the corpse rule (the spirit healer when the corpse lies among creatures or beside a
strong one) did not hold: the ghost ran back, rose 8 yd from the Overseer and was dead again fifteen seconds later.
Two changes:
- **The look-out runs during a keep-away too.** While the bot keeps away from a pack, goes around one or out of the
  reach of a creature that keeps to its place, the look-out for strong creatures did not run, and the keep-away's legs
  led wherever the pack was not. It looks every second, 50 yd far (a rider 63), and a strong creature that comes near
  is the one kept away from from then on (`keeps away from Nerubian Overseer (level 60 rare elite), N yd away, which
  came near while it kept away from creatures on its way`).
- **The spirit healer beside what killed it, whatever the gear.** A corpse under water, among two or more hostile
  creatures or beside one far above the bot sends the ghost to the spirit healer at any durability: its quarter of the
  durability costs less than rising there, and the urgent vendor trip repairs worn gear. (The 40 % still holds for the
  second death at one place.)

*Bot A (60, hunter) ground Stonelash Scorpids in Silithus right after its quest pair with bot B had parted beside the
Twilight camp. Ten seconds after a won fight three of the camp's Overlords and Masters were on it ("it was attacked"),
six in the end; it left at 54 % health "the way it came (used Feign Death, Disengage)", was held fast, stayed, left
again at 41 % "the way it came" and died inside the camp at (-6473, 212). None of the Twilights is strong enough for
the look-out for strong creatures (ordinary creatures of the bot's level), and the look for packs looks only along a
moving bot's way. Three changes:
- **No grind target in the middle of a camp it cannot take, nor across one.** The grind's target choice
  (`PickGrindTarget`) looked at the creatures 15 yards around a target, not at the camp around it: a scorpid that had
  wandered to the camp's edge was a target like any other, and at the level cap the grind takes creatures of its own
  level, the Twilights themselves among them. A target in such a camp, or one whose straight way from the bot leads
  into one, is passed over (the check made only for the target that would be the best so far).
- **The way it came not into a camp.** An escape's first leg goes back along the bot's trail when nothing stands on it
  now; the legs in the seven directions kept out of camps it cannot take, the trail did not. The trail of a bot that
  rode along the camp's edge led back into it. A trail point in such a camp (deeper into it, for a bot that stands in
  one), or a way to it that leads into one, is passed over (`the way it came was closed (into a camp)`).
- **Nothing after a Feign Death, on any tick.** Nothing is cast while the Feign Death lasts (one that was resisted the
  run removes, and Disengage follows).

*Four times it "has nothing in The Barrens it can safely get to: it looks at the zones again", and each time the look
kept it in the Barrens (no other zone on its side has as much), where the grind led into the same creatures. Its inn
was the Crossroads (it had bound there at 07:00), 1300 yards north; the hearthstone was never used: the boxed-in rule
counts refused ways, and its ways ended in packs and fights it left. Now the second "nothing it can safely get to"
within half an hour sends the bot home by hearthstone when its inn is 250 yards or more away (`it found nothing in The
Barrens it can safely get to from here twice within half an hour`).

**The walk to a quieter place through a camp**. The walk to a quieter place (`FindRestSpot`, through `CanWalkTo`)
refuses a path into the reach of a creature (its aggro range and 8 yards, at least 14), but left out every creature
the bot already stood within that reach of: in the middle of a camp that was all of them, though none had seen it.
Such a creature now counts too: the path may not lead nearer to it than the bot stands and into its aggro range plus 3
yards (one already in a fight with the bot does not count). The same holds for the other callers of that check (the
lure out of a caster's sight).

*Three bots of the round stood where the rescue or a loop took them, each for a cause of its own:

- *The strait to Fray Island.* A bot (44) handed a quest in on Fray Island and swam back along the road map's link
  "The Barrens Fray Island > The Merchant Coast", one of the short swims the sea scan keeps (about 250 yd at sea
  level). Halfway across it was put back on the ground as one that "swims in the open sea, where fatigue kills": that
  rule rescued after 8 s in the core's dark water, and the strait's middle is dark water. The fatigue bar runs a
  minute before its damage begins (`Player::HandleDrowning`, a second a second in dark water, ten back a second out of
  it). `OrderService::TrackBreath` now counts it the same way (`BotRuntime::fatigueUsedMs`), and `CheckStranded`
  rescues at 40 of the 60 s, before any damage; a swim of the strait uses less. The link's way across is no wrong
  choice: Fray Island is an island, and of the strait's water the core's map data (the liquid flags of
  `maps/0013439.map`) calls a stretch of about 95 yd on the link's path dark water, about 20 s of a swim; east of it
  the water is not dark, but the walked path is mod-playerbots'.
- *Knocked off the plateau above the Infectis Scar.* Bot A (60, death knight) walked a whole path to the rim of the
  plateau at (2000, -4388, 72) and pulled a Stitched Horror with Death Grip; the Horror's Mighty Blow (14099, a
  knockback) threw it over the rim onto the slope 31 yd below, off the navmesh, where its walk back up was refused and
  `StepOffLedge` found no step it accepted: the straight line down to the scar's floor ran through the air above the
  slope's bend. `StepOffLedge` now also takes a way down the slope along its ground (`SlopeWalk`: a point every 1.5 yd
  at the floor below the one before, a rise of at most 1 yd and a drop of at most 4 yd a point, no water, nothing in
  the way, ending at the candidate's height on the navmesh), walked point by point like a walk back (`StepTrailOut`),
  its line "..., down the slope along its ground". (bot B's step down at (2052, -4358) in the same round was the
  straight kind and needed no rescue.) And so that the blow does not throw a bot over an edge in the first place
  (three such rescues in four days): `WorldIndex::KnocksBack` knows the creatures whose SmartAI script casts a spell
  with a knock back effect (443 kinds, the Stitched Horror among them); `Escape::DropBehind` finds a drop of 6 yd or
  more 3 to 12 yd behind a character, in the direction from the creature through it (water is none). The rule of a
  melee bot that has not got under way to its target (`CheckPull`) does not pull such a creature to a place with a
  drop behind the bot, it walks up to it ("it walks up to it (it knocks back, and the ground drops behind the bot)");
  and in a melee fight with one `Escape::StepKnockbackSide` (four times a second) steps round the creature to a side
  with no drop behind it, the other side first, then a quarter and a half round either way, on the floor at the
  creature's height and by a whole path ("steps round ... to its other side"). The Horror's first Mighty Blow comes 5
  to 8 s into the fight.
- *A mine under Stonard.* A bot travelled from the Blasted Lands to Stonard's flight master for a zeppelin and looped
  from 04:42 on in the Nethergarde mine 25 yd below the town: the travel node graph has a node in the mine ("Blasted
  Lands Garrison Armory", a miner's spawn) and walking links from it to Stonard's flight master, innkeeper and spirit
  healer whose walked paths run in the town and drop the last 25 yd straight through its ground; every route to
  Stonard from the south ended with that step ("its step would run 17 yd through solid ground"). The navmesh's walk
  between the two is 1026 yd (through the mine's entrance). `tools/gen_road_links.py` looks for such jumps from 10 yd
  on now (was 40: a rise or fall of 10 yd or more in less than two thirds of it on the ground, with no navmesh walk
  between the two points of at most four times their distance, 200 yd at least): 276 links are left out (were 111), 40
  walks take their places (were 33), the bridges between parts are as before. New in the old world: the mine under
  Stonard, the Azurelode Mine (a 601 yd walk in its place), the Drowned Reef off Southshore and the Wetlands, and
  Witch Hill in Dustwallow Marsh (a node 11 yd above the end of every path to it).

*Five bots of level 60 (bot A, bot B, bot C, bot D, bot E) picked the Noxious Plaguebat on the rock at (2246, -5146,
62) as their grind target within a minute, had their walks refused ("32 yd through the air"), were cut off at the
rock's foot at (2304, -5130, 54) and stepped off the ledge there. It now skips a creature whose ground (the ground
under it, for one that flies) has neither navmesh nor water (`GroundGuard::HasGroundAt`), looked at only for a
creature that would be the best target so far.

*A bot (60, priest) ground in the Eastern Plaguelands, went around the Unliving Mossflayers of Zaeldarr's camp (11
spawns of level 54-55 around (1600, -3255)), kept away from them, and its next grind target, a Putrid Gargoyle 319 yd
to the south, lay behind the camp: its walk led through the middle, three were on it and it died after 64 s. What it
asks, `Risk::EntersCamp`, held such a camp for nothing: its creatures are more than three levels below a level-60
walker (`CampAt::walkerLevel`, "too far below it to count"), while one Mossflayer costs the bot 33 % against its
average of 24 % (`ga_bot_foe_cost`). A camp now carries its two commonest kinds (`CampAt::kinds`), and the camp
verdict (`CannotTake`, behind `EntersCamp` and `InCampItCannotTake`) judges a camp whose kind costs the walker 1.2
times its average or more by that cost (`Risk::CanFight` with an entry), also above the walker level; a kind it found
cheap does not make it bolder. The road map's camps (no character) are unchanged. `.ga admin spot` names it: `its
creatures are far below it, but what it learned of their kind says it cannot take them`.

*A bot (60, an Alliance death knight) started an errand from Feralas for quest 5089 (its ender in the Burning Steppes)
and took a voyage on "the Portal to Blasted Lands to Blasted Lands": the one in Thunder Bluff. Its route ("Feralas The
Forgotten Coast > ... > Thunder Bluff flightMaster (14507 yd ...; it leads through a town of the other side)") went
through the Barrens, up the Mesa Elevator into Thunder Bluff; it died to the Bluffwatchers, took the same way from its
spirit healer at Red Rocks, died again, hearthed to Cenarion Hold and took it once more. Two causes. *The link:* the
teleporters players click (since the Orb of Translocation, 2026-11-24) were travel links for both sides ('C'); the
Portals to Blasted Lands of the Horde's capitals carry the Horde's faction (1735), those of the Alliance's 1732. A
teleporter's side now comes from its game object's faction (`IndexTransports`: friendly to one side only, that side;
hostile to both, no link), and no ship, portal or teleporter serves a side whose town of the other side one of its
ends lies in (`ServesTeam`, for `CountTravelLegs` and `NextTravelLink`: a portal of faction 0 stands in Orgrimmar,
another leads into Stormwind). *The gate:* WalkTo's town gate leaves a voyage to the voyage's own gate, and that gate
(creatures far above the bot, a group it cannot take) stood in the dock branch only; the way to a portal or teleporter
had none. Both branches share it now (`gateWalk` in `StepVoyage`), and it refuses a way to a dock, portal or
teleporter in a town of the other side, and one whose route leads through such a town unless the bot stands in one (it
may walk out): `.. does not walk to .. for ..: the way (..) leads through a town of the other side`, with the dock
gate's consequences (the errand dropped, or the zone written off and the hearthstone).

*A bot (60, warrior) ground in the Eastern Plaguelands and pulled a "pair of Shadowmages" six times in forty minutes
("its own pull (2 expected)"): it won four of them going down 13, 39, 15 and 45 %, ran once at 51 % with a Major
Healing Potion and got away, and the sixth time left at 80 % health seven seconds into the fight "by how the fight
went", used Hamstring, waited out a Snap Kick and died on the run after 35 s with its target at 86 %. Read in the
world database: the pairs there are a Shadowmage and a Dark Adept standing 6 to 7 yd apart (two of the four Shadowmage
spawns near the place), not two Shadowmages. Two causes. *The pull check:* a fight against two or three creatures of
different kinds taught nothing, so its note of the Shadowmage stayed where a fight it had to leave against two
Shadowmages had put it (0.4 against one of its level, 7 fights, last written the evening before) and the Dark Adept
was judged by its average: the pair came to about 64 %, below the limit of 80 %. `Escape::OnFightEnd` now learns from
such a fight too (`BotRuntime::Fight::kinds`, entry and level of each creature that came, passed when every one was on
the bot at once): the fight's cost (the lowest health, mana at half weight; all it had for a death or a fight it had
to leave) against what `FightNeed`'s own sum reckoned with each kind's cost, the same factor for every kind of it,
each kind's note learned toward that as in a single fight (a death or a forced leave never lowers it); its average is
not touched, and a fight with an elite among them teaches nothing. A line for a death or a forced leave: `.. died to 2
at once (Shadowmage, Dark Adept): from now on it counts them together as about N% of what it has (it had reckoned
M%)`. The notes feed `Risk::KindRatio`, so the other warriors judge the Dark Adept higher too. *The leave:* the run
was reckoned at 40 % of its cost for a getaway that was ready by its cooldown: Intimidating Shout, 25 rage the warrior
had not seven seconds in, and a fear 8 yd around it that would not have reached the Shadowmage bolting from range.
Without that share the run (its learned run factor is 3.6) was one it would not live through, and it would have fought
on, as it had won the same pair at 52 % a minute before. A getaway counts (`GetawayHelps`) only when the bot can pay
for it (`CanPay`: rage, energy, mana) and, for a spell that holds or scares the foes in an area around the bot (Frost
Nova, Psychic Scream, Howl of Terror, Intimidating Shout), when every foe stands within its radius (`ReachesAll`);
every help counts as ready only when it can be paid for (`HasReadyHelp`). Of the warriors' runs "by how the fight
went" at 70 to 90 % health in the live log about a hundred got away and two died: the runs themselves stay as they
are.

*A bot (60, feral druid) ground the Tortured Druids and Sentinels in the south of Silithus and died at (-7145, 394) to
a Hive'Ashi Drone: "fight 42 s: 2 foes at once (Hive'Ashi Drone level 58), health 100% -> 0% ..., its target at 72%
health, it was attacked", left at 31 % and died on the run. No drone stands there: the Tortured Druids' and Sentinels'
script casts "Summon Hive'Ashi Drones" (21327, one drone of level 57-58) at their death. Its fights against them cost
it 3 to 10 %, a drone's 16 %; in the fatal one it was attacked, killed two of them and had their two drones on it.
Nothing of the module knew a creature's death brings another: `WorldIndex:: MinionOf` leaves deaths out (they mostly
come after a quest's end or an event step). `WorldIndex::DeathSummonOf`: what a creature's script summons at its death
(`SMART_EVENT_DEATH`, a summon or a spell with a summon effect, with the count of that effect), when it is hostile to
players and attackable. It counts as one more foe of the fight wherever a fight is judged: `FightNeed` (the check
before a pull and the decision to leave a fight: each foe still alive brings its summon, at the summon's level and its
kind's learned cost, not held by a pet), the spot verdict (`FightAt`: the target's and each sure joiner's, as company,
so such a target is no single one; not among the foes that join at once) and the lines (`.. at the death of ..` in the
pull line, `the target brings .. at its death (counts in full)` in `.ga admin spot`).

*A bot (60, mage) ground the Blighted Horrors of Lake Mereldar in the Eastern Plaguelands, which live under its water.
Its second pull there ("2 expected") brought four, a Blighted Horror and a Plague Monstrosity from homes 53 yd away,
as the fight drifted 42 yd with its steps to range; it left at 46 % (Frost Nova, Blink, Mana Shield) and died on the
run under water after 32 s: of seven directions six had no path, the way it came none. A grind is the bot's own
choice, and under water is the worst place for a fight: no grind spot is a spawn under water (`PlanGrind`), and no
grind target is a creature under water (`PickGrindTarget`), but for a farm order (some items only swimmers drop).
Quest objectives under water are unchanged.

*Again (60, warrior) worked "Hameya's Plea" in Zul'Mashar, the Mossflayer camp of the Eastern Plaguelands. Its pull of
"1 expected, 1 more possible" brought three (a Cannibal and a Scout from homes 28 and 32 yd away, after 10 s) and it
won at 67 %; eleven seconds later its next pull there, counted the same way, brought four (a Cannibal at once, then a
Cannibal and a Shadowhunter after 30 s), and it died. The Mossflayer Scout's script runs for help 4 s into every fight
(an in-combat timer, not its health), so its helper comes for sure; the count gave the helper of any creature that
runs for help a share (a fifth to a third, by the bot's class), as for one that runs when nearly dead. A creature
whose flee for assist is on a timer of the fight or at half its health or more (`WorldIndex::FleesForHelpEarly`) now
counts its helper and what stands with it in full, in the check before a pull and in the spot verdict (`.ga admin
spot` says "runs for help early in a fight"). And a pull that brought two or more foes than it expected, when the bot
lived, sets the place aside for 20 min (until its next level): its count does not hold there, and the next pull there
would be counted the same way. Line: `sets the place of its pull aside for 20 min: it expected N foes and N came`.

- **A bot** (60) had ground Dust Stormers in The Crystal Vale of Silithus and entered the world there after a restart.
  Every route out began over the node of Hive'Ashi (an elite on it: level 68 on the danger map) or led through the
  Twilight camp (`around every group`, `without a look at groups` in `.ga admin route`); eight walks were refused in a
  minute and it went home by hearthstone. The straight line to Cenarion Hold (1267 yd) passes nothing above level 59.
  When the walk gate refuses a route (creatures far above the bot, a group it cannot take, a camp, a place it has set
  aside) and the path finder has a straight way there, asked hop by hop, at most 1.6 times the straight line plus 100
  yd, that the gate lets through, the bot takes that way (`StraightWayIsSafe`, once a task; the objectives' rule for a
  way far around asks the same). Line: `takes the straight way to .. (..): the road map's way (..) passes ..; the path
  finder has one of N yd (N yd straight) past nothing it may not pass`.
- **Bot A and bot B** chose grind spots on the rock beside Light's Hope (a Noxious Plaguebat and a Carrion Grub are
  spawned on its top, which the navmesh does not cover): every walk there was refused, each bot set the spot aside for
  20 min, and the next one chose it. A grind spot needs walkable ground at its spawn, or water
  (`GroundGuard::HasGroundAt` in `PlanGrind`).

- **Bot A** (26), after the lift ride of the round, travelled after its leader bot B (29) from Ghostlands by the Orb
  of Translocation and the Thundercaller to Orgrimmar; from there its travel to Whitereach Post was refused ("2
  level-28 creatures stand together on the safest way; no flight: the walk from the landing passes a group it cannot
  take"), and it was put beside its leader 6993 yd away (`Squads.CatchUpFallback`). Its leader had walked that way.
  Now the member flies to the flight master of its side nearest to its leader (Freewind Post) and waits there, and its
  leader comes to fetch it (Catching up, above); the teleport is left for when that finds nothing either. Found with
  it: the commit of the lift ride had broken the chain of the rejoin's rules, so a far member's failed way did not end
  its walk ("finds no way" once a tick until it was put beside its leader); the chain is whole again.
- **A bot** (60) kept away from the Crimson Courier (level 60 elite) on its round through the Eastern Plaguelands and
  waited 66 yd from it; a Crimson Bodyguard (level 57 elite, worth 66 by its health and damage: 3 and 3.75 times an
  ordinary creature's) attacked it there. The bodyguards walk rounds of their own (no formation), so they are not
  where the courier is. A creature strong by its worth was never fought once it caught a bot on a keep-away: the bot
  ran at 100 % health and died on the run 29 s later. The log of the week: of the runs from one bodyguard one died,
  one could not shake it off after 36 s and won the fight then (lowest 50 %), one got away after 27 s; the fights
  stayed in were won (one against four, lowest 29 %). One elite on the bot that is strong only by its worth (not by
  its level, not a rare elite or a boss: `StrongByLevel`) is now judged by the fight's own numbers (`ShouldLeave`,
  stay or run), in the keep- away it was caught on, in the run's look every two seconds and in the main rule. And a
  death on a run from a creature the bot had not fought (a keep-away it was caught on, a strong creature near) teaches
  the kind's cost nothing: the bot had "learned" that a bodyguard costs it 150 %, and would only have run from them
  (`BotRuntime::runDeathUnfoughtAt`).
- **Bot A** walked back to its quest partner bot B, who had gone to Undercity on an errand; when the pair parted the
  walk ended with "is back beside its squad leader ?". That line now comes only when the member is back with its
  leader; the task's own line ("the quest partners parted") says why the walk ended.

*A bot (60, druid) died in Silithus at (-6428, 241). Not its grind spot: it was grinding Dredge Strikers when it made
a detour of 93 yd for a Sungrass at (-6385, 220), in the middle of the Twilight Base Camp (a Twilight Master 14 yd
from the node, Overlords and Avengers of level 58 to 61 at 30, 31, 39 and 45 yd, eleven more within 80). The camp rule
did not see a camp there (its creatures stand 30 to 40 yd apart, not in pairs) and the guarded-place verdict counted
only two within 30 yd, and the detour asked neither its straight way nor the camp at all, as the gather rounds do. On
its way the druid went around two Overlords, then fought two Avengers (35 s, 97 % to 84 %), and when a third came it
left the fight at 78 % by the count of foes (`Escape.MaxFoes` 3: three foes at once are left at once, whatever the
health) the way it came, through the camp, and died on the run 17 s later; the spirit healer stood in a place it keeps
away from, so it went home. Built: a node among four or more creatures that would attack the bot within 45 yd (down to
eight levels below it), three of the strongest of which its fights do not allow, gets no detour and no gather round
(`OrderService::NodeAmongMany`), and the detour asks what the gather round asks: a camp it cannot take at the node or
on the straight way, a place it keeps away from on it, creatures on it the walk gate refuses. The run itself was the
rule; no change.

Bot A "gives that up" at (-4638, -1792, -32) and (-4629, -1816, 53): no fight, the other caller ("keeps being
stopped"). It was a squad member: its leader bot B rode the lift of Freewind Post (the Mesa Elevator, Thousand
Needles) up and later down, and its follow steps after it ran straight into the cliff (110 to 250 yd through solid
ground), each refused, a line a minute until it was 250 yd behind and the catch-up teleported it. Now a member 8 yd or
more above or below its leader, 20 yd and more from it, with no way on foot to it walks to it along the road map, the
lift included, as a quest partner walks to its leader (`OrderService::UpdateSquad`, `StepPartnerMeet`; lines "has no
way on foot to its squad leader ...: it walks to it along the roads" and "is back beside its squad leader"); its
leader waits for it. No teleport (the owner: bots move like players). A walk that finds no way either gives up for two
minutes and the member follows as before. The older catch-up of a member 250 yd or more behind or on another map
travels now too ("Squads", "Catching up"). *Only near its leader*: the walk along the roads starts only within
`Squads.CatchUpYards` (250) of the leader; one farther off travels after it by the catch-up, with flights. And a rest
does not run the stuck clocks (`PauseStuck` while `StepRest` holds the bot, as in a fight): the member, without drink,
rested 112 s at the flight master and its travel ended "stuck" five seconds after the rest, before it flew. *The pause
never runs a clock past now*: a step's gap is at least 100 ms and can be longer than the time since the clock was set,
`UpdateStuck` took now minus that clock without a wrap, and with the rest's pause every bot whose task had begun
within its last step was "stuck" the second its rest ended (live, 19 in the quarter of an hour after the pause was
installed, about one a day before). `PauseStuck` moves a clock at most to now, and `UpdateStuck` starts a clock again
that stands ahead of now.

*A bot (60, enhancement shaman) was on a grind for Rotting Sludge in the Eastern Plaguelands when Living Decay
attacked it at the foot of the rock beside Light's Hope, and its AI then pulled the Noxious Plaguebat that hangs on
the rock's top, 8 yd above (no navmesh up there). For five minutes every chase step towards the bat was refused, and
every two seconds "fights something it cannot get to ... it gives that up": that only dropped the bot's target, the
bat stayed in the fight and mod-playerbots took it again at once. Then, after the module had ended a fight in which
nothing happened, a run got it onto the rock's slope (6 yd up, off the navmesh) and an 8 yd straight line on onto the
top; the rescue took it down. Three causes, three changes:
- *Up from a place without navmesh:* the ground guard refused a straight line onto ground without navmesh only from a
  start on the navmesh (`EndsOffTheNavmesh`), or for a step under 3 yd. Now any straight line that rises onto ground
  the navmesh does not cover is refused, wherever it starts (`GroundGuard::MayMove`, `climbsOffMesh`).
- *Giving up held for no time:* in a fight with every step refused and no way out, the creature is left alone as a foe
  that does not die (15 minutes, its spawn too), the fight is ended and the bot walks away from it
  (`OrderService::LeaveUnreachableFoe`, one line "cannot get to ... leaves that creature alone"). A melee bot that
  cannot get to its target has no victim (mod-playerbots' melee attack waits for the reach), and the bat that cannot
  reach the bot either regenerates in its place (the core's "cannot reach" state, its target at 100 % in the fight
  line) and attacks nobody; at each look the rule found nothing, only dropped the target and said nothing. It asks the
  AI's intended target and the creatures that have the bot on their threat list too now, and when it still finds none
  (or the bot is running) it says so once in half a minute ("cannot get to what it fights and lets go of its target:
  ...").
- *No pull of what cannot be reached:* a melee fighter does not pull a creature 4 yd or more above or below it when the
  path finder has no way to it (a straight line or nothing, or a path that ends more than 3 yd under or 5 yd beside
  it); the creature is left alone for 15 minutes (`Escape::CheckPull`, one path search per target). Not for a creature
  that flies (it comes down to whoever pulls it) or a bot that swims; a ranged fighter may still shoot it.

**Spawns under the ground**. A bot (60, warrior) worked "The Twilight Mystery" in Silithus for half an hour around one
Dust Stormer: every 30 s "does not cast Charge at Dust Stormer (-6740, 719, 5): the path finder has no walkable ground
there", twice "does not pull Dust Stormer: it stands 8 yd below it and no way on the ground leads to it", once "cannot
get to Dust Stormer ... on a level the path finder has no way to", a task "stuck" after 270 s with its walk not
getting on, 153 turns back in half an hour. That Dust Stormer's spawn (guid 46100) lies at height 4.9, 22 yd under the
sand (the terrain there 24-28, the navmesh 27): no player can get to it either. mod-playerbots picks it from above all
the same (its grind target asks for 5 yd of height and the line of sight, and the core's line of sight does not look
at the terrain), so the AI turned to it again at every look, and the pull check's answer for a creature it leaves
alone was `BotDriver::DropTarget`, which stops every movement: four times a second while the walk to the next spawn
went on. Two changes:
- A creature in the world moves with its next respawn or the next start.
- *Left alone without a standstill:* the pull check lets go of a creature it leaves alone with `BotDriver::LetGo`
  (the target and a chase, not the walk).

**Through a portal to its zone's side: the crossing hour**. A bot (15, undead) wrote Silverpine off in Undercity ("2
level-17 creatures stand together on the safest way"), picked Ghostlands for its 21 quests, took the Orb of
Translocation to Silvermoon and walked seven minutes to Ghostlands; the moment it arrived an errand of three hand-ins
outside its zone ("Return to Quinn" in Silverpine, 9000 yd) took it back through the Orb, and after a restart the same
again. A ship or zeppelin that takes a bot across sets its hour on that side; a portal or a teleporter players click
set nothing, so the errand rule saw three hand-ins and went. Now the arrival through a portal is such a crossing too
when it was for a hand-in (`errandCrossing`, its second leg allowed) or when the bot arrived on the side of its target
zone; the first portal of a longer way to its zone (Darnassus to Rut'theran for Darkshore) sets nothing.

*Bot A (60, druid healer) died in Lower Blackrock Spire at Shadow Hunter Vosh'gajin: the group (bot B the death knight
tank, bot C, bot D, bot E) pulled him ready, with the two Smolderthorn Shadow Priests that stood beside him, and 8 s
into his fight his SmartAI cast Hex on his victim (spell 16097: a polymorph, magic, 10 s; nobody of the group dispels
magic). The boss and both priests turned to the healer, whose heals had the most threat after the tank, and it died in
11 s beside the frog; the rescue rule knew only the tank as the one who takes a creature off a member. Now when the
tank is dead or crowd-controlled (confused, stunned, fleeing), another member of the group with a taunt it can cast
where it stands (Mocking Blow, which a warrior has in Battle Stance too, Dark Command, Hand of Reckoning, Taunt,
Growl) takes what attacks the healer off it, the boss first, else the boss from whichever member it went for
(`StepDungeonRescue`, a line "takes ... off ...: its tank ... cannot act"). And a route of the road map no longer ends
or begins at a ship's or zeppelin's node unless the walk's own end or start is within 45 yd of it
(`RoadMap::FindRoute`): a level-38 druid's walk to Jungle Stalkers 423 yd beyond Grom'gol took the route "... >
Gromgol Base Camp > Zeppelin (The Iron Eagle)", whose node stands 50 yd up beside the tower where the zeppelin stops;
the walk from it was judged through the air, the step up to it was refused at the tower's foot, and the task ended
"objective spot not reached". *Off a zeppelin at Orgrimmar's tower.* A bot that went ashore there stood in the air and
was rescued (bot F at 02:25, bot G at 02:00, eleven bots in two days, each "stands off the walkable ground" at (1318,
-4658, 74)): no friendly service stands within 250 yd of that tower, so the hop off the deck went to the zeppelin's
own stop, 8 yd above the platform, and the path finder's search for the navmesh's ground did not reach the platform
from there. The hop now takes the nearest ground of the navmesh within 25 yd of that point
(`DungeonNav::NearestOnMesh`), the old search after it. *The objective's item in a corpse it left.* A caster or a
hunter kills its target 20 to 35 yd away, auto loot takes a corpse only within `GuildAdventure.AutoLoot.Range` (10
yd), and the look at the spawn moved the bot on 3 s after the fight: the item of the objective stayed in the corpse.
Bot H (22, warlock) set "Consumed by Hatred" aside twice for "10 fights at Bristleback Hunter and its like without one
Bristleback Quilboar Tusk", a drop of 80 %; bot I (hunter) and bot J (shaman) the same at drops of 80 %. Now a corpse
of its own kill (or its group's) within 45 yd that holds the objective's item for it is walked to before anything else
of the objective, 12 s at most each (`StepObjectiveLoot`), and the objective's NewRpg status is set again after it
(the check that NewRpg left the quest waits meanwhile: the walk is a status of its own, and the first build ended the
task "NewRpg left the quest" a second after each fight).

*The owner's bot A (death knight tank) died in Lower Blackrock Spire with eleven Firebrand creatures on it: it pulled
a Firebrand Grunt carefully "to its group: 6 creatures" (those within 10 yd of it), and 14 came over 35 s, the last
whose homes lay 22 to 27 yd from the Grunt. Two causes. *The count:* every creature in a fight calls those within
`CreatureFamilyAssistanceRadius` (10 yd) of it that would assist it, at once and again every
`CreatureFamilyAssistancePeriod` (3 s) from wherever it is (`Creature::CallAssistance`,
`CanPeriodicallyCallForAssistance`), so a hall whose creatures stand within that reach of one another comes one after
the other; the Firebrand hall's spawns make chains of 8, 11 and 5 within 12 yd. The conductor's pack now follows the
chain (`StepDungeonWay`: every creature within the call's reach and 2 yd of a member that would assist it, 40 at most;
the line says "N of them by calls for help"), and the camp lies where no member of the chain is within that reach and
12 yd (at most 60 yd back). *Where the group stood:* the gate gathered the group where the tank stood, and the camp
lay 25 yd behind it; the pulled creature turned to the healer, who stood between the camp and the hall ("called off
(something else attacked it)" after 8.7 s), and the fight was 15 yd from the hall. Now the camp is chosen first and
kept for that creature (two minutes), the tank walks back to it and the group follows, and the gate gathers it there
before the pull. *A run from foes as fast as the bot.* Bot B (29, hunter) left two Needles Cougars at 66 % health
("used Disengage, Wing Clip") and died on the run 15 s later: cats run 14 % faster than a player, and the run's
estimate counted the foe at its heels for 8 s and the other for 2.5. A foe whose run speed is the bot's or more (and
that is not rooted or stunned) now counts at its back for 15 s each (`RunNeed`), so the bot stays and fights such foes
unless the run still costs less.

**The night of 2026-11-26: a target that did not die, a post of the other side**. *A nearly dead target that does not
die.* Bot A (18, rogue) pulled two Bristleback Hunters in the Barrens; one fled at 11 % for help, the Gouge that
stopped it came 14 yd from a Bristleback Water Seeker, two Seekers joined (Frost Nova, Poison), and the rogue died 28
s later with "its target at 20% health". The escape keeps a bot in a fight while its target is at 20 % or less (the
kill takes a foe out within seconds); a hunter that shoots from out of reach of a rogue held by a Frost Nova does not
die. That rule now holds only while the target keeps losing health: 6 s without a new low and the bot no longer
finishes it first ("no longer finishes .. first: it has stayed at N% health for 6 s"), and the fight's own estimate
decides. While the Frost Nova holds it the bot cannot run anyway (`CanRun`). *A post of the other side.* Bot B (40,
druid) walked from the Dreadmurk Shore to its hand-in at Brackenwall Village; the road map's way led past Sentry
Point, where seventeen Theramore Sentries (level 35-36) stand a few yards apart around Private Hendel. It was attacked
there by three, left the fight at 31 % and died on the run. Two things let the way through: a group counted for a
walker only from three creatures not more than three levels under it (the sentries are four and five under a
level-40), and the group was what stood within 18 yd of one point of the way (three), while the sentries call one
another through the whole post (`Creature::CallAssistance`, again every few seconds from wherever the one in the fight
is). Now (`RoadMap::CrowdAt`) creatures hostile to one side only (the other side's soldiers and guards) count as a
chain: every one within 12 yd of a counted one that is a friend of it, up to 40; and a group counts for a walker from
three creatures not more than three levels under it or from four not more than eight under it (`RoadMap::GroupCounts`,
used by the route search and every walk gate): four or more creatures five to eight levels below a bot cost it 43-46 %
of its health in the live fights, with nine deaths in 105. Camps of creatures hostile to everyone keep their count. In a
test the way from the Dreadmurk Shore to Brackenwall's flight master for a level-40 Horde walker went over Swamplight
Manor and Sentry Point ("biggest group 3 (up to level 36)") and goes past the spirit healer now (the post counts as a
group of 9, which it cannot take). Also from that night: the rule that a death to a group of
several kinds teaches each kind its share left the count at 54 % after bot B's death ("from now on it counts them
together as about 54% ... (it had reckoned 54%)"): a kind's note counts only from its second fight, so a first death
teaches it nothing. *No stand at the quest area while the one target
is dead.* Bot C (40) stood 263 s at "the quest area" of "Tiger Mastery" (its Paw drops from Sin'Dall alone, one spawn,
a respawn of 300 s) and bot D 240 s at the area of "Khan Dez'hepah": the creature's spawn was down ("sees nothing ...
within 45 yd: on to the next spawn" set it aside), no spawn was left to choose, and the planner fell back to the
quest's POI, where nothing happened until the rule for a quest area that gets nowhere ended the task. A kill or item
objective whose target has spawns in the zone (on the bot's map, within the reach of quest NPCs) does not fall back to
its quest area any more: it waits for those spawns, and other work comes first. *The tank's taunt for what attacks the
healer.* the owner's bot E (60, druid healer) died in the Firebrand hall of Lower Blackrock Spire at 04:32, eleven
seconds after two Firebrand Grunts came onto it beside a Firebrand Invoker that cast at it; the death knight tank had
four on itself and the Invoker as its target, and the rescue's line read "3 damage dealers turned to it" without the
tank. The taunt of the rescue went only to the first creature on another member and only when it was not the tank's
target already, so the Invoker, which the tank "attacked" from 23 yd while it cast at the healer, was never taunted,
and the Grunts behind it neither. The taunt now goes to the first creature on another member that the tank's taunt
reaches (range and sight), the healer's first, whether or not it is the tank's target.

*A walk-in whose way goes round.* the owner's bot A (60, death knight, the tank of a Lower Blackrock Spire run) walked
into a Smolderthorn Berserker at 05:01:50 ("2 creatures with it"), 35 yd away and out of its sight; the navmesh's way
there led round a corner past Bloodaxe Evokers, which came with the Berserkers: "6 foes at once (Bloodaxe Evoker level
59)", dead 18 s later "during travel" (the walk-in's own walk). The conductor chose the Berserker as the creature in
its sight on the way, but its way was more than twice the straight line. `GoForWalkIn` now leaves out a creature more
than 15 yd away whose way on the navmesh is longer than 1.5 times the straight line plus 10 yd (at least 40 yd): "does
not walk into ..: its way there is N yd for M yd straight; the group meets it on its way", and it is no walk-in for 30
s (the group's stretch walks the way and meets it there, with what stands on it in sight). With it: a walk-in at a
creature that is in a fight already came again each second (six lines in ten seconds for one Scarshield Legionnaire,
"18446744073709551615 creatures with it" when its pack was empty): one line and one count per creature in 20 s.
On the same run the tank stood a minute and a half "walking into" a Smolderthorn Witch Doctor 86 yd away and a floor
below, every second, its walk getting no nearer: the creature a camp pull had been chosen for is kept for two minutes
while the group goes back to the camp, without a look at where it is now, and the walk-in's hold lets go of one beyond
60 yd. A kept creature now counts only while it is still among what stands around the tank; else it is forgotten. *A
fight it loses without hurting anyone any more.* Bot B fought a Stormsnout to 42 % at "Egg Hunt" and then hurt nothing
for 60 s, a healing potion included, until the rule for a foe that does not die ended the fight at 39 % health; a
minute later it fought a Thunderhead (21) for 80 s, a second potion, and died, "its target at 100% health". The rule
for a foe that is not hurt at all (fifteen seconds) did not hold, since a foe had been hurt, and the 60 s of no
progress came too late. Now (`TrackFight`) a bot outside a group that has hurt none of its foes for 20 s and lost 20 %
of its health since the last foe it hurt (potions counted against it) has its fight ended as for a foe that does not
die (the creature and its spawn left alone 15 min, the task ended, a walk away), and the line names its target, its
distance and reach, whether it swings and faces it, and what holds its AI, so the next case shows why it did no damage
(the live log has no reason: the lizards fought normally in other fights). *A pull of one that brought three.* Bot C
(41, druid) pulled a Firemane Scout in Dustwallow Marsh ("its own pull (1 expected)"), two Firemane Ash Tails came and
it died with its target at 1 %. Not changed: the Scout and the Ash Tails stand 30 to 40 yd apart with no call for help
or flee script in their rows, and the live log has no `pull joiner` line (debug is off there); the cause is not known.

*A bot (32, paladin) fought a Highland Strider in Arathi, "its own pull (1 expected)"; two seconds later Fozruk (42)
and three seconds later Sleeby (40), Znort and Feeboz (39) were on it, and it died with Lay on Hands spent. The four
are a formation (Fozruk the leader, his companions assisting him) on a round of 235 waypoints across the Highlands,
and they are neutral (faction template 15, the "Creature" faction with no enemy group): they attack nobody by
themselves, so the pull check rightly did not count them. What drew them in was the bot's own Seal of Command (it
knows spell 20375 and had it on): in 3.3.5 each melee swing with it chains to up to two more creatures within 5 yd of
the target, and a chain, like every spell that hits enemies, hits neutral creatures too; the formation walked past the
Strider (Sleeby's last home 2 yd from where the Strider stood) and Fozruk's companions came with him. Now
(`Escape::StepSealOfCommand`, four times a second for characters the AI plays) a paladin in a fight takes its Seal of
Command off while a creature in no fight stands within 5 yd of it or 6 yd of its target ("takes its Seal of Command
off: Fozruk (level 42, neutral, 4 yd away) is in no fight and its swings would chain to it"), and mod-playerbots'
"seal of command" is not put on meanwhile (its list then takes the next seal, Righteousness); Consecration is not cast
while such a creature stands within 9 yd. `Escape::StrongBystanderWithin` (the mage's area spells, a step back) counts
neutral creatures as well. Not covered: the area attacks of the other classes (a warrior's Cleave or Thunder Clap, a
druid's Swipe, ...) beside a neutral pack. (Only for a creature beside a target the paladin swings at, within 10 yd of
it: in a test the seal came off for a Sand Skitterer 148 yd away that stood beside a victim as far off.)

*A walk-in refused again and again.* the owner's bot A (the tank of a Blackrock Depths Upper City run) "could not
pull" a Doomforge Craftsman to a camp and "did not walk into" it every 2 to 4 s, "its way there is 1065 yd for 38 yd
straight" (53 lines in a round). The careful pull had chosen the camp for the Craftsman before its pull failed, and
the blocker choice keeps a camp's creature for two minutes past every other rule, so the creature that GoForWalkIn had
just left out came back each tick: the camp chose it, the pull failed, the walk-in refused it. Now a failed pull gives
its camp up, the kept camp holds only a creature the pull and the walk-in have not left out, and a creature
GoForWalkIn leaves out for its way is no blocker for two minutes (`DungeonRun::wayRefused`), its line once in ten
minutes. *A rest in the sea with no place for it.* Bot B worked the naga of "Naga at the Zoram Strand" 12 yd under the
sea of Ashenvale; at 74 % health and 25 % mana it "needed a rest ... and found no dry ground within 150 yd: it does
not rest in the water and goes on", fought a Sea Witch down to 2 % mana with a potion, pulled the next at 4 % ("1
expected"), a Razortail came from 38 yd and it died with its target at 1 %, "under water for 99 s" (the death line's
note; it did not drown). Two causes: the rest's search for dry ground looked at its rings at the bot's own height, 12
yd under the beach, where the path finder finds no ground (it looks 5 yd up and down), and from under the surface the
path finder has no whole path at all; and with no place found the bot went on and pulled. Now (`Escape::FindRestSpot`)
a bot in the water looks at the ground under each spot of its rings, and a bot under the surface asks the path from
the surface above it and swims that way, up and along the surface ("went N yd ashore first (up and along the
surface)", `MoveSplinePath`); and while a rest is due and there is no place for it the check before a pull holds every
pull ("does not pull ..: it needs a rest (health N%, mana N%) and has no place to take one here; it waits for its
health and mana where it stands"), so it starts no fight until its health and mana are back above the leader's
thresholds. A creature that attacks it is fought as before. *A camp that walks towards the way.* Bot C worked the
Wastewander camps of Tanaris and set out for a Southsea pirate 498 yd away; 13 s later three were on it (a Wastewander
Shadow Mage, voidwalkers) at the mages' camp, and it died. Now (`NearestOnWay`, `WalkAbout`) a creature that walks
about at random counts as near as its walk about its home can bring it (up to 15 yd; a summoned minion with its
summoner's walk): for the look on the way, the circle of a walk around a camp and the leg to its point. *A fight that
ends beside a pack.* Bot D went around a Bloodsail camp of the Southern Savage Coast on its way to a hand-in, was
attacked by a warlock and its succubus, and chased the warlock when it ran for help towards three swashbucklers and a
warlock that stand together; it killed it and stood 7 yd from them when its fight ended. Five seconds later the four
were on it ("it would not live through the run") and it died. Now a fight that ends within the reach of creatures the
bot cannot take together (not in a fight, within their aggro range plus 10 yd, with what stands within the core's call
for help of them; the pack look's own measure) sends the bot back the way it came before anything else
(`Escape::BackOutAfterFight`, "backs out of the place after its fight, beside N creatures it cannot take together");
the task it was on ends as for a pack on its way. Not in a dungeon.

*A pack on its round coming at a bot that stands.* A bot ground in Thousand Needles and stood six seconds after a won
fight when Achellios the Banished (a level-31 rare on a waypoint round) and his three Galak Packhounds (his formation)
came along their round onto it: six foes in all, and it died. The look for a pack on the way looks only along a moving
bot's way. Now a bot that stands (out of a fight) also looks at creatures that walk a round, or with a formation
leader that does, whose next leg leads into their reach of it and nearer to it than they are now: with their formation
and what answers their call for help, a pack it cannot take together (the pack look's measure) sends it away as from a
pack on its way that walks (`Escape::FindPackComing`, "keeps away from N creatures that come at it on their round that
it cannot take together"); the task waits for them to pass.

*A shaman's Fire Nova beside neutral creatures.* A bot pulled one creature in the Barrens ("1 expected") while the
herd of four kodos of the Field of Giants walked past it; two seconds later all four were on it and it died. Kodos are
neutral (faction 7, which has no reputation: the core lets a player hit them) and attack nobody by themselves, so the
pull check rightly left them out; but they walk as one formation (`creature_formations`, group AI 515: the others
engage what one fights), and mod-playerbots' enhancement shaman casts Fire Nova whenever its foe is in melee: the
flames burst from its fire totem (10 yd, spell 8349) and hit neutral creatures as any area spell does. Now Fire Nova
is not cast while a creature in no fight stands within 12 yd of the shaman's fire totem (the radius and the creature's
size; `GuildFireNovaAction` in `BotDriver::GuardConsumables`, `Escape::BystanderWithin`, the same search as the mage's
area spells without their strength limit; "does not cast Fire Nova: Barrens Kodo (level 20, neutral) stands 8 yd from
its Searing Totem III and is in no fight").

*A patrol's formation on a rest's road.* A bot won a fight in Thousand Needles at 52 % health, took a bandage and
rested 23 yd away ("1 hostile creatures near, 0 there"); seven seconds later a Pesterhide Snarler and Steelsnap were
on it, and it died. Steelsnap (level 30) walks a round of 94 points with two Snarlers that have no path of their own
(`creature_formations`, group AI 514: they follow him), and the risk model's packs on a round (`PatrolPacks`) knew
only patrols with paths of their own (the Crimson Courier and his bodyguards). Now a patrol's formation members walk
with it in that count (`sFormationMgr->CreatureGroupMembers`; a rare member is left out), so a formation on its round
that the bot cannot take together is "too strong for it" for spots (the spot verdict) and for a rest's quiet place
(`Risk::OnStrongRoad`: 40 yd off its road). The look for a pack coming at a bot that stands (above) also covers a
rest.

*No forge in a town of the other side.* A bot caught up on its Mining in Duskwood and walked 1500 yd to the forge of
Goldshire to smelt ("it leads through a town of the other side"); every travel out of the town was then refused for
the town it stood in, and it went home by hearthstone. A travel to an anvil or forge (`PlanFocusTrip`) had no way gate
of its own and the town rule of `WalkTo` counted every travel as one with a gate. Now `PlanFocusTrip` leaves out a
place in a town of the other side (`RoadMap::InHostileTown`), and the walk to an anvil or forge and the walk to a
waiting squad member are held to the town rule of `WalkTo` like the walks without a gate.

*A straight way past a town of the other side.* A bot stood among creatures at Raynewood Retreat in Ashenvale with
nothing to do and was sent 351 yd out to the spirit healer of Nightsong Woods; the path finder walks straight there,
but the road map's way (1491 yd over The Shady Nook) led past five Ashenvale Sentinels 75 yd beside the healer, the
town rule refused the walk, and two such ends sent it home by hearthstone. Now, when the road map's way leads through
a town of the other side and the straight line does not, the path finder's way hop by hop (`ChainReaches`, at most 1.6
times the straight line plus 100 yd) is walked instead ("takes the straight way to (x, y) (travel): the road map's way
(...) leads through a town of the other side; the path finder has one of N yd past it").

*An objective far around by road, near on the navmesh.* A bot at Ghost Walker Post in Desolace had the Hatefury satyrs
of "Befouled by Satyr" 1260 yd off and 7000 yd by the roads; the path finder's straight way hop by hop (148 polygons a
hop, the grids loaded around the bot) had none, so the spawns were left as too far around three times in a row, the
quest set aside, the zone written off twice and the bot sent home by hearthstone. `tools/navpath` on the whole navmesh
walks there in 1375 yd. Now the rule for an objective far around asks the open world's navmesh (`DungeonNav`) after
the path finder, once per task: a way of at most 1.6 times the straight line plus 100 yd (4000 yd at most) whose own
legs the walk gate lets through (what lives on them, a group, a camp, a place set aside, as for a straight way) is
walked along the navmesh ("takes the navmesh's way to ... for quest ...: N yd (M yd straight), the road map's (...) is
L yd"; else "does not take the navmesh's way ...: it passes ..."). For a level-31 test character at the same place the
way is 1346 yd, refused for what lives on it, as the straight line was.

*A grind spot behind a camp.* A bot kept away from Zaeldarr the Outcast's pack of Mossflayers in the Eastern
Plaguelands, was given a Putrid Gargoyle 319 yd off as its next grind spot, walked into the Mossflayer camp and died
there with three on it and no way out. A grind spot whose straight way leads through the middle of a camp the bot
cannot take is now left out (`PlanGrind`, `Risk::EntersCamp`, the last 40 yd the spot's own matter; not for a bot that
stands at a camp). Open: that camp is of level 53 to 55, so for a level-60 bot it is "too far below it to count" by
level (camps hold up to three levels above their creatures), although a Mossflayer costs the bot 33 % of its strength
alone; a camp judged by the kinds' costs a bot has learned would catch it.

*The hearthstone for nothing safe, in one zone.* A bot found nothing in Thousand Needles it could safely get to,
travelled to Ashenvale, found nothing there 13 minutes later, and the rule "the second time within half an hour" sent
it home by hearthstone, to Freewind Post in Thousand Needles. The two times now count only in the same zone.

*The surface walk along the navmesh's corners.* A bot led the group of his Blackrock Depths Upper City run (a run
until it is stopped, begun anew after every restart of the round) and stood an hour, from 08:57 to 11:05 in bursts, at
the top of the East Garrison's stair at (597, -64, -52) on its way to the Emperor: "starts travel", the step to its
next point of the navmesh's way (640, -128, -46), 77 yd on, refused as "shortcut + no path" (the core's path finder
had no polygon there, as in Lower Blackrock Spire on 2026-11-25), "travels and stands ... gives that up", "ends travel
after 17 s: stuck", every 17 s, until the boss clock passed the Emperor over. The surface walk that answers such a
refusal (`ViaDungeonPath`) walked the straight line to the next point over the navmesh's surface, and from there that
line clips the side of the stair 4 yd out (the navmesh's way bends round it: `tools/navpath` gives 79 yd over corners
at (598.9, -67.7) and (600.5, -71.5)), so `moveAlongSurface` stopped there and the walk was not taken; from 6 yd
beside it, at 02:09, the same line had gone through. When the straight line stops short, the surface is now walked leg
by leg along the corners of the navmesh's own way to the point (`DungeonNav::FindWay`, `SurfaceLine` per leg).

*A pulled creature's formation.* A bot died in Arathi to Fozruk (a neutral level-42 ogre) and Sleeby, Znort and
Feeboz, the three companions of his formation on their round through the Highlands: its own pull of one of them, "1
expected", brought all four in the same second ("pull joiner ... after 0 s"). The core makes the members of a
formation engage with the one that engages when its row in `creature_formations` says so (`CreatureGroup::
MemberEngagingTarget`: the leader's row needs "members assist the leader", a member's row "the leader assists its
members"; Fozruk's companions have 515, so a pull of any of them brings all four, neutral or not). The pull check
counted creatures that answer a call for help and creatures whose aggro reaches the way, neither of which neutral
formation members are; it now counts every member such a row brings, of the target and of every sure joiner. With it,
a hunter's Multi-Shot, Volley and Explosive Trap are not cast while a creature in no fight stands in their reach.

*A quest item inside a clam.* A bot stood 338 s at "the quest area" of the Zesty Clam Meat of "Clamlette Surprise" in
Tanaris until NewRpg gave up. The meat comes only from opening a Big-mouth Clam, whose use spell (58165) hands out
`spell_loot_template` loot, and the clam drops from 94 kinds of creature (up to 53 %); the item source index knew
containers by `item_loot_template` only, so the meat had no source. Items whose use spell has loot of its own now
count as containers of what that loot holds (`WorldIndex::IndexItemSources`), for the source index only: LootService
opens such a clam when it is looted, so they are not quest containers.

*A bot took the straight way to the Syndicate Highwaymen of "Foul Magics" in Arathi (the road map's way led round by
Hammerfall and Witherbark Village): 877 yd from (-986, -2987, 61) to (-894, -2115, 46). Its own steps found "no path
... path type 0xa, 2 points" three times, the walk ended "no way", and that end counted against the spot for the whole
guild: the third such end within a day, so the guild left the camp alone for 24 h; the same a minute later for a
second camp 640 yd off, then the quest waited a quarter of an hour. Before a walk's own steps are given up as "no
way", the whole navmesh is asked once per task in the open world (`WalkTo`, the own steps' fail rule): with a way of
up to 4000 yd the bot walks it as an open way (`task.openWay`, `ViaDungeonPath`), with a line `finds no path with the
path finder ... the navmesh has a way of N yd there`. With it: the danger map leaves out spawns that stand there only
during a holiday (`game_event_creature`: the Flame Eaters of the Midsummer fires, level 42-60), as `WorldIndex` does
for everything else (`RoadMap::IndexHostiles`); the look-out still sees what stands there while the holiday runs. (the
bot's refused flight walk at Apocryphan's Rest was the Siege Golems, rank 2 of level 40, counted nine levels higher as
elites: as built.)

*A navmesh walk that ended at its first refused step.* The walk along the whole navmesh's way to a target on another
level (the round of the Grimtotem mesas) was set aside at its first refused step: the refusal reaction asked
`SetAsideOtherLevel` again, which had tried the navmesh once already and went on to the road node and then to "set
aside", 6 to 19 s after "the navmesh has a way of 255 yd there, and it walks that way" (bot A and bot B at Apothecary
Zinge in the Undercity's Apothecarium, 27 yd below the ring they stood on, 2026-11-26 01:21 and 03:42; the third such
end of the day made the guild leave Zinge alone for 24 h). While the bot walks the navmesh's way, four refused steps
are let pass, and the walk's next leg goes along the navmesh's surface (`ViaDungeonPath`'s refusal rule, which did not
see the refusal because the reaction had taken it: `BotTask::navRefusedAt`).

*Dives.* The swim's last stretch went from the surface to the target's depth in one slanting line, which runs through
the rock where the floor rises between them. A landing more than 3 yd under the surface now gets a point over it at
the surface first, and the swim goes straight down from there (`StepSwim`); its legs are measured in three dimensions
(a leg straight down has no 2D length). A fight on the way holds the leg's clock (bot A gave a swim up five seconds
after a fight of 24 s, "gets no nearer"). An objective's spot within sight is NewRpg's to walk to, and the swim looks
only in the planner's walks: when a refused step arms the swim, the planner takes the objective's walk over until
within 8 yd (a crawler 15 yd down behind a rock, 41 yd away, was set aside at the next refusal without a look). The
objective's look around ("sees nothing of quest .. within 45 yd: on to the next spawn") reaches as far up or down as
the spot lies, up to 60 yd more (a bot over a crawler 47 yd down saw nothing within 45 yd). *A flight at the master.*
A flight asked for after the way on foot was refused is judged at the master as it was then (`TryFlight(..,
afterRefusal)`: the walks to the master and from the landing do not count against it); bot B walked 14 yd to Gringer
in Booty Bay for Grom'gol, was turned down there for "the walks are most of the way" and walked into the country its
way had been refused for. *The journey gap.* A journey that ended before its flight (`BotTask::flew` stays false) does
not hold the next one back: its five-minute gap made seven tasks of bot B in Stranglethorn Vale end "no flight: it has
just flown for another task" within 16 s, and the zone was written off for six hours.

*Up from a detour under water.* A long walk that begins under water goes up to the surface first; that look was
latched for the whole task when the task began ashore. Bot A (60) mined an Iron Deposit 58 yd down in Faldir's Cove on
a detour of its vendor walk, and every step on ran through the rock of the cove, refused for a minute and a half until
the vendor was given up. The look now runs whenever the bot is under water (`WalkTo`), and only a destination down
there too latches it. *Across the sea when nothing is left on its side.* A bot that found nothing to do where it
stands goes for the zone on its side with the most quests, however few; with none left there it now crosses for a zone
worth a move (three quests, not the eight of an ordinary crossing; the hour after a landing and the zones it found
empty from where it stood still hold). Bot B (30, Horde) counted 0 in every zone of the Eastern Kingdoms but
Stranglethorn Vale's 1, whose way was refused, went home by hearthstone and ground on with Thousand Needles at 5
across the sea.

*A forge within reach by its walk.* A place to craft looked for within a reach (a hub's 200 yd, the 1500 yd of
smelting on a Mining catch-up) is taken only when its walk (`WalkLength`: the road map's route, else the path
finder's) is at most one and a half times that reach. A bot (33), catching its Mining up in Desolace, set out for the
forge of Shadowprey Village 1410 yd away as the crow flies, a route of 5077 yd round the centaurs' land, walked eight
minutes and gave it up for a pack on its way.

*The second check now counts only when it comes at least five minutes after the first and within 300 yd of where the
first was made: a bot that moved on is not boxed in, and two checks a minute apart say the same thing; a check too
soon from the same place leaves the first standing. *Why so often.* The refused walks of those bots that day: 376 for
a group on the way (pairs one to three levels above the bot 146 of them, trios at its level 33), 147 for a camp (all
but 13 at the bot's level or below), 138 far around, 110 for a level, 89 for a town of the other side, 67 for a place
set aside. The groups are judged with the bot's own fight costs, every level above the bot multiplying a foe's cost by
`CostPerLevelAbove`, 1.3, which nothing had measured. Over 15,000 single fights the bots below level 60 won from
2026-11-20 to 26, each bot against its own fights at its level (health and half the mana), one level above cost 1.20,
two 1.44, three 1.61 to 1.70: 1.2 a level (three below 0.70, two 0.78, one 0.89; `CostPerLevelBelow` stays 0.92).
Pairs two levels above cost 2.28 single fights at the bot's level on average and 3.81 in their worst tenth, and none
of 119 was lost; the model with 1.3 made them 4.2, with 1.2 3.6. `CostPerLevelAbove` is 1.2 now; what an elite's or a
rare's health and damage are worth in levels (`ThreatLevelOf`, `EliteMultiplier`) keeps the old 1.3
(`StrengthPerLevel`). Trios at the bot's level are left as they are: 20 of 57 such fights were left or lost. Camps
too: they are trios and more at the bot's level.

*Bot A (33, a cat druid) walked to Khan Dez'hepah (35) of "Khan Dez'hepah" in Desolace, got off its mount 55 yd before
him and saw "nothing of quest 1365 within 45 yd": the look at an objective's creatures begins once the bot is within
60 yd of the spawn (`SightDistance`) and reached 45 yd from the bot. The task ended, the next one (Hatefury Betrayers,
534 yd east) led straight through Khan's place, and 6 s later the bot fought Khan, his Kolkar Destroyer (22 yd west of
him) and a Kolkar Battle Lord and died. The look now reaches the spawn and 15 yd beyond it (80 yd at most) and as far
up or down as before. *A hearthstone that waits.* Bot B (42, priest) found nothing in Tanaris it can safely get to
from Wavestrider Beach twice, 15 min apart, used its hearthstone to Gadgetzan, 1300 yd off in the same zone, and a
second later picked Feralas, a flight from Gadgetzan it could have walked to. The second such look no longer uses the
stone at once: it waits three minutes, and the stone is used only when the bot then still stands within 300 yd of the
place, between two tasks and out of a fight (`BotRuntime::nothingSafeHearthAt`, at the top of `RunAdventure`). *The
navmesh's way judged.* Bot C (49) stood on a cliff above the Southsea pirates' cove in Tanaris; its routes to
Gadgetzan's flight master began with a guessed first step, so it asked the whole navmesh and took its way, four times
in a minute, and each time the look for packs ended it at once: "its way led into the middle of their camp" (32
creatures). Then "the place holds it" and the hearthstone. The navmesh's way is the shortest and knows no creatures.
Every place that takes it now judges its legs first as the straight way of an objective is judged
(`OrderService::NavWayIsSafe`: danger, a group it cannot take, the middle of a camp it cannot take, a place set
aside), and a way that does not do is not taken (`... the navmesh's way (N yd) does not do: ...`). At a camp's edge
only the first 60 yd are let pass (the way out); before, a bot at a camp's edge had its whole navmesh way let pass. *A
target four levels up.* Bot D (31, shaman) pulled a Sparkleshell Snapper of level 35 among the tortoises of "Hardened
Shells" in Thousand Needles: the estimate said "1 expected" and a cost it could afford, a Crystalhide and a Reaver
came, and it died. The spot verdict leaves a target four or more levels above the bot alone (`Risk.MaxFoeLevelAbove`),
but the AI turns to whatever stands among the quest's targets, and the check before a pull judged only the cost. A
target whose strength (its level, an elite's by its health and damage) is four or more levels above the bot is not
pulled now, whatever the estimate says, and no rest is waited for it (`does not pull ...: it is 4 or more levels above
it`). *A copy of what it wears, put on every minute.* Bot E (50, shaman) carried five Franciscas (main hand only)
beside the one it wore; the module's look for an upgrade beside an older copy of its kind
(`StorageSupply::WearBagDuplicates`) put one of them on in place of the one it wore every minute, 573 times in a day,
bot F 144 times, and once in place of an Axe of Rin'ji (53) it had just taken out of the guild storage:
mod-playerbots' upgrade check compares a piece with the weakest place of its kind (the off hand), and the place it
goes to may hold a copy of it or a better piece. `PutOnThisOne` puts nothing in place of what scores as much or more
there, and a one-hand weapon of a bot that holds two goes in place of the one that scores less. *An island.* Bot A
(34) was given the hand-in of "Claim Rackmore's Treasure!" at Rackmore's Chest on Ranazjar Isle, 680-850 yd off
Desolace's coast; its travel ended "stuck" at once, twice, and the errand was given up for half an hour, again and
again: the swim to a target is armed only by a step the ground check refused, and a walk that never starts refuses
none. A walk with no route and no whole way of the path finder looks for the swim first, once per task
(`OrderService::WalkTo`). *The guild leader's consumables.* the owner watched his leader through a Dire Maul West run:
its four bots used their elixirs and scrolls inside, bot G nothing. The leader's character was played by hand at the
start (or not yet in the world), so it was not among the members that got their round; once the AI plays it, it is. A
member that is in the group and had no round of the run's consumables yet gets it then (`DungeonRun::suppliesGiven`).
*A caster that turns to the healer while the tank pulls it back.* Bot H taunted a Petrified Treant to a camp 65 yd
back ("casters among them"); the Treant stood and cast at the priest, and the group stood 16 s "too far away" before
the tank went to it. A careful pull whose creature, on the way back or while the tank waits, turns to somebody else
ends at once and the tank goes to it (`Escape::StepPull`: `the creature turned to <name>, the bot goes to it`). *A run
from casters and nets.* Bot E (50, shaman) had a hand-in at the Bloodsail Correspondence in the middle of the pirates'
camp on the Wild Shore, an errand across the sea from Tanaris: the errand judged the ender's place only when it lies
on the bot's own map. At the camp's edge three Bloodsail of level 40 were on it; it left the fight at 87 % health and
died on the run 36 s later: two Bloodsail Mages cast Fireball at its back every four to six seconds, a Raider's Net
held it. The run's estimate counted a foe that cannot keep up for its first seconds only. A kind whose script casts a
damage spell of 20 yd's reach or more every eight seconds or less, or a spell that roots, counts for the whole run
like a foe as fast as the bot (`WorldIndex::HoldsARunner`, in `RunNeed`), so the bot stays and fights where the run
would not save it; and an errand's ender is judged on any map (`OrderService::FindErrand`). The conductor's rules for
the members (the slots on the tank's trail, the walk to the tank, the catch-up, out of traps, the rescue runs, the
spread, the stomach and the twins' sides) asked `GuildBotHolder::IsAIDriven`, which is true only for a guild bot on
its home session: the leader's character in watch mode is played by the AI on its owner's client session, so the
conductor left it out and only mod-playerbots' follow moved it. They ask `IsAIPlayed` now (a guild bot or a watched
character), and so do the look for ground effects and the Starfall rule. Read on the live log: the run began anew at
18:13:46 with its four bots, which stood among creatures and were taken to the entrance; the owner's login put bot G
into the world two seconds later where it had stood with them, 243 yd from the entrance, and the AI played it (watch
on login). Then the tank, waiting for it, walked 243 yd straight back to it, and the member walked the navmesh's way
to the tank: both through Petrified Guardians and Treants nobody had fought. Now:
- a member that comes into the world within a minute and a half of its login after its run had begun, more than 60 yd
  from its leader inside the same instance, is put beside the leader once, as the members are when a run begins with
  its group apart (`came into the world inside ... after its group's run had begun`);
- a member of a dungeon group 40 yd or more from its leader whose navmesh way back passes a hostile creature in no fight (within
  its aggro range and 4 yd, 6 yd up or down; one the leader stands that near to does not count) does not walk it: it
  holds where it is (its movement stopped and its AI held, `RunSquadMember`) and its leader comes back for it along the way, the tank first, as for a member with no way up
  (`waits where it is ...: its way to ... passes ..., which is in no fight; its group comes back for it`, the leader's
  `goes back to ...: ... would pass ... on its way`); the way is looked at again every 10 s, and after two and a half
  minutes the member walks as before;
- the waiting leader's walk to its member is for the open world only (in a dungeon creatures stand near wherever a
  group waits, and the run has its own rules for a member behind). *Two foes at once, by class (option A).* The
  estimate counted two foes of the bot's level as 2.5 single fights for every class (`Escape::OthersShare`: while the
  cheaper foe is killed, the other counts half a foe). The owner chose option A: each class learns from these fights
  what two foes really cost it. Now every fight against exactly two ordinary foes teaches the character what the
  second foe cost on top of two single fights, as a share of the cheaper one by what the character knew of each kind
  before the fight (a fight lost, or left by how it went, counts as costing all it had); its value is the mean of its
  first five such fights, then a running average, kept in `ga_bot_pair_share`. The share every estimate uses (the
  check before a pull, the spot verdict, `Risk::CanFight`, the look for a group on the way, the kind notes' own sums)
  is the mean of its class over the characters with three such fights or more, between 0 and 1.5
  (`Escape::OthersShareOf`, `Risk::PairShare`); 0.5 while no character of the class has three. The startup line `two
  foes at once, the share of a second foe by class: ...` names what each class has learned. *No hearthstone while it
  grinds.* A bot that grinds where it stands has work: the delayed hearthstone now waits while the bot has fought in
  the last three minutes (`BotRuntime::lastFightEndAt`, set when a fight ends), and after 15 minutes of such fights
  the pending stone is dropped. The stone of a bot boxed in waits the same way: a bot, a level-33 priest, ground the
  satyrs of Sargeron in Desolace at 30000 experience an hour for six minutes while its ways out were refused, and took
  its hearthstone a minute after its last fight. *Walks that stand still; a camp below a cliff.* The first now waits
  12 s (was 25). The cause of the second is not found yet: no moving flag was left set in any of the stalls looked at
  (a first guess), NewRpg's state was "go camp" with the idle movement, and in four of ten the AI was held for six to
  nine seconds more at the moment of the stall. So the stall line names NewRpg's state, the movement and the AI's
  state, and the AI's state names a pause of the module of 3 s or more by its place in the code (`BotDriver::PauseAI`
  keeps its caller's place: "held for N ms more (the module's pause of M ms from File.cpp:line)", else
  "mod-playerbots' own"); the next round's lines are to show who holds it. It does so now only for a spot within 20 yd
  of the bot's height, and the pack look takes the creatures beside such a spot in three dimensions.

*Why the walks stood: a creature let go of and picked again.* The stall lines of the next round said "rpg go camp,
movement 0" in 64 and the AI held in only 12, never by a pause of the module: NewRpg had the walk and the AI was free,
and the bot did not move. In 25 of them the bot had let go of a creature beside its way a few seconds before ("leaves
... alone on its way: nothing its work wants"; that line is written once per creature in ten minutes, so more of the
others were the same). mod-playerbots' grind target is the nearest creature within its aggro range and ten yards while
NewRpg walks, and its "attack anything" took it again at every look of the AI; the module's check before a pull let it
go four times a second, and each pick stopped the walk and put the AI into its combat engine for a moment. Now the
module puts its own "attack anything" into each bot's AI context (`GuildAttackAnythingAction`, as the drink and food
actions): it is not used for a creature the bot let go of in the last 30 s (`BotDriver::LetGo` notes it,
`BotDriver::IsLetGo`), so mod-playerbots leaves it alone and NewRpg walks on. A grind and a quest's creatures are not
let go of, so nothing they fight changes.

*Loot beside the way held for twice in vain.* Bot A and bot B (35, 37) got off their mounts again and again for a Food
Crate of Nesingwary's camp in Stranglethorn that mod-playerbots did not loot: the hold of 30 s, then mod-playerbots'
own short retry delay, then the next look brought it back; bot A's travel ended "stuck" 86 yd from where it began. An
object it held for and did not loot (the object still there to loot when the hold ended) is left alone for a quarter
of an hour the next time it comes up within ten minutes, and at once after a hold that ran its 30 s
(`BotRuntime::lootIgnored`); the line "leaves <object> beside its way ... alone for 15 min: it held for it before and
did not loot it".

*A helper the core counts and the module did not (a bot).* The bot, a level-60 warrior grinding in the Eastern
Plaguelands, pulled a pair of Shadowmages ("2 expected"); 18 s in a third Shadowmage came from 31 yd and a Crypt
Slayer from 36 yd, and it died. A Shadowmage runs for help below 15 % health (its script), and the core looks from the
runner itself and counts both creatures' sizes (`IsWithinDistInMap`: 30 yd and about 3 more); the check before a pull
looked 2D within 30 yd of the fight's middle without sizes. It looks now from the nearer of the fight's middle and the
runner's own place (a caster runs from where it stood casting), with both sizes; the same sizes count in the escape's
look at a runner's helper (`AddFetched`), in stopping a runner (`StepStopRunner`) and in the spot verdict (3 yd more).

*A dungeon group bigger than a party (Upper Blackrock Spire).* Blackrock Spire's map takes 15 characters (the run
window offers that many for Lower and Upper Blackrock Spire), and a party holds five. The owner's group of 15 for Upper
Blackrock Spire went in with the five of its leader's party; the other ten stayed outside: the core takes a character
into the instance of its party's leader, and the run could not put them into a full party. Its party is a raid group
now whenever the group has more than five characters, as for a raid (`KeepRaidGroup`, the wait for the raid group
before the leader goes in, `StepDungeonEnter`, and a squad member's join through `LeadsRaidRun`). And before the run's
teleport the squad's catch-up sent eight of the fifteen after their leader by ship from Silithus and Dustwallow while
the leader waited for those that caught up, two and a half minutes: a leader on its way to a dungeon run with the
run's teleport (`Dungeons.Teleport`) waits for nobody behind it and its members do not travel after it; the run takes
them in from wherever they are.

*A runner followed into other creatures (Again).* A bot (60, warrior) pulled a Shadowmage and a Dark Adept in the
Eastern Plaguelands; the Shadowmage runs at 15 % health (its script's "flee for assist", in fear when no helper is
within the core's 30 yd), the warrior followed it 41 yd across the field, a Diseased Flayer 8 yd from its way joined,
and the warrior died to the three. A melee character in the open world does not follow a foe of its fight that runs
away (in fear, or for help) where the runner stands within the aggro range (plus 6 yd) of a creature in no fight, nor
more than 18 yd from where the run began: it turns to another foe on it, or waits where it stands until the runner
comes back (`Escape::StepChaseRunner`, four times a second, the open world's version of the dungeon groups' rule). A
line per runner it lets go: `lets <creature> run and does not follow it: <who> stands where it runs to; it waits where
it stands`.

*A helper that walks about, and its voidwalker (a bot).* The bot pulled a Wastewander Shadow Mage in Tanaris as "2
expected" (the mage and its voidwalker); the mage ran for help at 15 % to another Shadow Mage 36 yd from the fight
that walks 5 yd, and that one came with its voidwalker. The pull check counts the helper of a runner with its walk (up
to 10 yd), and the helper's minions come with it (the minion of a creature answers no call for help, it follows its
owner); the spot verdict counts the helper's walk too.

*An open-world squad shares out no foes (bot A and bot B).* The two warriors (45 and 44) of a squad pulled Wastewander
camps as affordable for two: three foes stayed on the member and killed it, then the leader pulled "5 expected" and
died with the member at full health beside it. Foes stay on who pulled them or on who hit them first, and nobody of an
open-world squad takes them off another: in the pull check (`Escape::PullBudget`) the squad's partners count half
(`PullPartnerShare`), also for "one more guild character would make it affordable". The pull check is off in a dungeon
run (the tank holds the creatures there).

*The class's ratio for a kind: the middle one (a bot).* A kind a bot has fought fewer than twice is judged by what the
guild's characters of its class learned of it, as a share of each one's average. That was the mean, and one character
whose average sits at the floor (0.15) or who died to the kind once drew it up for every other: a level-53 shaman
judged two level-49 Felpaw Scavengers in Felwood at its class's mean of 1.95 (one shaman's note stood at 3.8 times its
floored average, the others at 0.9 and 1.3), kept away from them on its way four times in a minute and went home by
hearthstone, 13 km from Winterspring. It is the middle one now (`Risk::KindRatio`), and the bot's own single fight
with the kind counts beside it, half each (the bot's one Felpaw fight had cost it three quarters of its average).

*Pyroguard Emberseer's hall (Upper Blackrock Spire).* the owner's group of 15 rested 125 s in the Dragonspire Hall in front of
Emberseer's room, set off for the Blackrock Altar along a way of 208 yd, and 7 s later was put beside it: "no nearer to
object 175706 in a minute". Two causes. The minute of the walk to an object that wakes a boss is a wall clock (a group
that fights all the time never moved it), and it ran on through the group's rest; the clocks of that walk now stand
still while the group rests together (`groupRestBegan`). And the two doors to Emberseer stayed shut: the instance's
script opens them only when the Blackhand Dreadweavers, Summoners and Veterans within 15 yd of the hall's seven runes are
dead, and it counts them only after a player walked into area trigger 2046 at the hall's west entrance, which a client
reports and a bot has none to report. When a member the AI plays stands in a trigger of a short hand list the module
sends the report for it, once per run (`StepWayTriggers`, the line `walks into area trigger N in <dungeon>: reported as a
client does`); and the hall's rune guards hold Emberseer back like the conditions other bosses have (`clearFirst`, a hand
entry in `Dungeons::Load`): the group clears the hall first, the doors open by the instance's own rule, and it walks up
to the altar as players do. Not every scripted trigger of a dungeon is reported: the Ring of Law's starts the arena's
waves, Scarlet Monastery's sends Mograine to the player, Upper Blackrock Spire's stadium is the event of Rend's row.

*A dead character the AI plays accepts a resurrection somebody offers it at once, as a player clicks Accept
(`OrderService` dead step, before the dungeon run's own revival), with the line `accepts the resurrection <who> offers
it in a fight`; its run's revival clock starts anew.

*A way through Zul'Gurub's drops in a second.* Zul'Gurub's navmesh has 4997 parts and 53833 drops between them. While
the owner's raid had no way on foot to High Priestess Jeklik (her place is a part no drop reaches), every step of its
leader asked for that way, and each search looked at every drop for every drop it reached: about 600 ms of the world
thread, every second for two minutes (`the planner took 1052 ms in one world tick ... <bot> (travel) 1052.0 ms`, nine
such ticks in ten seconds). The drops are indexed by the part they leave (`MapNav::dropsFrom`), and a pair of parts no
drops joined is not searched again for a minute (`MapNav::failedPairs`; a drop is only ever taken out, never put
back).

*Thunder Bluff's Hunter Rise: a road point under the ramp, a pickup on foot.* A bot (44) went for the pickup of
"Deadmire" at Melor Stonehoof in Thunder Bluff from Dustwallow Marsh, 4451 yd away, and walked it (a route of 7646 yd,
twelve minutes) where its next travel flew back in 91 s: only travels and voyages looked for a flight. At the ramp up
to Hunter Rise the route's next point, (-1384, -48, 157), lay 3.3 yd under the ramp's surface (mod-playerbots recorded
its link so); the core's path to it ended short, the ground guard refused the climb ("it would climb 14 yd onto ground
from which no way leads back down": the walk back from a point under the ground finds no way), the bot left its route
and stood 14 minutes at the ramp's foot until the pickup was given up. Two changes: a point of a route goes onto the
ground of the map's navmesh nearest to it, 2 yd sideways and 5 yd up or down, when it lies more than a yard off it
(`NavmeshGroundNear`, PathProbe; the nearest ground, so a road under a bridge stays the road); and a pickup, hand-in,
vendor, trainer, objective, interaction, quest event or exploration whose spot is 2500 yd or more away looks once for
a flight when it begins (`StartJourney` with `longWay`; FindFlight weighs the walks to the flight master and from the
landing against the way on foot, and the five minutes between two journeys hold). The line reads `goes to ... by
flight: the way on foot from here is long`.

**Idle time, the night of 2026-11-27**. What was found and changed: *A new walk waited for the AI's last move.*
mod-playerbots' NewRpg walks with MoveTo, which sets the AI's next look to the time the move takes, up to
`Playerbots.MaxWaitForMove` (5 s); a place the planner gave right after a move (a new task's GoTo, DoQuest or Visit)
was looked at only after that wait (bot A stood 31 to 54 s of five minutes between the spawns of "Dream Dust in the
Swamp"). BotDriver wakes the AI (`SetNextCheckDelay(0)`, `WakeForNewWay`) when the place or the NPC changes and the
AI's wait is no longer than a move's (5.5 s), not in a fight, a cast, death or a hold of the module (`PauseAI`).
*Gather walks that a pack ended.* They did not count among the refused gather ways (three refusals pause gathering for
ten minutes), so a bot went for the next node behind the same camp at once (bot B at the Southern Savage Coast); they
count now, and the count goes back to 0 only when a node is reached. *The objective nudge.* A creature an objective
needs, in sight, that the AI does not attack is given to it after 10 s. *Where the rest of the standing is.* The
status line now ends its activity counters with `stood most while: hold 40 s, turn-in 12 s` (the tasks the bot stood
still with, the longest first; "waiting on purpose" for the planner's waits). *Skinned corpses an item wanted.* Bot C
(43, Skinning 306) worked "The Essence of Enmity" (Brogg's Totem on a slain Firemane dragonkin) 41 minutes in four
hours: 96 kills and 19 uses. Auto loot skinned each corpse, and the core removes a skinned corpse at its next update
(`Creature::AllLootRemovedFromCorpse`), so the totem had nothing to go on. An interaction that wants a corpse keeps
the corpses of its creatures from being skinned for 90 s from its last step (`QuestInteraction::KeepCorpses` /
`KeepsCorpse`, asked by auto loot on the map threads and by the gather detour). *A spawn in the rock beside a cave.*
Bot D (9) stood five minutes in the Burning Blade Coven: two Razormane Scout spawns of its objective lie in the rock
beside the cave, NewRpg walked to a spot that near itself and tried again every 31 s, each step refused (14 and 22 yd
through solid ground), and the rule that sets a target aside wants three refusals within 45 s; the objective's own "no
progress at this spawn" came after three minutes, then the second spawn, then the rescue. A refused step onto the
task's own spot within sight, with no way at all and no whole path there, sets the spot aside at the first refusal
(`cannot get to its spot ...`). *A hop onto a lift as it left.* Bot E (12) hopped onto the upper stop of Thunder
Bluff's Mesa Elevator as the platform went down and stood in the air over the shaft until a rescue. A bot over the
shaft with the platform gone hops back onto the landing (`stands over the shaft of the lift ...`). *A capped bot's
slow looks.* Bot F's steps at the level cap took 50 to 97 ms every quarter of an hour (the looks for the guild's
ammunition, consumables, materials and enchantments run in one step); a look of 20 ms or more now writes `looked for
... at the level cap for N ms`, so the next round names which.

**Idle time, the second look (2026-11-27, 02:09 on).** With the commit above the live status lines gave 26 s of every
five minutes standing with a walk to do (31 to 32 s before), 60 s in all, and the breakdown named where the rest is:
the grind, 19,446 s in 345 windows, the level-60 grinders of the Eastern Plaguelands 70 to 80 s each. *An empty grind
spot.* A spot with nothing left to fight was left after 20 s (`GrindIdleMs`), three or four times in five minutes (a
bot: a fight, 20 s, "nothing to fight at the spot"). It is left after 8 s now when nothing is left to loot within 30
yd (`BotDriver::HasLootTarget`; 20 s at most), a hunt for skins and a farm order keep the 20 s. *What holds the AI.*
*Slow navmesh ways.* A way on the whole navmesh that takes 50 ms or more writes a line with its ends and its caller
(`DungeonNav::FindWay`): the leader of the owner's Zul'Gurub raid had planner steps of a second every ten seconds for
twenty minutes with no route search counted.

**Idle time, the third look; openers that did not go out (2026-11-27, 03:20 on).** *Openers.* Of the careful pulls of
two days 75 ended "could not open on ..." and became a walk into the creature's sight or up to it. 50 of them were the
core's "line of sight" (38 Exorcisms of a paladin tank in Blackrock Depths): the place was chosen with the creature's
own `IsWithinLOS(x, y, z + 2)`, which adds the creature's height to the point as well, so a place behind a pillar or a
rock passed. The place is chosen as the core measures a player's cast now (from the caster's eyes to the creature's
hit sphere, `SightFrom`), and an opener the core refuses for the line of sight chooses its place anew from where the
creature stands, also to either side, twice at most (`has no line of sight to ... from where it stands: it pulls from
... instead`). 15 were a shaman's Lightning Bolt with the result OK four times in four seconds and never a hit (bot A,
46, then walked to its Sprite Darter for quest 3125, two Grimtotems came with it, and it died on the run). A bot sends
no movement opcodes, a flag of a direction can stay after its last spline ended, and the core cancels a spell with a
cast time at its first update when the caster "moves" (`Spell::update`); before an opener such flags go when no spline
is under way (`still had the movement flags 0x.. of a move that has ended: cleared before its opener on ...`), and a
creature that walks about can leave the bolt's range while it is cast from 28 yd, so an opener with a cast time is
cast from 7 yd further inside its range (never from inside the creature's sight); it waits up to 3 s for a creature
that walks to stand, and a cast whose creature walks out of its reach meanwhile is broken off and cast again (`breaks
off its opener on ...`, a debug line). During a warrior's Bladestorm the core refuses every other spell with "spell in
progress" (`PLAYER_ALLOW_ONLY_ABILITY`): the opener waits for it to end, 10 s after the pull began at most (a warrior
threw seven times into its last four seconds and walked into the bat's sight). Each walk of the creature is waited out
(3 s at most, for 20 s after the pull began), and a spell with a cast time that the core calls out of range steps 7 yd
inside its range (3 yd for an instant): a paladin cast its Exorcism ten times at a scorpid that wandered off. Under
`GuildAdventure.Debug` an opener that ended without a fight writes what the bot and the creature were doing (a thrown
weapon's projectile still in flight gives such a line too). *Processing.* At the level cap two to four miners switched
to the profession mode for the same Thorium Ore above the line and walked to a forge each; the guild's processing has
one maker at a time now (half an hour), and a walk to an anvil or forge only for a surplus of 100 casts (a warrior
walked 218 s to the forge of Aerie Peak for the 30 ore above the line). *Consumables.* An Elixir of Healing Power
(item level 61, a recipe of the Burning Crusade whose vial only Outland's vendors sell) sent a druid into the
profession mode; no consumable above the guild's highest level is made, and one whose material no vendor in reach
sells or whose place the bot does not get to is left out for an hour (`cannot make ... for the guild here`). *The
profession mode at the cap.* A bot at the level cap whose professions have nothing to do hands back to the autopilot
after 30 s (was two minutes, ten after a look among hostile creatures) and waits where it stands meanwhile (the druid
had walked 236 s to an inn in the Hinterlands). The cap's looks for the guild's jobs (ammunition, consumables,
processing, enchantments) wait their interval after the profession mode has handed back (a warrior was sent back into
it 2 s later for the same Dense Weightstone), and ammunition and consumables send a bot into it only below three
quarters of their stock (19 of 20 sent the warrior on a walk of 726 yd past camps to a quiet place for one
weightstone; the profession mode then makes the stock up). A consumable the cap's look sent a bot in for and the
profession mode did not raise in the storage is left out for an hour (`made no ... in the profession mode it was sent
into for it`), and a craft for the guild that does not start says why (`could not start ... for the guild: ...`): a
mage was sent in for Wizard Oil every quarter of an hour: its look asked for 5 casts, the mode for 20, and the
materials were there for fewer; the look for the guild's consumables now tries fewer casts. A kind it lacks a vendor's
material for no longer ends the look: the next kind is tried at once (seven alchemists found no vendor for Elixir of
Brute Force and brewed nothing else for a quarter of an hour). Nothing that binds when it
is made is a consumable for the guild (a warlock made bound, unique Firestones six times for a storage that stayed at
0). *A place that holds the bot.* When its travel was begun four times without getting off the spot, a bot with two or
more hostile creatures within 40 yd goes back the way it came at once instead of waiting a minute there (`... and it
does not wait among it`): a warrior of 58 waited beside the Mossflayers of the Undercroft, began the same travel again
and died with five on it. *The open sea.* A bot in water where the fatigue bar runs is rescued after 40 s (was 8; the
core's fatigue kills after 60 s): the swim to Fray Island off the Barrens, which the road map lets stand, takes about
half a minute, and three bots were taken out of it. *Nothing to do for two minutes.* The hold's way out uses the
hearthstone only for an inn 1000 yd away or more (was 100: a warrior used its stone for an inn 770 yd away in its own
zone and picked Tanaris a second later). *An interaction's spot without a way.* A step to an interaction's spot that
the ground check refuses sets the spot aside as for an objective (interactions were missing from that rule: a bot
walked its own steps towards an object 54 yd away behind 37 yd of rock for 518 s, "gives that up" nine times). *The
objective's creature.* A creature of the objective in sight that the AI does not take is given to it 5 s after the
last progress (was 10: a warlock of 12 stood 10 to 19 s before every Wind Witch, 217 s of five minutes). *A navmesh
way across a continent.* A mage cut off in Silithus asked the open world's navmesh for its way to an ender in
Winterspring, and loading the tiles around both ends cost the world tick 667 ms; no way of more than 4000 yd straight
is asked of it. *What a creature summons in a fight.* Bot B (48, warlock) pulled one Centipaar Swarmer in Tanaris ("1
expected"); the Swarmer casts Silithid Swarm (spell 6589) every one to three seconds of a fight, four were on the bot
after 11 s, it left at 76 % health and died on the run with its target untouched. The index of minions
(`WorldIndex::MinionOf`) leaves out creatures of no type, which the swarms are, and the check before a pull counted
only the minions that are alive. What a creature's script summons in a fight (in combat, at a health, on aggro;
hostile to players, whatever its type; twice for a timer of five seconds or less) is one more foe now in the check
before a pull (`... that Centipaar Swarmer summons in the fight`) and in the spot verdict (`the target summons ... in
the fight`), as what a creature's death brings is (`WorldIndex::CombatSummonOf`). Once the summoner fights, its
summons stand in the fight and count as foes of their own. *A voyage's walk into a camp.* A voyage's walk to its dock
was let walk on when a pack stood on its way (only a ship's wait should be): a level-54 priest's walk from Felwood
through Timbermaw Hold to the flight master of Everlook kept away from the furbolgs' camp every seven seconds for 393
s, until the stuck rule ended it, and the next voyage took the same route. On land and 250 yd or more from a dock it
ends at a pack as other tasks do, the second time the route's first node is no start of its routes for half an hour,
and an errand's voyage stopped twice drops the errand for a while. *No zone for three minutes.* The waits a bot holds
were dropped and its hearthstone used in the same step: a level-54 warrior in Silithus had five zones waiting, and
from its inn in Feralas it picked Felwood with five quests, a flight Cenarion Hold had as well. When something was
dropped the zones are looked at again first, and the way out (the hearthstone, the rescue) comes half a minute later
if there is still no zone. *A squad member on the Cauldron's rim.* Its leader rode the lift down; in the second its
ride ended at a middle stop the member set out for the spot in the shaft, and two minutes later for the leader on the
floor, 8 yd away on the map and 50 yd below: a walk under 20 yd was never probed and never routed, and the straight
steps down were refused every 30 s, twice two minutes. A short walk to a destination more than 8 yd above or below is
probed like a longer one (the road map then leads over the lift: `Searing Gorge > Scaffold Cars > (lift) Scaffold
Cars`), and the walk back does not begin while the leader stands where no walkable ground is. *A call for help.* Bot C
(55, warrior) pulled one Deadwood furbolg in Felwood ("1 expected"); 15 s in a Den Watcher called for help at half its
health (its script's SMART_ACTION_CALL_FOR_HELP, every creature of its side within 20 yd), a Den Watcher, an Avenger
and Chieftain Bloodmaw came, and it died against four. Running for help was counted, calling for help was not. What a
creature's script calls in a fight (in combat, at a health, on aggro; `WorldIndex::CallForHelpYards`, 65 kinds, 10 to
50 yd) counts for sure in the check before a pull (`... (Deadwood Den Watcher calls for help)`) and in the spot
verdict (`the target calls every creature of its side within 20 yd for help in the fight`).

*A shaman's mana.* Bot A (34, enhancement) spent 60-70 % of its mana on one creature of its level and all of it on a
Lashtail Raptor (36) in 44 s, then died with the raptor at 5 %. mod-playerbots' enhancement strategy casts Fire Nova
whenever a foe is in melee (its aoe strategy's trigger "enemy within melee", 22 % of the base mana a cast) and Call of
the Elements at the start of every melee fight, which sets every totem of the bar (Strength of Earth, Healing Stream,
Searing: 20 % of the base mana). Now Fire Nova needs two foes in a fight within 10 yd of the fire totem (as
Consecration, DQ19), and Call of the Elements is not cast in the open world, where the shaman sets one Searing Totem
(`BotDriver::KeepTotems`); in a dungeon or a battleground its talents' totems stay (`GuildFireNovaAction`,
`GuildCallOfTheElementsAction` in `BotDriver::GuardConsumables`). Under `GuildAdventure.Debug` a refusal is a line
once per half minute (`does not cast Fire Nova: 1 foe(s) in a fight within 10 yd of its fire totem (from 2)`, `does
not cast Call of the Elements: in the open world it sets one Searing Totem`). *A voyage that looked for no flight.*
Bot B (33) was refused a travel to Arathi, whose flight check set the bot's minute; six seconds later it picked
Desolace across the sea, and its walk to the zeppelin in Tirisfal looked for no flight from Tarren Mill: refused for a
group on the way, then the hearthstone. A voyage's walk to the dock looks for a flight at its first step whatever the
minute says; from Hammerfall, after the stone, it flew to Undercity at once. *Off a mesa by the navmesh.* Bot C (29)
went for an Incendia Agave of "Sacred Fire" on the canyon floor of Thousand Needles, 140 yd below the mesas: its route
led onto a mesa, the straight step down was refused, it walked back the way it came and, the second time, was rescued.
The navmesh has the way down, but each of the four places that ask it did so once per task, and the first try, from
where the task began, used it up. It is asked again from a place 40 yd or more from the last try, three times a task
at most (`BotTask::OpenTryDue`), and a failed try names the navmesh's reason in the line it belongs to (`the navmesh
has none either: ...`). *A creature that stuns.* Bot D (50, a cat) pulled a Frayfeather Stagwing for "Hippogryph
Muisek" with one Hippogryph expected and one more possible; three came, it judged them at its average (48 %) and died
in 42 s. The Stagwing's Swoop (spell 5708) stuns all within 5 yd every 3-5 s by its SmartAI script. A kind whose
script casts a spell with a stun aura on a fight timer of 12 s or less (`WorldIndex::StunsOften`, 85 kinds) counts
half again until the bot has fought it itself (`EntryCost`, the class's notes when they say more). *A warrior among
ogres, no change.* Bot E (38, arms) walked to its hand-in at Hammerfall by a route over the node "Boulderfist Hall",
was attacked by three Boulderfist ogres of level 36 and died with a potion drunk. The route judged the three as a
group it can take, and the log says so: of 225 fights of the guild's warriors against three creatures of their level
since 2026-11-24, 211 were won, at a median cost of 1.8 times their single fights (the estimate counts 4.5), 4 lost.
By class the same count gives mages 5.6 and warlocks 8.9 times (they leave such fights often), rogues 2.4, paladins
3.1; a cost by class is a change for later. *Engineers that walked from vendor to vendor.* Bot F and three more
engineers of level 60 (skill 312-315) walked across the Wetlands, Arathi, Hillsbrad and the Hinterlands, one vendor
after the other, to buy 25 Coarse Blasting Powder each, and bought nothing: the powder is sold two to four at a time
and comes back after three hours, and 879 purchases of the guild bought nothing in two days. What they bought it for
was to turn the storage's surplus Linen Cloth into Coarse Dynamite. The processing of the guild's materials makes no
explosive or device (`Professions::ProcessForGuild`), and no trip is planned to a vendor whose limited stock is
smaller than what is wanted, nor to one a guild character found sold out until its restock time
(`OrderService::PlanMaterialPurchase`, `_soldOut`). *A forge for one bar.* Whenever a miner's ore brought the guild
storage one above the line of `Professions.ProcessAbove`, level-60 miners walked to a forge to smelt one Thorium Bar
("1 of its scarcest material above 1000"), up to nine at once and 200 such walks in a day. A material is processed
only when at least 20 casts of it are to spare. *A zone counted again from afar.* Bot G (43) found nothing in Feralas,
went to Tanaris, found nothing there either and picked Feralas again 19 minutes later with 4 quests. The mark "nothing
it can do where it stands" held for a zone across the sea only; it holds for every zone the bot does not stand in.

*Bot A (35, a mage) worked "Foul Magics" in Arathi; a Syndicate Highwayman in stealth 32 yd from it was walked onto by
the stalking rule (a straight walk), into the Syndicate's camp; it won that fight, three Mercenaries beside it came on
it on its way out and it died. The rule takes the nearest hidden creature that stands where the bot may fight (the
spot verdict at its place, `IsPlaceUsable`) with no camp on the straight way (`Risk::EntersCamp`), and names one it
leaves once per task (`does not walk onto ... in stealth`). Bot B (32, a priest) and bot C (32) picked Thousand
Needles for 9 and 5 quests and set off for its nearest giver, Pao'ka Swiftmountain on Highperch, whose way passes
level-39 creatures; the zone's count had left that giver out, the travel did not: the way and the flight were refused
("no flight: the landing lies in a zone far above it", the reason of the nearest landing, Camp Mojache or another),
the zone was written off, and bot B went home to Arathi by hearthstone after 15 minutes of travel. `ZoneEntry` takes
the nearest giver the count counts (a place the bot may use, its work and its way from the zone's hub within the walk
margin) and the nearest of all only when there is none. Under `GuildAdventure.Debug` a line per landing a flight
leaves out names the landing and its reason (`would not land at ...`). And bot D (42) kept away from Brimgore, a rare
elite on his round in the Wyrmbog, twice for 82 and 102 s, and its objective ended "objective spot not reached" after
210 s: a keep-away and a run pause the task's stuck clocks, as fights and rests do (`PauseStuck`). And the zone pick
counted Desolace with six to eight quests for bots of level 32 and 33 whose work lay behind pairs and camps of
level-33 and -34 creatures on every way from Ghost Walker Post: they went there and had their tasks refused one after
the other. The count judged the way from the zone's hub by the strongest creature on it only; it now judges the groups
on it as the walk gate does (`JudgeHubWay`: the safest way and the way around every group, the group or camp no way
avoids; `HubWayPasses` asks the bot's own `Risk::CanFight`), for a quest's work (`QuestWorkReachable`), a giver or
ender (`PlaceWayReachable`), the zone's entry and the pickups of `PlanQuests`.

*Bot A pulled a Southsea Dock Worker in Tanaris with Faerie Fire (Feral) from 28 yd, "3 fewer would join than at its
place (Andre Firebeard 45, Southsea Dock Worker 44, Southsea Dock Worker 45, Southsea Freebooter 45); 1 may still
come"; two Dock Workers whose homes lay 5 yd from it were on it two seconds later, then six, and it died on the run. A
creature within the core's assistance radius (10 yd) of the one that engages answers its call at once
(`Creature::CallAssistance` from `Unit::Attack`, the assistants after 1.5 s), wherever the bot stands, so the two had
to count at both places. They did not because the core's `Creature::CanAssistTo`, which the pull check asked, ends
with `CanSeeOrDetect(enemy)`: mod-playerbots' cat druid prowls within 30 yd of its target before a fight (its prowl
trigger), a rogue sneaks, and asked while they crept no creature beside the target saw them; at the target's place the
Dock Workers counted only by their aggro range on the bot's way. The call goes out when the creature engages, by which
time the bot has attacked and is out of stealth. `Escape::WouldAssist` is the core's check without that look (react
state, alive, not evading, no civilian, attackable, not engaged, no owner, no flag that ignores calls, the same
faction answering calls, hostile to the bot) and stands in for it in the pull check, the helpers a fleeing foe
fetches, what a pack on the way brings and the dungeon's pack count. *And the AI's hold in a stuck line.* Every stuck
line of the day said "ai held (an action's time or a pause)": playerbots waits `Playerbots.ReactDelay` plus up to 200
ms after every update of its AI and a cast holds it for the global cooldown, so `IsActionDurationActive` is nearly
always true between two looks. The line names the hold with its milliseconds now, and only above 2 s ("held for 13677
ms more"). The case that showed it, bot B (35) on "Panther Mastery" with 31 turns back in five minutes, was NewRpg's
quest walk that killed a panther every 36 s 100 to 160 yd from the spawn the planner had picked (the task ends after
three minutes "objective spot not reached" and begins again: no change). *An instant flight is waited for.* Bot C
booked a flight from Bloodvenom Post to Orgrimmar for an errand; NewRpg drops its flight status in the moment it asks
for the flight, and in the next second the travel step, seeing no flight, planned the way on foot from the master,
gave the errand up as "too far on foot" and sent NewRpg off along the road; the core's teleport came a moment later,
and the walk that went on from the master of Orgrimmar took it 77 yd into the rock under the city, where it fell for
seven minutes until a rescue. With instant flight paths the planner never saw a bot at the master after its booking
either (the teleport came first), so 914 of the 6354 flights of the live log were taken for a jump the planner did not
cause and the task was planned anew. The booking now counts as standing at the master, the travel step waits up to 8 s
for the teleport ("taking the flight"), the booking is not forgotten in those seconds, and a landing sends NewRpg to
rest, so nothing of the old place walks on. *No Water Walking.* mod-playerbots' shaman casts it whenever it swims, a
character that walks on the water cannot dive, and the module's swims and dives took the aura off again: 44 Fish Oils
of the guild storage that day for three shamans on "Clam Bait", whose crawlers live 55 to 70 yd down off Desolace. The
action (on itself and on its party) is the module's now and never useful. *No retreat into a fort.* Bot D (24) had
nothing to do beside Northwatch Hold and "walks 180 yd out to The Barrens Northwatch Hold": the node of the fort,
among 13 Theramore marines of level 16 and 17, which one link out of it left free (the rule for a node among groups
asks for every link), and every travel from there ended on a pack until the place held it and it used its hearthstone.
A retreat's node is no place in the middle of a group the bot cannot take (`RoadMap::GroupAtPoint`, the count of the
way).

*After Lethtendris the group waited for a Wildspawn Felsworn on its round to cross the way ahead, then went back out
of a "trap" four times in 70 s (Choking Spores had hurt bot A out of a fight: back 65, 65, 3 and 10 yd along the
tank's way), and the satyrs of that round came onto bot A, 60 yd behind the tank; bot B and bot C turned to them, the
tank's fight had no foe on it in its 25 s, and bot B died with three on it (bot C lived with a potion). The death line
now names the leader ("during no task of its own (it follows its squad leader bot D on a dungeon run)"). The group's
way back and forth out of a hazard next to a patrol's round, and a tank that does not take creatures off its members
60 yd behind it, are the dungeon conductor's (`OrderDungeons.cpp`, the trap rule after `NoteHazards`, the help rule of
DP6).

*From then on every walk the ground check let through was "normal + not using a path, 2 points" on plain ground
(Northshire, Menethil, Baradin Bay), it was found "off the walkable ground" and put at a graveyard every 36 s, 45
times. A ship adds a bot it takes on board to its passengers with the core's "no path finding" state
(`MotionTransport::AddPassenger` with all), and only a removal with all takes the state away again: the module's going
ashore does that (`BotDriver::LeaveTransport`), a teleport off the deck does not (`Player::TeleportTo`), so every path
of the core was a straight line from then on. Now an AI-played character that is on no transport and has that state
gets it cleared, four times a second, with a line in the activity log. Not the grids before the path finder (ccdeaec)
or the swimmer's probe: a login clears the state, which is why a restart ends such a loop.

*So a straight swim could run up to six yards under a sloping lake floor and pass, and a swimmer whose movement
stopped on such a line (a fight, a rest) stood inside the ground. Walkers keep their rules (their lines down a ledge
clip the slope). The lift's line names the last walk the ground check let through.

**A foe it cannot get at**. A bot, a level-20 warrior, was attacked in a lake of the Stonetalon Mountains by a Venture
Co. Deforester (a caster: Fireball every two seconds, its SmartAI) from the bank, stood 47 s in the water without a
hit ("its target at 100% health"), left at 31 % by the fight's numbers and died on the run; then it "learned" that the
Deforester costs it 130 %. A single foe of its level is fought out until the bot is low (the rule for one ordinary
foe), and the rule for a foe that does not die waits 60 s of no progress, which a fight that hurts the bot never
reaches in time. Now a fight in which no foe has been hurt at all after 15 s while the bot lost 15 % of its health or
more ends like a fight with a foe that does not die (`TrackFight`): the module ends it, the bot walks away and leaves
that creature alone for 15 minutes (its spawn too), a line names the creature and its distance; also beside its
group's fight. And a fight in which its foes lost nothing teaches no cost (`Escape::OnFightEnd`), a death in it
neither.

**A pair it had to leave, and a runner for help**. A bot, a level-17 priest in the Ghostlands, pulled two Dreadbone
Sentinels ("its own pull (2 expected)"; one cost it about 12 % of what it has), left the fight at 27 % health with the
first at 54 % ("by how the fight went", Psychic Scream), rested 16 s, and a minute later pulled the next two on its
way to another quest by the same estimate and died to them on the run. A fight the bot left taught nothing, and a
death on such a run neither, so the pair was judged as before. Now a fight it left by how the fight went against the
foes it had pulled (not for a strong creature that came near, not a keep-away) counts as costing all it had, as a
death counts (`Escape::OnFightEnd`): for a pair of one kind the kind's cost per creature rises to at least that share
of the pair (2 x 2.5 = everything), so the next pair is too much and two Sentinels on the way are walked around; a
single kind it had to leave the same; its average and its pace stay. A death on such a run counts as the death it is.
The Sentinels were for "Spinal Dust", which it had set aside until level 25 a second before: a quest the bot has set
aside (until a level or for a while) no longer makes its creatures the bot's work on the way (`QuestWants`), so it
fights them only where they stand in its way or attack it.

A bot, a level-17 druid in bear form in the Barrens (Cat Form comes at 20), pulled a Bristleback Water Seeker
carefully ("1 fewer would join"; a Bristleback Hunter counted "if one runs for help"). Both kinds poison and run for
help at low health (their SmartAI); the Seeker ran 27 yd to the Hunter, the Hunter came 24 s into the fight, a second
Hunter 45 s later, and the druid died on its run with the first Hunter at 66 %. Now a foe of the bot's fight that runs
for help (the core's assistance movement) toward a creature of its faction in no fight within 30 yd of it is stopped
once per runner with what the bot's class has and can cast now (`Escape::StepStopRunner`, four times a second): a
bear's Bash, a cat's Maim, Entangling Roots or Moonfire in caster form; a warrior's Hamstring, Piercing Howl or Heroic
Throw; a rogue's Kidney Shot or Gouge; Hammer of Justice; Frost Shock or Earth Shock; Fire Blast, Ice Lance or
Frostbolt; Concussive Shot, Wing Clip or Arcane Shot; Mind Flay; Curse of Exhaustion; Chains of Ice or Death Grip. The
core decides form, stance, range and cost; a line in the activity log names runner, helper and spell. (The mana at "0
%" in a fight line of a death is the death's, not a sign of spells cast.)

*A bot, a level-60 mage of the owner, entered the world after a restart in the Eastern Plaguelands at (2764, -5530),
where it had ground for an hour, and 32 s later was "cut off from every road" and "put back on the ground" at the node
"Acherus: The Ebon Hold" (2528, -5549, 377): Acherus floats about 200 yards above the ground there, and its seven
nodes (Death's Breach and its halls) link only to one another and by flight to Light's Hope. From the deck every grind
task ended "grind spot not reached" (no whole way, or a way through the air), 120 in a row and no fight, and the next
login put it there again. The chain had three causes:

- *Grids that did not exist.* After a restart only the grids around the characters in the world are created, and the
  navmesh of a grid that was not created answers no for every way into it. The bot stood 74 yd from one grid's edge
  and 160 yd from another's: the route's first node, Browman Mill, 413 yd away in the grid that did not exist, got the
  path finder's straight line (incomplete, two points, 297 yd through the hill), which the ground check refused; the
  walk checks of the cut-off test said no to every node beyond the edge (a "no" is remembered for three minutes), and
  the nearest node it found on the navmesh was the one in the grid that did exist: Acherus above it.
- *Acherus as a node to put a bot at.* A few nodes whose walking links lead only among themselves and that all stand at
  least 40 yd above the terrain under them (the terrain of the map's grid, not what is built on it) are an island: no
  place for a rescue, a retreat or a rest, and no end of a route. Small groups on the ground keep their nodes (Camp
  Narache on its mesa, Rut'theran by the sea, Freewind Post at its lift); the startup line names every island found.
- *No count of the loop.* A task whose target no way led to ("grind spot not reached", "objective spot not reached",
  "spot not reached", "no way to its level") now counts like a refused way at the place the bot stands: eight within
  300 yd and 15 minutes and it walks back the way it came, else it uses its hearthstone (its inn is at Light's Hope,
  290 yd from the deck). Its next login on the deck is cut off from every road again, now with Light's Hope's nodes,
  and the rescue or the hearthstone takes it down.

**Two Shadowmages "at 45 %"**. It took them, and they killed it. The guild had fought such pairs 562 times in three
days (2026-11-20 to 22). For a warrior a pair costs 50 to 60 % of its health down to the lowest point of the fight
(bot A 53 %, bot B 63 %), and in half of those fights the warrior drank a Major Healing Potion. Casters and hunters
lose 15 to 28 %. A single Shadowmage costs any of them 7 %. There were two causes:

- **A kind's cost was learned from the health at the end of the fight.** A potion or a heal in the fight brings the
  end back up: 100 % -> 71 % with the lowest point at 27 % taught 29 %. So a bot had learned 16 % per Shadowmage,
  about 40 % a pair. `OrderService::EndFight` now passes the lowest health of the fight to `Escape::OnFightEnd`. Over
  the guild's fights of those days, ordinary fights against one foe cost 6.7 % down to the lowest point against 5.5 %
  to the end, so a bot's own average rises by about a fifth as it learns.
- **A kind a bot had not learned was judged by the bot's own average.** That is what the 45 % was, while four warriors
  of the guild had learned what a Shadowmage costs a warrior. `Risk::KindRatio` keeps, per class and kind, what each
  character learned (a note of two fights or more, or one that took nearly everything) as a share of its own average.
  A bot without a note of that kind takes the mean of the others of its class against its own average, upwards only
  (what the others found cheap does not make it bolder before its own first fights; `EntryCost` in FightEscape.cpp).
  On the live notes of that night the warriors' ratio for the Shadowmage is 1.4. A warrior that never fought one
  judges a pair at about 65 % of its strength (was 45 %). A warrior at 79 % of its strength, as the one in the test
  was, does not take that: its limit is 80 % of that, 63 %.
- **And elites in the pack look** (found in the test run of this fix): `FightNeed` and the run's estimate counted an
  elite by its level times 2.5. A level-60 mage's pack look judged a Scarlet Praetorian (56, three times the health,
  3.75 times the damage) and a Scarlet Archmage of Tyr's Hand at "about 64%: it takes them", and it died to them. An
  elite now counts for what its health and damage are worth when that is more (`EliteMultiplier`, the look-outs'
  `ThreatLevelOf`: the Praetorian is level 66). The next pair of Scarlet elites on its way was "a pack it cannot take",
  and a single Praetorian cost it 52 % of its health when it was attacked by one.

*(1) bot A (25, on its way to Stonetalon) went round six times in fifty minutes: from Mulgore it walked to Camp
Taurajo's flight master, flew to Thunder Bluff, rode the lift down and walked the road to Malaka'jin, and on that road
the next look for a flight sent it back to Camp Taurajo. `FindFlight` measured the walk from the landing as the crow
flies (Thunder Bluff to Malaka'jin 1017 yd) while the road it then took is 8749 yd, down the lift, through Mulgore and
the Barrens. The walk from a landing is now the route's length when there is a route (`fromLanding`, also in
`FlightPlan::fromLanding`), and the share of a flight's walks is judged with it. (2) bot B and bot C (23) worked "The
Guns of Northwatch" inside Northwatch Hold, where marines of level 15-17 walk rounds in groups; every walk out ("a
pack on its way ... [they walk: no way around them]") ended the task, the zone was written off and both went home by
hearthstone. A pack that walks a round now waits like one strong creature on the way (`BotRuntime::packWalked`,
`PauseForRoamer`: 20 s at a time, a minute per task), and its place is not set aside (it does not stay there). (3) bot
A stood ten minutes at (-1197, 109, 95), 120 yd from the Mesa Elevator and 48 yd under the mesa's top, "on a
transport", until the lift's wait gave up and it was rescued from under the ground: it was a passenger of the lift's
platform without standing on it (mod-playerbots adds a bot to a transport its position is over, once a second, and
takes it off again only in the same look, which does not run while the module holds the AI), so each ride of the
platform carried it up and down through the rock. A passenger of a static transport more than 12 yd from it that is
not riding with the module's lift step is taken off where it stands and put on the ground there (`is a passenger of
the lift .. yd away from it .. it is taken off the lift`).

*Bot A (23) and bot B (22) died in Ashenvale "during no task" within 100 s of each other to Foulweald furbolgs of
level 23 to 25. They had used Karang's Banner of "King of the Foulweald" (quest 6621): its spell puts down a banner
whose trap sends event 6721, and the event's script summons 17 furbolgs in waves over three minutes and Chief Murgut
(26) at the end. `Risk::JudgeSummon` looked only at spells that summon a creature themselves and saw nothing. Now it
follows an event a spell sends (`SPELL_EFFECT_SEND_EVENT`, the `event_scripts` rows that summon) and an object it puts
down whose trap casts a spell, each creature with the second it comes at, and judges the costliest 40 s of them
together (a bot does not finish one wave before the next); the reason line names them: `using Karang's Banner summons
4 x Foulweald Ursa (level 24), ... in waves over 180 s, too much for it at level 23`.

*A bot (24) died in a lake of Ashenvale to Eck'alom, a rare of 27, in a fight of 42 s it lost with the rare at 7 % and
its mana at 0 from 57 %. A minute before, its rest had walked 26 yd towards dry ground, stopped within 4 yd of the
place still in the water ("ended by: still in the water"), and the priest went on to its next target at 44 % mana. A
rest that stops within 4 yd of its dry place in the water now walks on to it once (to 2 yd beyond it) before it gives
up.

*A bot (26) pulled a Son of Cenarius in Stonetalon for quest 1058, "2 expected" (the Son and the Treant Ally it
summons at a reset); a second Son that wanders 15 yd, its home 21 yd from the target, came with its own treant, four,
and the druid died on the run, its squad's shaman after it against three treants. The check before a pull counted that
Son a quarter ("may walk in", its walk capped at 10 yd) and its treant at the same quarter. A creature that walks
about and has a minion of its own (`WorldIndex::MinionOf`) is now counted with its whole walk and in full when it may
come at all (the owner: every cause of a death is fixed, not only when it repeats): two foes, not a quarter of one.

*A bot (60) was grinding in the Eastern Plaguelands when a single Nerubian Overseer (60) attacked it. It could not run
("held fast"; the way back was closed by four creatures), went from 100 % to 0 % in 15 s, and only then learned that
the fight costs it about 120 %. The Overseer had killed it 70 yd from there on 2026-11-18. It is a rare elite with six
times the health and four times the damage of an ordinary creature, and it walks a waypoint round of 1135 yd (150
points). The bot died 3 yd from that road.

`.ga admin spot` at that place said "Nerubian Overseer 60 elite on patrol, its way 3 yd from here (a round of 1135 yd;
counts 9%) ... it would work there". Two rules let it through:
- An elite counted as its level plus three (63) and as 2.5 times an ordinary foe (37 % for the shaman). The look-outs
  had weighed it by its health and damage for a long time (`ThreatLevelOf`: level 72), and they kept away from it a
  second before the fight.
- A patrol on a round over 400 yd was never "too strong for it alone", only discounted for being away most of the time.

Now an elite near a spot counts as at least what its health and damage are worth (`Escape::ThreatLevelOfKind`, the
look-outs' measure; `EffectiveLevel` in RiskModel.cpp). And a rest's quiet place is not within 40 yd of such a
creature's road (`Risk::OnStrongRoad` in `Escape::FindRestSpot`). The same `.ga admin spot` now says "(a round of 1135
yd; too strong for it alone, counts 100%); the fight would cost about 300% ...: the spot waits: a creature far above
the bot stands there". Scarlet Warders (54, three times the health, 3.5 times the damage) count as 62 by their health
and damage and stay workable for a level-60 bot.

*A level-60 shaman grinding beside their road walked 58 yd to a quieter place ("14 hostile creatures near, 7 there"),
33 yd from the road, and died to the five of them 39 s into its rest.

*A level-60 shaman grinding Hate Shriekers 86 yd from the road went around Vile Tutors to a point 24 yd from it; the
Courier came by five seconds later, the shaman left the fight at full health and died on the run. The walk around
(`StartDetour`) took no road into account, and the look-out for strong roamers did not run while it walked (the detour
returned before the look). Now a point to walk around to, or the middle of the way there, within 35 yd of such a road
(`Risk::OnStrongRoad`, packs included) is no choice, and a strong roamer that comes within its reach plus 20 yd during
a walk around ends it ("breaks off its way around ..."), so the next step keeps away from it.

*A bot (60, a balance druid) died for the third time that day while grinding at Hive'Zora in Silithus: "left a fight
against 3 foes (Hive'Zora Reaver level 60) at 86% health: held fast, fights on ... the way it came was closed (no
path)", and dead 16 s later. Each of its deaths there (and one to the Cyclone Warriors) began with "its own pull (1
expected)" and ended with three to five creatures on it, all at once, from 27 to 56 yd away. A call for help does not
reach that far (the core's assistance radius is 10 yd, and the hive's Reavers, Wasps, Waywatchers, Hive Sisters and
Tunnelers have no formation and no call-for-help script), and the spot verdict counted the one to three creatures that
stand at those spawns. So the spot choice was not the cause. The cause was **Starfall**: its stars fall once a second
for ten seconds on up to two random enemies within 30 yd that the druid can see, also on creatures in no fight (core
script `spell_dru_starfall_dummy`). mod-playerbots casts Starfall only when no unengaged enemy is within 40 yd
(`CastStarfallAction::isUseful`), but it looks only at the moment of the cast, and the druid moves while the stars
fall: "ran to range", and the rest's walk to a quieter place. The cast's mana and its cooldown are lost then; the
stars that fall in a fight of its own still do their damage.

*A bot (60) was rescued "standing off the walkable ground" at (2476, -4152, 46) in the Eastern Plaguelands, sitting to
drink 20 yd under the surface of Blackwood Lake. It had fought Plague Monstrosities and Blighted Horrors under water;
a straight movement under water had left it 1.9 yd inside the lake bed (the terrain there lies at 48). The core counts
water only for a point at most 0.2 yd under the terrain (`GridTerrainData::GetLiquidData`), so for the bot there was
no water at all: the rest's "no rest in the water" rule saw dry ground and it sat down, and the rescue's exemption for
swimmers did not hold. The water checks (`IsSwimming`, `IsDiving`, `Escape::WaterAt`, `Escape::WaterDepth`) ask at the
lake bed for a point up to 3 yd under it now (`WaterProbeZ`); `.ga admin spot` at that point says "in the water (18.2
yd of water there: no place to rest)" where it said nothing before.

*A bot (60) used its hearthstone from the Eastern Plaguelands to Silithus for "3 quests to take or work on there",
found nothing it could do there (a hand-in at the Bronzebeard Encampment and "Noggle's Lost Satchel", both behind the
elite silithids of Hive'Regal, refused as too dangerous on the spot) and ground. The count from afar judged a quest's
work places by the safest way from the zone's hub, but its givers and enders only by the place itself, and the work
places only by creatures. Now, from afar and for a zone the bot does not stand in, a giver and an ender count only
when the safest way from the zone's hub to them passes nothing the bot's walks would refuse (`PlaceWayDanger`, cached
per place, side and level), the quest log's objectives there only when their work is reachable that way, and the work
places of a quest are also its objects to use and the creatures and objects its items come from. The zone's hub is
where a bot that comes from elsewhere arrives; in the zone it stands in the walk gate judges the ways from where it
is.

*Bot A (60, profession mode) took 2 Thorium Bars for quest 6026 and 5 Arcane Crystals for quest 9121 out of the guild
storage (the quest items from the guild, K2) and put them straight back with what it gathered and made, four times in
five minutes: the profession mode's deposit (`StoreProfessionGoods`) and the bags made room for after a vendor visit
(`MakeBagSpace`) put every crafting material into the storage, quest items of the kind trade goods included. Both keep
what a quest in the log asks for now (`StorageService::DepositMaterials` takes what the caller keeps). Bot B's Mithril
Gyro-Shot (1943, 1007 and 1006 taken within four hours) is no fault: a hunter grinding at the level cap shoots about
600 rounds an hour, takes from the storage below 1000 up to its 2000, and buys at vendors once the storage has none;
the Gyro-Shot there was made by an engineer's skill-ups, and nothing makes it on purpose.

*A bot (60, druid) left two Dust Stormers of Silithus at 75 % health and died on the run seventeen seconds later. The
run was judged with Travel Form as its getaway (it takes all but 40 % of a run's cost), but a Dust Stormer runs 43 %
faster than a character, Travel Form 40 %; and every foe at the bot's back by the bot's average fight, where Dust
Stormers cost it 2.3 times that (they hit back with Lightning Shield and Lightning Cloud). A getaway that is only
speed (Travel Form, Sprint) counts only against foes slower than it now (`GetawayHelps`), and a foe at the bot's back
counts as much more as its kind costs the bot more than its average fight, up to four times (`RunNeed`). With both,
that run would have cost about all the druid had: it stays and fights with Barkskin.

- *Two warriors at one pair of Shadowmages.* Bot A and bot B (60, warriors) died four minutes apart at the same pair
  of Shadowmages (59-60, casters with Shadow Bolt that flee for help) in the Eastern Plaguelands, bot A attacked on
  its way to a grind target, Again by its own pull of "2 expected" at 95 % health right after a fight that had taken
  it to 34 %. The Shadowmages stand in pairs, 9 yd apart; a fight against one of them is rare, and only fights against
  one creature taught a bot what a kind costs, so each pair was judged by the bot's average, about half of what it
  had. Against a warrior such pairs scatter widely: Again won seven of twelve, left two and died three times, on
  2026-11-18 twice already. A fight against two or three creatures of one kind teaches that kind's cost now, by the
  estimate's own sum (two are 2.5 single fights, three 4.5); a death never lowers it (`Escape::OnFightEnd`,
  `BotRuntime::Fight::oneKind`). A bot that died to a pair counts a pair of that kind as more than it has from then
  on. And two deaths of the guild's characters at one place within six hours set the place aside for the whole guild,
  whatever was on them.
- *Charge onto the rock.* Since walks onto the rock beside Light's Hope were refused only warriors and a feral druid
  got onto its top (bot A, bot B, bot C, bot D three times in an afternoon), each rescued from it: by Charge at the
  Noxious Plaguebat standing there. A charge is a movement the core starts by itself (`MoveCharge`), which no point
  movement and no chase asks the ground guard about. Charge, Intercept, Feral Charge and the other charges and leaps
  of an AI-played character are refused now when they would end where the path finder has no walkable ground
  (`GroundGuard::MayLeap`, the spell check).
- *The inn at the level cap.* The look for elites comes before that count now, against the elites near the bot
  (collected once per look).
- *The bot's refused quest* ("Into The Maw of Madness", Silithus): its way passes the elite silithids of Hive'Regal,
  rightly refused; the bot ground near Cenarion Hold and crossed to the Eastern Plaguelands for three quests.

*A bot (60) died in Mazthoril of Winterspring for the second time that day: its grind at the level cap had picked
Cobalt Broodlings and Whelps there, a Cobalt Scalebane (elite) came on it, it left that fight at 91 % health and could
not shake it off, and a Cobalt Mageweaver (elite) killed it. The broodlings and whelps of the cave stand 20 to 60 yd
from the elite Scalebanes and Wyrmkin, and the Mageweavers walk rounds over the cave's floor. The choice of the
grind's spot (`PlanGrind`) asked only the risk model, which counts what would join a fight there, not what wanders or
walks into the next one; the grind's look for a strong creature beside its target (`PickGrindTarget`) looked 20 yd
around it, and took the Mageweavers (elites, 57 and 58) by their health and damage at no more than 60, not stronger
than the grind's band.

- *The Crimson Courier and its bodyguards.* Bot A and bot B (60) died seven seconds apart grinding Hate Shriekers in
  the Eastern Plaguelands, both "[Crimson Courier (level 60) was near]": they left their fights with one shrieker and
  four or five elites caught them (the clone's bot C the hour before). The courier (elite, 60) and its four bodyguards
  (elites, 57 and 58) each walk a path of their own, all of the same length, a round of thousands of yards over the
  plaguelands, side by side. The spot verdict counts a patrol on such a round (more than 400 yd) a few percent and
  never as too strong, which is right for one creature that seldom passes; so the shriekers on their road were usable
  spots. Patrols whose rounds are as long (within a tenth) and whose nearest points lie within 20 yd of each other
  count as a pack now (`PatrolPacks` in RiskModel.cpp); a pack the bot cannot take together counts as too strong for
  it, each of them in full within 30 yd of its way and 60 % beyond, whatever its round. `.ga admin spot` names it
  ("one of N that walk together, too strong for it together").
- *The rock.* A bot was rescued from the rock beside Light's Hope again: its straight step up was refused, then a
  fight with a Noxious Plaguebat took it up by the chase, in short steps, each ending at a point the core counts as
  walkable ground. The path finder takes a polygon within 7 yd of a point for one the point lies on, and the rock's
  face 3 to 6 yd above the slope at its foot is that near; once the bot stood up there, "off the navmesh" no longer
  held for its next step (that rule needs the bot on walkable ground). Walkable ground is a point within 3 yd of the
  navmesh's surface now (the end of the core's probe, `HasNavmeshAt`), and a short step up onto a point without counts
  from half a yard of rise (it was one).

*Four bots at the level cap used their hearthstones within a quarter of an hour, two from Silithus to Eastern
Plaguelands and two the other way. The stones were travel as built (each inn lay in the zone it went to, another
continent: L32). The choice behind them was not: each bot counted 0 quests in the zone it stood in and 3 to 5 in the
zone across the sea, which is counted from afar (givers and hand-ins that stand in it at a place the bot could use,
without the walks to them), and so went there; there the same quests were 0 again (their ways refused, their givers
set aside), and two or three hours later, when the hour on that side was over, the count from afar sent it back (bot
A: Silithus at 10:57 for 4, 0 there at 11:52, Eastern Plaguelands at 14:07 for 3; bot B the other way at 11:45 and
14:10). A zone the bot stands in and has nothing to do in is remembered now (`BotRuntime::afarEmpty`, kept across a
restart as kind 8 of `ga_bot_wait`): from afar it counts no quests for that bot for six hours at its level, so the bot
stays and grinds where it is instead of crossing back.

- *Divine Protection before Divine Shield.* Bot A (60, paladin) and bot B (60, paladin) died on the run, bot A webbed
  by a Nerubian Overseer (a level-60 rare elite) at 11 % health, bot B from a Cobalt Scalebane (elite, 56) at 38 %.
  Both runs had begun "used Divine Protection, Hammer of Justice", with Divine Shield ready: when Divine Shield met
  the global cooldown in a tick (cast result 67) and Divine Protection did not, or the bot had cast Divine Protection
  when a second creature came on it (`StepDefend`), Divine Protection's Forbearance (two minutes;
  `spell_pal_immunities` in the core) kept Divine Shield and Lay on Hands from it for the rest of the run, and Lay on
  Hands was never cast below 35 %. Divine Protection waits now while Divine Shield or Lay on Hands is ready
  (`KeepsForbearanceFree`, in the help a run casts and in the defence of a bot that stays); and a paladin held fast on
  its run casts Divine Shield too, after Hand of Freedom (it ends the root, and the run goes on under it).
- *Elites beside a grind target.* A bot ground Cobalt Whelps in Winterspring among elite Cobalt Scalebanes and left
  three fights with them: the grind's look for a strong creature beside its target (`PickGrindTarget`) took them by
  their level, 56, below the bot. It takes an elite by its health and damage now (`Escape::StrengthOfCreature`), as
  the look-out does.
- *A walk on after it left its route.* A bot (60, hunter) used its hearthstone in Un'Goro, "no zone is reachable from
  where it stands". Twenty minutes before, on the crater's floor north of Golakka, it travelled to Silithus: the route
  began at Valor's Rest, 200 yd up the passage to Silithus, and from where it stood the path finder had no way to that
  node (its path ends at (-6479, -492, -207), below it; from a little further east the passage is walked). The step
  was refused, the walk left its route, and with the route given up nothing asked whether a way led there at all:
  NewRpg walked the hunter 1100 yd towards Silithus as far as the floor went, into the Golakka basin under Silithus's
  cliffs, whose ground the map counts to Silithus. The travel "arrived"; every target in Silithus was a way back
  through the crater, and every way out of the basin passed elite Stegodons or Devilsaurs, refused. After three
  minutes with no zone it took the stone, as built. A walk that has left its route asks the path finder now (a whole
  way, hop by hop: `ChainReaches`); without one the walk has none, it stands, and the task's stuck rule ends it (a
  travel's third such end sets its zone aside). From the crater's floor the next zone's travel then goes to Marshal's
  Refuge's flight master, 656 yd by road.

- *The wand went on.* A bot (60, mage) stood five minutes near Light's Hope, its grinds ending "grind spot not
  reached" every two minutes, until the rescue. Before it, the module had ended a fight with a Noxious Plaguebat that
  did not die (at 100 %, immune or held by a script), and the mage's wand ("Shoot", a repeating spell) went on at it.
  A bot with a repeating spell counts as casting, and the rule that takes over a walk that does not get on waits for a
  cast to end, so neither NewRpg's walk nor the planner's own steps ever started. The core ends a wand's Shoot only
  when its target dies; the module ended only a hunter's Auto Shot that outlived its fight (`StopLeftoverAutoShot`).
  It ends every repeating shot now, also at a creature the bot leaves alone, and a target "in combat" counts as a
  fight only when it is on the bot.
- *A hostess immune to players.* Pilgrim's Bounty puts a Bountiful Feast Hostess of the Horde (level 80, faction 714)
  beside the inn of Light's Hope Chapel. The look-out and the other looks at live hostile creatures of the escape now
  leave creatures immune to players out, as the road map and the world index did with their templates.

*The Bloodpetal Trappers live down in Un'Goro below the cliffs of Silithus; the refusal set aside only the one spawn,
and the next one, a few yards farther, came at once. Now: an objective whose way is too far around first looks for a
flight (`StartJourney`, which a spot under 1500 yd as the crow flies did not try, now also when the road there is 1500
yd or more: Cenarion Hold's flight lands in the crater), and the refusal line names why there was none; the third such
refusal of a quest within ten minutes sets the quest aside for a quarter of an hour.

- *The quest area had no stuck rules.* Shadow (60) and its quest partner stood five minutes at (-6480, 218) in the
  Twilight camp of Silithus for "Vyral the Vile", 256 yd from the quest's point, NewRpg "doing" the quest without a
  step, until the rescue. They hold for the quest area now (`BotTask::questArea`).
- *On the floor of a lake.* It was not stuck: it could swim up. A bot with water just above it (1 yd) counts as
  swimming for that rescue now. (Refusing a chase to such a point would stop every fight with a creature on a lake's
  floor.)
- *A target 18 yd below.* A bot (60) stood five minutes on a hill of Terrordale in the Eastern Plaguelands: three
  grinds in a row picked a Putrid Gargoyle whose place lies 18 yd below the hill, and no fight came of it ("the spot
  counts as empty", but the next grind beside it picked the same creature); then its AI kept going down for the
  gargoyle while the planner's own steps took it up toward its next target, until the rescue. A creature the grind
  picked for a minute with no fight coming of it is left alone for a quarter of an hour now, as one that does not die:
  no grind picks it and the AI lets go of it.

- *Under the lake's floor.* A bot (60) was rescued twice from one spot of Lake Mereldar in the Eastern Plaguelands,
  (1723-1732, -4529/-4536, 56-60), sitting: "no floor under it (surface at 59)". Both times it had fought Plague
  Ravagers on the floor, which rises toward the shore, and moved in the half minute before without a walk the ground
  check looked at: a swim may run 3 yd through solid ground (the slope it touches), and steps under 3 yd are not
  looked at, so a chase or a swim that ended beside a creature on the slope, inside the ground, passed. A swimmer's
  way that ends 2 yd or more under the floor of the water (out of the water there, no floor under the end, the top of
  the ground above it) is refused now, however short, with its own line: "the way ends N yd under the floor of the
  water".
- *The rock climbed in short steps.* A point whose nearest navmesh is more than 7 yd away counts as without navmesh
  now, and a short step that rises 1 yd or more onto such a point is looked at too.

*The bot's last walk ran from the hill west of the rock, (2214, -5141, 73), 34 yd down onto it as "a straight line of
2 points, 0 yd through the air". The cause is the core's path finder: it looks for a polygon of the navmesh within 3
yd across of the walk's end (50 yd up or down), the rock's top has none, and for a character (unlike a creature, which
gets no way) it then builds a straight line from wherever the walk begins (`PathGenerator::BuildPolyPath`: a player
"can fly" there). `.ga admin path` from the rock's foot, the hill and a place 200 yd away all give "normal + not using
a path, 2 points, ends as a STRAIGHT LINE". From afar such a line runs through hills and the air and was refused; from
the hill or the foot it runs on the ground, passed every rule, and put the bot where nothing leads on (the off-navmesh
rescue judged that right). The ground check now refuses a walk from walkable ground to a point the path finder has no
walkable ground at, unless that point is in the water (`GroundGuard::EndsOffTheNavmesh`, in `MayMove` and in
`WouldCancel` for the escape's legs), with its own line: "the path finder has no walkable ground there (a straight
line of N yd onto it)". What the bots wanted on the rock (the bat) is then refused like any target behind a refused
step: the AI lets go of it, a task's target is set aside.

*"During no task" says only that no task ran at the moment of the death: a task ends when a fight is left, a character
enters the world without one, and a task that ended for a pack on its way waits before the planner tries again. What
killed them:

- *A bot* (60, paladin) was saved at 44 % health among Infected Mossflayers and entered the world there after the
  round's restart; a second later it was in a fight against three, found no open way and died against five. The
  login's grace (twelve seconds unseen, then out of the place) applied only to a character not in a fight yet, and
  creatures notice a character in the moment it is added to the map, before the planner's first step. That fight is
  ended now and the grace applies.
- *A bot* (60, shaman) stood at the edge of the Twilight camp of Silithus for the 25 seconds its hand-in waited after
  "a pack on its way", and its AI pulled an Avenger and a Geolord at 59 and 39 % mana; resting at 48 % health and 18 %
  mana it was attacked twice and died. Between two tasks a bot starts no fight now (the pull check lets go of a
  creature that is not on it).
- *A bot* (60, shaman) refused a pull for a Crimson Courier and its four bodyguards (elites on a long round), took a
  grind target 83 yd off six seconds later, met the five at 18 yd on its way, was held fast and died. The pull check
  records such a strong walker now, so the next target and its way keep away from the walker's round (the sights the
  look-out keeps for 90 seconds).

*Seven bots were rescued within three minutes from one spot beside Light's Hope, (2246, -5146, 62): a rock without
navmesh where a Noxious Plaguebat hangs, 10 yd above the ground they fought on. Their AI went for the bat, and the
straight line up to it passed the ground check: it allows a way through the air (a drop off a ledge) of up to 25 yd,
and these lines ran 9 to 23 yd through the air. Up through the air is no way on foot: a straight line (no path of the
navmesh) that ends 3 yd or more above where it begins and runs 5 yd or more through the air is refused now
(`GroundGuard::MayMove`, and `WouldCancel` for the escape's legs). The bot's rescue in Silithus (z -54 under a surface
at 3, a normal path of 12 points to there) was the round-150 case: a hive's floor with a navmesh and no collision
data.

*Bot A (60, warrior) left a fight against two Shadowmages at 49 % health "by how the fight went" (it had lost 48 % in
twenty seconds and its target stood at 62 %: a verdict of the fight's own numbers after the round-148 change, and it
got away), rested 38 yd away, and 16 seconds later it was "under the ground" and rescued: the place is a gully of the
Eastern Plaguelands with a Rich Thorium Vein and a Diseased Flayer in it, 32 yd below the terrain, where the path
finder has its navmesh and the collision data no floor. The walk there had passed the ground check (a path of 13
points). The rule for a bot under the ground asks the path finder now: a bot with a polygon of the navmesh under its
feet is not under the ground (a bot inside rock or under the world has none). The walks back of bot B at Plaguewood
and bot C by the Pestilent Scar (32 and 48 s, then their tasks) are the round-146 rule at work.

- *The walk to the inn was one straight move.* A bot with nothing to do (the profession mode with nothing to craft or
  gather, the wait at the level cap, the order `IDLE`) walks to the nearest inn, its "safe spot". That walk was one
  straight NewRpg move, and the next step of the task ended it at once: "starts safe spot ... ends safe spot after 0
  s: over", 768 times in a day; most bots got to their inn only because NewRpg walked on by itself. A bot (60, in the
  profession mode) stood half an hour in a pocket of Hive'Zora in Silithus, the straight move to Cenarion Hold's inn
  933 yd away refused by the ground check every 30 seconds. The walk follows a route now (`WalkTo`, as every walk of
  the planner) and goes on step by step until it is at the inn, has no way or is stuck; a bot at its inn holds there.
- *A node on another level.* Bot A (60) walked to a Truesilver Deposit on the floor of the Infectis Scar, stood on its
  rim 46 yd above it for two minutes, every step refused, and gave it up; bot B had done the same an hour before. The
  rule for a quest's target on a level the path finder has no way to (set aside at the first refused step) holds for a
  node of the profession mode's walks too, such a node is noted for the guild (three bots that cannot get to it: the
  guild leaves it alone for a day), and the profession mode skips a node the guild leaves alone.
- *Not changed:* from bot A's pocket the path finder leads only back the way it came (west), so a route out begins at
  a node it cannot walk to (Hive'Zora's, under the ground); a bot that walked in walks back along its trail, one that
  entered the world there (a restart) has no trail and is rescued once. Bot B's walk back in Winterspring is that rule
  after a vein in a hollow (35-54 s, then its route).

*A bot (60, frost mage) died grinding in the Eastern Plaguelands: a Shadowmage and a Crypt Slayer came at it at a
Death Singer of a small Cult of the Damned camp (the risk model's verdict for the spot, 12 %, was fair: its learned
costs of the three kinds are 4 to 7 %); twelve seconds into the fight it "left a fight against 2 foes at 70 % health
[by how the fight went]" with its target at 95 % and died on the run, the Shadowmages' bolts following it.

- *The fight's own numbers measured the opener.* A level-60 mage casts Frost Nova, steps back to range, then Icy
  Veins, Ice Barrier, Cold Snap and its water elemental (mod-playerbots' cooldowns); its first spell on the target lands
  9 to 13 seconds into a fight. The verdict "by how the fight went" took ten seconds without progress for a fight that
  does not move, and measured how fast the bot takes the foes' health from the fight's start, so it projected a fight
  the bot could not win: five level-60 mages left 25 fights against two ordinary foes at 80 to 100 % health in four
  hours. The kill rate is measured from the moment the foes first lost health now (four seconds of it at least), and a
  fight counts as not moving after twenty seconds without progress.
- *No step back from a caster.* The step back to range after a Frost Nova (`Escape::StepBack`) ran 19 yd from a rooted
  Shadowmage, which casts from where it stands: the run cost the seconds and the cast it broke off, and the bolts went
  on. A creature of the mage class (`unit_class` 8) is no reason for a step back any more; from a rooted melee creature
  beside it the bot still steps back.

Seven minutes of four level-60 mages after it: 24 fights, none left, one against two Hate Shriekers won at 32 % with a
potion. The run from casters stays as it was (a run's cost is learned per bot, `runFactor`). With
`GuildAdventure.Debug` a line now names every spell an AI-played character casts in a fight (the trace every two
seconds misses every instant spell).

- *Bystanders.* Enhancer (60) died to Georgia, the Horde's flight master in the neutral town of Light's Hope: level
  65, elite, a civilian (she starts no fight) and attackable for the Alliance. The log has five such fights since
  2026-11-20 (bot A and bot B died with her at full health, bot C pulled her itself: "its own pull (1 expected)").
  mod-playerbots turns to any hostile creature beside its way, and the route node "Lights Hope Chapel flightMaster" is
  right beside her. A creature that does not fight the bot and is a civilian or has a service (flight master, vendor,
  trainer, innkeeper ...) is now let go, before a pull and in a fight, unless a quest of the bot wants it; the bot
  also forgets it as its old target (mod-playerbots went back to her a second later). What is not prevented: a spell
  that hits several creatures (a chain, a nova, a totem) catching her beside a fight; then she fights the bot and its
  escape rules apply.
- *A chase through the ground.* A bot (60, a druid in cat form) fought a Putrid Gargoyle, which flies, and ended 18 yd
  under the slope where it stood ("no floor under it"); the rescue put it back ten seconds later. A fight's chase is
  not checked by the ground guard (core patch CP-10 checks point movements only), so this stays the rescue's: nine
  "under the ground" rescues in two days. *Since core patch CP-13* a player's chase asks the ground guard too: a chase
  that would run through the ground is stopped, the refusal line says "(its chase in a fight)", and three of them in
  45 s in a fight make the bot give up the target.

*One rescue was left: a bot "cut off from every road" 18 yd under the surface of Silithus. Inside Hive'Ashi, where the
ooze-covered deposits lie, the path finder's way towards the road node above the hive (and towards one ooze-covered
vein) is incomplete from some spots and ends in a pocket at (-6361, 1125, -10) from which no path leads on or back;
the bot walked that partial path to its end and stood.

- *Gathering nodes the path finder does not lead to* (within 300 yd, for a round, and for a detour in passing) are not
  chosen; such a node waits half an hour. The bot had set out three times for the vein whose path ended 25 yd short.
- *Cut off from every road: the way it came first.* Wherever a bot is found cut off (four places in the planner), it
  walks back along its trail (the last 200 yd it walked out of combat) and plans anew, and what led it there waits half
  an hour; the rescue comes only when it has no trail, or the walk back did not get back where it came from and it is
  still cut off (the owner: rescues are a workaround). A trail-out once per quarter of an hour, as before.
- *A route whose first stretch is a guess, from under the surface* (no node near the bot has a walk the path finder
  proves, and the bot stands more than 8 yd under the surface: a cave, a hive, a building): the way it came first, then
  a route from there. In the open (a lake, a snow field) such a first stretch is walked as before: the first test turned
  two of them into a minute's walk back each.

What is left: from deep in the hive with a trail that does not lead out, the walk back ends inside and the rescue
follows, once per quarter of an hour at most; the navmesh itself is not changed.

- *Five rescues that were none.* Each came one second after a character in the profession mode set out from the forge,
  anvil or inn it had crafted at for five minutes or more ("has not moved for 5 min ... task travel to Rich Thorium
  Vein"; bot A twice at Light's Hope, the second time with its hearthstone; bot B, bot C twice, bot D, Again at
  Cenarion Hold). The rescue's clock stands still while nothing walks, but that happens in the planner's step, which
  is not called while a character crafts or enchants; the clock ran on. It starts anew now whenever the character
  crafts or enchants.
- *Grinding at the cap fought almost nothing.* The planner chose spots of level 50 to 60, but the step at the spot
  picks its target by the grind settings (three levels below the character: 57 to 60), so at a spot of level-54
  Plaguehounds it found nothing ("nothing to fight at the spot" every twenty seconds; a bot had one fight in four
  minutes). The band of the cap goes with the task now. Two more things the test showed, for every grind: the planner
  chose spawns whose creature the character had just killed (twenty seconds of "nothing to fight" each; it leaves
  spawns that are down alone now, as the objectives do), and a spot where four fights had come of the targets counted
  as "empty, no fight came of its targets" (the grind step does not run during a fight, so it never saw one; a fight
  resets that clock now).
- *A pack that walks.* A bot (60) went around a Crimson Courier and its four Crimson Bodyguards, elites of level 58 to
  60 that walk a round of 421 points through the Eastern Plaguelands, at 45 yd; sixteen seconds later the five were on
  it, its escape found every way past them and it died. The way around a pack is drawn where the pack stands; a pack
  whose nearest creature walks (or half of it) is not walked around any more: the character keeps away from it, as
  from one roamer that walks. A camp is still walked around (one of it may walk a round inside).
- *The hearthstone for the ship.* Bot A, bot B and bot C in the south of Silithus picked the Eastern Plaguelands
  across the sea; the walk to Theramore's ship was refused (a town of the other side on the way, level-61 to 64
  creatures around them, no flight master they could walk to), and they hearthed to Cenarion Hold, which is right: no
  way led anywhere from there. But the refusal also wrote the zone off for ten more minutes, so from the inn they did
  not take the flight to Theramore and the ship. A refused walk to a ship followed by the hearthstone leaves the zone
  open; from the inn a second refusal writes it off as before (the stone is not used at the inn). Bot D's hearth to
  its inn in the Eastern Plaguelands from Silithus was the travel rule (another continent, L32).

**At the level cap: the professions, then grinding**. A bot at the level cap with no quest left in its zone and no
hand-in elsewhere used to wait at an inn. Now:

- *The profession mode first.* A bot on the autopilot whose plan has a primary profession it has not learned, or one
  below the plan's target (300 when the plan names none), gets the order "profession mode" (`CRAFT`), the order the
  owner sees in the addon, with a line and an event ("has no quest left at level 60 and works on its professions now").
  The mode is the one of docs above ("Profession mode"): it learns, crafts, buys, gathers and hunts for its professions.
- *Grinding when the professions have nothing to do.* When the mode finds nothing to craft or gather for two minutes it
  hands back to the autopilot as before; at the cap the autopilot then grinds creatures of ten levels below the bot up
  to its level (50 to 60 at the cap of 60) within 1500 yd in the zone it stands in, by the grind rules (the risk model's
  verdict, beasts before humanoids), and gives the professions another look after 30 minutes (what it grinds brings
  cloth, leather, herbs and ore by its gathering detours).
- *Waiting at the inn* only when there is nothing to grind either; every five minutes it looks again at its quests,
  its professions and grinding.
- A bot with the order `LEVEL_ZONE` grinds too and keeps its order; secondary professions do not hold a bot in the mode.

- *Elites count nine levels higher on the danger map* (four before). A level-60 warrior's route to a hand-in led
  through Tyr's Hand (Scarlet elites of level 55 to 57 among their casters): with four levels the elites stood below
  the four levels from which a way is walked around or refused, and its level-58 squad member died there to three of
  them, "during no task" (it followed). The owner's ruling is a detour or a refusal for elites; with nine every elite
  down to five levels below the walker counts, and the route through Tyr's Hand now names level-64 creatures and a
  group the warrior cannot take, which the gates refuse.
- *A rare elite is no rare.* The risk model and the danger map left rares out or counted them a little ("seldom
  there"). A rare elite (rank 2) is one spawn that is up until somebody kills it, and nobody does on this server: King
  Mosh, a level-60 devilsaur on a round through Un'Goro Crater, killed a level-60 shaman at the plants of its quest. Only
  plain rares (rank 4) are still counted as seldom there; a rare elite counts as an elite, on the danger map and on its
  round.
- *Quest items crafted for another bot, throttled.* Quest 6026 "That's Asking A Lot" asks for Thorium Bars, a Golden Rod
  and Unstable Triggers. From 2026-11-16 the guild's smiths and engineers were set to craft them every 30 s for each of a
  dozen bots that had the quest: 9000 starts in five days, 12,000 Unstable Triggers, 5000 Thorium Bars and 1700 Golden
  Rods "crafted", of which a few hundred really were (most starts stood at no forge or anvil, so the cast failed and the
  next look began it again), and each start ended the crafter's own task ("ends turn-in quest 8285 after 1 s: crafting
  from the guild storage"). What was made went into the guild storage, where crafting for skill used it before the bot
  that needed it looked again. Now a recipe is only started where it can be cast (its anvil, forge or fire in reach, its
  tools in the bags), an item is crafted for one bot's quest at most once in half an hour, and a crafter that crafted for
  another bot is left to its own work for five minutes (`QuestSupply.cpp`).
- *A stall beside a quest area.* A rogue stood five minutes, mounted, 300 yd from the area of "The Twilight Lexicon",
  where NewRpg's walk to the next point of the quest had stopped, until the rescue: the rule for an objective at a quest
  area that gets nowhere asked for the bot within 60 yd of the area, and the way's own stuck rules end once the bot was
  near. It holds for a bot that was near the area too now.

- *A zone across the sea counted as from here.* At the level cap a bot with no quest left waits at the inn and looks
  at the zones every five minutes. The look picked Eastern Plaguelands across the sea (five quests, counted from afar)
  and then counted that zone as from where the bot stood, where its quest givers are out of the bot's region: none, so
  it stayed, picked again five minutes later, and stayed (bot A at Cenarion Hold, bot B at Everlook). A zone that is
  not the bot's own is counted from afar too when the plain count finds nothing, and the zone is picked anew at once.
  Bot C at Light's Hope had nothing left: every zone of its level (Eastern Plaguelands, Winterspring, Silithus)
  counted no quest for it.
- *A member below the cap does not follow a capped leader that waits.* A level-58 member stood beside its level-60
  leader at the Cenarion Hold inn for half an hour: the leader waited at the cap with no quest left, and the squad rule
  (a level gap of up to three) kept the member with it. A member below the level cap plays its own order while its
  leader waits so (not a quest partner: its pair's rules part it), and follows again once its leader has quests.
- *A place that kills the guild's characters.* The Twilight camp of Silithus (six Twilight Overlords, eleven Twilight
  Flamereavers and Vyral the Vile, all of level 60 and 61, in a hollow with one way out) killed five level-60
  characters of one guild on three days (bot A, bot B, bot C among them), each with up to eight creatures on it and no
  way to run ("of 7 directions 7 had no path"). It is no camp by the open-sides rule (its walls close the sides, its
  creatures stand in a line), and each character came there on its own, with a death place of its own. Now a death
  with three or more creatures on it and another guild character's death within 80 yd in the last two days set the
  place aside for every guild character in the world for eight hours or until it is above the level of what died there
  (`Risk::OnDeath`; `ga_bot_death_place` keeps a death two days).

- *Two hearthstones a second after a zone was written off.* A paladin and a hunter of level 53 ground near Dreadmaul Post
  in the Blasted Lands; their ways past the level-60 Dreadmaul ogres were refused, so the zone was "nothing it can safely
  get to" (it waits in `unreachableZones`); the zone picked next (Western Plaguelands) had no way either: the land way
  north leads through Stonard, a Horde town whose Stonard Grunts (level 65) the bots rightly count as enemies, and
  Nethergarde's flight master stands 540 yd away behind the ogres. A refused zone travel used the stone when the bot
  stood in a zone it had set aside for itself, and the zone written off a second before was one. Now only a zone that
  keeps killing the bot (it died there twice) allows the stone at a refused zone travel; anything else is the no-zone
  hold's matter (its three minutes).
- *Back the way it came before the stone.* A level-17 warrior on the Westfall coast and a level-39 rogue in Dustwallow
  Marsh stood beside a camp (12 murlocs, 19 Mirefin) with every route's first node beyond it; the first used its stone at
  the second "the place holds it", the second after eight refused ways in a minute. Now the bot walks back along its
  trail first (the points it walked out of combat, up to 200 yd; `StartTrailOut`, `StepTrailOut`: the core's path from
  point to point, the AI held, at most 90 s, given up in a fight or when it does not get on), once per quarter of an hour,
  and its ways and zone travels are counted anew from there; the stone the next time.
- *Places to craft on their own floor.* A priest in the profession mode went for the nearest Stove of Booty Bay by the
  map, on an upper floor 18 yd above the docks with no stair to it from there; it walked under it, into the bay, and was
  rescued, at the same place in two rounds. A place to craft within 120 yd is taken only when one path of the path finder
  ends at it on its floor (`PathEndsAt`: within 6 yd across and 4 yd up or down).
- *A target let go without stopping the walk.* Two bots in Stranglethorn stood two minutes each 90 and 103 yd from their
  quest's spot, "movement 0; rpg do quest": mod-playerbots picked a creature beside the way (a Venture Co. Geologist, a
  Mosh'Ogg Warmonger) at every look, the check before a pull let it go as off the bot's work, and the letting go
  (`BotDriver::DropTarget`) stopped every movement, four times a second. `BotDriver::LetGo` ends only a chase of that
  creature and a cast at it; the walk to the work goes on.
- *The class trainer that teaches most.* In-place learning of class spells took the list of the nearest friendly class
  trainer, and a start zone's trainer lacks the higher ranks: a bot whose nearest trainer of its class stood in its start
  zone learned nothing more from some level on. `ClassTrainerForLearning` takes the trainer whose list teaches the bot
  the most now, then the one with the longest list, then the nearest on its map. Bots that missed ranks get them at
  their next login or level-up.
- *A bot at the level cap leaves a zone without quests.* A level-60 death knight in Silithus kept Silithus (0 quests)
  over Eastern Plaguelands (7, across the sea; a crossing needs 8) and Winterspring (1; a move needs 3), and waited at
  the inn for good: a bot at the cap does not grind. Such a bot now goes for a zone with quests: on its side one worth a
  move, else across the sea one worth a move, else on its side any with a quest.
- *A quest pair that cannot work its quest parts.* The same death knight was the quest partner of a level-60 warlock for
  "Vyral the Vile"; the leader's walk to Vyral was refused every half hour (a camp of level-61 creatures on the route), so
  the leader waited at the Cenarion Hold inn, its member beside it, until the pair's hour was up, and the two paired
  again half an hour later. After they met, a leader that works no task of the pair's quest for four minutes (out of a
  fight and a rest) parts the pair, and the quest waits two hours before partners pair up for it again
  (`QuestPartners.cpp`, `NoWorkSeconds`).
- *Not built: a "place that leads nowhere" check.* The shop on Booty Bay's eastern docks (Kelsey Yance, Narkk, Haren
  Kanmae) looked like a patch of ground a walker gets into and not out of; the path finder has whole paths in and out of
  it, the live log has one rescue there (the stove case above), and a check of the way from an NPC's spot to the road
  map's node left out quest givers of Lakeshire (their spots lie off the path finder's ground by a hand's breadth).

**A squad member's own vendor visit**. When the leader's vendor visit is done, every member within 60 yd makes a visit
of its own at that vendor (`OrderService::StepMemberVendorVisit`): it walks within the core's interaction distance
(the AI held, 45 s at most, out of combat), its worn gear goes as on its own visit (`HandleWornGear`), it is repaired
at an armorer, and room is made; a visit that freed nothing in its bags pauses the leader's trips for it for half an
hour (`visited V with its squad leader: N free bag slots (was M)`, `freed nothing in its bags ...: its squad leader's
next trip for it waits 30 min`).

**A quest item's vendor: within reach before the purchase**. The core sells only within its interaction distance
(`Player::GetNPCIfCanInteractWith`, 5 yd), and NewRpg counts a vendor as reached farther off: before a quest item's
purchase the bot steps in (ten seconds at most). And a quest item's vendor trip counts against the quest like a task
of it: two refused or blocked ends leave the quest a quarter of an hour, no walk from vendor to vendor.

*What they were: a refused travel to the zone it had picked used the stone at once (a hunter 600 yd from its inn on
the Feralas coast, while Tanaris had as much work as Un'Goro; a death knight in the Blasted Lands); "no zone
reachable" used it at once (a paladin went ashore in Rut'theran for a hand-in in Darnassus, found no zone on that
side, and errands are planned only after a zone); and "the place holds it" used it after one minute (a Shore Strider
at the Feathermoon ferry). Now a refused zone travel sets the zone aside and the autopilot picks another one (the
stone only out of a zone that keeps killing the bot); with no zone the hand-ins it can reach come first and the stone
only after the three minutes of the no-zone hold; and a place that holds the bot makes it wait a minute, the stone
only the second time within a quarter of an hour.

**A quest area that gets nowhere** (2026-11-14, a druid stood five minutes at the quest area of "Bloodpetal Poison" in
Un'Goro, NewRpg "doing" the quest, until a rescue): an objective at a quest's point (no spawn) where the bot stands and
the quest gets nowhere for four minutes ends, and the quest waits a quarter of an hour (no rescue).

A squad member with no free bag slot at all sends its leader to a vendor at any distance (the leader's own bags may
have room: bot A had none, its leader bot B 25, the vendor of Marshal's Refuge was beyond the 400 yd of full bags).

**Bags for an empty bag slot** (2026-11-14, the storage work's bag check: one of the owner's new recruits, level 12, had
no bag at all, sixteen slots full of quest items and two Skinning Knives; nothing gave a guild bot a bag). A character
the AI plays that has an empty bag slot puts on the largest plain bag (no profession bag) it can use: out of the guild
storage at its look into the storage (once a minute, above the kind's reserve, straight into the bag slot, so a full
backpack is no obstacle; `put on a bag out of the guild storage: X (N slots)`), else the largest one a vendor it visits
sells, paid from its money and what it lacks from the guild's budget (`bought a bag at V: X (N slots; price)`). A smaller
bag is not swapped for a larger one.

*A pair on a way no longer counts two levels higher on the danger map; creatures standing together are a group from
two on, and the walk gate and the route search ask the risk model whether the walker can take that many
(`Risk::CanFight`, the bot's own learned fights). Server settings: `GuildAdventure.Walks.GroupFrom` (2; was 3) and
`GuildAdventure.Roads.PairLevels` (0; was 2, the old bump).

**The way in is judged like the way out** (2026-11-14, the guild leader at level 51 in the Blasted Lands: it walked to a
Redstone Crystalhide 40 yd from the Dreadmaul ogres, levels 58 to 60, and from there every way out was refused for the
ogres; its emergency hearthstone followed). The walk to an objective leaves its last 60 yd out of the way's danger, for
the spot is the risk model's matter; creatures far above the bot in those yards are not, unless they stand right at the
spot (12 yd: the target and its company). Such a walk is refused like the walk out would be.

**A target in the water: the swim first** (2026-11-14, a shaman on a cliff of Feralas had every Sea Spray of quest 7721
set aside one after the other, each "on a level the path finder has no way to", every 30 s: they float in the sea
below, where the navmesh ends). The set-aside of a target on another level waits for the swim (`StepSwim`, once per
task); only a target the swim finds no way to is set aside. And two such ends of one quest's tasks leave the quest for a
quarter of an hour (`no way to its level` counts like a blocked end).

**The last leg of a navmesh path** (2026-11-14, a paladin in Thelgen Rock went for a Tin Vein in the cave's wall: the
navmesh ends 4 yd before the vein, the core ended the "normal" path at the vein's own spot, and its last leg ran into the
rock; the bot stood there "under the ground" until a rescue put it on a road). The ground guard trusted every plain
navmesh path; now it samples the leg from the path's last corner to the destination like any straight line, and a last
leg through solid ground is refused (`PathProbe::ProbeMovement`). (`.ga admin path` from the cave to the vein: "3 yd
through solid ground ... leaves the ground".)

**Waits are no standstill** (2026-11-14, a druid beside Stonard waited 75 s for a patrolling grunt to move on, its task
ended, and one second later it was "rescued" for five minutes without moving). The five minutes of "has not moved"
stand still while the bot waits on purpose: away from a creature (an escape or keep-away) or for a roamer to move on.

**A lift's stops: blocked by height** (2026-11-14, three bots caught on the floor of the Searing Gorge's Cauldron). The
road map has four nodes "Scaffold Cars" one above the other at (-6905, -1207), the stops of the lift from the Cauldron's
floor (z 179) to its rim (z 240); only the floor's stop has walks out of the Cauldron. At 19:17 one refused step towards
the rim's stop took all four out of the road map (`ga_road_block`): nodes went out by their distance on the map alone.
From then on the floor had no node a bot could walk to: bots there were "cut off from every road" and the rescue put
them at the rim's stop in the air, from where they were rescued again. Now a refused step takes out only nodes within
12 yd of its height; blocks of stacked nodes are given back once at startup; and a node with no ground around it at all
is no rescue node.

**A squad member's full bags send its leader to a vendor** (2026-11-14, the storage work's bag check: two squad members
of the guild had no free bag slot and no vendor trip for hours, since 08:23 and since 15:47). A member plans no upkeep of
its own (it follows its leader), so a member within 100 yd with full bags (one free slot or none) makes its leader's
upkeep urgent, and at the leader's vendor visit the bags of every member beside it (60 yd) get the visit's care
(`MakeBagSpace`: the loot filter's junk sold, materials and what it does not use into the guild storage). The log line
says "a squad member's bags full".

**A spot on another level near by: the planner's own steps** (2026-11-14, a druid stood 19 and 6 yd from Scrimshank's
Surveying Gear in the Gaping Chasm of Tanaris, a cave under its feet, for 239 s and 388 s: NewRpg's walk does not get
down). An interaction whose spot lies more than its climb above or below the bot within 80 yd is walked there by the
planner itself along the core's whole path (`walks to the spot of quest N itself: it lies .. yd below it`), when the path
finder has one, hop by hop.

**A long way around is no refused way**. An objective whose road is more than four times the straight line (and longer
than 2500 yd) still takes another spawn at once, but it no longer counts against the quest (the guild leader left "The
Corruption of the Jadefire" for a quarter of an hour after one such spawn and one pack on its way) nor towards "boxed
in".

**A zone whose quests lie behind stronger creatures** (2026-11-14, the guild leader at level 51 in the Blasted Lands:
every way from Nethergarde Keep to the quests' creatures passes the Dreadmaul ogres, levels 58 to 60; the walk rule
refused them one after the other, the zone counted 0, its way to the ship passed Stonard's and Grom'gol's Horde guards
(level 65 on the danger map: hostile, rightly counted), no flight master was in reach, and it used its hearthstone).
The zone pick counts a quest, and the planner offers its pickup, only when the way from the zone's hub to the nearest of
its targets (the creatures it asks to be killed, the creatures that drop its items; the four nearest spawns in the
zone) passes no creature more than `Walks.MaxLevelsAbove` above the bot, and no town of the other side
(`OrderService::QuestWorkDanger`, the road map's route for a walker of the bot's level, cached per quest, side and
level). A zone whose quests all lie behind such ways counts 0 and is not picked.

**No blind walks at all**. A walk the road map has no route for goes only along a whole way of the path finder (hop by
hop, the planner's own steps), else it does not start (`finds no way to walk to (..): no route of the road map ...,
and the path finder has no whole way there`); the planner's own steps take no straight line the core hands out for
want of a path; and the ground guard is never switched off any more (`the ground check is off for 60 s` was the way
out of a dead end: it let the core's straight line through for a minute). In its place the bot gives up what it was
doing there: a fight it cannot get to (the AI lets go of the creature), a travel (counted as stuck), a walk NewRpg
kept starting (it stops), a task (the stuck rule ends it).

**Rescue nodes on the navmesh; the cut-off test** (2026-11-14, the druid in the Cauldron: rescued "cut off" from the
floor, put at the lift node "Scaffold Cars" at (-6900, -1339), which has no polygon, and rescued again 26 s later "off
the walkable ground"). A rescue puts the bot at the nearest road node that stands on the navmesh (a path from it in
some direction), and the cut-off test does not count nodes off the navmesh among the eight it asks.

**A flight when the way on foot is refused** (2026-11-14, a shaman in Feralas: the walk to Tanaris was refused for a group
on the way, the flight had been turned down because the walks to the master and from the landing were most of the way,
and it used its hearthstone). A travel whose way on foot is refused asks for a flight once more without that rule (the
walks are judged as walks of their own) before it gives up (`takes a flight towards X after all: its way on foot is
refused`).

**The hearthstone on travels only to another continent or a capital**. The travel hearthstone (a travel to the zone
the bot's inn is in, an errand's ender beside its inn) is used only when the inn is on another continent or in a
capital city of the bot's side (Stormwind, Ironforge, Darnassus, the Exodar; Orgrimmar, Undercity, Thunder Bluff,
Silvermoon); else the bot walks or flies. Bot setting `Travel.Hearthstone` (312): only in an emergency / to another
continent or a capital (default) / whenever it shortens a travel (the old rule). The emergency uses (boxed in, no zone
it can get to, a refused way to its zone or its ship, a zone that killed it) stay whatever the setting says.

**A target on another level** (2026-11-14, the guild leader on the scaffolds of the Searing Gorge's Cauldron: 88 s and
three refused steps for each target, and a restart forgot every one). The ground guard's first refused step towards a
task's target that stands 8 yd or more above or below the bot, when the path finder has no whole way to it from where
the bot stands (and the bot itself stands on the navmesh), sets the target aside at once (`cannot get to X at (..) (..):
it stands N yd above it, on a level the path finder has no way to from where it stands`). When no node of the road map
within 300 yd of the target has a way there either, it is set aside for two hours and kept across a restart
(`ga_bot_wait` kinds 5 to 7: a creature's or an object's spawn, an area); else for the usual 20 minutes.

**No walk goes blindly straight**. A short walk (below `Roads.MinDistance`) goes straight only while the path finder
has a whole path for it, and that is asked again from where the bot stands every 40 yd and after a refused step (the
walk NewRpg makes is not the path that was asked for); without one the road map is asked (Theramore's flight master to
the ship: 382 yd over the pier, where the straight walk ran 156 yd through the air beside it and the bot was put at
the graveyard). A walk after a flight asks its way from the landing (a route planned before the flight kept the walk
from the landing to the ship from asking at all). A refused straight step towards a target the path finder has a whole
way to makes the planner walk the bot along that way itself at once (`has its straight step towards X (..) refused:
the planner walks it along the path itself`; the guild leader on the Searing Gorge's rim stood 24 s after its refused
drop before the route down).

**The last yards to a fishing spot** are the planner's own point movement along the core's path, and a spot the path
finder has no whole way to from where the bot is gets set aside at once (a priest stood two minutes in the water 12 yd
below its spot on a bank, NewRpg's walk did not set off).

**Refused steps towards the AI's own target** (2026-11-14, a warlock stood ten minutes on the shore east of Booty Bay:
its AI kept going for a Bloodsail Raider in the water below the ledge, and each of its travels and its voyage took the
refused steps as their own, "finds no way on foot", three zones set aside). A refused step towards a creature the AI
goes for that is not the task's target makes the AI let go of it (`lets go of X ... no way on the ground leads there`);
the refusals do not count against the task. And an errand's travel that a pack stops twice within ten minutes gives the
hand-in up for half an hour (the warlock had set out for Bookie Herod's Strongbox at the Kurzen camp five times in two
minutes).

**Walked around or refused only from four levels up**. A single ordinary creature up to three levels above the walker
no longer makes a route longer and no longer closes a walk: `Walks.MaxLevelsAbove` is 3 (a walk is refused past a
creature four or more levels above the bot), `Roads.CostFromLevelsAbove` 4 (a route costs 12 times its length past
such a creature, more beyond). Elites count four levels higher (an elite of the bot's own level is walked around or
refused), two creatures that stand together two higher (a pair two levels up), and groups of three or more and camps
are judged by the risk model as before. Both values are settings (the first a bot setting per guild and per bot).
Travels keep their limit of five levels above the bot; the strong-camp rule stays.

**Creatures that walk about meet one another**. A group on a way counted the creatures within 18 yd of a point of it,
by their spawns. The Scorpid Terrors of the Shimmering Flats stand 22 to 40 yd apart and wander 30 yd: no group was
counted on the ways through them, and a level-31 druid on an errand's travel was attacked by two of level 34, could
not live through a run and died. A creature that walks about now counts within 18 yd plus the share of its walk its
reach has (half of it, 10 yd at most): through the Terrors a way has a group of 2 of level 34 (the route for a
level-31 walker goes around them, 1053 yd instead of 435). The start of a route no longer passes every group within
120 yd for a walker that stands outside the reach of all of them (20 yd then): the 120 yd are for one that stands
among them and has to get out. A level-14 tauren on the shore of Lordamere Lake took a route into the middle of the
Vile Fin murlocs' camp 30 yd from it, kept away from it every ten seconds for a minute and a half, and its voyage
ended stuck (`RoadMap::OutsideStartStretch`).

**Rescues that were not needed**. Every rescue is a defect now, and its line names the task and its target (`(task
travel to Thorium Point; ...)`). Read on the live log, the guild leader's four rescues of the evening and what was
wrong:
- *The scaffold of the Searing Gorge's Cauldron*: rescued as "off the walkable ground" while it stood on the navmesh.
  The test asked the nearest road nodes, and the Cauldron's lifts are nodes without a polygon of their own: the core
  answers "not using a path" for them. `IsOffNavmesh` asks the ground around the bot first (eight points 4 yd around
  it; a path to one of them means it stands on the navmesh).
- *The Cauldron's floor below Thorium Point*: rescued as "cut off from every road". The three nearest nodes were the
  town's on the rim above; the floor's own node, 360 yd away, is walkable. `IsCutOff` asks the eight nearest.
- *Hearthstone and graveyard*: a rescue within half an hour of the last one took the hearthstone (on cooldown, the
  graveyard), wherever it was: the guild leader was sent home to Tanaris from below Thorium Point, the quest it was
  handing in 124 yd above it, and 41 s later put at Theramore's graveyard on its walk to the ship. Only a rescue
  within 150 yd of the last one on its map counts as "the road node did not help" now.
- *Shore leave*: a ship its owner had left it on (the Moonspray) counted as a crossing the planner had chosen, and
  the hour on its side of the sea held it three minutes in Rut'theran with no zone it could get to. Going ashore from
  a ship it was found on is no crossing.
- *The way into the Cauldron*: the ground guard lets a drop of up to 25 yd through the air pass, and a bot dropped
  over the Cauldron's wall onto its floor, where no path leads out (the lifts are no way for the path finder). A drop
  of 6 yd or more from which the path finder has no way back up to where the bot stands is not taken now (`the way
  drops N yd at (x, y) and no way leads back up from there`); the reaction to a refused movement goes on as before.
  Not changed yet: the walk to Theramore's ship; a target on a level the path finder cannot reach (the Cauldron's
  scaffold), to be set aside at the first refusal and across a restart; the hearthstone as a way of travel planning
  (the owner: only to another continent or back to Stormwind).

**A gather walk ended by a pack**. The reaction to a pack or a strong creature on the way set the target aside for
every task but travels, and the walks of a gather round, a hunt and a fishing trip are travels; the round's look at
set-aside places follows the straight line to the node, which did not cross the camp (the route did). Such a walk now
counts with its place: set aside at once, for 15 minutes, as a grind target (`sets travel (target Mithril Deposit)
aside for 15 min`).

**No gathering node among creatures far above the bot**. A node of a gather round or a detour is left out when a
hostile creature four or more levels above the bot stands or walks its round within 60 yd of it
(`RoadMap::StrongestNear`, the danger map's spawns and patrol points, elites higher; `OrderService::StrongNearNode`).

**Breath as the game counts it**. The dive clock of `CheckBreath` started anew whenever the bot was at the surface for
a moment, but the game gives the breath back only ten seconds a second (`Player::UpdateMirrorTimers`): a bot that
bobbed up now and then in its fights used up its three minutes while the clock said a minute.
`OrderService::TrackBreath` counts the breath as the game does (a second a second under water, back ten a second above
it), every tick; the bot comes up when that and the way up reach a third of the breath (60 s at most), in a fight at
60 %; at the surface its AI is held until the breath is back (8 to 16 s: its hunt had taken it down again at once).
The line names the breath used: `comes up for air at (..) after 57 s under water (8 yd deep; 58 s of its 180 s of
breath used)`.

**Up for air only when the breath runs short**. The rule above came up after a third of the server's WaterBreath.Timer
whatever was left, so a bot went up with two of its three minutes still in it, and it took the server's timer for
everyone: an undead's Underwater Breathing (a multiplier of the breath) and a Water Breathing aura or the guild perk
Gills (no breath limit at all) were not counted, so those bots came up for nothing. `OrderService::BreathMs` gives the
breath as `Player::getMaxTimer` does (the timer times `SPELL_AURA_MOD_WATER_BREATHING`, none with a Water Breathing
aura or CP-8's breathing hook); `CheckBreath` sends the bot up when the breath left is no more than the way up (depth
at 4 yd/s, counted half again) and 25 s, in a fight 12 s; the way up may take what is left less 8 s (at most 45 s)
before the bot is brought up. A character that breathes under water counts no breath and does not come up.

**Out of a canal whose floor leads nowhere**. The canal's floor lies 2 yd under the water and is a part of the navmesh
of its own (101 polygons from the War Quarter to the east wall); the water's surface over it belongs to the rest of
the city, which a ramp out of the canal at (1747, 375) joins. The core keeps a swimmer 1.6 yd under the surface
(`WorldObject::UpdateAllowedPositionZ`, `GetMinHeightInWater`), half a yard over that floor, so every path of the bot
starts on the floor and none leads out; the bot had come in by a path that ended in the water (its own steps towards
Brill). `OrderService::WadeOut` (from `WalkTo` once per task and from the cut-off way out): a bot wading in water at
least 1 yd deep (its head over the surface; not a diver) whose own path to its destination or to one of the six
nearest road nodes does not leave the water, while the path from the water's surface does within 300 yd, swims out
along that surface path to the shore and 12 yd on, in one movement (`MoveSplinePath`: a new path would start on the
floor again); nothing else moves it meanwhile. Not for a walk to a place in the same water within 400 yd, and not for
a bot under the water: there the path finder has straight lines only, and the first live hour sent a warrior fighting
naga 24 yd under Desolace's coast "out along the surface" to the shore twice on its way to the next naga. Log line:
`stands on a floor N yd under the water at (..) that leads nowhere (its walk): it swims out along the surface, N yd to
the shore at (..)`. A floor with a whole path to one of the goals on dry ground is no pocket: nothing is done and
nothing written.

**Grinding in the water** (2026-11-14, found with the breath test: a warrior farming the Loch's frenzies stood six
minutes on the lake's floor, its target picked every second, until the rescue). A grind target near a bot in the water
is swum to straight (point movements; NewRpg's walk does not start there); targets picked for 60 s with no fight
coming of them make the spot count as empty (`has picked targets at its grind spot for 60 s and no fight came of
them`); a bot in the water whose walk has no way looks for its swim before the off-navmesh rescue puts it on a road,
and a target in the water is its own landing.

**Out of the water to a target on land**. A bot in the water whose step has no way (the ground guard's refusal) arms
the swim too, unless it dives for its own target there; with no water within 45 yd of the target, the landing is the
water near the bot (up to 300 yd, twelve paths asked for, the nearest towards the target first) from which the path
finder leads onto the land, towards the target; the rest of the way is the walk's.

**A camp's patrols carry it** (after the Bloodsail deaths off Booty Bay). A creature
on patrol whose way runs through the middle of a camp carries the camp along its way, up to 40 yd beyond the camp's
farthest creature: a road map node or a link's point within the patrol's reach of such a way counts as in that camp
(for walkers that cannot take it; the camp's middle stands for where the route meets it, so the camp a walker stands
in or walks to stays its own). A Bloodsail mage walks from the middle of its camp 25 yd beyond its tents; a level-44
hunter met it there on a walk to a vendor and had five of the camp on it.

**A node the detour does not take**. Two miners in the profession mode stood five minutes beside a vein in Duskwood
and Stranglethorn ("rpg idle") until the rescue put them on a road: at the place of a gather round the planner waited
for the detour to take the node, and the detour does not take every node (its own rules). It waits 15 s now, then the
place counts as visited.

**A road beside a camp**. The road map's camp scan looks 20 yd to either side of a link's path too, not only at the
path itself: a road that passes close beside the middle of a camp counts as one through it (for walkers that cannot
take it).

**No quiet place, no stand-still**. A priest on the profession mode, its Inscription far behind and so worked on
alone, stood 70 minutes on the Westfall coast among murlocs: nothing is crafted with hostile creatures within 30 yd,
the walk to a quiet place found no road node without hostile spawns within 800 yd, and the branch of a crafting
profession in focus returned before anything else could happen (`does not craft at (-9623, 1464): 3 hostile creatures
within 30 yd` every three minutes). Now, with no quiet place in reach, its other professions have their turns for two
minutes (`can do nothing for its Inscription (119) now (no place without hostile creatures to craft at in reach)`):
gathering, fishing, and with nothing at all the way back to the autopilot.

**Orange and yellow recipes before green ones**. The kit was the cheaper by the materials' worth per point at the
chance the core gives (in this core it falls in a straight line from orange at the yellow threshold to grey, so a
green kit at 181 still gives a point in two), and a batch ran on past the change of colour.
- **The order** (`Professions::CraftForSkill`, `Professions::EnchantForSkill`): an orange or yellow recipe it can make
  now; then one whose lack it can see to by itself (a material it makes, a vendor's, the anvil or forge), which it sees
  to first; a green one only when there is neither (`crafts .. (green: nothing orange or yellow can be made here)`), or
  when what the better recipe lacks cannot be had where it is (a vendor beyond the hub's reach, the hub's walks to an
  anvil used up: `.. (green: what its orange and yellow recipes lack cannot be had here)`); never a grey one. A recipe
  whose material creatures drop does not count as one it can make. Within a colour, the least material's worth per
  expected skill point, as before.
- **Batches up to the change of colour** (`CastsInColour`): an orange or yellow recipe is cast as often as the expected
  points up to green take, a green one up to its next expected point; then the next look decides anew (a recipe learned
  in place at the new skill can be orange).
- **No floor.** The guild storage is there to be used (the owner); a reserve the leader sets on an item in the Storage tab
  holds for this as for every automatic take.

- **Bolts of cloth counted as bought** (`Buyable`, `WayToCast`, `CraftForSkill`): one clothier sells bolts of linen,
  wool and silk, in Silvermoon, so every recipe that takes a bolt counted it as a vendor's material, the purchase found
  no vendor the bot could get to, and the profession did nothing (a tailor at 120 wrote `can do nothing for its
  Tailoring (120)` every few minutes for hours, beside 776 Wool Cloth in the storage). A material the bot makes itself
  out of the guild storage is made first now (`makes a material first for its Tailoring: .. Bolt of Woolen Cloth`), and
  only a vendor of its own side (or a neutral one) counts.
- **Tools sold** (`OnPlayerCanSellItem` in `CraftOrders.cpp`): mod-playerbots sold the scribes' inking sets and the
  jewelcrafters' kits (white items it had no use for) at its vendor visits, and the profession plan handed out a new one
  half an hour later; in between nothing could be made (17 inking sets and 10 kits that day). A guild character the AI
  plays keeps one of each tool now (`keeps its ..: the tool of its professions is not sold`).
- **The tool its recipes lack comes first** (`CraftForSkill`): every enchanter stood at 150 to 154 with its Runed
  Copper Rod; what gives skill from there asks for the Runed Silver Rod, and the green enchantments the copper rod still
  served gave a point in forty casts, with dust disenchanted out of the storage for each. A recipe that makes a tool the
  bot's orange or yellow recipes lack counts as orange and is made once (`crafts 1 x Runed Silver Rod`).
- **What only another profession makes is ordered**. A tool its orange and yellow recipes lack that lies in the guild
  storage the bot takes out (`took 1 x .. from the guild storage: the tool its Enchanting recipes lack`). Else what it
  cannot make, buy, mill or disenchant itself is ordered as a craft order of the guild with the crafters who can make
  it: a material of the tool's recipe it knows (the smith's Silver Rod for the enchanter's Runed Silver Rod), or the
  tool itself when it knows no recipe for it (`orders 1 x Silver Rod from the guild's crafters for its Runed Silver
  Rod (<bot> can make it): its Enchanting recipes lack Runed Silver Rod`). The order is an ordinary one: shown in the
  Storage tab, made on the crafter's town trips or in its profession mode out of the guild storage, the product into
  the guild storage, from where the bot that needs it uses or takes it. One look in ten minutes per bot, no order
  while one of the item is open, and a line when nobody of the guild in the world knows the recipe.
- **A crafter leaves its squad**: a bot on the profession mode that is a squad member leaves the squad (it followed
  its leader and crafted nothing: one tailor for hours), and the members of a bot on the profession mode go their own
  ways; not a dungeon group (`.. leaves the squad of ..: its order is the profession mode`).
- **A floor for green recipes** (bot setting `Professions.GreenMinChance`, 20 %): a green recipe or enchantment whose
  chance of a point a cast is below it is not made at all, also when nothing orange or yellow can be made.

**A tool is not made twice**. A bot with Jewelcrafting in its plan got a new Jeweler's Kit about once a minute: the
kit is no tool by its item data (the recipes name it as an item, its TotemCategory is 0), so the loot filter's keep
rule did not see it and the bag sweep put it into the guild storage; the next look of the hand-out
(`Professions::LearnPlanned`), which only asked whether the character had one, made another: 117 kits in a guild's
storage after a night. The hand-out now takes the tool out of the guild storage when one lies there (`took 1 x
Jeweler's Kit from the guild storage: the tool of its profession plan`), makes a new one only when neither the
character nor the storage has one, and runs at most once in half an hour per character and tool. `Professions::IsTool`
names the module's tools for whoever decides what a bot keeps (the planner's bag step and the crafter's rule ask it;
the loot filter's two rules in `Storage/LootService.cpp` should).

**Gear made for the guild: green or better, and only for who can put it on**. `Professions::CraftGearFor` (the bot
setting `Professions.CraftGear`) leaves out white and grey pieces, and a guild character counts as a wearer only when
it could put the piece on now (`CanWearCrafted`): the core's own check for that kind of item (side, class and race, a
required profession and its rank, a required spell, the level), the weapon or armour proficiency, and the reputation
the item asks for. mod-playerbots' rating, which decides what is an upgrade, had asked the core's check already, so no
piece was made for somebody who lacked a profession; the proficiency and the reputation are new, and the rule now
stands in the module's own code. Bots that take gear out of the storage (`StorageSupply`) ask the core's check as
well: nobody without Engineering 100 takes the goggles. Gear that crafting for skill leaves there stays until the
leader sells or disenchants it (the Storage tab's buttons).

**Surplus crafted gear is disenchanted**. `CraftOrders::SurplusOf` says how far a kind of item in the guild storage is
surplus; it looks at green and blue weapons and armour that a profession recipe makes:
- **nobody of the guild in the world can put it on** (`Professions::CanWear`: a required profession and its rank,
  class, level, armour kind, reputation): every copy is surplus, and these go first;
- **more copies lie there than guild characters would wear it** (mod-playerbots' rating for the levelling gear, the
  dungeon set's for a role): the copies beyond that are surplus; one always stays.
`CraftOrders::DisenchantSurplus` (bot setting `Professions.DisenchantSurplus`, on; per guild and per enchanter): an
enchanter whose skill is enough disenchants such pieces by itself, at its profession looks (at a hub after a hand-in,
in the profession mode), once a minute, at most three pieces a look; the materials go into the guild storage, and
each piece has its line: `disenchanted 1 x Flying Tiger Goggles from the guild storage as surplus (crafted, nobody of
the guild in the world can put it on): 3 x Strange Dust into the guild storage`, `... as surplus (crafted, 6 of it lay
there): ...`. When an enchanter needs dust or essences for a recipe (`DisenchantForMaterials`, E7), surplus pieces
come first as well, the likeliest piece for the missing material within a rank. Loot that is not crafted, grey and
white pieces and epics are not touched; "in the world" means the guild's characters that are logged in at that moment
(a benched engineer does not keep the goggles).

### Recipes from vendors

`Professions::BuyRecipesAt` / `RecipeOffers` / `SellsRecipe` (bot settings `Professions.BuyRecipes`, on;
`Professions.RecipeMaxPrice`, 10 gold; `Professions.RecipeYards`, 300; per guild and per bot):

- **Which.** A recipe item of a vendor's list for a profession the character has, planned or not, that it can learn
  now by the item's own rules (`Player::CanUseItem`: the skill and its rank, the level, a reputation) and does not
  know yet; for gold only (no tokens), at most `Professions.RecipeMaxPrice`, and within what the guild's budget
  allows it. Recipes in limited supply count while the vendor has one.
- **Where.** At every vendor the bot visits (selling, repairs, provisions, a quest item), up to five recipes a visit.
  And, looked for once a minute like gear, with a walk to a vendor within `Professions.RecipeYards` that sells one
  (`Buying a recipe for its profession at <vendor>`; after such a trip not again for five minutes).
- **Who pays.** As with gear and quest items (`GuildBudget::Request`): the bot's own share first, the guild bank the
  rest, within `Budget.ItemPercent` of the bank and the bot's allowance; a purchase that fails gives the money back.
- **Then.** The recipe is learned at once (the item is used up as when a player reads it): `<bot> bought recipes
  from <vendor> and learned them: Recipe: Bristle Whisker Catfish (Cooking 146; 3s 80c, the guild bank paid 1s
  90c)`. Whoever stands at the vendor and can learn it buys it; the rule "the highest skill learns it" is for the
  recipes of the guild storage.

### Cooks make food for the guild

`Professions::CookForGuild`, called at the top of `OrderService::WorkOnProfessions` (bot settings
`Professions.CookStock`, 40, and `Professions.CookMinutes`, 15; per guild and per bot):

- **Who and when.** Every AI-played guild character that knows Cooking, whether Cooking is in its profession plan or
  not: at its profession looks, which are the three minutes after a hand-in at a hub on the autopilot and every look of
  the profession mode. Food for the guild comes before its recipes for skill.
- **What.** A cooking recipe it knows, grey or not, whose product is food (the item's spell is of the food category)
  that one of the guild's characters eats at its level: the active roster bots and the leader, each with its level; a
  character eats the food with the highest required level it may eat (`StorageSupply`), so a food counts for the
  characters at its required level and up to twelve levels above it. Of the recipes that can be made: food that
  leaves its eater "well fed" first, then the kind more characters eat, then the higher one.
- **How much.** Until the guild storage holds `Professions.CookStock` pieces of that food; then the next kind. A batch
  is what a profession look crafts anyway (`Professions.CraftBatch` at a hub, at most three batches per hand-in; the
  profession mode's batch). When nothing is to cook (the stock is there, or no material), the cook looks again
  `Professions.CookMinutes` later.
- **From what.** Its bags and the guild storage (core patch CP-7): each reagent that comes out of the storage leaves its
  line (`used 1 x Raw Bristle Whisker Catfish from the guild storage as a reagent for ...`), the start of a batch one
  (`cooks for the guild (profession mode): <bot> crafts 5 x Bristle Whisker Catfish. (the guild storage is to hold 40
  of each food its characters eat)`), and what was made goes into the storage with the usual line (`put what it made
  into the guild storage: 5 x ...`). Nothing is bought for it and nothing hunted: only what is there.
- **Where.** At a cooking fire, and only where nothing hostile is around (the looks themselves are behind
  `IsQuietToCraft`). On the autopilot the bot cooks when a fire is where it stands after its hand-in; the profession
  mode walks to a quiet fire (`PlanFocusTrip`).
- The fish recipes are vendor recipes: cooks get them at vendors they pass ("Recipes from vendors").

### Engineers make ammunition for the guild

`Professions::AmmoForGuild`, called in `OrderService::WorkOnProfessions` after the cooks' food (bot setting
`Professions.AmmoStock`, 5000 rounds, 0 = never; per guild and per bot):

- **Each type.** No profession of this client makes arrows, so it is bullets: for each of the guild's hunters in the
  world whose ranged weapon is a gun (the active roster bots and the leader) the best ammunition of the engineer's
  recipes that the hunter can use (`Ammo::Fits`, `Ammo::Better`) is a kind to keep, when it is no worse than the best
  ammunition a vendor sells the hunter for gold (what it buys anyway, `Ammo::BuyAt`; and a hunter takes ammunition out
  of the storage only when it is no worse than what it carries). A kind nobody shoots is not made. The kind more
  hunters shoot comes first, then the better one. At level 60 no bullet an engineer makes beats Impact Shot, which
  ordinary vendors sell from level 55 (22 damage; Thorium Shells 17.5). An engineer's bullet beats the vendors' for a
  hunter of 5 to 9 (Crafted Light Shot), 15 to 24 (Crafted Heavy Shot), 30 to 39 (Crafted Solid Shot, Hi-Impact
  Mithril Slugs) and 44 to 54 (Mithril Gyro-Shot, Thorium Shells from 52).
- **How much.** Until the guild storage holds `Professions.AmmoStock` rounds of the kind (above its reserve), a batch
  at a time; the hunters take it out as they take any ammunition there (docs/storage.md section 9). The storage takes
  ammunition only when a guild character made it, which this is.
- **From what.** Its bags and the guild storage (core patch CP-7), every reagent with its line; what a recipe lacks that
  the engineer makes itself (blasting powder out of stone, bars out of ore) is made first, two steps deep. Nothing is
  bought: a material only vendors sell leaves that kind for later.
- **Where and when.** At a hub after a hand-in and in the profession mode (where it walks to the anvil or forge a recipe
  wants). At the level cap a bot comes to a hub seldom and its professions are mostly done: before it grinds, an
  engineer whose recipes could make what runs low goes into the profession mode for it (a real order change with its
  line and event), and the mode hands back to the autopilot when there is nothing left. It looks every quarter of an
  hour.
- **One engineer at a time.** The first engineer of a guild that sets out for the ammunition makes it for half an hour
  (or until the stock is there); the others go on with what they do. (In the first run three engineers at the cap went
  into the profession mode in the same second for 1040 rounds, each walking to an anvil 1100 to 1700 yd away.)
- **Crafting for skill does not add to a full stock**. Two death knights with Engineering 1 to 75, bot A and bot B,
  crafted for their skill in the profession mode, and the cheapest skill point was Crafted Light Shot: 8400 rounds
  went into the guild storage in one round, on top of the 4800 bot C had made for the hunters.
  `Professions::CraftForSkill` now leaves a recipe whose product is ammunition while the storage holds
  `Professions.AmmoStock` of it, and one whose product is another stackable consumable (a potion, a bandage, food, an
  explosive: in this client explosives are trade goods) while it holds `Professions.SkillCraftStock` of it (919, 200,
  0 = no cap; per guild and per bot). What the crafter carries of it counts too (what it made goes into the storage
  when its crafting ends, and the next look can come first), and a batch, and the material made for it, is no larger
  than what the storage takes up to the stock (a batch of 20 casts of Crafted Light Shot is 4000 rounds). Another
  orange or yellow recipe gets its turn, or none. Nothing is sold or deleted. Other trade goods (bars, blasting
  powder) are not capped: they are materials.
- Lines: `<bot> is level 60 (the level cap): the ammunition of the guild's hunters runs low in the guild storage
  (below 5000 of a kind) and it can make more: its order is the profession mode`, `<bot> makes ammunition for the
  guild (profession mode): <bot> crafts 6 x Thorium Shells. (2 of the guild's hunters shoot Thorium Shells; the guild
  storage and its bags hold 3960 of it)`, `put what it made into the guild storage: 1200 x Thorium Shells`.

### Endgame consumables for the guild's dungeon runs

At a dungeon's start his group got a Solid Sharpening Stone, an Elixir of Ogre's Strength and a Scroll of Stamina IV:
the run uses the best the guild storage holds for each character, and the storage held no flask, no elixir of the
level-60 recipes, no dense stone and no oil (read in its database: Elixir of Greater Agility was its best elixir,
Solid Sharpening Stone its best stone). Nothing made them: a crafter at 300 gets no skill from a recipe, so its town
trips made nothing, and only cooks (food) and engineers (ammunition) kept a stock for the guild.

`Professions::ConsumablesForGuild`, called in `OrderService::WorkOnProfessions` after the ammunition (bot setting
`Professions.ConsumableStock`, 920, default 20; per guild and per bot):

- **What.** Of the recipes a character knows, those whose product a dungeon run uses: an elixir or flask whose buff a
  fight uses (stats, attack and spell power, healing, armour, health, mana, regeneration, crit, hit, ratings; not
  detection, water breathing or a vision), a scroll of the same kind, a sharpening stone, weightstone or oil, a scope
  (`DungeonSupplies::Classify`), a healing or mana potion. The kind is the effect (agility, strength, a stone for
  blades, a weightstone, a wizard oil, a mana oil, healing potions ...); of each kind the best it can make, the
  highest item level first, nothing more than 15 item levels below the guild's highest level (its active roster and
  its leader), nothing it could not use there. A kind whose best it cannot make (no Black Lotus) falls to the next
  best; a kind the storage holds `ConsumableStock` of at that level or above needs nothing. The kind the storage has
  least of first. What the guild has of a consumable is the guild storage and the crafter's own bags (`GuildStock`):
  what it made goes into the storage only when its crafting has ended, and its next look came before that (a bot made
  5 x Gift of Arthas three times in 35 s, each look counting the storage's 15, and 30 lay there against a stock of 20,
  2026-11-27). The cooks', engineers', processors' and key makers' stocks are counted the same way.
- **How.** As gear for the guild: what a recipe lacks that the bot makes itself comes first (two steps deep), a
  vendor's material (a Crystal Vial) is bought from the guild's budget (at a hub within 300 yd and three purchases per
  hand-in), a place (an alchemy lab, a forge) is walked to in the profession mode or next to a hub. Batches of the
  usual size; what was made goes into the guild storage as everything a bot makes. A consumable whose casts gave
  nothing twice in a row is left for an hour.
- **When.** After a hand-in at a hub and in the profession mode, a look every quarter of an hour; at the level cap (where
  a bot seldom comes to a hub) the autopilot puts the bot into the profession mode when it can make what runs low,
  before it grinds, and the mode hands back to the autopilot when there is nothing left (as for ammunition). One crafter
  of a guild at a time (half an hour).
- **Use.** A dungeon run's characters use what fits them at its start and after a wipe, a raid's elixirs before its hard bosses
  too; the levelling bots use scrolls
  by themselves, elixirs only with `Storage.Supply.Elixirs` (B28, off).
- Lines: `makes consumables for the guild's dungeon runs (profession mode): <bot> crafts 5 x Elixir of the Mongoose. (for
  Elixir of the Mongoose; the guild storage and its bags hold 0 of it)`, `buys N x Crystal Vial from .. for consumables for the guild:
  ..`, `walks to .. to make consumables for the guild: ..`, `is level 60 (the level cap): the guild storage holds fewer
  than 20 of .. for the guild's dungeon runs and its recipes make it: its order is the profession mode`.
- Not built: buff food at a run's start (cooks make it, `CookForGuild`, but a run does not eat it), resistance potions.

### Off hands under a staff, bags that are not tidied, raw materials processed

Four of the owner's points of the evening.

- **An off hand under a two-hand weapon.** `BotDriver::OffHandUnderTwoHand`: a piece only for the off hand (held in
  it, a shield, an off-hand weapon) while the bot holds a two-hand weapon (no Titan's Grip) is no upgrade
  (`IsUpgrade`, `WantsItem`); it goes the loot filter's way.
- **Bags that are not tidied.** Read in the inventories of his guild's 40 bots (read only): Argent Dawn and Cenarion
  turn-ins (Core of Elements 2253, Evil Bat Eye 3714, Bone Fragments 2776, Dark Iron Scraps 572, Crypt Fiend Parts
  423, Savage Frond 347; quest items, which the storage does not take, S3), soulbound tokens (Scourgestones 5759,
  Insignia of the Crusade and the Dawn 159), the items of quest 6026 "That's Asking A Lot" (Thorium Bars, Unstable
  Triggers, bombs: every bot has the quest in its log), Major Healing Potions (about 58 a bot, used in fights), food
  and drink, profession tools, and a few soulbound pieces nobody wore (Brann's Trusty Pick on 26 bots). The bag sweep,
  which stores, sells and disenchants what the loot filter would, ran only with fewer than eight free slots and at a
  vendor visit; at level 60 with big bags and few vendor visits neither came. It runs every half hour now whatever
  room the bags have, and at once when a piece for the off hand lies under a two-hand weapon
  (`LootService::SweepFullBags`). With it QI1 (quest items no quest needs any more are sold, else deleted) would have
  reached the reputation turn-ins at once; until the owner decides what becomes of them, a turn-in of a repeatable
  quest that gives reputation stays with the bot, neither sold nor deleted (`LootService::QuestItemKeeps`: the Argent
  Dawn's Core of Elements, Bone Fragments and Scourgestones, the Darkmoon Faire's Evil Bat Eyes).
- **Ore into bars, processed materials on stock.** His storage held 57377 Runecloth, 7902 Thorium Ore, 7830 Dense
  Stone, 3837 Mageweave, 3447 Silk, 3398 Rough Stone, 2574 Solid Stone. `Professions::ProcessForGuild` (in
  `WorkOnProfessions` after the consumables; a look every quarter of an hour): of the recipes a character knows whose
  product is a trade good the storage takes, those whose every material no vendor sells lies in the storage above
  `Professions.ProcessAbove` (922, 1000); it uses only what lies above that line, the one with the most to spare
  first, and a product other than bars out of ore up to `Professions.ProcessStock` (923, 200; bars out of ore have no
  cap: ore is good for nothing else). Not what breaks a material apart (a Greater Magic Essence into lesser ones: it
  would go back and forth with the recipe that joins them). A vendor's material (flux) is bought from the guild's
  budget, a forge or anvil is walked to, as for gear; at the level cap a bot on the autopilot goes into the profession
  mode for it. Lines: `processes raw materials of the guild storage (profession mode): <bot> crafts 5 x Thorium Bar.
  (for Thorium Bar; the guild storage holds .. of it, and .. of its scarcest material above 1000)`, `walks to .. to
  process the guild's materials: ..`, `is level 60 (the level cap): the guild storage holds more than 1000 of what its
  recipes make Thorium Bar of: its order is the profession mode`.

### Enchantments for the guild's gear

*Since 2026-11-26* the item level is the guild bot setting `Professions.EnchantMinItemLevel` (924, default 60,
`GuildAdventure.Professions.EnchantMinItemLevel`); the quality (blue or better) stays.

Read first (read only): his Alliance guild has two enchanters at 300 (Shadow and bot A know 96 and 93 enchantments,
bot B 208), its level-60 characters wore 1 to 3 pieces of blue quality and item level 60 or more each (the death
knights 14 to 16, their campaign gear) and almost none of them had an enchantment; the guild storage held 326 Armor
Vellums, 6 Weapon Vellums, Illusion Dust, Eternal Essences and Radiant Shards. Nothing of the module put an
enchantment on another character's gear: an enchanter's own skill-ups (`EnchantForSkill`) go on its own pieces.

**How it is done.** The core puts an enchantment on another player's item only through a trade window (`Spell::
CheckCast`, `SpellCastTargets::Update`: an item target is the caster's own, or the trader's "will not be traded"
slot), and mod-playerbots answers trades by itself. The game's other way is the one players use without meeting: the
enchanter writes its recipe on a vellum (`Spell::EffectEnchantItemPerm`: the vellum is used up and the recipe's scroll
is made), and whoever holds the scroll puts it on its own piece (the scroll's use spell is the recipe, without reagents
or rod). A first Armor or Weapon Vellum holds every classic enchantment (their level is 0); the guild's scribes know both
recipes. So: the enchanter makes the scroll, it goes into the guild storage, the wearer takes it out and puts it on.

- **Which pieces.** What a guild character the AI plays wears, of blue quality or better and item level 60 or more.
  Pieces in a role store are not worn and wait until they are.
- **The best for the role.** By the stat weights the gear is rated with: the wearer's dungeon role (tank, healer) when
  it has one, else mod-playerbots' weights of its talents (`BotDriver::EnchantScore`, playerbots' reading of an
  enchantment: stats, armour, weapon damage by the weapon's speed, an equip spell, a proc for those who strike).
  Skill, riding and run speed enchantments count nothing. Nor does what works against one kind of creature only
  (Demonslaying, Beastslaying, Elemental Slayer). A death knight's weapon is left to its rune, which costs nothing; a rune
  an enchanter has overwritten comes back. An enchantment goes on only when it is clearly better (5 % and
  half a point of the weights) than the one on the piece.
- **The enchanter** (`Professions::EnchantScrollForGuild`, in `WorkOnProfessions`: after a hand-in at a hub and in the
  profession mode, a look every 10 minutes): of all the pieces, the one its recipes would improve most, with the best
  enchantment it can make now for it (materials in its bags or the guild storage, the rod in its bags), better than what
  is on the piece and than a scroll for it that lies in the guild storage. It takes a vellum out of the guild storage,
  casts the recipe on it (five seconds, `StepEnchanting`), and the scroll goes into the guild storage. A piece a scroll
  is being written for is left to that enchanter for three minutes (two enchanters do not write the same scroll). The
  best it can make now is what the piece gets: when the materials for a better one come in, it writes that one and the
  wearer puts it on over the first.
- **No rod.** Every ten minutes the enchanter looks whether enchantments it knows lack a rod
  (`Professions::LackedRods`, `OrderService::SeeToLackedRod`). When it knows the rod's recipe, it orders one of itself as
  a craft order; when it does not and a vendor sells the formula, it gets a farm order to buy it and learns it there.
  What the leader took off the lists is not ordered again. A tool whose item level lies above the level cap is none it lacks: an
  enchanter past 300 learns the Runed Fel Iron Rod from its trainer, and its ore comes from Outland.
- **No vellum.** When the best such enchantment lacks only its vellum (neither bags nor storage hold one), it orders
  10 from the guild's scribes as a craft order (`CraftOrders::Add`; the vellum recipe's ink and parchment are theirs).
- **At the level cap** an enchanter on the autopilot that has a scroll to write goes into the profession mode for it
  (as for the endgame consumables), which hands back to the autopilot when there is none left.
- **The wearer** (`Professions::UseEnchantScroll`, in its supply step, a look every 5 minutes): out of a fight, with
  nothing hostile within 30 yd, not in a dungeon or a dungeon run, not on a ship or a flight: the scroll of the guild
  storage that improves one of its pieces most for its role; it takes it out and puts it on (five seconds, it stands
  still; from the saddle it gets off). A scroll that did not take goes back into the guild storage.
- Bot setting `Professions.EnchantScrolls` (921, on; per guild and per bot: off for an enchanter, it writes none; off for
  a bot, it puts none on).
- Lines: `enchants a vellum for the guild (profession mode): Scroll of Enchant Bracer - Superior Stamina for <bot>'s
  .. (+9 Stamina instead of none, the best it can make for its role as a tank)`, `made Scroll of Enchant .. for the
  guild: into the guild storage (..)`, `takes a scroll out of the guild storage for its gear: Scroll of Enchant .. on
  its .. (..)`, `put Scroll of Enchant .. of the guild storage on its ..: +9 Stamina (was none)`, `orders 10 x Weapon
  Vellum from the guild's scribes (<bot> can make it): ..`, `is level 60 (the level cap): it can write .. on a vellum
  for the guild: its order is the profession mode`, and for each vellum out of the storage `used 1 x Armor Vellum from
  the guild storage: it writes Scroll of Enchant .. on it for the guild`.
- A cast refused because the character was moving (its AI moved it between the stop and the cast, result 51) is tried
  again up to three times with the AI held, instead of ending the job (the bot's scroll had gone back to the storage).
- No bag sweep while an enchantment is under way (`LootService::SweepBags`): the scroll or vellum lies in the bags for
  the second before the cast, and the half-hourly sweep put the bot's Scroll of Enchant Bracer - Greater Intellect
  back into the storage in the second it was taken.
- Not built: enchantments that need materials the guild does not have (Large Brilliant Shards: none in his storage) are
  not gathered or disenchanted for; the head and legs (librams and arcanums, no enchanting recipes).

### Gathering skills keep up with the zone

*Mounted on a catch-up (2026-12-03):* the mount rule is the autopilot's, and the autopilot does
not run while a catch-up goes on, so the rule of the tick the catch-up began held (mostly "walk the last yards"): a
bot walked an hour of gathering on foot. The catch-up's own step sets the mount rule again every tick.

`OrderService::CatchUpGathering` (bot setting `Professions.CatchUpGathering`, on; per guild and per bot):

- **When.** On the autopilot (`AUTO`), between two tasks, for the zone the bot quests in or is on its way to (wherever
  it stands), once a minute: for each gathering skill of its plan that has work left (Mining, Herbalism, Skinning)
  what most of the zone asks for is held against the bot's skill (`Professions::ZoneGatherUsual`: the middle one of
  all the zone's mining or herb nodes by the skill they need; for Skinning of its skinnable creatures by their level).
  When the bot's skill is below that, the catch-up begins for the skill that is farthest behind: `cannot gather most
  of what Arathi Highlands has with Mining 75 (most of it asks for 125): it catches the skill up before it quests on`.
  **Highest available nodes first & ignore grey nodes while leveling**. The rounds over nodes (`PlanGatherRound` in
  profession mode and catch-up) strictly prioritize the highest-skill available non-grey node tier first (smallest
  `skill - required`: orange up to 25 above required, yellow up to 50, green up to 100; `Player::UpdateGatherSkill`),
  and pick the closest safe reachable node within that tier. Grey nodes (`skill >= required + 100`) are completely
  ignored across `PlanGatherRound`, `GatherDetour` (`Professions::FindNode`), and map-thread `AutoLoot` while the
  character is on a profession-leveling mission (`OrderType::Craft` or gathering catch-up). A node beside the way
  while questing normally (not leveling professions) is still taken whatever its colour. **Smelting.** A miner smelts
  the guild storage's ore for as long as smelting still gives skill-ups (orange, yellow, and green up to grey: `value
  < TrivialSkillLineRankHigh`, exempt from `ProfessionsGreenMinChance`; orange/yellow smelts still sort before green
  ones), at a forge where it stands or by walking to a safe forge (`smelts for its Mining`, `walks to .. to smelt for
  its Mining`); the bars go into the guild storage, where the smiths and engineers take them (gear for the guild makes
  bars from ore as well). The storage's reserves hold. New smelts are learned where the bot stands, as the trainer
  would teach them. *Until 2026-11-14 the measure was the zone's lowest node* (`ZoneGatherFloor`, "it can gather
  nothing there"). A Silver Vein (75) stands somewhere in almost every zone up to level 50, so no miner was ever
  behind: twelve of the owner's fourteen miners of level 28 to 45 had a Mining of 44 to 110.
- **What.** The profession mode's gathering for that one skill and nothing else (`RunProfessions` with
  `BotRuntime::catchUp`): rounds over the places of nodes its skill opens and that still teach it, a hunt for skins at
  the place with the most skins to learn from, with journeys (flights) where they are far; vendor trips as usual; its
  goods into the guild storage when the bags fill. No crafting, no quests, no hand-ins meanwhile. The why line reads
  `Catching up on Skinning (27 of 100 for Duskwood): hunting Prowler for skins`.
- **Until.** The skill reaches what most of the zone asks for: `has caught up: <skill> N (was M, T
  min): back to its quests in <zone>`; the bot then picks its zone as usual and quests on. It also ends when the
  bot finds nothing its skill can gather for two minutes (`finds nothing its <skill> N can gather in reach`) or gains
  no point in twenty (`gained no point of ...`): it quests on and the zone is looked at again half an hour later.
  A change of the order ends it.
- **Worth the journey**. A catch-up only begins when the skill is at least `Professions.CatchUpMinGap` points behind
  (bot setting 910, default 25); with a smaller gap the bot quests on. A bot that has nothing else to do (the hold
  `Nothing left to do in ..`) catches up any gap. Once begun it goes on in one go until what most of the zone asks for
  is reached, through as many places as that takes. A catch-up that was given up is looked at again half an hour
  later, then one, two and four hours later, since every try is a journey there and back; one that succeeded resets
  that. And because the look is made for the zone the bot is on its way to, a bot that was away for a catch-up when
  the server restarted goes on with it where it stands instead of travelling back to its zone first.
- Fishing is not part of it (no node of a zone asks for it; a bot fishes at a hub, and in the profession mode
  travels to water its skill reaches).

### A walk that does not get on: the planner's own steps

The point is the rim of Whelgar's Excavation. Neither the navmesh nor the mount is at fault: the core's path finder
has a normal path from there to the camp (209 yd), to the raptors in the pit (125 yd) and so on. The bots come from
the camp's quest givers with a target that lies below in the pit or up on the next hill, and NewRpg's long-distance
walk (`MoveFarTo`) heads for the point nearest to its goal and sets that again every tick; at the rim that point is
where the bot stands. Routes did not help: their steps were handed to NewRpg too ("has not moved 40 s after taking its
route: it walks straight instead").

Now a walk of the planner that has not moved the bot for ten seconds (`WalkTo`: every task walk and every step of a
route; not in a fight, a cast or a flight) is walked by the planner itself from then on (`BotTask::ownSteps`,
`OrderService::OwnStep`): the core's own path to the walk's next point, about 45 yd of it per step as a point
movement, NewRpg resting meanwhile; the ground guard sees each step as before. `does not get on with its walk (N s at
(x, y), D yd to go): the planner walks it along the path itself`. The takeover of an objective walk NewRpg does not
start (above, 25 s) goes straight to this mode. Where the path finder has no way either, the step is refused by the
ground guard or leads nowhere, and the task ends by its stuck rule as before, now within about a minute. The own steps
are a stretch, not the rest of the walk: under them the bot goes on foot (NewRpg rests, and it is NewRpg that mounts),
so after 150 yd NewRpg gets the walk back; a walk that went over to own steps three times keeps them. The line also
shows up in cities (canal bridges and the mage tower of Stormwind), not only at cliffs. The stuck line names the last
own step: where to, how long ago, how far the bot is from it and whether its spline still runs. mod-playerbots' AI is
held while the planner's own steps walk (`BotDriver::PauseAI`, a step's gap at a time, renewed while the step runs; a
fight is not held). The debug line of each step (with the setting `GuildAdventure.Debug`: where from and to,
how far along the path, and how the step before ended) showed the own steps of three bots getting 1 to 4 yd each, a
step every 2 s (bot A's walk to the tigers of "Tiger Mastery", 21 of 25 steps; bot B's walk past the Wastewander
Bandits of Tanaris, 8 of 15; bot C's 5 of 11): the AI went for a creature beside the way, its movement took the step
over a moment after it began, and the check before a pull let the creature go again ("leaves .. alone on its way").
With the AI held the steps get about 45 yd each.

### Quest items from the guild

A quest that asks for an item the bot does not have was worked only when the planner knew a source in reach (a
creature, an object, a vendor, another quest). Many such items are ordinary goods the guild already owns or can make
(meat for the cooking quests, cloth, bars, an essence): `QuestSupply.cpp`, every 30 s per bot, out of fights
(`GuildAdventure.Quests.ItemsFromGuild`):

1. **Out of the guild storage**: the bot takes what its open quests still miss, where it stands (the storage is
   reached from anywhere, as for the owner). `took 3 x Bear Meat from the guild storage for quest 418 "Thelsamar Blood
   Sausages"`.
2. **From another guild character**: one the AI plays that carries the item, needs it for no quest of its own and
   does not use it itself (playerbots' item usage: its drink, food, ammunition stay) puts it into the storage, and
   step 1 takes it out.
3. **Made by the guild**: when a profession recipe creates the item (3149 items have one), the bot itself or another
   guild character in the world that knows the recipe and has the materials (bags and storage, core patch CP-7)
   crafts what is missing (`CraftService`; the crafter stands still for the casts), and step 2 brings it over on a
   later look.

Only what the storage takes travels this way (no soulbound quest items). **Vendors**: a quest item a vendor sells was
bought "for at most half the bot's money"; it is paid from the guild's budget now (`GuildBudget::Request`, the bot's
own money first, then what the guild hands it within `GuildAdventure.Budget.*`; `Cancel` when nothing was bought).

The first build also took a priest's own drinking water for it, which led to the "does not use it itself" rule.

Not built: the auction house (it needs an auctioneer and the mail for the goods), disenchanting for an essence.

### Content lock and the level cap

The owner: classic content only while the level cap is 60. Zones whose level range ends above the server's
`MaxPlayerLevel` are not loaded from `ga_zone_template` (`GuildAdventure.Zones.WithinLevelCap`, default on;
`GuildAdventureMgr::LoadTemplates`): they are missing from AUTO's zone choice, from `LEVEL_ZONE` orders
(`ZONE_INVALID`) and from the addon's zone list. With the cap at 60 that is Hellfire Peninsula (58-63) and the 14
zones after it; 42 zones stay. Before, a level-59 bot that left the Burning Steppes could pick Hellfire Peninsula
through the Dark Portal (a portal leg counts 6000 yd, the Eastern Plaguelands were farther away). Raising
`MaxPlayerLevel` brings the zones back without any other change.

A bot **at the level cap** gains no experience, so three rules change for it:

- When its zone runs dry it is not bound to the neighbourhood (3000 yd): it goes to the nearest fitting zone with three
  eligible quests, wherever that is.
- It does not grind.
- With no quest left it walks to the nearest inn and waits there ("Level 60 and no quests left for it: Idle at the inn in
  ..."). Every five minutes it checks from the inn whether a zone has a quest to pick up again, and only then leaves.

Professions, dungeons and raids will give capped bots their work later.

### Quest planner (port of the wowbot335 WAQ design)

Ported design, not code:

- **Tasks.** Every planning step enumerates: a *turn-in* per completed quest in the log (nearest ender the bot can talk
  to in the target zone, up to 2500 yd, or within 400 yd in any zone; enders farther out are *errands*, below), an
  *objective* per open objective of the quests in the log (nearest spawn of the creature/game object, or of a
  creature/game object that drops the quest item, **inside the target zone**; else the quest POI if it lies in the
  zone; else a spawn up to 1500 yd outside the zone, when it is not more than three levels above the bot: targets just
  across the border), a *purchase* for an objective item nothing in reach drops but a vendor within 3000 yd sells
  (for at most half the bot's money), and a *pickup* per eligible quest of the zone (nearest giver).
- **Item sources** (`WorldIndex::IndexItemSources`): for every item a quest asks for, the creatures and game objects
  whose loot holds it, directly or through one reference table. Rows flagged for the quest (`QuestRequired`) count at
  any chance; ordinary loot (cooking meat, "Flask of Oil", "Murloc Eye") from a 10 % chance on, so the nearest source
  is one worth killing. An item that lies inside another item (`item_loot_template`: Tallonkai's Jewel in the Gnarlpine
  Necklace) has the sources of that container, and the planner opens such a container when it is in the bags
  (`OpenQuestContainers`; locked ones are left). 2615 items have sources on the 3.3.5a world database (2174 with
  quest-flagged direct rows alone).
- **Items another quest rewards** (the chapters of "The Green Hills of Stranglethorn", the antidote of "Need for a
  Cure"): the planner picks that quest up, wherever its giver stands within 2500 yd, before it looks for a vendor.
- What is still without a source is listed in [quest-item-gaps.md](quest-item-gaps.md) with how the game hands each
  item out: 119 objectives of levelling quests, 47 of them made by using an item (the quest interactions), 10 crafted
  with a profession, the rest low drop chances, fishing, skinning and scripts.
- **Eligibility** comes from the core (`Player::CanTakeQuest`: level, class, race, previous quests and chains,
  exclusive groups, skill, reputation, daily/weekly/seasonal) plus `Player::CanAddQuest` (log space) plus NewRpg's own
  rules (`IsQuestWorthDoing`: not grey, not repeatable, not seasonal; `IsQuestCapableDoing`: at most 3 levels above,
  normal type, solo) — the same rules NewRpg applies at the giver, so the bot never walks to a giver that will not hand
  the quest out. Plus the bot's block list.
- **Ranking** (`QuestTaskRank`) and **active quest commitment**: nearby pickups (giver within 60 yd, at least 3 free
  log slots) first; then turn-ins and objectives together, nearest first; far pickups last (only with room in the log).
  Ties: more progress, then the lower quest id. Once a bot starts working on a quest's objectives (`Objective`,
  `Interact`, `Event`, `Fish`, `Escort`, or quest item `Vendor`), it commits to that `activeQuest` until the quest is
  finished — ignoring closer spawns of other quests and nearby pickup/turn-in shortcuts (active escorts, fresh script
  events and quest-partner squads still take priority). If all safe spawns of `activeQuest` are currently respawning or
  respawn-only avoided, the bot waits up to **2 minutes** (re-checking every 5 s and reclaiming respawn-only avoids as
  soon as a spawn comes back up) before setting the quest aside for 5 minutes and moving on. A single flee on a quest
  objective/interaction only sets aside that spawn/area so the bot tries another spawn; fleeing multiple times (`>= 2`
  within 30 min) or three blocked/refused task ends in a row (`QuestMissLimit = 3`, refused pulls `>= 3`) sets the
  quest aside and releases the commitment.
- **Failure rules** (wowbot335 A21, table `ga_bot_quest_block`): a quest fails when NewRpg gives up on it (no progress
  at its spot for 5 minutes), when its giver does not hand it out or its ender does not take it within 45 s at the
  NPC. A giver or ender the bot cannot get to, **or that is not there** (never in sight during those 45 s: dead,
  respawning, on patrol), is no failure: it is skipped for 20 minutes (the quest stays in the log; review H4). A giver
  or ender that was in sight but did not hand out or take the quest is skipped for only 2 minutes (in a start zone one
  giver often holds every quest: a 20-minute break left a bot idle in Shadowglen on 2026-11-12), and in the bot's
  first minute in the world such a miss is no failure at all: the bot tries again at once. The activity log records
  what the bot and the NPC looked like at that moment (§ Activity log). The first failure abandons a quest in progress
  and allows one retry; the second blocks it for that bot for good. **A completed quest is never abandoned:** after
  two failed turn-ins it stays in the log and the planner leaves it alone (the owner can turn it in when playing the
  bot).
- **Death rule** (new, wowbot335 has no counterpart): three deaths at the same quest's objectives within 30 minutes
  set the quest aside until the bot gains a level or 30 minutes pass ("Too dangerous for now: … (3 deaths); doing
  something else first"); the planner works other quests or grinds meanwhile. A quest set aside twice counts as a
  failure (A21: abandoned with one retry, blocked the second time). Three deaths during one grind task set the grind
  spot (100 yd around it) aside the same way; three deaths on the way to an NPC (giver, ender, vendor, trainer, flight
  master) skip that NPC for 30 minutes, and three deaths during a travel count like a stuck travel. A death does not end
  the task: releasing the spirit and walking back
  are not jumps, the bot carries on where it was, and its why line comes back after the revival. `.ga bot plan` shows
  the deaths of the current task and what is set aside.
- **Corpse camping**: a bot that dies a second time within 10 minutes and 40 yd of its last death (it revived among the
  mobs that killed it) takes the spirit healer at the graveyard instead of walking back: the module sends the client's
  `CMSG_SPIRIT_HEALER_ACTIVATE` through the bot's session, so the usual price applies (resurrection sickness, 25 %
  durability loss); below 40 % durability the bot runs back to its corpse instead. The ghost steps across the graveyard to the healer with a short hop. Before: a level-11 Night Elf
  revived at its corpse on the Darkshore beach and died again four times in ten minutes.
- **Grind gaps**: no quest task left → grind at the densest cluster of fitting mobs (level −3…+1, not friendly, not
  elite, drops loot) within 1200 yd inside the zone.

### Quest interactions

NewRpg walks to a quest's spot and lets the grind and loot strategies work; it never uses a quest item, casts a spell
on a quest NPC, uses a quest object or walks into an exploration trigger, so such objectives failed twice and were
blocked. For those the planner does the work itself: an `interact` task (`QuestInteraction.cpp` plans it from static
data, `OrderInteraction.cpp` carries it out).

| Plan | When (resolved per quest objective and team, cached) | What the bot does |
|---|---|---|
| use item | the quest's start item or a source item (`ItemDrop`) has an on-use spell that names the objective: kill credit for it, a spell condition naming the target creature or object, a "near" condition or a spell focus; for an item objective any item whose on-use spell creates it (the quest's own first, then the rest: handed out by the giver, from a container, from an earlier quest), the first the bot carries with all the spell's reagents | uses the item like a client (`CMSG_USE_ITEM`): on the creature or object the conditions name (Inoculating Crystal on a Nestlewood Owlkin), next to the object of a "near" condition (Neutralizing Agent at the Irradiated Power Crystal; every other try names the object as target), at a spell focus within its range (Crystal Phial at the Shadowglen Moonwell); where it stands when the spell needs no target and no place (binding pages, combining a charm's halves); on a corpse when the spell's conditions want a dead target (capture vessels, ooze jars: it attacks a living one of those creatures first) |
| cast spells | a creature objective that killing cannot credit: friendly or not attackable, with a script (C++ or SmartAI), no quest item | casts its helpful spells that can target another creature (heals first, then buffs, at most a dozen) on it until the credit comes (Gift of the Naaru on a Draenei Survivor; Lesser Heal and Power Word: Fortitude on Guard Roberts) |
| use object | a game object objective without a quest item; an item objective that only game objects hold, with no lock or an "open"-type lock (no lockpicking, herbalism, mining, fishing, inscription, no key) | a locked object with the character's open-lock spell for its lock type ("Opening", instant, as the gathering in passing), any other like a client (`CMSG_GAMEOBJ_USE`; the core's object use does nothing for a chest); takes the loot of a chest and closes it (`DoLootRelease`); a chest that had nothing for the bot although it still lacks the item it came for is set back to `GO_READY`, so its next opening makes the loot anew |
| explore | the quest has the exploration flag and an `areatrigger_involvedrelation` row | walks into the trigger and reports it like a client (`CMSG_AREATRIGGER`; a bot has no client that would) |
| provoke | a friendly objective creature with a SmartAI script that has a gossip choice and, in the script or its timed action lists, a faction hostile to players or an attack; with a follow action and a "distance to creature" event, the place where it turns | talks to it like a client (`QuestEvents::Talk`, the gossip choice of the script), leads it to its place if it follows (Travel profile, `WalkTo`, waits when it falls 20 yd behind), and fights it when it turns; the kill gives the credit. The Threshwackonator 4100 ("Gyromast's Revenge": turn the key, it follows to Gelkak Gyromast and attacks there); the only other script of this kind up to level 60 is the Deserter Agitator ("Traitors Among Us", a talk that turns some of them hostile, no follow) |

The long walk goes like an objective's: `WalkTo` (the road map's route when there is one) and the gate of task walks
(`LeaveDangerousWalk`, the spot's own creatures not counted): a spot behind a group the bot cannot take or creatures
far above it waits `Walks.PostponeMinutes` (bot A swam through five Greymist murlocs off Auberdine on NewRpg's
straight way to the Cliffspring River Waterfall and died; with the change it walked over land and filled the tube).
Spell foci without a spawn are not places to stand ("Bank" shares that focus and named the plan). The task walks to
the nearest spawn of what the plan acts on (else the objective's POI), takes over 25 yd from it (the *hold* profile:
NewRpg stands down, the bot fights back when attacked), steps into range (line of sight only to creatures), acts, and
waits 6 s for the credit (scripts react after the cast). A creature with a gossip menu or quest-giver flag gets no
cast-spells plan (that is a "speak with" or escort quest). A creature or object acted on is not chosen again by the
task; the next spawn comes when nothing is left in sight (a creature is waited for 45 s, an absent object only 5 s:
objects do not walk). The objective's POI is used only when the target has no spawn at all, and a POI spot that did
not work is set aside as an area: with the only spawn set aside (a chest waiting to respawn), the POI next to it sent
the bot straight back every few seconds. A use where the bot stands (combine pages) is not ended for a place set
aside: its spot is the bot itself, and the planner chose it again at once (a druid began and ended "The Lost Pages"
every 6 s for half an hour in a place it had set aside, 2026-11-25). Five acts in a row without progress (cast spells:
one more than it has spells) are an A21 failure, a target it cannot get close to in 3 minutes is skipped for 2. Deaths
count as at a normal objective. Each act and its result go into the activity log (`activity: <bot> quest <id>: used
item <item> (check <SpellCastResult>) on <target> ... progress before the act`, `cast <spell> (result ...)`, `used
object, looted <n>`, `entered area trigger`, `progress <have>/<need>`, `interaction failed`). One item for several
creature objectives (Umi's Mechanical Yeti on Legacki, Sprinkle and Quixxil, "Are We There, Yeti?") acts on each
objective's own creature; before that every objective listed all three and the one for Sprinkle used the item on
Legacki again (a level sweep). Every act gets the bot off its mount first (item spells and casts fail
mounted). A spawn's spot counts as reached only within 10 yd of its height, and a target more than 10 yd above or
below is walked to through NewRpg's path instead of a point movement: bot B stood 23 yd above the crates of "Filthy
Paws" in the Silver Stream Mine and the straight move down was refused by the ground guard until "cannot get close". A
POI spot's height is the surface (`GetHeight` from above), so it has no height rule.

**A follower's aid.** Some NPCs that follow the character for a quest have to be woken or called back with a quest item:
Kerlonian Evershade falls asleep every 25-90 s (Horn of Awakening, "The Sleeper Has Awakened"), Ringo faints (Spraggle's
Canteen, "A Little Help From My Friends"), Shay Leafrunner wanders off every minute (Shay's Bell, "Wandering Shay").
`QuestInteraction::GetFollowerAid` finds the item among the quest's start, source and required items whose on-use spell
names that NPC in its conditions (all three have an implicit-target condition on the NPC's entry); `NeedsAid` says when:
the NPC sleeps (stand state) or no longer follows anyone, outside a fight, for at least 2 s. `OrderService::AidFollower`,
called by the lead step of a quest event (OrderEvents.cpp, the "lead" kind), first opens the chest the item comes from
when the bot lacks it and the chest is in sight (the horn and the bell lie in a chest next to the NPC, as the quest's
item objective: `Resolve`), then walks into the spell's range, gets off its mount (item spells fail mounted), holds the
bot still for the cast (up to 4.5 s) and uses the item, again after 8 s if the NPC did not recover (Shay's Bell has a
cooldown: SPELL_FAILED_NOT_READY once or twice, then it rings), at most six times in a row. Log lines: `quest <id>: opened <chest>
for <item> (...), looted <n>, has it yes`, `quest <id>: used <item> on <npc> (<yd>, asleep|not following; check <result>)`,
`quest <id>: <npc> goes on after <n> use(s) of <item>`.

**Objects at their own interact distance** (2026-11-13): an object to open or use
counts as in reach only by the core's own test (`Spell::CheckRange` -> `GameObject::IsAtInteractDistance`: the player
inside the object's model box grown by the opening spell's range, 5 yd, its height included), not by `GetDistance`
against the plan's range. Before, a bot stopped 3 to 4 yd from an object below or above it (an Ancient Statuette on
the floor of the Zoram Strand, Sand Pears up in their trees, a Fel Cone, a Sack of Oats) and the open-lock spell
failed with `SPELL_FAILED_OUT_OF_RANGE` (97), six times on 2026-11-12/13; a bot tried the statuette for six minutes
(`OrderInteraction.cpp`, the last-yards step). An object the bot cannot get inside that box of is left after the
approach's minute, as before.

**Credit from the kill of other creatures**: some objectives name a credit creature that stands nowhere, and the
credit comes when other creatures die. The crocolisks of "The Grimtotem Weapon" (11169) cast "Captured Totem Test
Credit" (a kill credit for the Captured Totem, 23811) on their killer when they die, the Risen Husks and Spirits of
"What's Haunting Witch Hill?" (11180) "Witch Hill Information Credit" (the Restless Apparition, 23861).
`QuestInteraction::CreditSources` reads once which creatures give which credit: creature_template KillCredit1/2 and
SmartAI death events (and the events linked to them) that call `KILLEDMONSTER` or cast a spell with a kill credit
effect. The planner adds those creatures' spawns to the objective's (a kill objective, as for an item they drop), and
no interaction plan is made for such a credit creature. Before, a bot walked "the quest area" of 11169 for eleven
minutes with nothing to kill, and the friendly, short-lived Restless Apparition got a "help with spells" plan that two
bots waited ten minutes on ("no target in sight").

**A creature to weaken first** (2026-11-13, same round): the Sturdy Rope of "Raptor Captor" (11146) captures only a
raptor below 20 % health (its spell's TargetAuraState, `AURA_STATE_HEALTHLESS_20_PERCENT`); a bot used it about a
hundred times on raptors at full health, `SPELL_FAILED_TARGET_AURASTATE` (check 111). A use-item plan whose spell
wants its target below 20 or 35 % health (`InteractionPlan::weakenBelow`) is worked as a fight: the bot attacks the
creature, the AI fights it down to the line plus 30 %, then the AI is held and only white blows land (its spells would
kill it), and below the line the bot stops attacking and uses the item at once; the AI stays held 6 s for the cast and
the credit the creature casts itself (the raptor's "Raptor Capture Credit" takes 4 s). The planner does not run a task
in a fight, so this step (`OrderService::StepWeaken`) is called from the fight branch of the bot's update and four
times a second beside the pull check: once a second a warrior took a raptor from 40 % to dead between two looks. Log
lines: `quest <id>: attacks <creature> to weaken it below <n>% health for ...`, `quest <id>: used item <item> on
<creature> at <n>% health (...)`.

**An item that brings the objective's creature**: "Cleansing Witch Hill" (11183) wants the Witchbane Torch lit at the
end of the Swamplight dock (spell focus 1464, a send-event); Zelfrax (23864) then comes along a path and is the
objective, and he has no spawn. Without a plan the bot stood in "the quest area" for 314 s, NewRpg gave the quest up
and the bot took it again (a bot, a loop). The quest's own item whose spell needs a spell focus, sends an event or
summons the objective creature, for a creature without a spawn, is a use-item plan (`InteractionPlan::bringsCreature`)
where the spell wants it (at the focus, else the quest's POI); the result of the use is waited for a minute (the
creature walks up), and the AI fights it.

**Corpse items: the kill first, walked to** (same report): "The Essence of Enmity" (11161) wants Brogg's Totem used on
a slain Firemane. The "kill one first" step called `Attack()` without walking to the creature, so a bot "attacked" a
Firemane Ash Tail once a second for four minutes without a fight. It walks up now (`MoveChase`), and a creature no
fight comes of within 30 s is passed for the next (`quest <id>: no fight with <creature> after 30 s: the next one`);
the weaken step's own attack does the same.

**Keys**: the Grimtotem Key's spell opens a lock on a game object (its explicit target), and the Theramore Prisoner
its conditions name is the one set free; used on the prisoner it failed with `SPELL_FAILED_BAD_TARGETS` (12). An item
whose spell has an open-lock effect and wants a game object as target goes on a game object whose lock names that key
(`QuestInteraction::KeyObjects`: the Blackhoof Cage), from inside its interact distance with the key's spell range.
Without the key in the bags the plan is not usable, and when creatures drop it (here a quest drop of the Grimtotems,
20 %) the planner sends the bot to them first (`BotTask::fetchItem`: the task ends with `has the item for its
interaction`), then to a cage; each key is used up, so this repeats per prisoner. A key of the quest for an objective
creature that has no spawn is a plan of its own with the object's use bringing the creature (`bringsCreature`):
"Spirits of Stonemaul Hold" (11159) opens Ogre Remains with the Energized Totem, their trap summons a Stonemaul
Spirit, the AI puts it to rest. While the result of such a use is waited for, the bot attacks the objective creature
once it stands in sight (`quest <id>: attacks <creature> its item brought`): a Stonemaul Spirit stands and talks and
attacks nobody, and a bot stood beside it until the owner took over and hit it.

**Channels**: some items start a channel whose end gives the credit: the Ooze Buster of "Corrosion Prevention" (11174)
casts Ooze Channel on the ooze for 5 s (cancelled by the caster's moving), whose end kills the ooze and gives the
credit. A step or another cast of the bot's AI breaks it; a bot fought and walked through every channel after its
first one. While a channel the act started runs, the AI is held and the bot stands, out of a fight and in one (the
act's line ends with `it channels`). The Ooze Buster also needs the caster within 40 yd of a Zeppelin Power Core (its
script check `spell_ooze_zap`: the aura Energized!, which the cores give for 3 s at a time); out of it the use does
nothing, although the core's check of the cast beforehand says yes. Such script rules no data names are a hand list in
`QuestInteraction.cpp` (`NearRules`: spell, creature, yards; `InteractionPlan::nearCreature`): only targets near such
a creature are taken (spots too), the bot stands on the line from that creature to the target, 8 yd from the creature
and within the item's range of the target, and it acts only with the creature's aura on it: without it, it walks up to
the creature itself and waits there up to 15 s, else the next target (the cores lie inside the wreck and their
periodic spell wants a line of sight).

**Under water**: "Pearl Diving" (705) opens Giant Clams on the sea floor of Stranglethorn, 12 to 110 yd down, 20 of 80
spawned at a time. Three things kept the bots at 0 of 9 pearls: the spot's walk went to NewRpg, which stays at the
surface ("is stuck ... 42 yd above the floor", "spot not reached"); the look for a target reached 60 yd from the
surface, short of the deep clams; and a chest was taken only when the core activates it for the quest, which it does
only for loot flagged as quest loot (the Blue Pearl drops at 100 % without the flag). Now a spot or target under the
water the bot swims in, within 60 yd, is dived to straight through the water (a point movement without a path), the
look reaches the spot's depth below the bot, and a chest needs no quest activation. Coming up for air is the planner's
breath rule (the gaps work).

**Full bags**: a chest opened for an item objective with no room for the item gives nothing (the loot window opens,
nothing is taken) and counts as used, so the task ends "nothing left to act on here" and starts again at the next
spawn; a bot did that 16 times in a round at the Wyrmtails of "Catch a Dragon by the Tail" with 0 free bag slots (its
bags were full of green gear the bag sweep keeps). Before opening such a chest the bot checks room for the quest's
item; none: the bag sweep, and still none: the quest waits a quarter of an hour (a level-up lifts it) with the line
`no room in its bags for <item> ... the quest waits a quarter of an hour`. The use of an item that makes an item with
no room for it waits the same way (it used to restart every 30 s).

**A creature an item brings, an item its use uses up** (2026-11-24). "Echeyakee" (881)
asks for Echeyakee's Hide; Echeyakee has no spawn, the Horn of Echeyakee summons him beside his lair (its spell sends
event 2980, a summon of 3475 for three minutes). An item objective whose item no creature with a spawn drops looks at
the creatures that drop it; when the quest's own item summons one of them, or needs a spell focus or sends an event
and only one creature drops it, it is a use-item plan "use X next to Y and fight C for I"
(`InteractionPlan::brought`), and the bot attacks what it brought. Before, the quest went to "the quest area" and
NewRpg gave up after five minutes. The horn is used up by its use (charges -1): the minute for the creature runs on
without the item (the task had ended "the quest item is gone"; the bot met Echeyakee anyway at the quest area).

**An aura on the target** (2026-11-24): a spell's conditions can ask for an aura on its
target. The plan keeps the auras the target must have and must not have (`InteractionPlan::targetAuras /
targetNoAuras`, from `CONDITION_AURA` with condition target 1), and the bot takes only a creature that fits.

**A creature an object releases** (death knights stood in undying fights in the Blasted
Lands): "The Stones That Bind Us" (2681) counts the Servants of Razelikh, Grol, Allistarj and Sevine. Each is
invincible at 1 HP; its SmartAI makes the Stone of Binding of its master selectable within 40 yd when it falls to 5 %
(`SMART_EVENT_HEALTH_PCT`, `SMART_ACTION_REMOVE_GO_FLAG` `GO_FLAG_NOT_SELECTABLE` on
`SMART_TARGET_GAMEOBJECT_DISTANCE`), and the Stone's own script kills the Servant when used, the credit to the bot
that fights it. The bots fought each Servant down to 1 HP and stood there. The plan comes from those script rows, not
a hand list (`QuestInteraction::PlanReleaseObject`, `InteractionPlan::beatEntries` and `beatBelow`): out of a fight
the bot attacks the nearest free Servant of the objective within sight (the line `attacks <servant> to bring <servant>
below 5% health and use Stone of Binding`, 30 s per Servant), a chase that stands still (a bot on a ledge above its
Servant, out of its sight) becomes a walk to the Servant's own place after 4 s; in the fight (`StepWeaken`, from the
fight branch and the 250 ms loop) a Servant of the plan within 40 yd at or below its line makes the bot stop
attacking, walk to the nearest Stone of that entry within 40 yd of the Servant and use it (`uses Stone of Binding on
<servant> at 1 health`). The Stone answers within those 40 yd only, and only when the Servant falls to its line there: a fight that
began more than 28 yd from every Stone (a shot from the outside brings the Servant to the hunter) goes on at the nearest one, the
bot walks there with the Servant behind it (`the fight goes on there`). A Servant that is at its line too far from every Stone is
stunned for half a minute; the bot walks away from it until the fight ends and begins again.

**Kills that count only beside a totem**. A death event whose script gives a kill credit is read with its conditions
(`ConditionMgr`'s smart event conditions; the core checks the root event's own): no condition or a quest of the
killer's makes the creature a credit source as before; an aura on the creature itself and nothing else in one else
group makes it a *gated* source (`_gatedCredits`); anything else gives no kill objective at all
(`_conditionedCredits`). For a gated credit the planner looks for a quest item that summons a creature whose addon
aura puts that aura on the creatures around it (`QuestInteraction::PlanGated`): 11169's Captured Totem (item 33101,
spell 42452) plants a Captured Totem (23811) for 90 s, its aura 42464 casts 42454 on the crocolisks within 20 yd every
2 s, and only a crocolisk that dies with 42454 on it gives the credit. The plan "plant Captured Totem beside Mottled
Drywallow Crocolisk and kill them within 20 yd of it" (`InteractionPlan::gateKill`, `OrderService::StepGatedKill`):
next to a living crocolisk the bot plants the totem (its item cooldown is the totem's 90 s), kills the crocolisks
within its reach, pulls those within 35 yd of it to it, waits beside it, and plants again when it is gone; the AI's
own targets are only crocolisks within the totem's reach (`OffItsWork`), and neither the camp rules nor the peel take
the plan's creatures for guards (`IsCampGuard`). Ten fights against them without progress set the quest aside for half
an hour; after 12 minutes the task ends and the planner takes it up again (the interaction's own 15 minutes would give
the quest back). *Safety net:* a kill objective worked at its credit's sources (`CreditSources`) that brought no
credit in ten fights sets its quest aside for half an hour (`kills without credit`), for a condition the planner does
not read.

### Grey and failed quests

Every 20 seconds, alive and out of a fight, whatever its order, an AI-played guild character looks through its quest
log (`OrderService::CareForStaleQuests`):

- **A grey quest is abandoned.** Grey as the client paints it: the quest's level is at or below the level from
  which creatures are grey for the character (level 25: quests up to level 18). A quest without a level of its own
  is never grey. Bot setting `Quests.AbandonGrey` (on; per guild and per bot).
- **A finished grey quest** is kept while one of its enders is within 1000 yd (the planner's turn-in or an errand
  next door hands it in), and abandoned otherwise; never worth a trip.
- **A failed quest** (a timer that ran out, an escort that died while the bot was elsewhere) is given back, grey or
  not and whatever the setting says: it stayed in the log as failed for good. It goes through `FailQuest`, so the
  quest is taken again at its giver once; a second failure blocks it for that bot (the A21 rule).
- Not the quest of the running task or of the errand under way: that ends first.

Each one leaves a line; the game's own rule takes the quest's items. Nothing else is deleted.

```
activity: <bot> abandons quest 2459 "Ferocitas the Dream Eater": grey at level 21 (a level-8 quest)
activity: <bot> abandons quest 2438 "The Emerald Dreamcatcher": grey at level 21 (a level-6 quest); it was finished, but its hand-in is more than 1000 yd away
activity: <bot> abandons quest 5321 "The Sleeper Has Awakened": it failed (a timer, an escort); it is taken again at its giver, once
```

The planner did not work grey quests before either (`CollectLogTasks` skips what mod-playerbots holds not worth
doing: more than four levels below the character, a little wider than grey), nor take them; they only left the log
when it ran short (the quest log care).

### Quests the bots leave alone

NewRpg accepts every quest a giver offers that passes `Player::CanTakeQuest`, also the ones the planner has no way to
finish. Each of them used to cost a bot two rounds of five to eight minutes before the A21 rule blocked it for that bot,
and the next bot paid again (the owner's run of 2026-11-12: 11 objectives ended with "NewRpg gave up", 30 % of the logged
task time). `QuestSupport` now says "leave it" up front, from three sources:

| Verdict | Source | Example |
|---|---|---|
| listed | `ga_quest_block_template` in the world database: a hand-checked list with a reason per quest. Add a row to keep bots off a quest, delete one to let them try. A row with a `setting` applies only while that boolean module setting is on (a setting that does not exist counts as off): the 97 class quests whose reward `ClassAbilities` grants directly (pet taming, demons, stances, Bear Form, Redemption, totems) carry `ClassAbilities.Enable` | under water (The Vile Reef), needs bought items (Bartolo's Yeti Fur Cloak), the ender is out of reach (Delivery to Archmage Xylem), the attunement to Naxxramas, a level-80 raid in this client (9121-9123, 9378) |
| scripted event | the quest has the special flag "exploration or event", no area trigger to walk into and no quest item to use: it completes through a script the planner cannot trigger | escorts, defence events, talks with choices |
| learned | the planner blocked the quest with "no progress" for `GuildAdventure.Quests.LearnedBlockBots` (2) different guild bots (`ga_bot_quest_block`) | whatever the bots keep failing at |

The veto sits in the core's `Player::CanTakeQuest` (core patch CP-9, `PlayerScript::OnPlayerCanTakeQuest`) and applies
only to characters the AI plays (a bot, a watched character, a planned leader): NewRpg does not take such a quest, the
planner does not walk to its giver, and the zone choice does not count it. A character its owner plays takes any quest.
A quest that is already in the log stays there; the planner has no task for it and the quest log care (below) drops it
when the log fills up. `GuildAdventure.Quests.Filter = 0` switches the veto off.

`.ga admin quests` prints the counts and the learned quests; `.ga admin quests forget` deletes every learned block
(`ga_bot_quest_block` and the learned verdicts). Run it after the planner got new abilities, so the bots try again.

### Escorts

An escort quest completes through a script: the quest giver walks a waypoint path once the quest is taken, and the
quest is done when it arrives (and failed when the player falls more than about 60 yd behind, or the NPC dies).

- **Which quests.** `QuestSupport` takes a pure script-event quest (§ Quests the bots leave alone) for an escort when
  its giver has a waypoint path: an entry in `script_waypoint` (C++ escort scripts) or a SmartAI "waypoint start"
  action (in its script or one of its timed action lists). 84 quests on the 3.3.5a world database, about 40 of them in
  classic zones ("Protecting the Shipment", "Missing In Action", "Free From the Hold", the OOX robots). They are no
  longer vetoed; of the other script events (270 then) those with a plan are played, see the next section.
  `GuildAdventure.Quests.Escorts = 0` puts the escorts back with them.
- **The task.** An escort quest in the log yields a task *escort* that ranks before everything else, nearby pickups
  included: the NPC walks off the moment the quest is taken. NewRpg takes quests in passing, so any other task ends
  when an escort NPC next to the bot starts to move. The bot follows with the core's follow movement (behind the NPC,
  at its speed; NewRpg rests): NewRpg's own walk goes to where the NPC was and falls behind until the script fails the
  quest, which is what happened in the first try. Fights are playerbots'; the follow is set again after each.
- **Ends.** Quest complete: done, the turn-in is ordinary quest work (or an errand). Quest failed, the NPC out of sight
  for 45 s, no start within 90 s (the quest was in the log from an earlier try and the NPC stands at its spot), or 25
  minutes gone: a failure in the sense of the A21 rule, which gives the quest back so it can be taken afresh once, and
  blocks it for that bot the second time. A failed escort quest found in the log is given back the same way.
- **What the event brought and that waits**. An escort's or a stay or lead event's creatures that a script summoned or
  made hostile (a faction other than their template's), within 30 yd of the NPC (or the bot), not in a fight, hostile
  and in sight: the bot attacks them (`PickWaitingEventFoe`, `DefendWard`; activity line `attacks <creature> ...,
  which its quest's event brought beside <NPC> and which waits to be attacked`). They count on a player's coming into
  their aggro range, which this server halves (`Rate.Creature.Aggro 0.5`). Found in the world database (SmartAI
  summons without "attack the invoker" whose own script has no attack, quests up to level 60): "Questioning Reethe"
  (1273, Ogron's ambush: Paval Reethe makes Private Hallan, two Theramore Skirmishers and Lieutenant Caldwell
  hostile), "The Exorcism", "Mana Surges" and "Cleansing of the Orb of Orahil" (1955, 1957, 4961, Tabetha's Mana
  Surges), "This Is Going to Be Hard" (778, Fam'retor Guardian), "Counterattack!" (4021, the Kolkar waves), "Get Me
  Out of Here!" (6132, Maraudine Wranglers), "Wait for Sirra to Finish" (401, the enraged mounts). Not counted:
  summons whose script attacks or walks a path to the players (the Anvilrage of "What Is Going On?", Galak Assassins,
  the Spitelash of "A Crew Under Fire") and C++ escort scripts. For these quests the world database is changed too:
  each such creature attacks the nearest player within 40 yd (60 for the Kolkar waves) when it is summoned, and
  Ogron's ambush when Paval Reethe's script makes it hostile (data 2 2 from his list); so they attack a player who
  plays by hand as well. Rows with ids 50 and up; "Wait for Sirra to Finish" (401) is left as it is (its mounts belong
  to the sides' factions).
- **The bot stays beside its ward.** While its escort NPC is alive within 30 yd, the bot does not leave a fight above
  35 % health (`WardFightsBeside` in `FightEscape.cpp`: the decision to leave and the keep-away from a creature far
  above it), and the check before a pull lets it attack a creature beside the NPC whatever the count (Ogron's ambush
  is four at once: "does not pull Lieutenant Caldwell ...: the fight would cost it about 165%" had ended the escort).
  The set-off rule of an escort skips a quest that is blocked for the bot (its NPC walking off began the blocked
  escort again and again). The same holds for a quest event the bot defends at its NPC or leads an NPC through (kinds
  stay and lead, the plan's NPC): a bot, a level-29 shaman, left the first wave of three Galak Assassins at Kanati
  Greycloud ("Protect Kanati Greycloud", 4966) at 94 % health, was netted, could not shake them off and died 9 s after
  the event had ended. Whether a bot should take such an event at all (its waves judged by the bot's own fights, as
  `Risk::JudgeSummon` does for an item) is open: the quest's waves come from the giver's SmartAI action list on its
  accept.

### Quest events: talks, events at the giver, NPCs to lead

The other script events. For three kinds the world database says what a player has to do, and the planner does it
(`QuestEvents` reads, `OrderEvents.cpp` plays; `GuildAdventure.Quests.Events = 0` leaves them alone again):

- **How credit is traced.** Every SmartAI row that credits a quest ("area explored or event happens", "group event
  happens", "killed monster") is followed back to the events that start it: through its links and the timed action
  lists it sits in, through "set data" (to the rows that set that data on the creature) and through summons (the death
  of a summoned creature leads to whoever summons it), and through what the script itself brings about: "text over"
  back to the row that says the text, "has aura" back to the row that casts it. Scripts of creatures, game objects and
  area triggers; 53 805 rows, 75 ms at startup.
- **Talk** (109 plans): a gossip choice, or just greeting the NPC or game object, is at the root. For the quest's event
  ("Hidden Enemies": Neeru Fireblade, "The Smoldering Ruins of Thaurissan": the royal historian, the crystal pylons of
  Un'Goro) or for a creature credit of an objective ("Lost in Battle": the corpse; that objective is then not one to
  kill). The bot walks to it, greets it like a client (`CMSG_GOSSIP_HELLO`, a game object is used) and picks options
  until the choice is made: on each menu the option whose action menu leads to the choice (`gossip_menu_option`), so
  conditions and menus the core builds are respected. Then it waits up to two minutes for the credit (scripts hold
  speeches or send enemies first, which the bot fights); three talks without credit are a failure "no progress". A
  talk partner within 500 yd is visited wherever the bot is (the quest giver itself, an NPC in the same city); farther
  ones only as quest work of the target zone, within 2500 yd. *A credit per partner* (the objective counts more than
  one: six Theramore Guards): the wait for a credit is 25 s, the partner that gave it is left alone for three minutes
  and the nearest one not yet asked is next; eight partners in a row with nothing to say are the failure.
- **Stay** (101 plans, 14 in classic zones): the quest giver's own script reacts to "quest accepted" and the quest has
  nothing else to do: "One Shot. One Kill." (three waves on Sentinel Aynasha), "A Rogue's Deal" and "The Missing
  Diplomat" (a brawl with the giver or a man next to it), "Death From Below", "Gerenzo's Orders" (a speech). The bot
  stays within 10 yd of the giver and attacks what attacks either of them, and the giver itself once it turned
  hostile (`BotDriver::Attack`, since playerbots only defends the bot and its group). Six minutes without credit are a
  failure "no progress".
- **Lead** (2 plans): the quest giver follows whoever took the quest until it stands next to another NPC ("Mist":
  SmartAI "follow" with an end creature and an event credit; "Tooga's Quest" from the hand list). The bot walks to that
  NPC, waits when the follower is more than 25 yd behind, fights for it, and stands right next to the end NPC until
  the credit comes.
- **Clear** (1 plan, hand list only): the creature of an objective shows itself once the place around its spawn is
  empty of enemies ("WANTED: Murkdeep!"); the bot clears 80 yd around the spawn, stays and fights what comes
  (§ After the sweep).
- **Enter** (3 plans): an area trigger's script is at the root ("Resupplying the Excavation": the trigger at the
  dwarves on the road sets data on Huldar, who summons the traitor, whose death credits the quest). The bot walks
  into the trigger, sends what a client sends there (`CMSG_AREATRIGGER`), stays and attacks whatever fights next to
  it; six minutes without credit are a failure "no progress".
- **Followers that need help** ("The Sleeper Has Awakened", "A Little Help From My Friends", "Wandering Shay": the
  follower falls asleep, faints or wanders off and wants the quest's item used on it): three rows of the hand list,
  and the lead task calls `OrderService::AidFollower` of the quest interactions when that exists (it compiles with
  and without them). A follower that follows, or has left its spot, shows that its event runs: after a rest, an
  escape, a fight or a jump the lead goes on instead of giving the quest back.
- **Fresh and stale.** Stay and Lead events start the moment the quest is taken, and NewRpg takes quests in passing.
  The planner watches the quest log: a quest of these kinds that appears in it ends the running task ("a quest event
  started") and gets its event task before anything else is planned, also outside the target zone. One that has been
  in the log for longer (taken before a death, a restart, a rescue) has no event running: the bot walks back to the
  giver, gives the quest back and takes it afresh, once; the second time it is a failure.
- **What the trace cannot see** is listed by hand in `ga_quest_event_template` (world database): events of C++ scripts
  ("Pyrewood Ambush": stay; "Tooga's Quest": lead; "WANTED: Murkdeep!": clear), and quests whose script suggests a
  way that is not enough (kind `none`: "Take Down Tethyr!" needs cannons, "Gizelton Caravan" is a caravan escort in
  C++).
- **Verdicts.** A pure script-event quest with a plan is no longer vetoed (92 quests; 183 scripted events are left
  alone, down from 270; of zone quests up to level 60 it is 27, `.ga admin quests scripted` lists them: dungeon
  events, level-60 chains, battleground quests and "Survey Alcaz Island"). A traced talk comes before the guess "the giver walks, so it is an escort" (J.D. Collie walks
  for one of his quests; the three pylon quests are talks).
- **Not covered:** NPCs that follow and need an item used on them on the way ("The Sleeper Has Awakened", "A Little
  Help From My Friends", "Wandering Shay"), credit behind a creature that only appears after a kill ("Screecher
  Spirits"), events started by anything but the accept or a talk (an item used at a place, walking into an NPC's
  sight), talks whose choice gives no credit itself but starts a fight for a drop ("This Is Going to Be Hard").

Containers again: a container a quest hands out (its start item or a source item) is opened too, wherever the bot is
("Seeping Corruption": the box of empty vials), unless a quest wants it back as it is.

### Errands: hand-ins outside the zone

The quest planner works one zone, so a completed quest whose ender stands in a capital, in the next zone or across the
sea ("Report to Ironforge", every delivery) used to stay in the log for good, and the chain behind it with it (the
analysis of 2026-11-12 counted 101 such quests in classic content, blocking 65 more). An **errand** is the trip to such
an ender (`OrderErrands.cpp`): the travel code of the zone travel (flight paths, ships, zeppelins, portals) to within
200 yd of the ender, then an ordinary turn-in task.

- **When.** Every hand-in the bot can reach is due when its zone has no quest work left (before it grinds) and when it
  is outside its target zone anyway (before it travels there, and while it is on an errand: the other hand-ins it can
  reach from there follow, nearest first). In its zone and with quest work left it leaves only when three hand-ins wait
  outside or the quest log has fewer than three free slots.
- **Reachable** means: in the bot's region within 3000 yd on foot, or farther with a flight that covers the way
  (`FindFlight`, the same test a zone travel uses); across regions at most two legs (ship, zeppelin, portal), with the
  dock in walking or flying distance and, for a single leg, the ender within 3000 yd of the arrival dock. Never into a
  zone whose level range starts more than five levels above the bot. The cheapest ender wins (yards on foot, a flight
  counts 500, a leg 6000).
- **Failure.** Two stuck travels or deadly ways on one errand give it up for 30 minutes; an ender that cannot be dealt
  with is skipped like any quest NPC (the A21 rule for turn-ins). An order change forgets errands.
- `.ga bot plan` lists the running errand and every completed quest that waits for one, with the reason when it is
  not started ("the zone of the ender is too high", "too far to walk and no flight covers the way", ...). Activity
  log: `starts an errand: hand in quest <id> "<title>" at <NPC> in <zone> (about <n> yd; <k> hand-ins wait outside
  <zone>)`, `gives up the hand-in of quest ...`.

**Quest log care.** NewRpg empties the whole quest log, completed quests included, once fewer than two slots are free
(`NewRpgBaseAction::OrganizeQuestLog`), and it takes quests in passing, so the log fills with quests nobody works on.
Before that happens the planner abandons what is worth least until three slots are free again: quests the bot
out-levelled or failed, quests the planner leaves alone or has blocked for this bot, then quests it has no task for
(other zones' first). Completed quests and quests with a task stay. Activity log: `abandons quest <id> "<title>" to keep
the quest log open (<why>)`.

### Upkeep

Checked every 30 s before quests: the most worn equipped item below 25 % → nearest repairer; two or fewer free bag
slots → nearest vendor (NewRpg sells junk and buys food/water while there). After each level-up: the nearest class
trainer of the bot's class in its region, if it teaches a spell the bot can afford now → walk there and learn every
affordable spell (real cost, `Trainer::TeachSpell`). Food and drink: next section. At every vendor the module also
asks playerbots to buy what else the bot uses (ammo, reagents): playerbots' own buy gets only one kind of consumable
per call, and NewRpg buys only when it also sold something. Services farther than 3000 yd are skipped.

### Rest and provisions

The planner bought food only from 10 silver and only when a bot had none, and no bot below level 10 owned that much.

**Where it rests** (`Escape::FindRestSpot`, `GuildAdventure.Rest.SaferPlaceYards`, 40). A player does not sit down in
a camp or on a patrol's way. With a hostile creature (alive now, not far below the bot) or a hostile spawn within 30
yards the bot first walks to a quieter spot: among the points of its trail (the way it came) and three rings around it
(24, 40 and 60 yards away in eight directions) the one with the fewest hostile creatures and spawns within 30 yards,
if that is none at all or at least two fewer than where it stands (a spot with one creature fewer is not worth the
walk). The bot needs a whole path on the navmesh to it and a walk the ground guard would not cancel, and the spot is
the path's own end, so its height is the ground's (the first version kept the bot's height and sat a bot under a slope
twice); then it sits down. Once per rest, at most 12 seconds; a fight on the way ends the rest as always. The rest
line says so: `rested 7 s: ..., walked 38 yd away first (3 hostile creatures near, 0 there), ended by: rested`. Why
line "Resting: walking to a quieter place first". A spot with such a way to it is skipped. A bot below half its health
that carries food does not walk at all: it eats where it stands (a few seconds) and goes on. Right after a run from a
fight (an escape mark within 90 s and 120 yd) only a spot with nothing hostile within 30 yd counts, the eat-in-place
rule does not apply, and without such a spot in reach (40 or 100 yd) the bot walks back the way it came
(`StartTrailOut`: `it ran from a fight a moment ago and N hostile creatures stand within 30 yd: it rests farther
back`) and rests at its end; no rest begins while that walk goes on. A shaman had got away from two Venture Co.
creatures in the Barrens at 52 % health, rested 22 yd on "where 2 stood instead of 5", was attacked by three there 8 s
later and died on its next run.

**In the saddle, and the AI during a rest** (2026-11-12, found with two level-50 casters in Felwood): from level 20
the bots ride everywhere, and a mounted bot was never rested; besides, the AI of a bot that rested without food or
drink was not held, so it mounted up or walked off after a few seconds ("rested 14 s: mana 3% -> 11% ..., ended by:
moved on"). A level-50 priest that spends half its mana on one creature so fought on at 0-16 % mana, lost single
fights against creatures two levels below it and died. Now a bot that needs a rest gets off its mount (a journey,
`Travel` or `Voyage`, goes on: it rests where it arrives), and the AI is held for the whole rest, with or without
provisions (an attack wakes it at once). In the same run afterwards: 27 rests, 25 ended "rested", two by a fight, none
"moved on"; the priest began every fight at 77-83 % mana and lost no health in them.

**Without food and drink** the bot sits and waits for its own regeneration up to the rest's targets; after three times
`Rest.MaxSeconds` it goes on once it is above the values a rest starts at (before 2026-11-12: after `MaxSeconds`; a
mage without money went on at 56-68 % mana, pulled two foes and died without mana).

**Water.** Nobody sits down in the water. The water is asked from the map itself (`Escape::WaterAt`), not from the
character's cached state. A wet bot that needs a rest goes to dry land first (the quietest dry spot within 70 yards,
"went 40 yd ashore first"), or goes on without a rest when there is none. A bot whose head has been under water for
`GuildAdventure.Rest.AirAfterSeconds` (90; the core lets a character drown after `WaterBreath.Timer`, 180 s) goes
ashore to breathe ("ended by: breathed"; why line "Getting out of the water"): a bot that works a quest on the sea
floor does not come up by itself (a bot drowned at the Darkshore shore, 2026-11-12: two minutes without a fight, then
"rested 4 s: health 63% -> 0%"). The death line of the activity log now carries the height and the water: `died at
level 11 in Darkshore at (6222, 633, -4) map 1, under water for 150 s, last fought ...`.

**Rest** (`OrderService::StepRest`, `GuildAdventure.Rest.*`). Every second, for a bot on `AUTO`, `LEVEL_ZONE` or `IDLE`
that is alive, out of combat, not mounted, not in the water and not on a taxi or ship: below 65 % health or, using
mana, below 40 % mana it rests. It stops, gets the *hold* profile (no NewRpg, no "grind": nothing walks or pulls, it
still fights back), eats the best food and drinks the best drink in its bags (the module uses the item itself, as a
client would, so playerbots' thresholds do not matter) and goes on at 85 % health and 75 % mana. While the food or
drink runs the AI is paused so that no buff makes the bot stand up; a change of the combat state wakes it at once
(`PlayerbotAI::UpdateAI`). Without food and drink the bot sits and waits for its own regeneration; that rest ends
after 60 s once it is back above the start values. A fight, a death or mounting up end a rest. The task waits
meanwhile: its time limits and the stuck tracker stand still, the why line says "Resting: eating and drinking" (or
"eating", "drinking", "catching its breath") and comes back afterwards. A bot that came back to life at its corpse
with half health rests before it fights again. `FOLLOW` bots do not rest (they keep up with the owner's character).

**Provisions** (`GuildAdventure.Provisions.*`). A bot of level `MinLevel` (8) or more with at least 100 copper buys
food (and drink, using mana) at every vendor it visits: up to `Stack` (20) pieces of each, the best kind for its level
of which its share of the budget pays at least one bundle, for at most half of its money per visit (the core's vendor
purchase, real price). The owner's rules of 2026-11-12: nothing before level 8, and shopping belongs to a hub. So
below half a stack a bot goes to a vendor within `HubYards` (150) that sells what it lacks, looked for every three
minutes; the walk to a vendor from the field when fewer than 4 pieces are left is the option `TripWhenLow` (off: a bot
without provisions rests longer until it comes to a hub; on: at most once per ten minutes, while it still has some
only within 400 yards). The vendor is found by what it sells, among all vendors: the search by the "food vendor" flag
missed Brother Danil in Northshire, who sells bread and water without it, and sent a level-3 leader to Goldshire.
Below `MinLevel` only a hunter buys (its ammunition). A caster stocks `DrinkStack` (40) pieces of drink: it drinks
after nearly every fight, and without drink a level-50 mage rested 70 % of its time (65 to 160 seconds per rest).

A vendor NewRpg does not count as visited although the bot stands in front of it (seen with the innkeepers Belm in
Kharanos and Keldamyr in Dolanaar: 65-160 s there, then "gave up" without a purchase) is served by the module after
8 s within interaction distance: it buys, and repairs when the trip was for a repair and the vendor is an armorer.
`NearestService` no longer offers a vendor, repairer or trainer in a zone that starts more than 2 levels above the bot:
a level-9 priest at the eastern edge of Elwynn Forest walked to Lakeshire for food and died to a level-24 mob.

Limits: the bot rests where it stands, also between the mobs that just killed it (the death rules deal with that
place); a druid in cat or bear form cannot eat and only waits; pets are not looked at; bandages and potions are not
used (playerbots has no bandage action). The self-service at a vendor does not sell loot (NewRpg's visit does).

### Gear and the guild's budget

`GearUpkeep.cpp`, `GuildBudget.cpp`. A fight against one foe of their level cost them 25-37 % of their health, so two
foes at once were a lost fight whatever the escape logic did. The owner's rules: most gear is found or comes from the
guild storage (docs/storage.md §9); a vendor is the exception, only when one near the bot sells an upgrade and it is
within the budget; nothing is bought at a distance; the leader sets the budget.

- **At a vendor** (`Gear::BuyAt`, at every vendor visit beside food and drink): the bot buys the weapon and the
  armour pieces this vendor sells that mod-playerbots rates an upgrade for it (`BotDriver::IsUpgrade`: its class's
  armour kind, a better score for its spec), the best per place on the body, at most three per visit, through the
  core's vendor purchase, and puts them on. Log: `<bot> bought Solstice Robe (18s 69c, the guild paid 14s 31c) from
  Aldren Cordon`.
- **A vendor near it** (`OrderService::PlanUpkeep`, every five minutes): a vendor within `Gear.Buy.NearYards` (300)
  that sells such a piece within the budget (`Gear::SellsUpgrade`) gets a visit; the vendor is chosen by the risk
  rules like any other (`NearestService`). Why line "Buying better gear at <vendor>". `.ga admin gear <character>
  [<yards>]` lists what it would buy where: `<bot> (level 17) may spend 1g 27s 83c on one piece now ...`, `Hegnar
  Swiftaxe (287 yd) sells: Tabar (22s 14c), Bearded Axe (53s 5c)`.
- **From its bags** (`Gear::FillEmptySlots`, once a minute): armour the bot carries goes on where it wears nothing,
  whatever its kind. mod-playerbots alone only puts on the armour kind of the class (`RandomItemMgr::CanEquipArmor`:
  mail for a warrior below 40), so a warrior carried cloth shoulders and left its shoulders bare.
- **A warning** (`Gear::Warning`, `GuildAdventure.Gear.WarnGap`, 8): a bot of level 10 or more whose weapon (the main
  hand of a warrior, paladin, rogue, shaman or death knight; the bow or gun of a hunter; the wand of a mage, priest
  or warlock) or whose body armour on average is 8 item levels or more below its level is reported two minutes after
  it entered the world and then at most every half hour: a line in the activity log (`<bot> (level 18) wears gear
  far below its level: main hand Long Bayonet (item level 10), body armour item level 9 on average`) and a `GEAR`
  event in the guild's feed, so the owner sees whom to equip.
- **The budget** (`GuildBudget`; the numbers are bot settings the leader sets): the buyer pays up to
  `Budget.MemberPercent` (50) of its own money, **the guild bank** pays the rest. The guild bank pays at most
  `Budget.ItemPercent` (10) of its money for one item and at most `Budget.BotAllowance` (1 gold) for one guild
  character over its whole life (table `ga_bot_budget` holds what it has paid for each). An empty guild bank pays
  nothing: a bot then buys only what its own share covers. Every purchase the guild bank pays a part
  of is an event of the guild (`GEAR`: "... bought Wise Man's Belt from Franklin Hamar for 12s 54c, the guild bank
  paid 6s 80c") and a line of the guild bank in the activity log. The guild bank's gold reaches the buyer untaxed
  (docs/storage.md §10). The helper for other buyers (quest items): `GuildBudget::Request(buyer, price)` hands the
  buyer the guild bank's part and books it, `GuildBudget::Cancel` puts it back when the purchase fails,
  `GuildBudget::Available(buyer)` is the highest price it would accept now.

Limits: gold of characters that are not in the world does not count and cannot be used; vendors only sell white
items, and the vendors of the levelling zones sell hardly any weapon for the levels of those zones (the weapon
merchants stand in the cities), so in practice a bot buys when its way leads through a town; the first build ordered
such pieces "through the guild" from any vendor of the faction, which the owner ruled out the same day.

### Stat weights from wowbot335

The largest differences: stamina 0.1 for every spec that does not tank (wowbot335 0.6 to 1.7), a Blood death knight
levelling by tank weights, intellect of healers and casters far lower, attack power of Retribution, Enhancement and
hunters low, Feral and tank trees weighted towards hit and expertise. On his word the bots now judge by wowbot335's
weights:

- `tools/gen_stat_weights.py` reads the profiles of the specs the bots play and writes the world table
  `ga_stat_weight` (`data/sql/db-world/base/ga_stat_weight.sql`, 32 profiles x 3 phases): per class, mod-playerbots
  talent tree, variant (0 the tree; 1 the tank of a tree that also deals damage: Blood's bloodtank, Feral's
  feraltank) and phase (0 leveling, 1 preraid, 2 raid), the weights in mod-playerbots' stat types. A healer's spell
  power counts as healing power (mod-playerbots files spell power under both and weighs the one of the spec),
  ranged attack power as attack power, block for a death knight not at all. Run it again when the profiles change.
- mod-playerbots patch 0002 (`patches/mod-playerbots/0002-stat-weights-hook.patch`, docs/core-patches.md) gives
  `StatsWeightCalculator` a hook that runs after its basic weights and before its talent extras (Careful Aim and the
  like) and its hit cap. `BotDriver::LoadStatWeights` (startup) loads the table and puts the hook in.
- The hook takes the profile of the bot's talent tree: the leveling phase below level 60, the preraid phase at 60.
  A Blood death knight and a Feral druid take the tank variant only while their dungeon set as a tank is on
  (`BotDriver::SetRoleMode`, set by `RoleService`); a Protection warrior or paladin is a tank by its tree. The
  dungeon roles' ratings (`RoleScore`, `EnchantScore`, `BuffScore` for a role) take the role's tree: warrior and
  paladin tanks Protection, death knights and druids the tank variant of Blood and Feral; healers Holy (paladin,
  priest) and Restoration.
- A profile speaks for the stats it can list (the primary stats, hit, crit, haste, expertise, armour penetration,
  attack power, spell and healing power, mana regeneration, defense, dodge, parry, block): one it lists gets its
  weight, one it does not list is 0 unless mod-playerbots gave it a negative weight (spell power for a warrior,
  attack power for a priest: what the spec must not wear). Weapon damage, armour, threat, resistance and the bonus
  for stats nobody knows stay mod-playerbots' (wowbot335 has no weapon damage term, and its armour weight is on
  another scale), and so do its rules for armour kinds, weapon kinds and speeds and the hit cap.
- `GuildAdventure.StatWeights.Enable` (1) switches it off. Without patch 0002 the module says so at startup and
  mod-playerbots' weights stay.

### Risk

Why: with rest and provisions in place the deaths that were left came from where the planner sent the bots. It took
the nearest spawn of a quest target whatever stood around it, ranked objectives by distance alone (a level-8 priest
began "Protect the Frontier", level 10, because its prowlers were 71 yards away), grinded at the densest cluster, and
its death rule counted deaths per quest id: after "Bounty on Murlocs" was set aside the same bot died on at the same
murlocs under "A Bundle of Trouble".

`RiskModel.h/.cpp` holds the judgement, `OrderService` asks it at four places (`GuildAdventure.Risk.*`):

- **Danger of a spot** (`Risk::SpotDanger`): hostile mob spawns within 22 yards of it count one point each (0.3 when
  more than three levels below the bot, half a point more per level above it), every level of the target above the bot one point, a cave, mine or building
  one and a half (the terrain's indoor flag, remembered per spawn). The mob spawns come from `WorldIndex` through a
  32-yard grid.
- **Objective spot** (`Risk::SaferSpot`, in `CollectLogTasks`): not the nearest spawn of the target but, among up to
  twelve spawns no more than 250 yards farther, the one with the least `distance + 60 yd × danger`. Left out are
  spawns whose creature is more than `MaxFoeLevelAbove` (1) levels above the bot, one more with a pet at its side,
  spawns with a mob more than one level above that standing around them (a quest in level range whose objective lies
  between level-30 mobs: "The Totem of Infliction" for a level-24 hunter), spawns in an area the bot avoids, and
  spawns whose fight would cost the bot too much (next point); when none is left the objective gets no task for now,
  and the planner works something else (so such a quest does not keep the bot in the zone either).
- **The fight a spot means** (`Risk::SpotFightCost`, `GuildAdventure.Risk.MaxFightCostPercent`, 80): the target, if it
  is a creature the bot fights, and every creature that attacks by itself (hostile faction; the yellow ones of a
  starting area are no pack) whose spawn lies within its pull distance of the spot: the core's aggro radius (20 yards,
  a yard more or less per level above or below the bot, times `Rate.Creature.Aggro`) plus 6 yards. Each costs what the
  bot's own fights taught it (`Escape::FoeCost`: its cost of a foe of its level, 1.3 times per level above, 0.92 per
  level below (0.87 until 2026-11-13); a bot that has fought fewer than four times takes at most its level's prior: 15
  % below level 6, 25 % below 10, 40 % from there), they die one after the other while the rest keeps hitting, and a
  pet takes 40 % of it. A spot waits while that is more than 80 % of what the bot has. So a healthy bot takes a single
  foe a level above it and two weak ones at once; a bot whose gear is far below its level (cost 40 % and more per foe)
  no pair of its own level. `Risk::CanFight(player, rt, foeLevel, foes)` gives the same answer for a grind. `.ga admin
  spot <character> <x> <y> <z> [<creature entry>]` spells the verdict out: `<bot> (level 19; a foe of its level costs
  it 40%): at (-4923, -3899, 301) the target is level 19, 2 hostile spawns within reach: Mo'grosh Ogre 19 at 24 yd
  (near, counts a third), ...; the fight would cost about 100% of what it has (limit 80%, level cap 20): the spot
  waits`. Before (2026-11-12, for some hours): fixed margins, no foe above the bot's level and no pack unless the bot
  was two levels above everything in it, which left a level-3 character in Northshire without any quest work ("Kobold
  Camp Cleanup" stood at 0/8, the Defias thugs of level 3-4 were no target) until it wandered off to grind wolves.
- **Ranking** (`Risk::RankPenalty`): an objective's distance in the ranking grows by 60 yards per danger point of its
  spot and 120 yards per level its quest lies above the bot: quests at the bot's level and lonely targets come first.
- **Grind spot** (`Risk::GrindScore`, in `PlanGrind`): up to six fitting mobs within the cluster radius count for the
  spot, more than eight against it, as do the danger of the spot itself and mobs above the bot's level; before, the
  densest cluster won.
- **A level-up frees a place only when it puts the bot above what killed it there** (2026-11-12: a rogue's caution
  ended with its level-up to 16, it went straight back to the level 15-17 gnolls and died): a place set aside for its
  foes lasts until the bot has their level, a place set aside after two deaths or an escape until the bot is a level
  above the foes there, and "plays it safe" ends after its time or two level-ups, not one.
- **Vendors, repairers, trainers and innkeepers are chosen by the same rules** (`NearestService`, 2026-11-12: four of
  eight deaths of one live window were "during vendor"): not one in a place that is set aside, with creatures too
  strong for the bot around it or behind a straight way through creatures far above it (`Risk::IsSafePlace`); and one
  whose straight way leads back through a place the bot has just died at or run from
  (`BotRuntime::CrossesAvoidedArea`: the way comes within 60 yards of the middle of the place and at least 15 yards
  nearer to it than the bot stands), or whose way passes creatures two or more levels above the bot
  (`Risk::WayDanger`: the straight line for a short way, the road map's route for one over 350 yards; a level-16
  rogue was sent 520 yards to a fisherman past level-18 creatures and met three of them), is a later choice: the
  least bad of those is taken when no other is left. One behind creatures four or more levels above the bot is not
  taken at all (the trip waits). The way itself is `OrderService::WalkTo`'s matter (routes go around set-aside
  places there).
- **Death places are kept across restarts** (table `ga_bot_death_place`, `Risk::Load` / `RestorePlaces`): deaths
  within 80 yards and six hours count as one place, whatever lies between them. From the second death the place is
  set aside for 30 minutes, twice as long with every further death there (at most eight hours), until the bot is a
  level above what killed it; a death to a foe two or more levels above the bot sets it aside for two hours at once.
  A character that enters the world gets its places back ("still keeps away from 1 place where it died"). Before, the
  count lived in memory for 30 minutes: the camp above killed one bot seven times in three hours, each death more
  than half an hour or a server restart after the one before, so the place was never set aside.
- **Deaths by place and foe** (`Risk::OnDeath`, called from `OnDied`): every death is remembered for 30 minutes with
  its place. A death to a foe two or more levels above the bot sets the place (100 yards around it) aside until the bot
  is within a level of that foe (at most two hours); a second death within 80 yards sets the place aside until the
  next level or for 30 minutes. Objectives and grind spots there are not planned, whatever the quest. The older rules
  stay: three deaths at one quest set the quest aside, a second death at the corpse takes the spirit healer.
- **Playing it safe** (`Risk::IsCautious`): four deaths within 20 minutes, wherever, and the bot works no objectives
  for 15 minutes or until its next level; it still turns quests in and picks them up, and grinds at a safe spot (why
  line "Playing it safe after several deaths: grinding in ...").
- **Rescue from a death loop** (`Risk::Rescue`, `RescueDeaths` / `RescueWindowMinutes`): three deaths within ten
  minutes where the foes are four or more levels above the bot, or in a zone that starts more than two levels above
  it, and the dead bot gives the place up: it takes the spirit healer's resurrection (half health, a quarter of its
  durability) and goes home to its bind point, as a player would with the hearthstone, in one step (a ghost cannot use
  the stone, and alive at that spirit healer it would not finish the cast).
- A task whose spot lies in a place that was just set aside ends with the death (it would walk back in).

**Objective watchdog** (`OrderService::StepTask`, found while testing this): NewRpg's rule "no progress for five
minutes, give the quest up" only runs once the bot stands at the spot, and the planner's stuck rule only until the bot
was near it once. In between two bots stood 85 yards from a "Timberling Sprouts" spawn for 15 minutes. Now an
objective at a known spawn without a kill, a fight, a rest or an item for three minutes skips that spawn (20 minutes)
and takes another one; after three spawns in a row without progress the quest counts as failed.

Limits: elites are not in `WorldIndex`'s mob list, so an elite next to a spot does not count; patrols count only where
they spawn; the way to a spot is not judged (a bot can still walk through a camp on its way, the travel work); what the planner sets aside lives in memory and is gone after a restart; quest targets that are game objects
(a chest in a camp) count the mobs around them but have no level of their own.

### Leaving a lost fight

`FightEscape.h/.cpp`, called from `OrderService::UpdateBot` right after the fight tracking.

- **Estimate.** Every bot learns what a fight against one foe of its level costs it. The rest of a fight costs: the
  foes die one after the other, the weakest first, and everyone still standing hits meanwhile; a foe above the bot
  weighs 1.3 times per level, below it 0.92 times (0.87 until 2026-11-13), an elite 2.5 times. What the bot has: its
  health, for a mana user times (0.5 + half its mana). A foe that hits the bot's pet counts 0.4 of one that hits the
  bot (a warlock left a fight against two level-17 mobs, one of them on its voidwalker, ten times in a row before
  this).
- **A losing fight against one foe** is judged too, but only below 35 % health: one ordinary foe is otherwise fought
  out.
- **When.** Only fights against two or more foes, an elite, or a foe three or more levels above the bot are judged, and
  none against foes five levels below it. When the cost is above what it has times `GuildAdventure.Escape.Margin` on two
  ticks in a row, the bot leaves. A bot that follows its owner never does, and nobody does in an instance.
- **How.** It stops attacking, calls its pet back (passive while it runs), casts what its class has for it (Frost Nova,
  Sprint and Evasion, Psychic Scream and Power Word: Shield, Nature's Grasp, Stoneclaw and Earthbind Totem, Hammer of
  Justice, Hamstring ...: the highest rank it knows, when mana and cooldown allow), and runs in legs of 45 yards: away
  from the foes at first, each leg in the direction (of seven) with the fewest hostile spawns that it has a path to.
  mod-playerbots is paused meanwhile. A creature gives up 30 yards from its home once it has not been damaged for about
  11 seconds (`Creature::CanCreatureAttack`), a foe that was never hit at the 30 yards.
- **End.** Out of combat: "got away"; the place of the fight is set aside for 15 minutes (or until the next level), the
  bot's task ends and NewRpg is put to rest (it would walk on in a straight line from wherever the run ended), so the
  next walk is planned anew; the rest step takes over first. Rooted or stunned ("held fast": a Defias net): it fights on and may
  leave again 8 seconds later. Still chased after `Escape.MaxSeconds` (35): it fights on and does not run again for 90
  seconds.
- **The way out** (2026-11-12, after three bots died on the run among the Stonesplinter troggs of Loch Modan: the run
  led them into more of the camp). The bot keeps a trail of where it walked out of combat (a point every 10 yards, the
  newest 20). The first legs of a run go back along it, the way it came in: the newest point 30 to 80 yards away, if
  no hostile creature stands within 15 yards of it and the bot has a path to it; the escape line then says "the way it
  came". Without a trail, or when it is blocked, the direction is chosen as before, and the score now counts the
  hostile creatures that are alive there (more than the spawns). In a camp (hostile creatures within 25 yards that are
  not in the fight yet) the estimate grows by a fifth per creature, up to five, so the bot leaves when the second foe
  joins, not when its health is half gone. With three or more foes at once of its level or above, one level below
  counted too (`GuildAdventure.Escape.MaxFoes`, 3), the fight counts as lost whatever the estimate says: a warlock had
  stayed with three troggs until 43 % health and died on the run. Foes two or more levels below the bot are left to
  the estimate (a level-16 rogue had run from three level-12 gnolls at 96 % health and died on the run). Foes five or
  more levels below it are fought out only while the bot is above half its health (a level-19 mage ran out of mana
  against two foes of level 13 and 14 and died without a look at the estimate).
- **Stay or run.** A fight that looks lost is not left blindly: the run itself is estimated, and the bot runs only
  when that is better than fighting.
  - *The run, as measured*: from one foe a run cost 19 % of the bot's health on average, from two 22 %, from three 26
    %, from four 37 %, and took 11 to 16 seconds; 2 of 33 runs from one foe ended in a death, 9 of 72 from two, 11 of
    32 from three. The foes trail behind one another and give up 30 yards from where the fight began
    (`CreatureLeashRadius`). So the estimate counts the foe at the bot's heels for 8 seconds and every further one for
    2.5; the first estimate (15 seconds for every foe, below) was three times that and made bots stay in fights they
    could have left ("the run about 93%"). With three foes of its level on it a bot now leaves at once, not after a
    second look.
  - *The run, as first built:* every foe at the bot's back for about 15 seconds, at the rate the bot's own fights
    taught (`BotRuntime::fightHealthRate`: the share of its health one foe of its level takes off it per second, a
    running average beside the full cost, 2 % until it has fought, at least 1 %). A getaway spell that is ready
    (Vanish, Sprint, Blink, Frost Nova, Psychic Scream, Stoneclaw or Earthbind Totem, Divine Shield, Howl of Terror,
    Intimidating Shout, Feign Death, Disengage) leaves 40 % of that. The result is multiplied by what the bot's own
    runs taught it (`BotRuntime::runFactor`, 1.0 at first, 0.4 to 4): after every run the health it really lost is set
    against the estimate, and a death on the run raises the factor by half at least. `.ga bot plan` shows it ("its
    runs cost 1.3 times the estimate").
  - *The fight:* what the estimate says, times 0.75 when a spell that protects the bot is cast now (Evasion, Power
    Word: Shield, Barkskin, Divine Protection, Shield Wall; a spell that does not go out, as a shield without mana,
    does not count).
  - *The decision:* the bot stays when what protects it turns the fight (not when the number of foes alone says it is
    lost), or when it would not live through the run and the run costs more than 60 % of the fight. Staying, it casts
    what protects it and fights; it thinks about running again 12 seconds later. Else it runs, and casts its getaway,
    control and protection spells in the first four seconds as before. Log: `<bot> stays in a fight against 3 foes at
    78% health: the fight would cost it about 150%, the run about 133%, nothing to get away with (used Evasion)`. The
    escape line names the spells it cast: `... the way it came (used Sprint, Evasion): got away ...`. What it does not
    change: a bot whose gear is far below its level loses a fight against two foes of its level whatever it decides;
    the decision only stops deaths that the run itself caused.
- **A target fled from twice.** A task that ends with "left a fight" twice within half an hour for the same target
  sets it aside for 15 minutes, and twice as long each further time (at most two hours); the planner takes something
  else. An objective counts by its quest (its foes stand at many spawns; the quest is set aside like after three
  deaths, until the time is over or the bot is two levels on), a quest giver, ender or vendor by the NPC. A druid had
  started one turn-in 15 times in a row and left a fight on the way each time. Log: `<bot> sets turn-in (target ...)
  aside for 15 min: it left a fight there or on the way 2 times`.
- **Not past the rest of the camp, not into the water** (2026-11-12: a warlock ran from murlocs three times and each
  time into further murlocs). A leg is judged along its whole line: every living hostile creature that is not in the
  fight and would have the bot within its reach (its aggro range plus 5 yards, at least 12) on the way costs the
  direction 100 points, a leg that ends in the water 50; a trail point with such a creature on the way, or in the
  water while the bot stands dry, is not used. So such a leg is taken only when nothing else is left.
- **The place afterwards.** It is set aside for 15 minutes, and twice as long for every earlier escape within 100
  yards of it during the last two hours (30, 60, at most 120 minutes; "got away again (the place is set aside
  longer)"). Places that are set aside (after an escape or after deaths, `BotRuntime::IsInAvoidedArea`) hold for
  objectives, grind spots, quest interactions and, since the loop of 2026-11-12, for quest givers and enders too:
  `PlanQuests` drops pickup and turn-in candidates there and a running one ends ("place set aside after deaths or a
  lost fight"), so the bot does something else and comes back rested when the time is over or it has gained a level.
- **Log.** `<bot> left a fight against 2 foes (Defias Trapper level 13) at 95% health: got away after 10 s, health
  84%`; the fight line ends with `left` instead of `won`; the status line counts `left`; `.ga bot plan` shows the
  learned cost. Why line: "Running from a fight it would lose".
- **Keeping away** (`GuildAdventure.Escape.StepAside`): a roaming creature far above the bot is no property of a spot
  (Vultros, a level-26 rare that patrols Westfall, killed a level-13 rogue twice in half an hour). Every two seconds a
  bot looks for one within 35 yards: hostile, four or more levels above it, and a rare, an elite or on a patrol. The
  level is the creature's own plus what its health and damage are worth against an ordinary creature's (a level per
  factor 1.3: Emogg the Crusher, a level-19 rare elite with three times the health and 1.7 times the damage, counts as
  level 26; it killed a level-18 warlock and a level-17 mage that the plain level rule let walk into it). Out of
  combat it steps aside (the same run in legs, mounted too) until the creature is 60 yards away or 20 seconds have
  passed; in a fight it leaves the fight at once. The place is set aside for ten minutes, the task ends (a voyage goes
  on). (Until 2026-11-13 the same creature was not stepped aside for again within three minutes; see "No pass for a
  strong roamer" below.) Log: `<bot> keeps away from Sergeant Brashclaw (level 18 rare), 25 yd away`, then `kept away from
  ...: clear of it after 7 s`. Why line: "Keeping away from a creature far above its level".
- **With the travel work** (where the module has `GroundGuard.h` and `RoadMap.h`; both are used behind
  `__has_include`, so this file also builds without them): a leg is only started when the ground guard would not cancel
  it (`sGroundGuard.WouldCancel`), and the risk model leaves a quest spawn alone when the straight way to it (up to 350
  yards; longer walks are routed along roads) leads through creatures three or more levels above the bot
  (`sRoadMap.DangerAlong`, in `Risk::SaferSpot`).
- **Quest interactions**: their spot is chosen like a kill objective's (`Risk::SaferSpot`; a creature the bot cannot
  attack has no level of its own, only what stands around it counts: `Risk::ThreatLevel`), a POI or an area to explore
  is asked about with `Risk::IsSafePlace`, a bot that plays it safe starts none, and a running interaction ends when
  its place was set aside after deaths. The three hooks are in code only the integration branch has.
- Limits: without the road map the way to a task is not judged (a level-13 rogue walked through level-16 gnolls to
  its quest spot and died on the run from two of them); running from foes four
  levels above the bot or out of a cave costs most of its health; the learned cost starts again at every login.
- The one foe it fights: a strong creature near makes a bot leave a fight at once, but not when that creature is the
  one ordinary foe on it; then the fight's own estimate decides. A level-30 shaman attacked by level-34 Scorpid
  Terrors in Thousand Needles had left the fight six times in twenty minutes at 87 to 99 % health (`[Scorpid Terror
  (level 34) was near]`) and lost 6 to 50 % of its health on the runs, while the fights it stayed in against them it
  won at 45 to 92 %. Elites and rare elites keep the old rule.

### Casters without drink

Their money was not the reason (48 silver to 1.6 gold). Three changes:

- **Out of drink is urgent** (`GuildAdventure.Provisions.TripWhenOut`, 1): a character that uses mana and holds no
  drink at all walks to the nearest vendor that sells some, like a hunter without ammunition (`goes to a vendor
  (Innkeeper Kimlya, 529 yd): out of drink`), and buys its stack there (`DrinkStack`, 40). Food stays a matter of the
  hub. *Bounded on 2026-11-13*: only to a vendor within `GuildAdventure.Provisions.TripWhenOutYards` (600, straight
  line; 0 = never), and not while the guild storage holds drink the character can use, which the supply step brings
  within a minute wherever it stands (`StorageSupply::HasDrink`). Both are bot settings (per guild and per bot). A
  mage that knows Conjure Water takes no drink out of the storage (one took 37 of 40 bottles a priest of its guild was
  out of).
- **A mage conjures** its water in a rest when it has none (and its food when it is hurt and has none): `rested 15 s:
  ..., mana 48% -> 78%, no food, drank Conjured Sparkling Water`; the same mage had rested 100 to 128 seconds.
- **Two vendors at a hub**: when nobody near sells both food and drink, the one with the drink is taken, else the
  one with the food (a baker and an innkeeper are two people).

### A character that can heal heals itself

Its retribution paladin casts Lay on Hands and Divine Shield at critical health and Holy Light only under the shield;
a bot (level 17, Holy Light rank 3 in its book) ended its fights at 5 to 63 % health with 97-100 % mana, and sat its
wounds out in the rests. Now (`OrderService::StepSelfHeal`, `GuildAdventure.Fight.SelfHealBelow`, 45):

- **In a fight** below 45 % health a character the AI plays casts its heal on itself: a paladin Flash of Light or
  Holy Light, after a Hammer of Justice on what hits it when that is ready (so the cast is not pushed back); a priest
  outside Shadowform Flash Heal, Greater Heal, Heal or Lesser Heal; a shaman Lesser Healing Wave or Healing Wave; a
  druid in no form Regrowth or Healing Touch. mod-playerbots' AI is held for the cast. The fight line counts it:
  `fight 19 s: 1 foe at once (Redridge Brute level 18), health 100% -> 89% (lowest 44%), mana 100% -> 74%, won,
  healed itself 1 time`.
- **In a rest** without food such a character heals itself the same way while it has 30 % mana ("ate nothing
  (healed itself)" in the rest line), and drinks or waits for the mana afterwards.

### Before a pull, and after a death

The spot rule had kept the planner away from those packs (`.ga admin spot` says "the spot waits" for the three Brutes
that stand 8 yards apart); but at a spot playerbots picks its targets itself, the nearest one, and that was the pack.
And once three melee foes are on a bot, both answers are a death: creatures run faster than a player, so a run without
a getaway spell ends within ten seconds ("died on the run"), and staying does too.

- **The pull check** (`Escape::CheckPull`, four times a second while the bot is out of combat; once a second came
  too late for a charge or an instant spell, which start the fight within a fraction of a second of the AI's choice;
  not for a bot that follows its owner or its squad leader): when its AI turns to
  a creature, that creature and every living hostile one that would join (the rule of 2026-11-13 is under "Who
  joins a fight" below; at first: everything within 12 yards of the target, or with the bot's way inside its reach) go
  through the fight estimate, at full health, against what the bot has right now and the limit of the spot rule
  (`Risk.MaxFightCostPercent`); three foes of about its level are too many whatever the estimate says
  (`Escape.MaxFoes`). A pull it cannot afford is called off: the AI lets go of the target (no attack, no cast, no
  walk). For a pack, or a single foe too strong even for the rested bot, the place is set aside for ten minutes, the
  task ends, and for a minute, or until it is 70 yards away, the bot pulls nothing by itself (playerbots would turn
  to the same creature again): `does not pull Redridge Brute (level 17): 2 more would join (Redridge Brute 17,
  Redridge Brute 18); the fight would cost it about 186% and it has 100% (limit 80%)`. For a single foe the rested
  bot could afford it rests first: `waits with <creature> ...: it rests first`.
- **The rest follows the next fight.** A rest also starts when the bot has clearly less than a fight against one foe
  of its level needs under that limit (its learned cost divided by the limit, at most 95 %), and lasts until it has
  that much: a level-21 warlock whose fights cost it 80 % went into them at 85 % health and 75 % mana, which is 74 %
  of its strength. For bots whose fights are cheap nothing changes.
- **What a bot learned stays** (`ga_bot_fight_stats`): its cost of a fight, the health a foe takes per second and
  the factor of its runs are kept across restarts. Before, every restart put a bot back to the default of its level
  (40 % per foe) for its first four fights. The share for a pet now only stands in until the cost is learned: the
  learned cost was measured with the pet, and counting the pet again sent a warlock to bears that cost it 80 %.
- **Not back to life among what killed it.** playerbots uses a soulstone (or Reincarnation) at once, where the bot
  lies; a warlock died again 21 seconds after its death, at the same spot. With hostile creatures within 30 yards of
  the corpse the module takes the option away and the bot walks back like everyone else (`does not rise where it
  fell`). playerbots' own walk back already waits for a spot without creatures in reach.
- **A close call counts at once.** A target or NPC the bot got away from with less than 35 % of its health is set
  aside after that one time (a warrior got away from a named level-24 foe with 13 %, rested, walked back and died).
- **A quieter place, farther away.** When no place within the usual 40 yards is quiet enough, the search goes to 100
  yards once (a bot that entered the world inside a camp sat down to eat among the gnolls).
- **The escape line says what the leg rule did**: `[the way it came was closed (2 creatures on it); of 7 directions 5
  led past other creatures, 0 into water, 1 had no path; the one taken passes 0]`.

- **Out of a camp after a login.** A character that enters the world alive with hostile creatures within 30 yards
  (it stood in a camp when the server stopped) looks for a quiet place before anything else, like a rest does, and
  walks there before it eats, whatever its health: `entered the world with 4 hostile creatures within 30 yd: it looks
  for a quiet place first`, then `rested 6 s: ..., walked 22 yd away first (6 hostile creatures near, 0 there)`.

**The spot verdict** (`Risk::JudgeSpot(player, rt, spot)` → `Risk::SpotVerdict`, the one answer every planner
path asks: objectives, interactions, grind spots, gather nodes). A spot is not usable when the place is set aside;
when its target is above the level cap (`Risk.MaxFoeLevelAbove`) or a creature more than a level above the cap stands
within 22 yards; when as many foes of about the bot's level would join as it leaves a fight for (`Escape.MaxFoes`);
or when the fight would cost more than `Risk.MaxFightCostPercent`. What would join (changed on 2026-11-13, "Who
joins a fight" below): hostile spawns within their pull
distance in full, within 30 yards with a third of their cost, and up to 45 yards with a seventh (the spots where a
mage died three times at one gnoll camp had nothing within 30 yards and three creatures between 31 and 39). Elites,
rares and bosses count too (`WorldIndex::GetStrongSpawns`; they were in no list before): an elite as three levels more
and two and a half times the cost. `retryLevel` is the bot's level from which the spot would do (0: none within
eight levels, or the place is only set aside for a time), so a quest whose every spot waits can be left until that
level; a squad standing together raises the limits and gets such quests earlier. `.ga admin spot` prints the
verdict: "the spot waits: a creature far above the bot stands there", "... the fight would cost too much (worth
another look at level 23)".

- **A quest whose pulls keep being called off** is set aside for half an hour after the second one (`sets quest ...
  aside for 30 min: two pulls called off, its targets stand in packs it cannot afford alone`); the bot turns to
  another quest instead of walking from pack to pack. The pull check counts a wandering creature from farther away
  (its wander distance on top of the 12 yards).
- **The fight by its own numbers.** While it fights, the module measures how fast the bot takes the foes' health and
  how fast each foe takes the bot's. Against two or more foes (or one far above it) a fight that clearly goes worse
  than the bot can take (the projection is 1.2 times its health or more) is left early, whatever the learned average
  says (`[by how the fight went]`); a warrior had stayed with two orcs by its average and died with the first at
  9 %. Against one ordinary foe the measurement only replaces the average once the bot is below 35 % health (a foe
  at 5 % is finished; a first build that left single fights early gave up six close ones in ten minutes).
- **What a fleeing foe fetches counts at once**: the creature of its kind it runs to (within 30 yards) and what
  stands within 10 yards of that one are in the estimate while the bot can still walk away from one fleeing foe.
- **A rest moves** when a hostile creature that is not fighting comes within its reach of the resting bot (aggro
  range plus 8 yards, at least 15): `walked 38 yd away when something came near`, twice per rest at most.
- **The spirit healer when the corpse lies badly**: among two or more hostile creatures (30 yards) or under water
  (`will take the spirit healer: its corpse lies among 4 hostile creatures`), at its price, with gear at 40 %
  durability or more; a mage had died twice 50 seconds apart at one camp, a warlock drowned at its corpse.

- **Not into a pack on the way.** A walking bot (not mounted) looks at the next 45 yards of its way every two
  seconds: two or more hostile creatures that are not fighting and would have it within their reach, and that it
  cannot take together by the pull check's rule, end the walk: `keeps away from 4 creatures on its way that it
  cannot take together (the nearest: ...)`; the place is set aside for ten minutes and the planner routes around it.
- **Mana counts in the measurement.** The fight's own numbers are taken in the estimate's measure (health, and mana
  at half weight): a mage behind a Mana Shield lost no health for half a minute, then all of it, and left at 16 %.
- More spells for a bot that leaves or stays: Blind, Lay on Hands, Ice Barrier, Mana Shield.
- **Held fast on a run** (a net, a root): the bot casts what frees it and runs on: the human and gnome racials,
  Hand of Freedom, Blink, a druid's shift into travel or cat form (it keeps a travel form while it runs). Without
  any of them the run ends as before ("held fast, fights on") and is looked at again after eight seconds.
- **Creatures far below the bot count in a pack.** The pull check, the walk's look ahead and what a fleeing foe
  fetches left out everything five or more levels below the bot as trivial. A level-22 mage so pulled "one" level-17
  gnoll of a camp and had five on it within ten seconds, twice in three minutes; a level-16 paladin died to five
  level-13 gnolls. They count down to ten levels below now (at half the cost of a foe of the bot's level), and three
  or more foes far below the bot are judged like any other fight instead of being fought out until half its health
  is gone.

Not solved by this: what three or more melee foes do to a bot once they are on it (a third of the runs from three
end in a death, and staying is worse).

### Who joins a fight; pets; out of the place

Three things in the counting were wrong, and three in the escape.

**Who joins** (the pull check on the living creatures, the spot verdict on spawn data; one rule):

- *The call for help.* A creature that is attacked calls the creatures **of its own faction** within the core's
  assistance radius (`CreatureFamilyAssistanceRadius`, 10 yards) that would help (`Creature::CanAssistTo`). A spider
  does not come for a wolf. Within that radius plus 2 yards such a creature joins for sure.
- *Its own aggro.* Every other creature joins only when the fight comes into its own aggro radius (the core's: 20
  yards, a yard per level of difference, times `Rate.Creature.Aggro`, here 0.5) plus 3 yards; the fight is somewhere
  on the way between the bot and its target.
- *Perhaps.* A creature that walks about and is its wander distance farther off than that (the spawn data does not
  know the wander distance: 6 yards) may come or not: it counts **half**. Beyond that the camp counts as before, a
  third up to 30 yards and a seventh up to 45.
- *Half a foe is half a foe.* A creature that counts with a share counts with it as a foe to kill and as one that
  hits meanwhile. Before, its cost was reduced but it stood in the fight as a whole attacker: a single creature with
  six others 31 to 45 yards away came out at five times its cost.
- *A rare is seldom there* (hours between its lives, and one of several places holds it): on spawn data it counts
  with 15 % of its place, and not among the foes or as the strongest creature of the spot. When it is alive the pull
  check and the look-out for strong roamers see it. (A level-20 priest was kept from a gnoll camp by a rare the spawn
  data shows at two places 9 and 23 yards from the target.)

Before, everything hostile within 12 yards of the target plus its wander distance (the pull check) or within its aggro
radius plus 6 yards of the spot (the verdict) counted in full, of whatever kind. `.ga admin spot` names each
neighbour's share: `Venom Web Spider 20 at 14 yd (may walk in, counts half)`, `Ribchaser 17 rare at 9 yd (seldom
there, counts little)`; the pull check's line says `1 more would join (Venom Web Spider 19 perhaps)`. A real pack
stays a pack: the level-21 priest of the report spends over half its mana on one gnoll five levels below it (it has no
wand), two at once are its limit, and the camps it was kept from hold three and four.

The fight line now carries the pull check's count also when fewer came (`its own pull (3 expected, 1 more
possible)` on a fight against one foe), so the counting can be checked against what happened. With
`GuildAdventure.Debug` a `pull joiner` line says where each further creature of a fight came from. That line showed
that the "1 expected, 3 came" fights of a hunter at the Greymist camp were no miscount: the second and third foe had
their home 58 and 61 yards from the target and were on the bot one second after the pull, the waves of the quest
event "WANTED: Murkdeep!" it had started.

**A pet holds one foe.** A hunter and a warlock learn what a fight costs them with the pet holding the foe; a
hunter's came out at 3 %. A pull of three murlocs was so judged at 30 % and ended at 10 % health. Every foe the pet
does not hold (before the pull: all but the bot's target) now costs at least what a fight costs a bot that has
learned nothing yet (40 % from level 10, times the level factor), in the pull check, in a fight and for the spot
(`Escape::FoeCostAlone`). A fight against one foe is judged as before.

**The warrior's Intimidating Shout** never went out: it needs a foe as its target (the first effect of spell 5246 is
"target enemy"; Psychic Scream, Howl of Terror and Frost Nova are centred on the caster) and was cast on the warrior
itself. In an evening 58 runs of the warriors used a spell 5 times (Hamstring), the Shout never; a level-27 warrior
ran 35 seconds with two orcs at its back and died of it. It is cast on the strongest foe in melee range now. With
`GuildAdventure.Debug` a spell that would have helped and was refused is named once per run (`could not cast ... on
its run: cast result N`).

**Vanish and Feign Death end the fight, not the danger.**
- After one of them nothing is cast on a foe for the rest of the run: a rogue used "Vanish, Gouge", the Gouge put
  it back into the fight, and it died on the run ten seconds later.
- *Out of the fight is not out of the place.* A run used to end the moment the bot was out of combat. After a
  Vanish that is at once, among the foes: a rogue "got away after 1 s", began its rest at 35 % health between four
  orcs and was dead eight seconds later. A bot that is out of combat keeps going while a hostile creature (also one
  on its way home) is within 25 yards, until it is 45 yards from where it left the fight, for twelve seconds at
  most.

**A rider looks ahead too, and a pack gets no pass.** The look at the next 45 yards of the way ("Not into a pack on
the way") left out mounted bots, and from level 20 every bot rides. A level-22 rogue so rode off to its grind target
through three murlocs the pull check had refused seconds before, twice in forty seconds, and died of the second time.
A rider is checked against what would really have it in its aggro radius (plus 2 yards; roads lead past camps), a
walker as before. After keeping away from one strong roamer the same creature was not stepped aside for again for
three minutes, so the way past it stayed open; a pack never got such a pass (the first build was "clear of it after 1
s", started the same task again and rode into the same murlocs thirteen seconds later). The bot moves until none of
the pack is within 30 yards, the task ends (`ends grind after 7 s: a pack on its way`), and the second time within ten
minutes the task's target is set aside for a quarter of an hour, a grind target at once: `sets grind (target Dire
Condor) aside for 15 min: a pack it cannot take stood on its way there 2 times`.

**Around a pack, not away from it**. Two changes: the creatures within 30 yards of the place the bot is going to fight
at (an objective, a grind spot, an interaction, an event) are not "on its way", the pull check decides about them when
it is there; and a pack that does stand on the way is walked around, as a player would: a point beside the pack on the
side the way does not lead to, the pack's radius plus its aggro radius plus 8 yards from its middle, with nothing else
hostile on the way there and a path to it (`StartDetour`). The task goes on from there (`goes around 4 creatures on
its way ...`, `went around 4 creatures on its way after 6 s`). Only when there is no such point on either side, or
after three walks around within a minute and a half, the bot keeps away as described above and the task ends.

**Not staying when the run is clearly cheaper.** A bot with a defensive spell ready stayed in a fight whenever the
spell made it affordable: `stays in a fight against 3 foes at 86% health: the fight would cost it about 74%, the run
about 9% (used Evasion)`; the Evasion ran out, the rogue was at 30 % and died on the run it then tried. It stays that
way only when the run would cost at least 0.6 times the fight.

**A foe that runs for help brings it**. Two of the three were the deaths of a level-12 warrior, among troggs ("1
expected, 1 more possible", three came) and kobolds ("2 expected", four): both kinds run for help at 15 % health
(SmartAI action "flee for assist"; 823 creature entries have it: troggs, kobolds, murlocs, gnolls ...) and come back
with the nearest creature that would help them within the core's 30 yards. `WorldIndex::FleesForHelp` knows them from
`smart_scripts`. The pull check adds that creature for every sure foe that flees (two at most): it counts 75 % for a
character that fights in melee and 40 % for a hunter, mage, warlock or priest, who kill most runners on their way
(`Escape::FetchedShare`; `2 more would join (Stonesplinter Scout 12 perhaps, Stonesplinter Trogg 12 if one runs for
help)`). The spot verdict raises the nearest spawn of the target's faction within 30 yards to that share. With it both
pulls of the warrior come out above its limit.

**A camp is not more than three "may come" per ring.** The shares for the creatures around a spot (a third each
within 30 yards, a seventh each up to 45) stand for creatures that may come into the fight while it lasts; in a
valley with fourteen troggs within 45 yards they added up to more than four further foes, and a level-17 paladin's
fight against one trogg five levels below it came out at 202 % of what it has. Each ring counts for at most three
creatures' worth now (0.9 and 0.45 in all); a ring of three or fewer is judged as before.

**Cost by level difference, measured.** The model (13 % less per level, at most five levels) says 0.76, 0.66, 0.57,
0.50: it does not overstate what weaker foes cost, it understates it a little. Above the bot: one level 1.09 (melee)
and 1.35 (casters); the model says 1.3. Nothing was changed for this.

**A druid runs in Travel Form** (from level 16; after Nature's Grasp and Barkskin, which it cannot cast in the
form): a level-23 druid ran from three gnolls on two legs and was dead after eight seconds.

**No run a bot would not live through**. A rogue left its fights at 46, 36, 32 and 26 % health with two or three
creatures in melee and lived five to nine seconds each time; a level-12 paladin left two troggs at 34 % with `of 7
directions 7 led past other creatures`. The old rule let a bot run whenever the run cost clearly less than the fight,
also when it cost more than the bot had. Now:
- a bot does not turn its back when the run would cost 90 % or more of the health it has; it stays, casts what
  protects it and fights on (`stays in a fight ...: ... the run about 113% (it would not live through it)`);
- when the first leg of a run leads past further creatures and no spell went out that shakes the foes off (Sprint,
  a nova, a fear, Vanish ...), the run is called off at once: `left a fight ...: no open way, fights on after 0 s`;
- what protects a bot is cast when the second creature is on it, not when it turns to run: Evasion, Barkskin,
  Divine Protection, Shield Wall, Ice Barrier, once per fight (`Escape::StepDefend`; the fight line ends `, used
  Evasion`). The rogue's Evasion used to go out with the run, where it dodges nothing; it is no longer cast for a
  run. Its pulls of two orcs three levels below it had been judged affordable and took all its health twice in two
  minutes;
- a shaman slows the nearest foe with Frost Shock before it runs;
- the look for hostile creatures after a Vanish (see above) left out everything six or more levels below the bot:
  the rogue "got away after 1 s" from level-18 murlocs, sat down among them and died. They count down to ten
  levels below now.
The outcome of every run is in its line (`got away`, `died on the run`, `held fast`, `could not shake them off`,
`no way out`, `no open way`), so the share that ends alive can be counted.

**Home from a place that keeps killing it.** The rogue died five times within sixty yards in eleven minutes; the place
was set aside from the second death on, but the bot walks back to its corpse, stands up in the middle of the place,
and every way out leads through what killed it. From the third death at one place (within six hours) it goes home
instead, like a bot in a death loop among creatures far above it: resurrected at the price of the spirit healer and
moved to its bind point (`... it gives the place up and goes home`).

**A warlock's pet goes first, and it is a Voidwalker.** The trace of a level-23 warlock showed its pet at 99 to 100 %
health through every fight, the creature on the warlock from its first cast. Two causes: mod-playerbots never sends a
pet at a target by itself (its "pet attack" is a chat command; the pet joins when its master is hit), and its strategy
for a demonology warlock is "felguard", whose fallback below level 50 is the Succubus from level 20 on, which holds
nothing. Now a warlock without a Felguard gets the strategy "voidwalker" (`BotDriver::ResetStrategies` /
`SyncStrategies`), and when the pull check lets a pull pass the pet is sent at the target and the warlock waits until
it is there (four seconds at most) before its own first cast. A hunter's pet goes with its master's first shot
already.

**Attacked in the saddle.** The paladin of the next paragraph, and a shaman a round later (`fight 64 s: 1 foe at once
(Root Thresher level 7) ..., died, its target at 100% health, no damage done in its first 12 s (last action "",
without a target)`), had both just taken "The Kessel Run": the quest puts the character on an elekk (source spell
31973, a mount aura, 15 minutes). mod-playerbots gets off an ordinary mount when it is attacked, but not off this one,
and a mounted character neither fights nor runs. A character that is attacked and still mounted (or in a vehicle)
after four seconds now gets off: `gets off its mount to fight: attacked in the saddle for 4 s`. The quest is not
failed by that (the core casts the source spell on accept and nothing else looks at it; the quest's talks count on
foot).

**A caster runs to range while its foe is rooted** (`Escape::StepBack`). The fight trace (below) showed what a frost
mage does: it opens at 30 yards, casts Frost Nova when the creature is on it, then walks backwards five yards at a
time (mod-playerbots' "flee", `Playerbots.FleeDistance`) until it is out of melee reach, about ten yards away, and
casts again; the creature is back on it a second and a half after the root ends, and the rest of the fight is cast in
melee. A level-23 mage lost 44 % of its health to one creature a level above it that way, and 19 % in a fight in which
it could Blink. Now a mage, warlock, priest, hunter or druid in caster form whose every attacker in reach is rooted or
stunned for three seconds more, one of them within 14 yards, stops its cast and runs to 24 yards from it, away from it
or up to a radian to either side, not past other creatures, not into water, with a path and in sight of the foe; the
fight line says `ran to range 1 time`. A small sample; the learned cost of its fights will show it.

What the traces showed for the other two: a level-20 shadow priest without a wand opens with its instants and a
Mind Blast and then casts Smite until the creature is dead, 65 % of its mana for one creature of its level (its
shield keeps its health at 100 %); a wand would end the fight for nothing. A level-23 demonology warlock's
fights cost it 16 % health and 22 % mana, though its pet stood at full health throughout: the creature was on
the warlock from the first cast.

**The wand in place of a filler**. mod-playerbots' casters reach "shoot" last: the priest above cast its Smites with a
wand in its hand. Against one creature, at half health or more:
- a priest that has no Mind Flay yet shoots its wand between its Mind Blasts once its pain is on the target and its
  mana is at 85 % or less; a Smite or Holy Fire that has just begun is stopped for it;
- a priest, mage or warlock finishes a creature at 20 % health or less with the wand when its own mana is below 60 %.
  Not with two creatures on it (every second counts more than the mana there), not in Shadowform, and not while a Mind
  Blast, a heal or a shield is being cast. The fight line ends `, used its wand`. The opening (shield, pain, Mind
  Blast) is still about a third of its mana.

With `GuildAdventure.Debug` a character that uses mana writes a line every two seconds of a fight: `fight trace
8 s: health 90%, mana 75%, casts nothing, standing; Skeletal Horror at 53% health, 3 yd away, on the bot, rooted`.

**Twelve seconds without damage.** A level-11 paladin stood 62 seconds in a fight against one creature of its
level, its target at full health to the end, never healed itself, never ran, and died; nothing in the log says why.
A fight in which the foes have lost nothing after twelve seconds now notes what the bot was doing at that moment:
`..., died, no damage done in its first 12 s (last action "...", without a target, rooted)`.

**The death line says what the bot died of.** `last fought` named the last creature the bot had ever fought: a druid
died of fatigue on a sea route and its line named a creature of another zone, eight minutes and a voyage earlier.
A fight that ended more than 20 seconds before the death is given with its age (`last fought Dark Strand Fanatic
(level 16) 8 min before`), and the line says `not in a fight`, `of fatigue in deep water (no fight)` (the core's
"dark water") or `drowned (no fight)` (a minute or more under water).

- *Creatures below the bot cost more than the estimate said.* The estimate took 0.87 per level (0.66, 0.57, 0.50). The
  same factor divides a fight's cost when the bot learns from it, so a bot that fought creatures below its level
  learned a cost for its own level that was too high: a shaman's went from 0.39 to 0.51 in one round of crocolisks one
  to five levels below it, a tank's to 0.30, and spots of their own level were then refused for them.
  `CostPerLevelBelow` is 0.92 now (0.78, 0.72, 0.66). The learned values correct themselves with the next fights (a
  moving average); nothing is reset.
- *The helper does not come alone.* A foe that runs for help comes back with the nearest of its kind within 30
  yards, and what stands within the assist radius of that one comes too. The fight's own estimate knew that
  (`AddFetched`), the check before a pull and the spot verdict counted the helper only: a level-17 warrior pulled
  "1 expected, 1 more possible" among gnolls twice in ten minutes and had four on it both times, the second its
  death. Both count up to two of the helper's neighbours now, at the helper's share (75 % for a melee character,
  40 % for one that fights at range); the pull line says `..., Riverpaw Bandit 17 with it`, `.ga admin spot` says
  "and so do up to two that stand with that one".
- *No pass for a strong roamer.* A level-14 mage kept away from a level-26 rare beside a quest giver, started the
  same pickup again 26 seconds later, walked into the rare (the three-minute pass) and was dead in two hits. The
  pass is gone: the bot keeps away every time, and the planner counts it against the task's target as it does for a
  pack: the second time within ten minutes the target is set aside for a quarter of an hour (`sets pickup (target
  ...) aside for 15 min: a creature far above its level stood on its way there 2 times`).

- *A fight in the water costs what it costs on land.* The factor of three came from a druid that stayed in aquatic
  form; `LeaveTravelForm` ended that. Measured over one night: 83 single fights in or under water of 14 bots, none
  lost, at the cost of their fights on land (a hunter 0.12 against 0.10, a priest 0.35 against 0.29, a rogue 0.16
  against 0.18, a shaman 0.25 against 0.27). The factor is gone from the check before a pull, the spot verdict and the
  decision to leave a fight. It had refused pulls in every pond: `<bot> does not pull Young Wetlands Crocolisk (level
  22): 1 more would join (Fen Dweller 21); the fight would cost it about 147%`, while its fights there ended at 94 to
  100 % health.
- *A rider's pet counts.* The core puts a pet away when its master mounts and calls it back at the dismount, and
  the check before a pull runs while the bot rides up to its target: the pet counted as absent and every foe as one
  the bot fights alone (at least 40 % each, the cost of a bot that has learned nothing). `FightNeed` takes a pet
  that is put away for the ride as there.
- *The armour a mage never puts on* (`OrderService::StepSelfBuff`). mod-playerbots' mage casts an armour spell only
  once it knows Mage Armor (level 34) or Molten Armor; nothing asks for Frost Armor or Ice Armor alone. A mage without
  any armour spell on casts Ice Armor, else Frost Armor, while it does not know Mage Armor. Looked at every five
  seconds, not mounted, not while it casts or runs. Line: `<bot> puts on Frost Armor (mod-playerbots does not at its
  level)`.
- *What a mage's fight looks like*: the creature is on the mage at the start, Frost Nova, the run to 24 yards takes
  four seconds, two Frostbolts land while the creature is held, then it is back in melee for the second half of the
  fight, where every hit pushes a cast back. That half is where the 15 to 59 % of its health per creature go. Frost
  Armor slows what hits it; a second step back when the creature arrives again (Blink) is not built.

*A level-25 mage whose single fights cost it 55 % was sent to lumber piles in the Warsong lumber camp and died to two
level-28 Horde Scouts that walk through it. Three gaps of the spot verdict (`Risk::JudgeSpot`, the same for kill
spots, interaction spots and places, `Risk::IsSafePlace`):
- *A creature the bot cannot beat alone counts in full.* The rings around a spot count a creature with a share (a
  third within 30 yards, a seventh up to 45): a share of the cost of the fights it joins. For a creature whose
  fight alone costs the bot more than it may spend (`Risk.MaxFightCostPercent`), a share of its cost is a share of
  the bot's deaths. Such a creature counts in full within 30 yards and 60 % up to 45 (one far off is a risk worth
  taking, two are not). `.ga admin spot`: `Horde Scout 28 at 23 yd (too strong for it alone, counts in full)`. A bot
  whose fights are cheap is not touched by this: for one that pays 20 % per creature of its level, a creature three
  levels above costs 44 %.
- *Patrols.* The verdict knew where creatures spawn, not where they walk. `WorldIndex::GetPatrolPoints` holds a
  point every 12 yards of every waypoint path of an indexed creature (140,697 points); the nearest point of each
  patrol near a spot counts like a creature that may walk in (half at most, less on a round longer than 400
  yards), and in full when the bot cannot beat it and its round is short. `Warsong Shredder 27 on patrol, its way
  37 yd from here (a round of 213 yd; counts 15%)`.
- *The other side's guards.* The mob index left out creatures without loot, which is what town and camp guards are
  (Horde Guard, Splintertree Guard, Tarren Mill Deathguard, Hammerfall Guardian, level 40 to 50). They are on the
  danger list now (never grind targets); civilians are not. At the Crossroads: `Horde Guard 40 at 23 yd (too strong
  for it alone, counts in full)`. The same for creatures with a service flag that are hostile to a side of players:
  a city's guards answer questions, to their own side (Orgrimmar Grunt, Razor Hill Grunt, Bluffwatcher, Stormwind
  City Guard carry a gossip flag, and every creature with a flag was left out).
The mage's other death of that round was on a ride through a harpy canyon (two casters of its level came at it,
the run from casters does not shake them off); that is not changed here.

- *Two foes.* The estimate let every foe still standing hit for the whole time the one before it is killed: two foes
  of the bot's level were three single fights, three were six. The second foe seldom hits from the first second, and
  part of a fight's cost is mana and the way in, which a second foe does not double. Each of the others still standing
  counts half a foe now (`Escape::OthersShare`): two foes are 2.5 single fights, three 4.5. The same in the check
  before a pull, the spot verdict (`NeedOf`), `Risk::CanFight` and the decision to leave. "A pull it cannot afford"
  was 5 to 8 minutes per round for the bots whose single fights cost 27 to 39 %: for them every pair was refused.
- *Each kind of creature has its own cost* (`BotRuntime::foeCost`, table `ga_bot_foe_cost`). A level-17 mage's fights
  cost it 23 % on average: 0 to 8 % against boars, and 66 %, 98 % and twice its life against Black Dragon Whelps of
  its level (they cast, it cannot hold them off). One average for all sent it back to the whelps and kept it from
  pairs of boars. A bot remembers what a fight with each kind of creature costs it, against one of its own level (the
  mean of its first three fights with the kind, then a running average; a death never lowers it). From the second
  fight with a kind on (or the first that took 80 %), the check before a pull and the spot verdict use the kind's
  number, not below half the bot's average. A kind that costs it one and a half times its average and at least half
  its strength no longer raises the average. Lines: `<bot> has learned that a fight with Black Dragon Whelp costs it
  about 92% (its fights cost 30% on average): it judges that kind by itself from now on`; `.ga bot plan` lists `kinds
  of creature that cost it more`. Per character, not shared: what a kind costs depends on the class (creatures with
  mana cost a druid 1.8 times its other fights and a shaman 0.8 times).
- The fight line of a single fight says `, it was attacked` when the bot had not begun it.

- *Rested before the walk.* After a fight a bot rests below 65 % health. A level-17 warrior set out at 80 % for a
  target 211 yards away through the Riverpaw gnolls, was attacked at 65 %, two became four, and neither staying nor
  running would have saved it. When the straight line to the task's target is longer than 60 yards and has hostile
  creatures of about the bot's level along it (the road map's danger; the last 30 yards belong to the target), the bot
  rests first until it has 90 % of its strength. Not in the saddle, once per target, and not while something hostile
  is within 30 yards. Line: `rested 4 s: health 69% -> 94%, ate Stormwind Brie, before a walk of 404 yd past level-30
  creatures, ended by: rested`.
- *Out of the place the way it came.* A level-20 warrior had fought its way into a gnoll camp, called its next
  pull off ("3 more would join"), was given a task 515 yards away, turned to walk there through the rest of the
  camp and had three gnolls on it four seconds later, with no direction open. After a pull that was called off,
  when hostile creatures stand within 28 yards, the bot goes back the way it came (its trail) until none is within
  30 yards, and only then turns to its next task (`Escape::BackOut`; the keep-away of a pack carries it on). Line:
  `backs out of the place after the pull it called off: 3 creatures within 28 yd (the nearest: Redridge Brute level
  18, 12 yd away)`, then `kept away from ...: clear of it after N s`.

- *The shares of creatures that may join, as counted.* A creature counted as sure came in 55 of 100 cases ("2
  expected": 1.55 foes on average); a creature that "may walk in" or that a fleeing foe might fetch came in 11 of 100
  (468 pulls of "1 expected, 1 more possible": 1.11 foes). The sure ones stay whole: a pull has to be survivable when
  they all come. The others counted half (wanderers) and 75 % or 40 % (fetched, for melee and ranged characters); they
  count a quarter, and 35 % or 20 %. The rings of the spot verdict, which stand for the same creatures before the bot
  is there, go from a third and a seventh to a fifth and a tenth. `.ga admin spot` says "counts a quarter / a fifth /
  a tenth".
- *Four levels above the bot is too strong, whatever the estimate says.* The cost per level is capped at five
  levels, so for a bot whose fights are cheap a boar seven levels above it "cost 48 %": Bellygrub, level 24, wanders
  among the level-16 boars of "Redridge Goulash" and killed a level-19 warrior and a level-17 paladin (twice in 39
  seconds: it stood up at its corpse beside the boar). Three changes: in the spot verdict such a creature counts in
  full within 30 yards and costs at least all the bot has (`the fight would cost about 133%`); the look-out for
  strong roamers also sees an ordinary creature four levels above the bot once the bot is within its aggro range
  plus 8 yards (`keeps away from Bellygrub (level 24), 10 yd away`; rares, elites and patrols are seen from 35
  yards as before); and a bot whose corpse lies within 30 yards of a creature worth three levels more than it
  takes the spirit healer (`will take the spirit healer: its corpse lies beside Bellygrub (level 24)`).
- *Only what can reach the bot.* The Sewer Beast, a level-50 rare, swims in Stormwind's canals below the bridges.
  A level-25 rogue "kept away" from it four times in 70 seconds, 26 to 33 yards above it, on its way to a hand-in
  in the city; the hand-in was set aside and the place avoided, which sent its next walk of 306 yards over
  Goldshire. The look-out now asks for a whole path between the bot and the creature that is at most twice the
  straight line (or 25 yards more): from the streets to each of the canal's spawns the core's path is incomplete.
  A creature in the water to which there is no path counts only at about the bot's own height (it may come
  ashore). Caged creatures and creatures behind a wall are the same case.

**Careful pulls.** Until then the pull check could only say no: of 521 objective tasks of one live window 110 ended "a
pull it cannot afford". `GuildAdventure.Pull.Careful` (1; a bot setting):
- *Where the fight will be.* Who joins a fight depends on where it is: the creatures of the target's faction within
  the core's 10 yards of it come wherever the fight is; everything else only comes when the bot enters its own aggro
  radius. `JudgePull` counts for a place: the target's own for a class that fights in melee, the place it stands at
  for a caster without a pet (its distance from mod-playerbots, about 25 yards; a pet runs up to the target and
  brings what stands there, so a hunter and a warlock are judged at the target as before).
- *One that stands alone first.* When the target has company (or the fight is not affordable), the bot looks at the
  five nearest creatures of the same kind within 45 yards every two seconds and turns to one that would come alone:
  `turns to a Skeletal Mage that stands alone (34 yd) instead of the one with 2 beside it (Skeletal Warrior 21
  perhaps, Skeletal Warrior 22)`.
- *Else one creature is brought out.* A bot that fights in melee plans a pull to its own side (`PlanPull`) and takes
  it when fewer creatures count there and the fight is affordable there. With a ranged opener: the bow, gun,
  crossbow or thrown weapon in its hands, else a spell of its class (Hand of Reckoning, Avenger's Shield, Exorcism;
  Earth Shock, Lightning Bolt; Faerie Fire (Feral), Moonfire, Wrath; Death Grip, Icy Touch, Death Coil; Heroic Throw,
  Taunt; what its stance or form allows, what it has the power for). It walks to a point at most 28 yards from the
  creature, casts, and waits there until the creature is with it. Without an opener, and only for a creature that
  attacks on sight: it walks to just inside the creature's aggro radius and 10 yards back along the way it came.
  mod-playerbots is held meanwhile and gets the target back when the creature is within 6 yards. Lines: `pulls
  Pygmy Venom Web Spider (level 19) to it by walking into its sight (8 yd) and 10 yd back: 1 fewer would join than
  at its place (Starving Dire Wolf 20 perhaps)`, `pulls ... to it with Throw from 27 yd: ...`, then `pull of ...:
  the creature came to it after 7.3 s, 18 yd from where it stood`. Other ends: `the creature fights from a
  distance, the bot goes to it` (a caster or archer that does not come: after 2.5 seconds without it coming closer),
  `the creature did not come for it`, `called off (something else attacked it / it fights someone else / it did not
  get to its place / it runs)`; a pull that did not work is not tried on that creature for 45 seconds.
- *The same pull for a group* (`Escape::BeginPull(player, rt, target, fightAt)`): the bot opens on the creature the
  caller names and brings it to the place the caller names (a dungeon run's tank and its group's place). While
  `BotRuntime::pull.active` nothing else may move the bot or give it a target; `OrderService::Update` steps every
  pull four times a second; `Escape::CancelPull` hands the bot back.
- Why line of the planner: "Pulling a creature out of its group".

**Rests only below the leader's thresholds.** That rest is a setting of its own now, `GuildAdventure.Rest.BeforeWalk`
(percent; a bot setting), and off by default. What still starts a rest above the thresholds: a fight the bot's own
fights say it cannot afford with what it has (`waits with ...: it rests first`; 37 of the 646, mostly a second or
two), and going ashore for air.

**Drinking above the mana threshold.** Two causes, neither of them a rest that began above the thresholds:
- *mod-playerbots drinks by itself.* Its grind strategy has "drink" and "food" as default actions, and they judge
  by their own numbers: drink below 85 % mana (a constant in `DrinkAction::isUseful`), food below
  `Playerbots.LowHealth`. A bot working on an objective so drank after nearly every fight without any rest of the
  module: the leader's paladin took ten drinks in five minutes with "0 rests" in its status line. The module puts
  its own versions of the two actions into each bot's AI context (`BotDriver::GuardConsumables`, once a minute and
  after a login): they add the leader's thresholds (`Rest.BelowMana`, `Rest.BelowHealth`) and leave everything
  else to mod-playerbots. No patch of mod-playerbots.
- *A rest of the module ate and drank up to both "until" values once it ran.* A rest begun for health at 60 % drank at
  80 % mana. Now food is for health below `Rest.BelowHealth` and drink for mana below `Rest.BelowMana`, each on its
  own, at the rest's start or while it runs; the rest ends when what it was for is at its "until" value. The rare rest
  before a fight the bot cannot afford may still use both, the drink only once the health is back at its "until" value
  and the bot is still short (a mage's rest begun for health at 48 % drank at 49 % mana three times in one round,
  because health and mana together were too little; the food alone mended it).

**Consumables out of the guild storage, one piece at a time.**
- *In a rest.* A character with First Aid bandages itself first when the rest began for its health (its own
  bandage or one out of the storage, the best its skill allows; once per rest). Then food for health and drink for
  mana as before, but from the storage when the bot carries none: one piece, taken out in the second it is used.
  The bags are not filled from the storage any more, and while the storage has food or drink for a bot it buys
  none; what it still carries from a vendor is used up first.
- *In a fight* (`OrderService::StepPotion`, every 1.5 s): below `Fight.PotionBelowHealth` (35 %) a healing potion;
  a mana user below `Fight.PotionBelowMana` (15 %) a mana potion while its target has more than a quarter of its
  health left. The best potion of its bags and the storage. A character that heals itself does that first (it
  begins at 45 %). One potion per fight is the game's rule. A raid's tank uses it for armour: when a boss is on it
  (`OrderService::StepTankPotion`), it drinks the best Stoneshield potion of its bags and the storage. The guild's
  alchemists make those as one more kind of consumables (`Professions::ConsumablesForGuild`).
- *On a task with fights*: a scroll of the main stat (and elixirs, when `Storage.Supply.Elixirs` is switched on;
  it is off by default), looked at once a minute with the other supplies (not for every fight: a buff of half an
  hour for the fights of a quest objective, a grind, an escort or a quest event, one scroll per bot per half
  hour; nothing for walks, hand-ins, vendor trips, farm orders or dungeons).
- The pieces of each kind and the two thresholds are bot settings (`Storage.Supply.Provisions`, `.Potions`,
  `.Bandages`, `.Scrolls`, `.Elixirs`, `Fight.PotionBelowHealth`, `Fight.PotionBelowMana`), per guild and per bot.

**A pull the rested bot could afford: it rests first.** Since the bots drink only below the leader's mana threshold
they stand before their next target at about 80 % of their strength, where mod-playerbots had topped them up to 85 %
mana after every fight. The pull check answered "rest first" only for a single foe and refused a target with company
outright: `does not pull Syndicate Mercenary (level 31): 2 more would join ...; the fight would cost it about 73% and
it has 82% (limit 80%)`, and the task ended. Task endings on a refused pull rose from 20 in 27 minutes to 51 in 22.
Any pull the rested bot could afford now gets `waits with X (level N): 2 more would join (...); the fight would cost
it about 73% and it has 82%: it rests first`, and that rest eats and drinks at once, also above the leader's
thresholds: the pull check has said what the fight needs. It is the one case in which a bot drinks above
`Rest.BelowMana`; without a waiting pull a drink above the threshold comes only once the health is back and the bot is
still short of a fight (section 7 B27). What a pull asked for is served by the one rest that follows it, and no such
drink is taken above the mana a rest ends at (`Rest.UntilMana`): the request had held for three minutes, and a warlock
at 68 % health and 92 % mana drank twice in them.

**Mages conjure.** mod-playerbots has the two actions ("conjure water", "conjure food") and triggers for an empty bag
("no drink", "no food"), but no strategy joins them, so nothing ever cast them; the module casts the spells itself. A
mage that knows Conjure Water (level 4) and Conjure Food (level 6) buys neither kind and takes neither out of the
guild storage. With fewer than `Provisions.ConjureBelow` (4) pieces of one of them in its bags it stops where it
stands, when nothing hostile is within 25 yards, and casts the highest rank it knows until it carries twice that
(`rested 7 s: ..., conjured water and food, ended by: rested`). Not in the saddle (a rider conjures at its next stop
on foot, which is after its next fight), not on a ship, not while it leads or follows a quest's NPC. In a rest for
health or mana it conjures first and drinks then. A cast that does not go out (no mana, no room in the bags) is tried
again after 15 seconds, after two minutes when the mage had stopped only for it. Before level 4 and 6 it buys like
everybody else. Conjured pieces are refused by the guild storage and have no vendor price. Open, not built: a mage
handing its water to the others of a dungeon group (mod-playerbots has "give water" triggers that no strategy uses
either).

**Three findings of the dungeon work.**
- *A roamer on the way: around it, and no new keep-away while it is not getting nearer.* A squad on a road in
  Westfall kept away from Vultros (a level-26 rare that walks about there) 67 times in a row: each run ended "it is
  still near, goes on" and the next look two seconds later began the next. The look-out remembers the roamer it saw
  last and how far it was: beyond its aggro radius plus 5 yards it only counts while the gap shrinks. And when the
  bot is walking somewhere and the roamer stands on that way, the bot goes around it like around a pack (`goes
  around Samantha Swifthoof (level 40) on its way, 30 yd away; it was riding`), three times in a minute and a half
  at most; only then, or without a way around, it keeps away as before.
- *Rests without food or drink.* A bot that never passes a hub has nothing to eat or drink and nothing sent it for
  some: a paladin rested 37 of 80 minutes, 39 rests of up to 180 seconds with "no food, no drink". Three rests in a
  row of 15 seconds or more that had no food for the health or no drink for the mana they were for send the bot to a
  vendor that sells what it lacks, wherever one stands in its region (`goes to a vendor (..., 1240 yd): 3 rests in a
  row without food or drink`), unless the guild storage holds drink for it. The provisions level (8) and the least
  money (1 silver) hold. Inside a dungeon the planner's upkeep does not run: a run has to send its bots before it
  starts.
- *A piece the bot cannot put on* (docs/storage.md section 9).

Not built, and reported instead: a bot whose last stretch to a quest giver is refused ("5 level-24 creatures stand
together on the way") stays where its travel ended, which for the warrior above was inside the camp; and the waves
of a quest event are not known to the pull check.

*In 23 minutes the live bots began 28 careful pulls and every one wrote its ending: 19 "the creature came to it" (the
fights after them: 28 of 31 against one foe, none lost), 4 called off because something else attacked the bot, 2 "the
creature fights from a distance", 2 "the opener did not go out". What the round showed, and what changed:
- *The opener from the saddle.* Six of 21 ranged pulls ended `could not open on ... (N tries, the last cast result
  64)`: 64 is `SPELL_FAILED_NOT_MOUNTED`, the bot had ridden up to its place. It gets off its mount before the
  opener and before the step into a creature's sight.
- *Creatures that stand and cast.* A kind whose pull ended "the creature fights from a distance" (Murloc Minor
  Tidecaller, twice for one druid, each a fight against two) is remembered until the next restart and gets no
  careful pull again; the `unit_class` test alone does not know them.
- *A foe that runs for help runs from where the fight is.* The count of the helper it may fetch was taken around
  the creature's own place, so a pull to the bot's side showed no gain among gnolls, kobolds and murlocs and was
  not done. The helper is now looked for within the core's 30 yards of the fight's place: the bot's stand for a
  ranged pull, the few steps back after a walk into the creature's sight.
- *Three or more only with a reserve.* A pull that brings three or more for certain is only begun when the bot could
  take one more of the target's kind as well (`does not pull ...: the fight would cost it about N% with one more of
  them (three or more come for certain) ...`); not for a squad.
- *Who came that was not expected.* `pull joiner N of M expected after S s: <creature>, its home X yd from where the
  target stood, it wanders W yd, ...; the fight is F yd from where the target stood` is written for every creature
  beyond the expected count (with `GuildAdventure.Debug` for every joiner), so the next rounds say whether the
  surprises walk in, are fetched or stood nearer than counted.

**Dense camps of creatures of the bot's level.** A gnoll field in Westfall (four Riverpaw that stand together and six
that wander around them, level 15 to 17, within sixty yards) killed three bots of level 15 and 16 four times in fifty
minutes, and a gnoll camp in Redridge a level-21 warlock twice in two minutes. Read from the live log, the Riverpaw
fights of one morning: 24 own pulls (2 lost) and 44 attacks on bots walking by, 18 of them by three or more at once (2
deaths, 6 fights left). What was wrong, and what changed:
- *The corpse lies among what killed it.* The creatures that kill a bot turn for home the moment it dies, and "on
  its way home" was left out of the count of hostile creatures at the corpse: of 39 deaths of that night with
  three or more creatures on the bot, 31 found nothing hostile there. So a ghost walked back into the field
  (alive again among eight gnolls 44 seconds after its death), and a warlock rose by its soulstone 15 seconds
  after six gnolls had killed it. The killers count now: the spirit healer for a corpse among two or more
  (`will take the spirit healer: its corpse lies among N hostile creatures`), and no soulstone or Reincarnation
  there.
- *A camp is set aside after the first death in it.* A place was set aside from the second death on (or after one
  death to a foe two levels above the bot). A death with three or more creatures on the bot at once sets the place
  aside at once, for half an hour or until the bot is above them: the planner plans nothing there and routes go around
  it.
- *Around the whole camp.* The way around a pack went around the creatures on the bot's way only, and led past the
  rest of the field (`went around 3 creatures on its way after 7 s`, and a fight against four two seconds later,
  twice, both deaths). The pack now grows by every creature of its faction that stands within 22 yards of one of
  its creatures, and so on; the bot walks to where a straight line from it touches the camp's circle (a little
  outside it, the side nearer to its heading first), so the way there stays clear of the whole camp, and the next
  look goes on around it (`goes around 2 creatures on its way that it cannot take together (...) and the 7 that
  stand with them`). Up to 110 yards from the bot; without such a point the bot keeps away as before and its task
  ends "a pack on its way".

**Who came unexpectedly.** 39 lines in 25 minutes. Twelve said nothing about the pull check and are no longer written:
creatures ten or more levels below the bot (the check leaves them out on purpose) and creatures that came after the
fight had moved more than 45 yards from where it began or had lasted more than 45 seconds (a paladin's chain of fights
of 219 seconds). Six were skeletons a creature summons when it is attacked. Of the rest most were creatures counted as
"perhaps" (wanderers) that came, which is what the share is for, and five stood still 13 to 18 yards from the target,
just outside its call for help (the core's 10 yards, measured from middle to middle): a creature of the target's
faction that stands still up to 4 yards outside that reach counts as "perhaps" now, like a wanderer. The same round
showed a waste in the escape: a paladin whose fight a level-32 elite stood near "left" it four times in five minutes
at 92 to 99 % health with one foe or none, cast Divine Protection, Lay on Hands and Hammer of Justice, found "no open
way" each time and fought on. Now the way is looked for first and the spells go out only when the bot runs; a bot that
stays casts what protects it only with two or more on it or below 60 % health; Lay on Hands only below 35 %; and the
line says why it left (`[Stalvan Mistmantle (level 32) was near]`). (The 295 seconds "in a pull it cannot afford" of
that round were two tasks of 183 and 112 seconds that ended on a refused pull after five and one kills; the bot was
not idle.)

**Creatures far below the bot.** A level-21 shadow priest (453 health, gear of its level) died to four gnolls of level
14 to 16, and a round later, at level 22, to six murlocs and crawlers of level 17; a level-27 priest had died three
times that morning to murlocs of level 17 at the same shore. Of the night's 79 deaths, 11 were to creatures five or
more levels below the bot. Such creatures were left out wherever the question is what stands around a place: at a
login ("entered the world with N hostile creatures"), at a corpse, at a place to rest, and on the legs of a run (the
priest's run led "past 0 other creatures" through the camp that killed it). They count now down to twelve levels below
the bot everywhere (it was five there, and ten for pulls and packs on the way); what one of them costs in the estimate
stays small (0.92 per level below), many are still a fight. The priest's first death began 12 seconds after a server
restart had put it back into the world between the gnolls; the second while it stood enchanting its bracers 9 to 28
yards from the murlocs.

**Runs that end in a death (the morning of 2026-11-13, counted).** Of about 360 runs since 06:00, 27 ended in a
death. Begun at 80 % health or more: 5 of 244 (2 %). Begun below 60 %: 14 of 47 (30 %), and 10 of the 24 without
a getaway spell. Staying is no general answer: a bot that stayed with three or more creatures on it below 40 %
health died 7 times of 8, and with two on it at 60 % or more 3 times of 7, where a run from there ends in a death
once in a hundred; with one creature on it below 40 % it won 11 of 13. So the rule that changed is a narrow one:
with one or two creatures on it and its own target at 20 % health or less, a bot finishes the target before it
decides about a run (a rogue left two gnolls at 39 % health with its target at 5 % and died on the run ten
seconds later; at 27 % it left a whelp at 8 % and was dead after six).

**A spirit healer inside the camp.** A level-19 mage died to a level-22 orc in the Blackrock camp of Redridge, took
the spirit healer (its corpse lay beside the orc) and stood at the graveyard 98 yards away, inside the same camp:
every task was refused for its way ("passes level-23 creatures"), the walk out led through the orcs, and it was dead
again 93 seconds after its first death. When the graveyard a corpse's spirit healer stands at lies in a place the bot
keeps away from, or among creatures it cannot take, it goes home instead (the spirit healer's price, then its bind
point, which is the inn of its hub): `will go home instead: the spirit healer of its corpse (98 yd from it) stands in
a place it keeps away from or among creatures it cannot take`.

**An ordinary creature two levels up is no strong roamer.** A level-32 paladin kept away from a Highland Thrasher
(level 34, an ordinary raptor) four times in 40 seconds, each time ending its task, left its one fight with it at 95 %
health "[Highland Thrasher (level 34) was near]" and lost Arathi as a zone. The look-out for strong roamers counts a
creature's level plus what its health and damage are worth above a plain creature's, and that surplus was rounded up:
1.1 times the health and 1.2 times the damage (most beasts of that zone) made "two levels more", so the raptor counted
as level 36, four above the bot. The surplus counts in whole levels now, rounded down (1.32 times the strength is one
level; Bellygrub with 1.75 times the health still two). A real strong roamer is treated as before: around it when it
stands on the way, else away from it, and the second time on the way to one target sets that target aside.

**A strong roamer that turns back from a fight; riders.** Stitches, a level-35 elite that a finished quest sends down
the Raven Hill road of Duskwood, killed a level-30 warlock and a minute later a level-23 warrior at nearly the same
place. The warlock rode towards it and never looked: the look-out saw 35 yards every two seconds, which a rider and a
patrol that come towards each other cover between two looks. The warrior did keep away, twice, and each keep-away
ended `clear of it after 0 s` with Stitches 26 yards away: a creature that is walking back from a fight (it had just
killed the warlock) was left out of the look, so the bot walked on and was dead 19 seconds later. Now a creature in
that state counts (it is back on its round in seconds), and a rider looks every second and 63 yards far. Seven minutes
later it killed two members of one squad within three seconds, "during no task": a member beside its leader did not
look out at all (its fights and its way are the leader's), and the one that had ridden ahead "went around" Stitches at
31 yards while it walked towards it. A squad member looks out for a strong roamer itself now (packs on the way stay
the leader's matter), and nobody walks around a roamer that is coming at it: it keeps away. The look-out runs every
second or two for every bot that is alive, whatever it does (no task, a rest, a vendor, an inn): a resting bot gets up
and goes.

**A login among creatures.** A level-18 warlock entered the world on a murloc shore after a server restart ("entered
the world with 4 hostile creatures within 30 yd: it looks for a quiet place first"), was attacked within seconds and
died on the run twelve seconds later. It had not walked in among them: a restart respawns every creature at once,
around a bot that had cleared the place (and creatures respawn around a bot that is offline). A bot that enters the
world with hostile creatures within 30 yards is not seen by creatures for 12 seconds (the flag a client's character
has while it still loads, `UNIT_FLAG_IMMUNE_TO_NPC`; it cannot attack them either), which is the time of its walk to a
quiet place; the character's own timer ends it, whoever plays it by then. Only at a login, never in play (section 7
B26).

**In the middle of a camp.** A level-32 rogue hunting panthers beside the Kurzen compound of Stranglethorn rode into
it (`keeps away from 6 creatures on its way ... (the nearest: Kurzen Medicine Man level 33, 2 yd away; it was
riding)`), was "clear of it after 12 s" in a gap between the packs, and from there every task began in the middle of
40 creatures: four escapes in four minutes (`the way it came was closed (3 creatures on it); of 7 directions 7 led
past other creatures`), a rest at 26 % health in another gap, a walk from there, four of them on it and dead. Three
changes:
- *A rider looks beyond the step it is moving on.* The look for a pack on the way measured to the end of the bot's
  current movement, and the long-distance walk moves in short steps: a rider covers one in a second or two. For a
  rider the line goes on along its heading for 15 yards beyond the step's end. (A first build went the whole 45
  yards: where the next step turns, that line ran through camps the road only passes, rider keep-aways rose from
  12 to 34 in a round and tasks ended on packs 25 to 29 yards to the side.)
- *Clear of the pack is not out of the camp.* When a keep-away from a pack ends with nothing within 30 yards, and
  when a run from a fight ends, the bot looks around: four or more creatures that would attack within 55 yards,
  at most three levels below it, half of them or more standing with another one, and on every side (no gap of
  150 degrees between two of them as seen from the bot). Then it is in the middle of a camp and goes on, back
  along its trail or in the direction with the fewest creatures, for up to 40 seconds and 160 yards, until one
  side is open: `stands in the middle of a camp (9 creatures within 55 yd, on every side): it goes on until it
  is out of it`, `kept away from ...: out of the camp after 21 s`. A field of single creatures (where a bot
  works, one at a time) is no camp.
- The place is set aside as after every keep-away, so the next task does not lead back in.
- *A camp is worked from its edge*. The spot choice (`Risk::SaferSpot`) leaves a spawn alone when the straight
  approach to it, from 10 yards after the bot to 30 yards before the spawn, leads into the middle of a camp the bot
  (or its squad) cannot take (`Risk::EntersCamp`, "A camp as an area" below; spawns from 35 yards on, and for a bot
  inside such a camp every spawn in its middle: "Out of a camp first" below). A quest whose every spawn lies behind
  such a camp waits like any quest whose spots are too much.

- *The spawns count for "in the middle"*. The creatures alive around the bot and the places of the hostile spawns
  around it are looked at together; at least one of them has to be alive.

**An opener that the core calls out of range.** `could not open on Crystal Spine Basilisk with Throw (8 tries, the
last cast result 97): it walks into its sight instead`: the careful pull chose its place by the distance on the map,
the core measures in three dimensions (a creature up or down a slope is further than the map says), and a creature
that wanders has walked on by the time the bot stands there. Eight tries from the same place, then the walk into the
pack's sight that the careful pull was meant to avoid. After a try that fails for the range the bot now steps a few
yards nearer (to three yards inside the spell's range by the core's measure), twice at most and never into the
creature's sight, and tries again. For a bow, gun or thrown weapon the least distance of the plan also includes the
melee range the core adds to it.

Not covered by this: a bot that is attacked by several while it works inside a camp its quest sends it into
(a mage at the Thandol Span: three Syndicate on it during the interaction; the healing potion of the new
consumables rule is what it has there).

**A camp as an area.** The look for packs on the way sees creatures: two or more that would have the bot in their
aggro radius on the next 45 yards. In a camp that is too late: the way threads between the first ones, and when the
look fires the bot stands among them (a warrior walked to its quest objects through the Mosshide camp of the Wetlands
and had five on it; a shaman on a travel three minutes later, three; a rogue's route led over a road map node inside
Stonewatch Keep). The risk model now knows camps as areas, from the spawn data (`Risk::CampAtPoint`, RiskModel.h):

- A point lies **in the middle of a camp** when four or more spawns of creatures hostile to the team stand within
  55 yards of it, two of them within 30, half of them or more with another one within 12 yards, and on every side
  of the point (no gap of 150 degrees between two of them). A field of single creatures is no camp (nothing stands
  together), and a point at a camp's edge is outside (one side is open). Patrols, rares and beasts make no camp
  (a first build took the panthers of northern Stranglethorn, 25 around one point, for one: beasts that stand
  thick are a field to hunt in, and the look for packs on the way sees two of them together). Spawns, not
  creatures: a camp whose creatures are dead for the moment is still one.
- The camp holds **for walkers up to a level** (`CampAt::walkerLevel`): its creatures are at most three levels
  below such a walker. The level is the highest from which the creatures still make a camp, so a single strong
  creature beside a camp of weak ones makes no camp of its own level. `CampAt` also carries the middle, lowest and
  highest level of those creatures, their number, their middle and radius.
- A character **cannot take** a camp when the fight model says no to three of its creatures at once, four for
  a camp with ten or more spawns around the point (`Risk::CanFight` with the camp's middle level; a squad that
  stands together counts as for spots).
- Answers are kept per map, team, 12-yard cell and height band (30 yards), so a leg costs a table look per 10
  yards.

The question for a leg of a walk is `Risk::EntersCamp(player, rt, mapId, fromX, fromY, toX, toY, &camp, &atYards,
skipStart, stopBefore)`: does this straight leg lead into the middle of a camp the character cannot take, and where.
`Risk::LegEntersCamp(mapId, fromX, fromY, toX, toY, team, walkerLevel, ...)` asks the same without a character (the
road map's links; a node: `Risk::CampAtPoint`), `Risk::InCampItCannotTake` for one point.

Where the bot quality code uses it:

- **On a walk** (`FindCampAhead`, with the look for packs, four times a second for a rider): along the movement to
  its end and up to 30 yards further along the heading, 90 yards at most. When that leads into the middle of a camp
  the bot cannot take and two or more of its creatures are alive around the place where the way enters it, the bot
  goes around them as around a pack (`goes around N creatures on its way ... [its way led into the middle of their
  camp]`), and when there is no way around, or after three walks around in 90 seconds, it keeps away and the task
  ends as for a pack (the second time within ten minutes its target is set aside). Not for the camp the task's own
  fight is in (an objective, a grind, an interaction or an event whose spot lies in that camp or within 80 yards of
  where the way enters it: the spot's verdict and the check before a pull decide there), and not while the bot
  stands in a camp already.
- **A rest** is not taken at a quiet spot in the middle of a camp (nothing within 30 yards, and everything around
  it).
- **`Risk::IsSafePlace`** says no to a place in the middle of a camp the character cannot take: the graveyard of a
  spirit healer (the bot goes home instead), a vendor, the place of a quest giver or ender, an area to explore.

What it does not do: change routes. A route leg or a road map node inside a camp is the routes' matter (the
function above is there for them); a bot whose only way leads through a camp it cannot take ends its task before the
camp and, the second time, sets the target aside.

**A fight in which nothing happens.** A warlock stood beside Manor Mistmantle for over half an hour, "in combat" at
45 % health: no fight line, no step, no task start or end. The game counts a character as fighting for as long as
any creature holds a combat reference to it, also a creature that does not attack it, that it cannot see or that
cannot reach it; mod-playerbots' AI finds no target and does nothing; and the planner leaves a fighting bot to its
AI with the task's clock stopped, so neither the stuck rule nor the rescue ends it. `TrackFight` now watches the
fight by the clock on the wall: when for 45 seconds the bot has lost no health (two points below the most seen
since), its foes have lost nothing, nobody has joined or left, it has not moved three yards and casts nothing, the
module writes who holds the fight and ends it (`CombatStop` for the bot and its pet):

`<bot> has been in a fight for N s in which nothing has happened for 45 s (health .., N on it, at (..), last action
".."): in combat with <creature> (level .., entry .., N yd away, N yd higher, health ..%, on <its target> / on
nobody, evading, cannot reach its target, the bot cannot see it); its pet .. with ..: the module ends the fight`

After that the bot walks away from the creature that held the fight, as from a roamer it keeps away from (60
yards; `Escape::WalkAway`): where it stood the same thing would begin again.

The fight line of such a fight ends with "ended by the module (nothing happened in it)", and it teaches the bot
nothing about what a foe costs. Not in a dungeon (a boss that talks), on a flight or a ship, during an escape, or
while the bot is stunned, feared or confused. The line is also the diagnosis: it names the creature that held the
fight, so the cause behind it (a creature that does not evade, an invisible one) can be dealt with where it is.

**A foe that does not die.** Bot A, a death knight recruited that day, stood 297 seconds in a fight with a Servant of
Grol (Blasted Lands, quest 2681 "The Stones That Bind Us") whose health bar stood at 0 %. The creature's SmartAI sets
"invincibility at 1 HP" when it resets, and at 0 to 5 % it casts Spirit Shock, says a line and makes the Stone of
Binding selectable; the credit comes from the Stone's spell hitting it (spell 10834). A kill objective never uses the
Stone, so the creature cannot die. The rule above took 297 seconds instead of 45 because the Servant kept hitting the
bot and the bot kept casting: both count as something happening, and each reset the quiet clock (bot B, another new
death knight, had the same fight at the same place, 53 s). The death knights themselves fight as they should (bot C
won 27 fights that evening, bot B 4; the Servant was bot A's only fight). Now `TrackFight` also watches how the foes'
health goes: when no foe on the bot or its target has reached a new low (one point of health percent below the lowest
seen) for 60 seconds, or one of them has stood at one health point for 15 seconds (30 in an interaction task, whose
plan may bring a creature low and then walk to an object to use on it), the fight goes nowhere, whatever the bot does
or suffers meanwhile (the 60 seconds not while another character of its group fights within 100 yards: a healer beside
its squad's fight has no foe of its own):

`<bot> has been in a fight for N s in which its foes have lost nothing for N s: <creature> (level ..) stays at one
health point (a script holds it there) / stays at N% health (immune, or a script holds it) (health ..%, last action
".."): the module ends the fight and the bot leaves that creature alone for 15 min`

The module ends the fight, the bot walks away from the creature, the pull check leaves that creature alone for 15
minutes (unless it is on the bot) and the planner does not choose its spawn for a task in that time; a task that was
about it (an objective, an interaction, a grind) ends with "a foe that does not die", and two such ends of a quest
within ten minutes set the quest aside for a quarter of an hour, like a pack on the way (`IsBlockedEnd`). Not in a
dungeon (a boss with an invulnerable phase), on a flight or during an escape. Doing the quest itself (the Stone of
Binding used on the weakened Servant) is a matter of the quest interactions.

Two more holes the same evening showed. After the module's `CombatStop` the Servant, aggressive and two yards away,
attacked again in the same moment, so the fight never ended, and the walk away from it turned into "attacked on its
way, it fights after 0 s" (the rule that a bot caught on a keep-away fights what it can take): the same fight again. A
creature the module left alone for not dying is now no creature to fight on the way: the bot runs on from it, as from
one far above it. And a bot, the other death knight, stood "in combat" for over a quarter of an hour 14 yards from the
Servant of Sevine (rooted and stunned by its own Spirit Shock, the same script), nothing counted on it, its travel
task's clock standing still as for any fighting bot, and lost a few points of health a minute: the quiet rule's "the
bot lost two points of health" began the quiet anew each time. Health lost while nothing is on the bot (no attacker,
no target) is no fight going on any more, so that rule ends such a fight after its 45 seconds.

The walk away from what held such a fight (`Escape::WalkAway`, for this rule and the quiet rule) uses the keep-away's
legs, and with them its rules for a strong creature on a round: on bq the bot then waited 61 yards from the Servant
"until it has moved on", and its voyage waited for it as "on its way" (a creature at one health point that had just
chased it). A walk away ends once the creature is 60 yards off or the time is over, with no wait and no sight of a
roamer, and the task goes on from where the bot stands.

(a level-55 bot died at the Servant
of Sevine to four Voidwalker Minions and the Servant): the Shadowsworn Warlocks around the Servants summon a Voidwalker
Minion out of combat (SmartAI, spell 5108), so the minions have no spawns. The spot verdict counts them since
"minions a camp's casters summon" (`WorldIndex::MinionOf`), and the Servant of Sevine's spawn lies in the middle of
the Shadowsworn camp, which `Risk::SaferSpot` refuses at any distance for a bot that cannot take the camp; `.ga admin
spot` for a level-55 mage there: "Shadowsworn Warlock 54 at 27 yd (near, counts a fifth), Voidwalker Minion 54 at 27
yd (near, counts a fifth) ...; the point is in the middle of a camp (14 spawns of level 54-56 ...): it cannot take it
and keeps out". The test build of the quest interactions did not have those two changes yet.

Then the same live: bot A (47) pulled two Wastewander Shadow Mages in Tanaris for quest 3362, "its own pull (2
expected)", four came (two Voidwalker Minions), it left at 57 % and died on the run; bot B the same on quest 1691. Two
holes: the Shadow Mages (and nine more casters: Dark Strand Voidcallers and Adepts, Burning Blade Apprentices,
Twilight Shadowmages, Searing Blade Warlocks ...) cast "Summon Voidwalker" 12746, which summons a pet, not a plain
creature, and `WorldIndex::MinionOf` only knew the summon effect (369 kinds of creature with a minion now, 326
before); and the check before a pull, which looks at the live creatures, did not count a minion at all: it answers no
call for help (it has an owner) and stands beside its owner, not on the bot's way, but it fights as soon as its owner
does. Every creature the pull check counts now brings its minions at its own share: "Freshone does not pull
Wastewander Shadow Mage (level 43): 3 more would join (Voidwalker Minion 43, Wastewander Shadow Mage 42 perhaps,
Voidwalker Minion 42 with Wastewander Shadow Mage); the fight would cost it about 115% and it has 99% (limit 80%)".
`.ga admin spot` now also lists the target's own minion (the verdict counted it already).

**A strong creature on its way: wait until it has moved on, and keep off its way.** Stitches again, six deaths in a
day: four bots around Darkshire kept away from him fifteen times in a quarter of an hour, "clear of it after 0-10 s"
each time, and two of them died. Read from the log: a rider is sixty yards off after a second, so the keep-away was
over at once, the task ended, the planner's next task led back onto the road (a grind spot beside it, a route along
it), and he was there; and a warrior "went around" him at 49, 19 and 12 yards within twelve seconds (the circle
around a roamer is drawn where it stands at that moment, with eight yards to spare) and was dead fifteen seconds
later. Three changes:

- **No walk around a roamer that walks or fights, or that is within 40 yards.** From such a one the bot keeps away.
- **Clear of it is not enough while it is on its way.** Sixty yards off, the bot stands and waits (`<bot> waits N yd
  from Stitches (level 35) until it has moved on`) while the roamer walks or fights within 110 yards, for 75 seconds
  at most; when it comes within sixty yards again the bot runs again (three times at most). Then the keep-away ends
  as before (`kept away from ...: clear of it after N s`).
- **Its way is no place to work or rest.** Every strong roamer on its way that a guild character sees (a patrol, a
  summoned creature, one more than 40 yards from its home) is noted with where it was and how it walks
  (`Escape::RoamerNear`, kept for 90 seconds after the last sight). For a character it is four or more levels above
  (by its health and damage, as for the look-out), a spot within 80 yards of where it was seen last, or within 60
  yards of where it walks in the next 45 seconds, waits: `Risk::JudgeSpot` says "a strong creature is walking there
  right now" (quest spots, grind spots, gather nodes, the places of quest givers, vendors and graveyards through
  `Risk::IsSafePlace`), and a rest is not taken there. Stitches comes with a quest and has no spawn and no waypoints
  in the world database, so no verdict from the spawn data could know him; this one comes from what the bots see.

For a leg of a walk there is `Escape::RoamerOnLeg(mapId, fromX, fromY, toX, toY, level, &who)` (the first 300 yards
of the leg); the routes do not ask it yet.

**Out of a camp first; the last yards on foot.** The Kurzen compound killed three more bots in one night in spite of
the camp rules, and two bots died "during no task". Read from the log, four mechanisms:

- A level-36 warrior rode 509 yards to the first Kurzen at the compound's northern edge, a spawn the verdict rightly
  called usable, arrived in the saddle among its neighbours and had four on it ("it was attacked").
- A pair of quest partners pulled the compound's outer Kurzen one by one, each next spawn 30 to 60 yards further in
  (the edge rule held from 70 yards on only), and stood in its middle a minute later. The leader went out ("stands
  in the middle of a camp ... out of the camp after 26 s"); its member, which follows and decides nothing, stayed in
  a fight against three and died "during no task"; the leader went back in for it and then stood four yards from
  the corpse, "Squad: waiting", and its next task, 505 yards away, began there.
- A level-36 paladin entered the world inside Stromgarde after a restart. Creatures do not see a bot for twelve
  seconds after such a login; it found no place to rest, its rest ended at once, its objective task began in the
  same second, and it used the twelve seconds to walk 50 yards to its target. When they saw it, it stood on a
  Syndicate Conjuror with five around it ("does not pull ...", "backs out ...: the nearest ... 0 yd away"), and died.
- A level-42 warrior rode to a hand-in at an object inside the Bloodsail camp of the Stranglethorn coast; the look
  for packs fired at 8 yards, a Frost Nova held it, six were on it.

Five rules:

- **The last yards are walked** (`Escape::WalksLastYards`). mod-playerbots rides a melee character up to five yards
  from its target, at twice the speed every look-out here was made for. Within 60 yards of a task's target that has
  spawns of creatures which are no friends of the bot within 40 yards, the bot goes on foot (`gets off its mount N yd
  before <target> and walks the rest`), and stays on foot while it is within 100 yards of that target. On foot the
  AI picks its target from a distance, the check before a pull runs before the bot stands among the neighbours, the
  careful pull has room, and the look for packs on the way sees them at 28 to 45 yards. Objectives, grind spots,
  interactions, quest events, pickups, hand-ins, vendors, trainers, flight masters and fishing places; not a travel
  or a voyage, not a squad member, not in a dungeon; off with `Pull.Careful`. At a hub nothing hostile has its
  spawn, and the bot rides up to the NPC as before.
- **Out of a camp first** (`Escape::Step`). A bot that stands in the middle of a camp it cannot take and has no
  fight there goes out of it before anything else: with no task (a task ended there, it waits, it entered the world
  there), while it waits for its squad, and when a new task begins whose target is more than 70 yards away. Along
  the way it came, else to the emptiest side, until one side is open (40 seconds and 160 yards at most), and its
  task, if it has one, goes on from there: `<bot> stands in the middle of a camp it cannot take (N creatures within
  55 yd; the nearest: ..) with nothing to do there / while it waits for its squad / and its next task lies
  elsewhere: it goes out of it first`, then `kept away from ..: out of the camp after N s`. The camp: by the creatures
  alive around it when four of them at once are more than it can take, or by the spawn data with one of them alive
  within 55 yards. Looked at every two seconds while idle and once per new task; after a leave not again for half a
  minute.
- **A camp is worked from its edge, also from near, also from inside.** The spot choice now refuses a spawn from 35
  yards on (was 70) when the approach, from 10 yards after the bot to 30 yards before the spawn, leads into the
  middle of a camp the bot cannot take; and a bot that stands in the middle of such a camp gets no spawn that lies
  in the middle too (so it has nothing to do there, and goes out).
- **A big camp is four at once.** "Cannot take" asked the fight model about three of the camp's creatures; for a camp
  with ten or more spawns around the point it asks about four (three bots had four Kurzen on them that night; their
  Medicine Men heal, the fight lasts, the next ones come).
- **A login among creatures.** The bot backs away from what stands within 28 yards at once (`backs out of the place
  it entered the world in: ..`), and no task starts before the twelve seconds are over ("Waiting a moment after its
  login among creatures").

And a squad member runs with its leader also when the leader keeps away from a pack or goes out of a camp
(`StepSquadFlee`; before, only when the leader ran from a fight), not when the leader steps aside for one roaming
creature. The legs of a keep-away or a run count a direction that ends in the middle of a camp the bot cannot take
as closed while another is open (a hunter that kept away from three Kurzen at the east side of the compound was led
127 yards west by its legs, each free of living creatures, into the compound's middle).

What this does not do: a leader still helps a member that fights within 30 yards, also at a camp's edge; and a spot
at the edge of a dense cluster stays usable (the check before a pull and the careful pull decide there).

**Out of drink.** Read from the live log: the guild leader, a level-39 paladin with 37 gold, carried no drink; thirty
bots drank the storage dry one piece at a time ("0 left there" after almost every take); at a town it bought none,
because a bot bought drink only while the storage had none for it and a few pieces lay there at that moment; and the
trip for a bot out of drink was bounded to vendors within 600 yards, of which the middle of Dustwallow has none. It
rested 180, 93 and 106 seconds in ten minutes. Two rules:

- **At a town it buys.** A character that uses mana and carries fewer than half a stack of drink
  (`Provisions.DrinkStack`, 40) buys up to the stack at a vendor that stands within `Provisions.HubYards` of it, and
  at any vendor it visits, whatever the guild storage holds: the storage bridges the way to the next town, a piece
  at a time, it is not the supply. (Food is as before: what the storage holds first, the cooks make it for that.)
- **With none in its bags and none in the storage it goes to a vendor at once.** The rest that finds nothing to
  drink (no piece in the bags, none in the storage, no mage in its group) ends, its task ends ("out of drink"), and
  the planner's next look sends it to the nearest vendor that sells drink, as far as it takes
  (`Provisions.TripWhenOutYards`, now 0 = no bound, up to 3000 yards; the vendor is chosen by the risk rules as any
  other): `<bot> has nothing to drink at N% mana (none in its bags, none in the guild storage): it goes to a vendor
  now`, `goes to a vendor (.., N yd): out of drink`. On the way it does not sit down for its mana (a rest for its
  health runs as always and ends when the health is back). A hand-in or pickup it was at is finished first. When no
  vendor is in reach it rests as before and does not ask again for ten minutes. Not a squad member (it follows; its
  leader's mage gives it water), not in a dungeon or on a dungeon order, not on a ship, not with a quest's NPC in
  tow; a mage conjures.

**A hunter's Auto Shot that outlives its fight; a dry member does not hold its dungeon group.** In his Scarlet
Monastery Cathedral run bot A (43) rested 40 s at 37 % mana with no drink and then 155 s from 35 % mana, taking its
first Moonberry Juice in the last five seconds, with 97 of them in the guild storage, while bot B waited 120 s "for
its squad (bot A rests)". Three of its five rests in those twelve minutes had no drink, each right after a fight; the
ones that drank began after a bandage. The rest eats and drinks only while the character casts nothing
(`IsNonMeleeSpellCast`), and that counts an auto-repeat spell. The core ends a wand's Shoot when its target dies but
never a hunter's Auto Shot (`Unit::_UpdateAutoRepeatSpell` leaves spell 75 running). A player's client cancels it, a
bot has none, so the hunter stayed "casting" after its fight until something else ended the Auto Shot.

- `OrderService::StopLeftoverAutoShot` (every tick, after the fight tracking) ends Auto Shot when its target is dead,
  gone or out of the world, or when for 4 s neither the hunter nor its target fought and no pull of the module runs.
  mod-playerbots opens a fight with Auto Shot out of combat, and the first shot comes a moment later. A rest ends any
  auto-repeat spell before it eats or drinks.
- In a dungeon a group member that uses mana and has nothing to drink (none in its bags, none in the guild storage,
  no mage in its group) rests no more for its mana. It keeps up, its mana comes back as it walks, and its rests for
  health run as always. A rest only for mana ends with `nothing to drink: it keeps up with its group`. The group's
  healer is the exception: the group waits for its mana. A member with a drink drinks, and its mana from 35 % to 75 %
  takes 15 to 20 seconds.

**In a dungeon a bot rests where it stands.** Inside an instance a rest starts where the bot stands, beside its group:
no walk to a quieter place first and no move when something comes near (the group of his Cathedral runs had walked 22
to 58 yards away before its rests). The rest line says so: `where it stood in the dungeon (6 hostile creatures within
30 yd)`. No rest in deep water and the end of a rest at a fight stay as they are.

**No rest in the water.** Two causes. (1) Whether a bot stands in water was asked by its feet (`Escape::WaterAt`: the
water's level against the bot's height). The path finder keeps a bot at the surface of deep water, and there the
answer flips between "in the water" and "dry" by centimetres: the guild leader began a rest floating on 1.7 yards of
swamp water (the take-over line of that second: height 30.25, floor 28.52; his client then showed it swimming), and
the "quieter place" a rest walks to could lie on the water as well. (2) With no dry spot within 70 yards the module
did not rest at all, and mod-playerbots' own drink and food actions tried in the water, where the core takes the drink
off a swimmer at once, and waited out their ten to twenty-seven seconds each time. Now:

- `Escape::WaterDepth` gives the water's level above the floor under the bot (0 on dry ground, on a pier or bridge),
  and a place is no place to rest in water deeper than 0.6 yards (`Escape::TooWetToRest`): for the rest's start, the
  spot it walks to (`Escape::FindRestSpot`) and the look after the walk. Shallow water is ground.
- A bot in such water whose rest is due (to drink, eat, bandage itself, conjure) goes to dry ground first: the
  quietest dry spot the path finder has a whole way to, within 70 yards and then up to 150 (`Getting out of the water
  to rest`; the walk has the time the way takes swimming), and rests there: `.. went N yd ashore first`.
- With none in reach it does not rest in the water and goes on with its task; it looks again every five seconds
  (`<bot> needs a rest (health H%, mana M%) in D yd of water at (..) and finds no dry ground within 150 yd: it does
  not rest in the water and goes on`, once in two minutes).
- mod-playerbots' drink and food actions are not useful in such water (`BotDriver::GuardConsumables`), and the guard
  is put on every tick: an AI that is new (a hand-over from its owner, the end of watch mode) had mod-playerbots' own
  actions again for up to a minute and drank below 85 % mana.
- A rest the AI had begun ends when the owner takes the character over (it stayed open while he played and was
  logged as "rested 425 s").

`.ga admin spot` names the water at its point by depth ("1.7 yd of water there: no place to rest").

**Food only below the health threshold.** No fix was lost (the rest code of the live head was the branch's). It was
the rest a pull asks for: in it "not enough for the fight" was a reason to eat at any health below 100 %, and the
guild leader ate at 77 % health and 51 % mana (61 of the day's 2916 rests ate at 65 % health or more). Now food is for
health below `Rest.BelowHealth` in every rest; the rest for a fight drinks (up to `Rest.UntilMana`) and ends when the
bot has enough or has all a rest gives by the leader's rules. The check before a pull waits for a rest only when such
a rest makes the pull affordable (what the bot has after it: its health as it is, or `Rest.UntilHealth` when it is
below the threshold, and its mana at `Rest.UntilMana`); else it is "does not pull", as for any pull the bot cannot
afford. A rest for a fight starts only when it can give something.

- *The count looked around the creature's own place only.* The core does not make a creature's call for help once:
  it repeats it every `CreatureFamilyAssistancePeriod` (3 s) for as long as the creature fights, within
  `CreatureFamilyAssistanceRadius` (10 yd) of wherever it is then. What a pulled creature runs past, and what stands
  where the fight is, comes with it. `JudgePull` now counts a creature that would help the target as sure when it
  stands within the call's reach (10 + 2 yd) of the target **or of its way to the fight's place**, and as "perhaps"
  a few yards beyond.
- *The bot pulled from where it happened to come from.* `PlanPull` put the pull place on the line from the creature
  to the bot. When that run would bring company, `BestVerdict` now also looks at the places on the far side of the
  creature (`AwaySides`: straight away from where the others of its camp stand, the ones within 30 yards that would
  help it, and 45 degrees to either side of that), at the opener's reach less two yards (28 at most), and takes the
  place with the cheapest fight that the bot has a whole way to, a way that passes nobody's sight (the creature's
  own included): `pulls <creature> to it with Exorcism from 28 yd, from the side away from the others`. With no such
  place the pull is not made, as before ("does not pull").

A paladin opens with Exorcism (then Hand of Reckoning, Avenger's Shield); the other classes' openers are as they
were (the bow, gun or thrown weapon first). The creature is waited for where the bot stands, as before.

**No Consecration against a single target.** mod-playerbots' paladin strategies (retribution, protection, holy) cast
Consecration in every fight. The module puts its own version of the action into a paladin's AI context (as with food
and drink, `BotDriver::GuardConsumables`): it is cast only when at least `Fight.ConsecrationMinFoes` foes in a fight
stand within its eight yards (a bot setting, 2), in the open world and in dungeons, whatever the talents; a tank
holding several keeps it. Under `GuildAdventure.Debug` a refusal is a line, once per half minute: `Palatest does not
cast Consecration: 1 foe(s) in a fight within 8 yd (from 2)`.

**Interrupts.** What mod-playerbots does: each class has an interrupt trigger ("kick", "pummel", "counterspell", ...)
that fires when the bot's current target casts, but only the strategies that list it use it. Rogues (Kick), shamans
(Wind Shear), death knights (Mind Freeze), shadow priests (Silence), marksmanship hunters (Silencing Shot), bear
druids (Bash) and paladins (Hammer of Justice) have it. Mages do not: their strategies list Counterspell only against
an enemy healer, and in two days of the gaps clone's debug log (about 13,000 fights of four mages) one Counterspell
was cast. Arms warriors, every warrior of the guild by its default template, have none: Pummel is in the fury
strategy, Shield Bash in the tank strategy, and Pummel wants Berserker Stance while arms fights in Battle Stance;
Pummel and Shield Bash were cast 0 times in that log. And the trigger looks at the bot's current target only, and not
at whether the foe's spell can be interrupted at all.

`Escape::StepInterrupt` (FightEscape.cpp), four times a second for every character the AI plays, in a fight: the foes
of its fight (what it attacks and what attacks it) are looked at for a spell the game lets be interrupted (the core's
own test in `Spell::EffectInterruptCast`: a cast with a cast time or a channel of the "silence" prevention type with
the interrupt flag, with at least 0.3 s of the cast left). Its class's interrupt is cast on the first such foe in its
reach when it is ready: Kick, Counterspell, Wind Shear, Mind Freeze, Silence, Silencing Shot, a bear's Bash, Shield
Bash (with a shield, in Battle or Defensive Stance), Pummel. For Pummel an arms warrior changes to Berserker Stance
first, when the rage it keeps through the change (Stance Mastery and Tactical Mastery, as the core counts it) pays for
the Pummel and it has that rage; the rest of its rage is lost, as for a player who does the same, and its rotation
changes back to Battle Stance a moment later. A spell of its own that it is casting gives way. A paladin's Hammer of
Justice and a warlock's felhunter stay mod-playerbots' (a stun of a minute's cooldown; the guild's warlocks fight with
a voidwalker). Bot setting `Fight.Interrupt` (135, on; per guild and per bot). The fight line counts them (`,
interrupted N casts`), and under `GuildAdventure.Debug` each is a line: `<bot> interrupts Noxious Plaguebat's Slowing
Poison with Pummel (1 yd away)`.

**A paladin's cooldowns and heals.** (1) The decision to leave a fight counts what a paladin can give itself back with
a cooldown that is ready (`EmergencyReserve`: Lay on Hands as 90 % of its health, else Divine Shield with 30 % mana as
50 %; neither with Forbearance on it), and the module presses them itself below 25 % health (`StepSelfHeal`: `<bot>
casts Lay on Hands at N% health`; mod-playerbots has both on its "critical health" trigger, but a level-40 test
paladin among four murlocs went down to 9 % with both ready and neither on cooldown afterwards). Not before a pull: no
pull is planned on a cooldown of twenty minutes. (2) The module's own heal (`SelfHealSpell`): in a fight Holy Light,
and Flash of Light only while The Art of War makes it instant; out of a fight, in a rest without food, Flash of Light
for the last quarter of the health and Holy Light for more.

*(the client's line for a melee swing out of reach). A quest interaction that wants a corpse set a creature 42 yards
off as his target once a second, for 205 seconds; mod-playerbots' approach did not run between the calls, and the pull
check had let the lone creature pass. Now a melee bot that the pull check let at a target and that has not moved for
three seconds while the target stands beyond its reach is pulled to it (`Escape::CheckPull`,
`BotRuntime::pullOkSince`): its opener from range when it has one, else a walk into the creature's sight (`has not got
under way to <creature> (level N, D yd) for S s: it pulls it`). Such a bot is looked at every check, not every two
seconds. Not while it rests or casts.

**The why line after a walk around a pack.** The status line read "Keeping away from creatures it cannot take
together" for as long as the task ran after a walk around a pack. The task's own line comes back when the task goes
on.

**A swimmer's run.** A bot that leaves a fight in water too deep to stand in swims its legs in a straight line
through the water, at its depth or just above the floor where that rises (the path finder has no ways under water:
a level-39 warrior that a level-46 Coral Shark came for had "of 7 directions .. 7 had no path; none left" and
"fights on").

**A strong creature that keeps to its place; one creature on the way does not end the task; what an item summons.**
the owner watched a bot (level 43) walk to and fro at Sandsorrow Watch in Tanaris. His task was the water hole of
"Gadgetzan Water Survey"; 72 yards from it stands Jin'Zallah the Sandbringer, a level-46 rare elite (worth 53 levels
by its health and damage) that never moves (no waypoints, no script). The look-out treated it as one on a round: every
way that led within 40 yards of it was "a way into it", so the bot went around it, came within 24 yards of it on the
way back to its line, kept away, was "clear of it after 3 s", and its task ended ("kept away from a creature far above
its level"); 100 yards around the place were set aside for ten minutes, the water hole with them; Tanaris had "nothing
it can safely get to", the bot chose Stranglethorn across the sea and its voyage waited, went around and kept away
twelve more times in five minutes.

- *A creature that keeps to its place* (a spawn, a random walk or a waypoint path that stays within 30 yards of its
  spawn, not fighting or on its way home: `KeepsToItsPlace`; 15 yards of random walk until the bronze drakes at the
  Caverns of Time, which walk 16 to 18 yards about, held a warrior on its way to a vendor in there for twelve minutes,
  waiting for them "to pass") is no danger to a way that stays out of its reach: its aggro range for the bot, how far
  it walks about and 6 yards (`StandReach`). The look-out asks how near the next 70 yards of the bot's path come to it
  (`WayClosest`); a way that stays out is ridden; one into its reach goes around it (up to eight times in a minute and
  a half, the circle drawn with its reach and 8 yards: `[it keeps to its place: the way keeps N yd from it]`); inside
  its reach the bot steps out of it (`out of its reach`) and its task goes on; the third step-out from the same
  creature within three minutes counts as a way that ends inside its reach (`[it keeps to its place, and the bot's
  task led it into its reach the third time in three minutes]`: a bot, a level-23 shaman, stepped out of a Scorched
  Basilisk's reach 23 times in five minutes in Stonetalon while its own steps to the spot of "New Life", 17 yd below
  it, led back past it, 2026-11-26). Only a way that ends inside its reach, or finds no way around it, ends the task,
  and then its target counts as one it cannot get to, without a wait for the creature to pass (`asideStood`): it is
  set aside for a quarter of an hour at once (`sets vendor (target Yarley) aside for 15 min: a creature far above its
  level keeps to its place on its way there`), where a pack sets it aside the second time. In a fight it counts only
  once the fight has drawn the bot into its reach: a level-47 warrior left a fight against one Sandfury troll at full
  health beside the water hole because Jin'Zallah "was near", 40 yards off, and its quest task ended.
- *One creature on the way does not end a task*: after a keep-away from one creature on a
  round, every task waits where the bot got to (20 s at a time, four minutes per task: `waits with its <task> at
  <target>: <creature> is on its way`) and goes on when the creature's sights are off its way; journeys did so
  before. And no place is set aside after one creature (a pack or a camp still sets theirs aside): its sights keep
  spots and ways on its round out for a minute and a half (`RoamerNear`), and one that keeps to its place reaches
  only so far.
- *What an item summons* counts like a target (`Risk::JudgeSummon`, for the interaction planner before the item is
  used): the Untapped Dowsing Widget's spell summons a Centipaar Tunneler (level 47-48) out of the water hole, four
  levels above a bot. A summon that will fight the bot (a wild summon of a creature hostile to it; pets, totems,
  guardians and vehicles are the bot's own) is too much when it is above the level cap, four levels or more above the
  bot (an elite three more) or its fight costs more than `Risk.MaxFightCostPercent`; the objective then waits until
  the level from which it would do (`leaves quest 992 "Gadgetzan Water Survey" until level 47: using Untapped Dowsing
  Widget summons Centipaar Tunneler (level 48), too much for it at level 43`). The same holds for an object whose use
  springs a linked trap: each kind of object of the objective is judged by its trap's spell, and what the summons call
  in by their script counts too (`WorldIndex::MinionOf`). One kind of the Deepmoss Eggs of "Deepmoss Spider Eggs"
  (1069) springs two Deepmoss Hatchlings of level 14, and each calls a Deepmoss Matriarch of 22 at 30 % health: a
  level-19 warrior opened two and died with four on it. Now `leaves quest 1069 "Deepmoss Spider Eggs" until level 23:
  its objects spring a trap that summons Deepmoss Hatchling (level 14), Deepmoss Hatchling (level 14), Deepmoss
  Matriarch (level 22), Deepmoss Matriarch (level 22), too much for it at level 19`. Once brought, the quest's own
  creature is not judged again at the pull check (`QuestBroughtIt`: a summon without a spawn, of the bot's item or of
  the trap of an object its quest key opened, that an incomplete quest in its log wants killed, and less than four
  levels above it, an elite three): refusing it left it standing where it came. The objects the bot opens at the spot
  are judged too (2026-11-25, `OrderService::TrapRefused`): the planner chose a spawn without such a trap, but the
  interaction step took the nearest object in sight, and mod-playerbots' loot opens quest objects beside the way. Of
  the Kodo Bones of "Bone Collector" (5501) one kind (176751) springs a Kodo Apparition of level 38; a level-31 shaman
  opened such bones twice beside the untrapped ones it was sent to, fled from the Apparition both times and went home
  by hearthstone. Now the step passes such an object, and the loot beside the way leaves it (`leaves Kodo Bones beside
  its way alone: its trap summons what it cannot take`).

**An object in the middle of a camp is no place to use.** A bot (48) opened the Stolen Cargo of "Stoley's Shipment" in
the middle of the Southsea camp of Tanaris, was attacked three times on its way in and died at the crates with four on
it. Live it had never fought a Swashbuckler before it set out, so the verdict took its average cost for the five of
them and the pull share counted the camp's outer ones at a fifth. A fight's verdict hangs on such costs; a camp's does
not (`CannotTake`: three of its creatures at once, four in a camp of ten spawns or more, at the bot's cost per level,
its squad counted). So an object to use in the middle of a camp the bot cannot take is not used at all
(`Risk::SaferSpot`): the bot stands there for the seconds of the use, among the camp, and no careful pull draws the
creatures off first. A partner or a squad can make it workable.

**Backing away from a melee foe.** mod-playerbots' ranged combat strategy has a character that fights at range back
off five yards ("flee", `Playerbots.FleeDistance`) whenever its foe is in melee reach, straight away from the foe and
again while the foe follows, and it looks at nothing behind it; a mage's "blink back" does the same with twenty yards.
A bot (37) pulled one Kurzen Commando at the edge of their camp (the pull check: one), and 22 to 29 seconds into the
fight three more were on it: the fight had drifted 22 to 27 yards from where the Commando stood, into the next ones
(the Commandos stand 10 to 20 yards apart, in stealth). It ran at 43 % with three on it and died. The module's own
versions of the two actions (`BotDriver::GuardConsumables`) take the same steps at the same angles, but a step that
comes nearer to a hostile creature not in the fight yet and into its reach (its aggro range and six yards, at least
twelve: `Escape::StepWakes`) is not taken; with no step open the character fights on where it stands (`does not back
away from ...: every way back leads toward ...`, at most once per half minute).

**What comes to help the creatures on the way.** The look for a pack on the way counted the creatures within their
reach of the bot's way (a rider: within their aggro range), not what the core's call for help brings when one of them
is attacked (CreatureFamilyAssistanceRadius, repeated every few seconds while a creature fights). A bot (40) walked
along the north edge of the Bloodsail camp by Booty Bay to a Stranglekelp node 69 yards from the camp's middle; two
raiders lay within reach of its way, two were within its means, and three, then six were on it (the camp's five stand
8 to 12 yards apart, the raiders net, the run was held fast). The look now adds every creature that stands within the
assistance radius (and two yards) of one in reach and would help it (`CanAssistTo`), as the check before a pull does,
and judges the walk by all of them.

**No herb behind a camp it has just kept away from.** In the profession mode a bot (40) set out for three Stranglekelp
beside the Bloodsail camp of the Southern Savage Coast within 45 seconds: the first two travels ended "a pack on its
way", the third was caught. A keep-away from a pack or a camp sets the place aside for ten minutes; the herb search
left out nodes inside such a place, not nodes whose straight way leads into one. It leaves those out now too
(`BotRuntime::CrossesAvoidedArea` in `PlanGatherRound`).

**A fight that never ends because creatures come and go.** A bot stood "in combat" for 480 seconds at the Ogre Remains
of Dustwallow Marsh, two creatures in the count, not a step in five minutes. The rule that ends a fight in which
nothing happens began its 45 seconds anew whenever the number of creatures on the bot changed, and one that cannot
reach the bot leaves and comes back again and again. What counts now: the bot loses health, a foe reaches a new low of
its own health, a creature joins the fight for the first time, the bot moves or casts.

**Packs two characters could take: a quest for a partner.** Quest 604 "The Bloodsail Buccaneers" (ten swashbucklers,
who stand with warlocks and their imps and succubi) sat in the logs of five of the guild's characters without
progress: each pull was refused ("the fight would cost it about 155% and it has 78%"), and after two the quest was set
aside for half an hour, again and again. The check before a pull now notes whether one more guild character beside the
bot would make the pull affordable (its budget, rested, added to the bot's rested one; never for a creature the bot
cannot beat), and when the second refused pull sets the quest aside with that note, the quest becomes a hard quest for
the guild, so two characters that carry it pair up for it. A pack that two characters could not take either (362 %)
gets no such mark.

**The place of a keep-away is set aside when it begins.** A keep-away from a pack or a camp set its place aside only
when it ended, and the planner chooses the next task the moment the old one ends: with nothing set aside yet the next
way led into the same camp. The place is now set aside when the keep-away begins, at the middle of the creatures it
keeps away from, so the spot check of the next objective (`CrossesAvoidedArea`) sees a way into the camp as one.

**The looks on the way follow the path, not the straight line.** The look for a pack on the way and the look for a
camp took the straight line from the bot to the end of its movement. A long walk's movement ends hundreds of yards off
while its path curves: the bot's sixth death at the Bloodsail camp of the Southern Savage Coast was a zone travel
whose movement ended 392 yards to the south-east, its path first curving through the camp ("8 hostile within 60 yards,
none on its way"), and it rode within six yards of a warlock and its succubus. Both looks now take the next yards
along the movement's own path points (`WayAhead`: 45 yards for packs, 90 for camps, a rider's 15 more beyond a short
step's end). On the next run the bot went around the warlock group twice, kept out of the camp's middle and reached
Booty Bay.

**Who comes with the ones who come.** The check before a pull counted who would help the target and who stands on the
way; every creature that joins a fight calls for help itself as it engages, and what stands beside a sure joiner comes
as well. A level-43 warrior pulled a Mosh'Ogg Warmonger on its round ("2 expected": a Shaman beside its way), the
Mauler 9.5 yards from the Shaman was on it three seconds later, and it died where another guild character had died
half an hour before. The check now adds, for every sure joiner, what stands within the assistance radius of it and
would help it.

With the debug setting two more lines say what a fight or a look was about: `attacked, foe N ...` for a fight the bot
did not begin (where it stood, each attacker's home, a round it walks, who summoned it), and `pack look: ... it takes
them` when the look let a way past two or more creatures be.

**The same task ended the same way, again and again.** A bot began the escort of "Suntara Stones" (Dorius Stonetender,
Searing Gorge) again every few seconds for twenty minutes, each time ended by "a pack on its way": 31 of the round's
67 such endings. The rule that leaves a quest alone for a quarter of an hour after two of its tasks in a row ended for
what stood in their way, with no progress in between, counted objectives and interactions only, and setting the
escort's spawn aside does not stop an escort while its NPC stands in sight. Now every kind of quest work counts
(`ClearTask`): an escort, a quest event, a pickup and a journey to a far spot of a task, and a refused way ("way too
dangerous", "route too dangerous", "objective too far around", "no way on the ground" ...) counts like a pack or a
pull it cannot afford. A hand-in keeps its own rule (it waits for its way to clear and then sets its ender aside), an
errand's travel its own (it is dropped). An escort whose quest is left alone fails when its NPC walks on without the
bot, and the failed quest is taken again once, as every failed quest.

**Four or more creatures far below the bot.** Three deaths in half an hour, each against four or five creatures seven
to eight levels below the bot: a level-44 warrior on its way up the Bloodscalp ruins to Nezzliok the Dire ("left a
fight against 4 foes ...: no open way", then five), a level-42 shaman at The Emperor's Tomb of "Kurzen's Mystery" in
the same ruins (five, held fast on its run), a level-40 frost mage at Dalinda Malem's side in Thunder Axe Fortress
(four Burning Blade of level 32). The estimate's mean for four (seven single fights) is about right; its spread is
not, and the limit of 80% let fights in whose mean was near it. Three changes:

- `Escape::CrowdTail`: from three foes to four the need of a fight counts up to twice, for what the bot would not
  begin for its work: the look for a group on its way (`FindPackAhead`), and everything that asks `Risk::NeedOf`: the
  spot verdict, `Risk::CanFight` (camps, guarded places, the groups on a route). The pull check and the decision to
  leave a fight keep their own rules.
- `Risk::GuardsNear` counts creatures down to eight levels below the bot (were three), so Thunder Axe Fortress is a
  guarded place for a level-40 mage (`.ga admin spot`: "the spot waits: the place is guarded", where it said "it would
  work there").
- An object to use is a place to walk up to as well: the guarded-place verdict holds for the objects of
  interactions too (it held for places without a spawn only: quest NPCs, vendors, gathering nodes). On bq a level-42 shaman with "Kurzen's Mystery" opened
  Gri'lek the Wanderer, as the live shaman did, and then "leaves quest 207 ... for a quarter of an hour: every spot of
  it near is too much for it at level 42" instead of walking to the tomb.

**A detour or a refusal only for elites, creatures four levels above and groups.** The rules of the risk model and the
look-outs now draw the line there:

- `Escape::StrengthOf`: an elite counts by its health and damage (`ThreatLevelOf`), every other creature (a rare that
  is no elite included) by its level alone. The look-out for strong creatures (keep away, walk around, the waits for
  one on the way), the strong creature that stops a pull, the sights of roamers and the "caught on its way" rule use
  it; an ordinary creature with a little more health than its level no longer counts as one four levels higher.
- The pull check pulls a single ordinary creature less than four levels above the bot whatever the estimate says: no
  refusal and no rest first for it (the rest between fights keeps the leader's thresholds).
- The spot verdict: `Risk.MaxFoeLevelAbove` is 3 by default (was 1), so a target four levels above the bot waits, a
  target two or three above does not; a creature beside a spot waits it from four levels above (was three); a single
  ordinary target with less than one more foe to be expected beside it is never "too much".
- A wait for a strong creature on the way lasts a minute per task at most (was four).

Groups the bot cannot take (the pack look, camps, guarded places, the crowd tail) keep their rules.

**On its way it fights what its work wants, what attacks it and what stands in its way.** A level-47 rogue on its way
to the Dark Iron Slavers of "Culling the Competition" fought six Greater Lava Spiders in a row, one by a careful pull
with Throw from 28 yards: mod-playerbots picks targets near the bot whatever its task, and the rogue never got nearer
until the stuck rule ended the task. The pull check (four times a second, on the target the AI has chosen) now leaves
a creature alone on the bot's way to an objective, an interaction, a hand-in, a pickup, a vendor, a trainer, a
journey, a ship, a flight master, water to fish at or a safe place when no quest in its log needs it (a kill, a kill
credit, an item it drops), it does not attack the bot, and its reach (its aggro range and five yards, twelve at least)
covers neither where the bot stands nor the next 45 yards of its way: `leaves ... alone on its way: nothing its work
wants, and it does not stand in its way`, once per creature in ten minutes (mod-playerbots picks the same creature
again at every look while the bot does something else beside it). A grind, an escort, a quest event, a squad member
and a dungeon keep their own rules.

**Turkeys of Pilgrim's Bounty.** Level-1 bots killed turkeys among the skeletons and carrion birds of their quests. Pilgrim's Bounty spawns 3125 Wild Turkeys (level
1, neutral, a beast with loot: the game event's own spawns, `game_event_creature` of event 26) beside every starting
area. mod-playerbots' grind target takes the nearest creature with loot that gives experience within its aggro range
and ten yards while a bot is on its quests, a neutral one too, and the rule above let a turkey 12 yd from the bot
through: its reach was the twelve yards of the least reach, though a neutral creature attacks nobody. (The planner's
own indexes leave the spawns of game events out: no task ever went to a turkey.) Now a creature that does not attack
by itself has no reach and stands in nobody's way; it is fought on the way only when a quest wants it. And a creature
of a holiday (its spawn is a game event's, it is neutral to the bot, it does not fight the bot and no quest of the bot
wants it) is let go whatever the bot does, its grind included (`leaves ... alone: a creature of a holiday ...`, once
in ten minutes), and a grind never picks one (`PickGrindTarget`); a farm order's grind may take it. A holiday's
hostile creatures (the Scourge invasion) are fought as any other.

**The early game.** Four new bots (an orc in Durotar, three
undead in Tirisfal) went from level 1 to 7-8 in an hour without a death; what was slow: (1) "Lazy Peons": the
Foreman's Blackjack wakes only a peon asleep, few sleep at once, and the warrior walked to ten peon spawns in 13
minutes, 45 s at each. A target with an aura condition is looked for 160 yd around the bot now, the nearest one that
fits (`goes to Lazy Peon N yd away`). (2) "Night Web's Hollow": with its ten Young Night Web Spiders killed a mage
went on pulling young spiders for four minutes, twice: a kill objective that is done wants nothing more
(`QuestWants`), so the rule for creatures beside the way lets them go. (3) A vendor 25 yd below the bot (Sarkoth's
cave above Huklah): the navmesh's way of 456 yd was found and not walked, the NPC task walked only from 30 yd on the
map; it walks such a way until 8 yd from the NPC. ("The Mindless Ones" of a level-1 mage was the template it could not
cast yet, fixed before.) The same player saw a bot walk through a wall of Stormwind's Trade District, at (-8842, 562,
95): the navmesh there is whole (`tools/navpath`: 550 yd to Furen Longbeard on it), so the walk was a straight line,
and the ground guard sampled only the ground under a line, a floor on both sides of a wall. A straight line whose way
the map's static models (WMO walls; doodads left out) block at chest height is refused now (`a straight line of N yd
through a wall`).

**Telany in Stormwind.** A level-14 paladin: (1) on its way to the harbour every own step towards its route's next
point, 80 yd off in the Trade District, came back from the core's path finder as a straight line ("normal + not using
a path": the core stops after its limit of polygons, and the city's navmesh is dense), was refused, and the bot left
its route and stood; the whole navmesh has a way of 84 yd there (`tools/navpath`). An own step whose path is not whole
takes a point a step's length along the whole navmesh's way (`OwnStep`, `PointAlong`). (2) Westfall was written off
for a camp of seven level-15 creatures at Demont's Place on the way to the lighthouse, past Saldean's Farm and
Sentinel Hill, Loch Modan for a camp too, and it sailed for Darkshore. A travel into a zone refused for a group on its
way now goes to the last point of its route inside the zone before that group (`travels only as far as ... in
Westfall`) and works the zone from there; only when that way is refused too is the zone written off.

**Stormwind city pathing (2026-11-28).** A level-15 paladin in Watch
mode bouncing between the canal behind the Barber Shop and the Trade District, jittering "3 steps forward, 1 step back"
in the Dwarven District, detouring into Stormwind Keep's throne room on the way to the Cathedral, and city guards stuck
in falling loops over the canals. Five distinct causes were isolated and fixed:
- *Watch-mode navmesh filter (core patch CP-14).* A watched character still sits on the owner's live client session
  (`!session->IsHeadless()`), so `PathGenerator::CreateFilter()` gave it the permissive player filter (steep cliffs and
  cheap canal water) instead of the strict bot filter. `GuildBotHolder::StartWatch` now sets `SetUseBotPathFilter(true)`
  (cleared in `EndWatch`), and `PathProbe::WalkReaches` includes `UsesBotPathFilter()` in its cache key.
- *Short city walks and single-node road guesses (`OrderRoutes.cpp`, `DungeonNav.cpp`).* Inside a dense city where the
  core's 148-polygon path finder returns `shortNoPath`, `RoadMap::FindRoute` could pick a detouring hub route (`> 1.5x`)
  or a 1-node Euclidean guess (`task.route.nodes <= 1`, e.g. `Stormwind City flightMaster` up on the ramp). `WalkTo` now
  asks `sDungeonNav.FindWay()` + `NavWayIsSafe()` before accepting such a short walk (`< 1000 yd`), disables `mayRoute`
  while `task.openWay` is active, clears `openWay` if `PointAlong` fails outside dungeons, retries `OwnStep` at `20 yd`
  after `45 yd`, and bounds `DungeonNav::PointAlong` corner snapping to `std::min(60.0f, ahead)`.
- *Stormwind road-graph cleanup (`tools/gen_road_links.py`, `ga_road_link.sql`).* Travel node `2890` ("Stormwind City")
  sits indoors inside the Barber Shop at `(-8744.6, 657.8, 105.2)` 10 yd above the canal wall, and node `128` ("King
  Varian Wrynn") is a dead-end throne-room leaf. `SKIP_NODES = {128, 2890}` now unlinks every `type = 1` walking link
  touching either node (including links to blocked `entrance`/`exit` nodes so they cannot survive as 1-node routes), and
  `CURATED_LINKS` replaces the Trade District ↔ Stormwind Harbor link with `78` (Stormwind City innkeeper) ↔ `2465`
  (Stormwind Harbor, 903 yd via street and ramp). Regenerated `ga_road_link.sql`: 41 repaired walks, 4 bridges/curated
  links, 295 unlinked.
- *NewRpg GoCamp backwards jitter and passing quest-giver detours (`patches/mod-playerbots/0003-gocamp-direct-walk.patch`,
  `BotDriver::ConfigureNewRpg`).* During planner-driven `NewRpgGoCampAction` walks, `MoveTo` sets
  `lastdelayTime = min(5000, dist/speed*1000)` while `IsDuplicateMove` blocks re-issuing the same destination for
  `5000 ms`; on any leg shorter than 35 yd on foot (56 yd mounted), `MoveTo` returned `false` as a duplicate move and
  `NewRpgGoCampAction` fell through to `MoveRandomNear(10.0f)` (random 360-degree steps backwards, resetting the 3-yd
  stall detector). Enabling `NewRpgBaseAction::SetDirectGoCamp(true)` at startup skips both `MoveRandomNear(10.0f)` and
  80-yd passing quest-giver detours (`SearchQuestGiverAndAcceptOrReward`) during planner walks.
- *Self-extracted Stormwind mmaps polygon overflow (core patch CP-15).* Upstream `mmaps-config.yaml` lowered
  `walkableClimb` from `6` to `4` and `maxSimplificationError` from `1.8` to `0.8`. At `0.8`, Stormwind tile
  `0004830.mmtile` generates 35,857 polygons, silently overflowing Detour's 15-bit `dtPoly::neis` index
  (`DT_EXT_LINK = 0x8000 = 32,768`) and severing Cathedral Square (1-polygon island) and the Dwarven District (883-polygon
  island) from the Trade District while trapping patrolling guards in falling loops. Restoring `6` and `1.8` brings
  `0004830.mmtile` to 13,058 polygons in one connected 15,830-polygon Stormwind + Harbor mesh. Users who self-extracted
  mmaps with the old config need to regenerate their mmaps after updating.
- *Dry pier boarding & Watch-mode cross-map voyages (`DungeonNav.h/.cpp`, `OrderService.cpp`, `OrderRoutes.cpp`).*
  Live testing Stormwind → Stormwind Harbor → *The Bravery* → Auberdine (Darkshore) showed two further issues:
  (1) `TransportMgr`'s ship stop lies in the water at `z = 0`, so both `openWay` and `RoadMap` walks aimed at the water
  coordinate on the final stretch and stepped off the side of Stormwind's pier into the harbor (`z = 1.3` / `-1.2`)
  instead of walking out to the dry pier tip (`z = 5.6`). `DungeonNav::NearestOnMesh` now supports `dryOnly`
  (`NAV_GROUND`, excluding `NAV_WATER`) and a vertical search bound `maxHeight`; `DockWalkSpot` resolves the nearest
  dry pier or zeppelin platform spot beside `link.from`, `StepVoyage` walks to that dry spot (within `20 yd` of it and
  within `DockReachedDistance` of the ship) and prefers `dryOnly` when disembarking, and `OrderRoutes.cpp` overrides a
  route's final ship-water node with the dry pier destination. (2) During a cross-map boat loading screen in Watch
  mode, `OrderService::Step` previously treated `!player->IsInWorld()` the same as `!player` and cancelled the active
  voyage with `"the owner plays the bot"`. When `GetPlannedPlayer(guid)` is still non-null while `!IsInWorld()` or
  `IsDuringRemoveFromWorld()`, `Step` now returns without clearing the running task so the voyage stays intact across
  map transitions.

**Groups far below the bot are no group it cannot take.** A level-46 warlock kept away from packs of three and four
level-35 Kurzen Commandos, which cost it 10-20% a fight, until it used its hearthstone. Over the day's live fights
none of 100 against four or more creatures more than eight levels below the bot was lost (19-35% of its health on
average). `Escape::GroupLevelsBelow` (8): the look for a group on its way counts creatures down to eight levels below
the bot, the crowd tail counts only those (in `Risk::NeedOf` by each part's level, in `Risk::CanFight` by the foes'
level); what stands around a place keeps counting further down (`PackLevelsBelow`, 12).

**A creature that stands and casts after a careful pull is made to come.** The careful pull's last phase used to end
with "the creature fights from a distance, the bot goes to it", also when its place was in its group (a level-44
warrior pulled a Skullsplitter Mystic with Throw, went to it, had its three neighbours on it and died). Now the bot
goes to it only when the fight at its place is one it can take (`JudgePull` there); else it steps out of the creature's
line of sight within 26 yards (`FindLureSpot`: not nearer to it, not past or into other creatures' reach, not into deep
water, a whole path), and if the creature still stands, out of the reach of its spells, 44 yards from it; a creature
that comes for neither is left alone and the bot walks away from it (`... among its group: left alone`).

**No wait for a creature that stays about the place.** A bot waited 75 seconds beside Stonard for a level-65 Stonard
Grunt to move on; the grunts there walk loops of four points some forty yards across and never leave, the task ended,
and the rescue then took the bot for one that had not moved for five minutes. `Escape::StaysAround`: a guard, a
creature in a town of the other side, and one whose waypoint round is short (every point within 60 yards of its
middle) or lies wholly within 150 yards of the bot stays about the place. For such a creature the keep-away does not
wait for it to move on; the task's target counts as one behind it and is set aside at once (as for a strong creature
that keeps to its place), the place around the creature is kept out of the next ways for ten minutes, and a journey
does not wait for it on its way (`StepRoamerWait`): `does not wait for ... to move on: it stays about the place (...);
the bot turns to other work`.

**No spawn in the middle of a camp, however near.** A paladin of level 52 worked the Jaedenar Cultists, Adepts and
Guardians of "Forces of Jaedenar" one spawn after the other into the middle of their camp, each next one less than 35
yards on, while the spot choice refused a spawn in a camp's middle only from 35 yards on (its approach had to enter
the camp). In the middle, "it goes out of it first" began, every way out had creatures on it, and it died against
four. `Risk::SaferSpot` now leaves a spawn alone that lies in the middle of a camp the bot cannot take at any
distance; and the single-target exemption of the spot verdict (below four levels, no group) holds only outside such a
camp and with less than half a foe more to be expected (it was a whole one: in a camp the shares of the creatures
around stay small). Of the other deaths of that check, bot A (49) died to a careful pull of a Dunemaul Enforcer for
which one Brute "may still come" and two came (the pull check's estimate, not the new thresholds), bot B (47) thirty
seconds after entering the world among Centipaar silithids, with no task, bot C (39) on a travel through Badlands
hyenas after four gather detours.

**Minions a camp's casters summon.** A bot (43) died opening the Bloodsail Charts of "The Bloodsail Buccaneers" in the
Bloodsail camp of Stranglethorn: "left a fight against 4 foes (Succubus Minion level 41) at 71%: died on the run". The
spot had passed `Risk::SaferSpot`, but the Bloodsail Warlocks' succubi and imps have no spawns: each warlock's SmartAI
script casts Summon Succubus or Summon Imp out of combat. So the spot verdict counted half the creatures that stand
there. `WorldIndex::MinionOf` reads from the SmartAI scripts which creature a creature summons in a fight or around
one: a spell with a summon effect or a summon action, in combat, out of combat, at a health, on aggro, in range, at a
respawn or a reset. It leaves out summons for a quest's item, a talk, a death or an event step, and critters and
totems. The risk model's look at the spawns around a place (`ForEachMobNear`: the spot verdict, the camp verdict,
guarded places, a rest's quiet place, hostiles around) counts such a minion beside its summoner, at its level and on
its side. At the charts, for a level-40 priest, the verdict went from 6 warlocks and 67 % to 12 creatures and 149 %
(`Imp Minion 41 at 24 yd (near, counts a fifth)`). The pull check counts the minions that are alive anyway.

**A guarded place; a squad's water; a levelling shaman's totems.**

- *A guarded place.* A priest rode 355 seconds to Dalinda Malem inside Thunder Axe Fortress and 229 seconds to a
  chest among the naga, turned round at the gate both times ("a pack on its way"), and would have set out again
  half an hour later; a warrior died at the Bloodsail Correspondence. The verdict on a quest giver or an ender
  asked who would join a fight at the place itself (one or two of the eight Burning Blade around Dalinda), not
  whether the bot gets there. A place to walk up to (a giver, an ender, a vendor: `Risk::JudgeSpot` for a spot
  without a creature or an object of its own) is now also judged by what has its spawn around it: three or more
  creatures that would attack the bot, not more than three levels below it, within 30 yards, and more than it can
  take together (four at most are counted): `the spot waits: the place is guarded` (`Risk::GuardsNear`). Hubs have
  no such spawns. And what the spawn data does not show is learned once: when a pickup or a hand-in ends for a
  pack on the last 250 yards and creatures have their place within 40 yards of the target, the place is set aside
  until the bot has a level more or for two hours, across restarts (`Risk::SetPlaceAside`, kept like a place it
  died at): `sets the place of turn-in (target ..) aside until level N or for 120 min: a pack it cannot take stood
  on the last N yd of its way there, and creatures have their place around it`. (Elsewhere a hand-in still waits
  25 seconds and tries again, four times: a pair of raptors beside a hub wanders off.)
- *A squad's water.* A shaman that led a mage through Dustwallow drank the guild storage dry, one piece at a time, and
  then sat out its mana for 100 to 190 seconds in every five minutes beside a mage that carried twelve drinks. A
  character that rests for mana and finds no drink in its bags or the storage gets four from the mage of its group
  within 40 yards (what the mage conjured first, else what it bought; the mage keeps two and conjures its own again):
  `<bot> got 4 x Sweet Nectar from <bot>, the mage of its squad, to drink (20 left with the mage)`. Only from a
  character the AI plays.
- *A levelling shaman's totems.* mod-playerbots gives an enhancement shaman four totems (Strength of Earth, Magma,
  Healing Stream, Windfury; other talents four others) and sets them again whenever the last ones are out of reach:
  about a third of a levelling shaman's mana every 30 yards. In the open world a guild shaman sets one Searing Totem
  and nothing else (`BotDriver::KeepTotems`, looked at every 20 seconds and whenever its strategies are reset); in a
  dungeon it has the set of its talents again. `<bot> sets one Searing Totem per fight while it levels`.

**Not "on its way" when the way leads away.** A level-38 hunter stood in the Kurzen compound, creatures 27 to 37 yards
away on several sides. Eight pickups at a camp 600 yards away and then its own retreat ended "a pack on its way"
within 6 to 69 seconds, 350 seconds in all, and each target was set aside for a quarter of an hour. Two things were
wrong. The look for a pack on the way counted every creature whose reach covers the next 45 yards, also one the bot
stands beside and walks away from; now the way has to bring the bot at least three yards nearer to a creature than it
is. And the compound was no camp for that hunter (its creatures are five levels below it, a camp counts down to
three), so "out of a camp first" did not fire, while four of them had just taken it from 100 to 58 %: for the question
whether a bot should get out of where it stands, creatures down to six levels below it count, when four of them at
once are more than it can take. (The camps a bot keeps out of, and the spots it is refused, still count three levels:
nothing more waits for it.)

And the other way round, for a rider: the group of a pull the bot has just called off is known to be too much, so
for a minute its way keeps 20 yards off every creature within 30 yards of that pull's place, whether it rides or
walks (a rider's look counts only what would have it in its aggro radius, because roads lead past camps). A
level-44 hunter called a pull at the Bloodsail camp off ("6 more would join"), was given a vendor 203 yards away,
rode off past the same camp, and five were on it 25 seconds later.

**Caught on the way out.** A keep-away or a back-out that was attacked became a run from a fight, whatever had
attacked: a level-30 rogue that backed out of the Raven Hill cemetery after a pull it had called off was attacked by
one skeleton three levels below it, "left" that fight at 93 % health with Vanish and Sprint, ran for 35 seconds
through the cemetery and died with four on it, "during no task". Now the usual rule decides (`ShouldLeave`): what it
can take, it fights (`kept away from ..: attacked on its way, it fights`); a creature far above it, or a fight it
would leave anyway, is a run as before. And the line of such a run counts what is on the bot, not the camp it was
leaving.

*The spot verdict knows such a round and refuses the spawns beside it; three other places did not:

- **The look-out under water.** `FindThreat` asks whether the creature can get to the bot: a whole path, or, for a
  creature in the water, at most five yards above or below it (a walker on a shore is out of a swimmer's reach).
  Under water the path finder has no paths and the shark was more than five yards off in height: unseen. When the
  bot itself is in the water, a creature in the water reaches it (`keeps away from Coral Shark (level 46 elite), 32
  yd away`).
- **The check before a pull.** It weighed a creature that "may walk in" at a quarter, whatever it was; the bot
  "turned to a Young Murk Thresher that stands alone", "1 expected", and the shark was 16 yards from the thresher
  four seconds later. A creature four levels above the bot (by level, health and damage, as for the look-out) is not
  weighed: when it may come at all the pull is not made, and one that is on its way (a patrol, anything that moves)
  may come from 30 yards farther off than its aggro radius (`does not pull Young Murk Thresher: 1 more would join
  (Coral Shark 46 too strong for it)`). No rest "for" such a pull either.
- **After the death.** The place was set aside for two hours ("until the level of those foes") and the quest for
  half an hour. When what killed the bot is four or more levels above it, the place is kept for eight hours (`what
  killed it there is level 46, far above it: the place is set aside until level 46 or for 8 h`) and the quest
  rests two hours (`leaves quest .. for 120 min: it died on it to a creature far above it (Coral Shark, level 46)`).

And a strong creature that only swims is no matter for a point on dry land: `Escape::RoamerNear` / `RoamerOnLeg`
(the notes of strong creatures on their way) leave it out unless the point is water (the water's level above the
ground there; a pier is ground). The sharks off Theramore had closed the pier for walkers.

What this does not cover: a bot that fights one creature at the edge of such a field and has others wander in
(the shares for "may walk in" are measured over all places, a quarter; the new `pull joiner` lines will say what
they are in a camp), and a bot already inside a camp when its pull is called off (`backs out of the place ...: 6
creatures within 28 yd (the nearest ... 7 yd away)`, attacked on the way out).

### Fights in the water, travel forms

- **A druid in aquatic form does nothing.** playerbots shifts a druid that is under water and out of combat into
  aquatic form, and its combat strategies do not take it out again: attacked in that form it stood 8 yards from its
  foe for the whole fight, cast nothing and hit nothing (live: 93 seconds against one murloc four levels below it,
  dead, three times in a row). Now an AI-played character that is in combat in aquatic form, travel form or as a
  ghost wolf leaves the form (`leaves its aquatic form to fight`); not while it runs from a fight, where the form is
  the faster way out.
- **Two of eight bots played the wrong rotation**, in the water and everywhere else: docs/specs.md "Stored
  strategies".

A fight against two or more foes also says how it began: `its own pull (1 expected)` (the pull check had let the
target pass and expected that many foes; more came) or `it was attacked` (the bot had chosen no target: it stood or
walked within the reach of creatures).

The fight line says where a fight took place and how far the bot got: `fight 93 s under water, begun in aquatic
form: 1 foe at once (...), ..., died, its target at 97% health` (`in the water` = it stood in water, `under water` =
its head was under; the target's health only for fights it lost or left). What is left of the water: a bot pulls
more than it sees there (creatures above and below it), which the spot rule and the escape count three times.

### Out of ground effects

Read in his Maraudon run (Pristine Waters, 15:31 to 16:00): the Noxious Slimes cast Noxious Cloud (spell 21070) in
every fight, and two wipes and two deaths right after a revival ("not in a fight, last fought nothing") were
characters standing in it; his screenshot shows a bot brought back in the cloud.

- **Cause.** mod-playerbots has a strategy "avoid aoe" (its action steps out of a hostile area aura of a dynamic
  object, a damaging trap and a trigger creature with a damaging aura, up to `Playerbots.MaxAoeAvoidRadius`, 15 yd, its
  `AoeAvoidSpellWhitelist` left alone). Its switch `Playerbots.AutoAvoidAoe` is read by no code in our pin, and no
  default strategy list has it: no guild bot ever had it on.
- **Built.** Every AI-played guild character carries "avoid aoe" in and out of combat (`BotDriver::KeepAvoidAoe`,
  asserted every 5 s: a change of talents or a login resets the strategies). Four times a second the module looks
  whether it stands in a hostile ground effect (`BotDriver::GroundEffectOn`: a negative aura of a dynamic object whose
  caster is hostile); then it steps out at once with mod-playerbots' own action (`BotDriver::StepOutOfGroundEffect`,
  the AI released from whatever the module holds it for: a rest, the hold while the tank pulls, a pull); when that
  action finds nothing (in the first test 6 of 17 times: its value of the aura is a second old, or its flee point had
  no way), a step straight out of the effect's circle, 3 yd past its edge, away from its middle or to either side of
  that. A rest in it ends (`a ground effect`). `OrderService::StepGroundEffect`; an activity line every 10 s at most:
  `Dmmage stands in Flamestrike at 85% health in a fight: it steps out` (or `no way out of it found`).
- **Not yet:** a revival waits while a ground effect lies on the corpse (comes with the dungeon files, §7 GE1).
- **Around it, not in and out**. The step out did nothing about the walk that led in: its mover (the follow of the
  group's tank, the planner's walk, NewRpg) set it again at once (a hunter in a Cloud of Disease in Scholomance
  stepped out every few seconds for half a minute out of any fight, its rest ended by it). Out of a fight the module
  looks twice a second at the next 25 yd of the bot's movement (`OrderService::StepGroundEffectAhead`, the hostile
  dynamic objects within 40 yd): a way that leads into an effect is walked around it instead, the shorter arc at its
  radius plus 3 yd, each point on the ground and in sight of the one before (`walks around Cloud of Disease (10 yd
  across) on its way: 12 yd instead of through it`); a movement that ends in it (the place beside its tank) stops at
  its edge until the effect is gone or the movement leads elsewhere (`waits at the edge of ...: its walk ends in
  it`); with no way around, an effect that ends within 15 s is waited for at its edge, one that lasts is gone through
  quickly, with no step out on the way (`goes through ... quickly: no way leads around it`). In a fight the fight's
  own places count (the step out).
- **Auras that move with an enemy.** A Searing Infernal or a Firemane dragonkin wears Fire Shield (18968), Glutton a
  Disease Cloud (12627), a Scarlet Wizard Fire Shield III (2601): damage within 5 yd every 3 s, wherever the creature
  goes. A melee character that steps out takes the circle along and never finds a place to strike from. So
  `BotDriver::CollectCombatHazards` lets melee characters, tanks and the creature's current victim stay inside such a
  pulse (`IsSustainedMeleePulse`): the attackable creature's own aura, not channelled, at most 5 yd wide, lasting 30 s or
  more or without an end (its full duration counts, so its last seconds are treated like its first), with 3 s or more
  between two pulses. Ranged characters still keep clear, and everything else on the same creature, traps, trigger
  creatures and effects on the ground keep their own checks.

### Class abilities

In 3.3.5a some abilities come only from class quests, and in this world database no class trainer teaches them: the
hunter's pet handling (Tame Beast, Call Pet, Dismiss Pet, Feed Pet, Revive Pet), the warlock's voidwalker, succubus
and felhunter, the warrior's Defensive Stance, Taunt, Sunder Armor and Berserker Stance, the druid's Bear Form (with
Growl and Maul) and Cure Poison, the paladin's Redemption, and the shaman's totems: the four totem items (every totem
spell needs its element's item, and no vendor sells them) and the first totem spell of each quest. The order planner
does not plan class quests (their `QuestSortID` is negative, so they belong to no zone, and most need "use this item
on that creature"), and mod-playerbots gives their rewards only to random bots
(`AutoMaintenanceOnLevelupAction::LearnSpells`). So a guild hunter had no pet at level 20.

The owner: they are given automatically, like the class spells of D22, and the hunter gets a standard pet at level 10.
As built (`ClassAbilities.h/.cpp`, `GuildAdventure.ClassAbilities.*`): the world table `ga_class_ability` (class, race
or 0, level, a spell, an item or the creature of the hunter's first pet; its own file
`data/sql/db-world/base/ga_class_ability.sql`) lists them; `ClassAbilities::Grant` gives a bot every row of its class
and race up to its level that it lacks. `OrderService::UpdateBot` calls it on the first tick after a login, after a
level-up and every five minutes (a totem that found no room in the bags, a pet that could not be made while the hunter
was flying or mounted). The hunter's first pet is a beast of its start zone at the hunter's own level (the row of its
race wins over the row for every race: Ice Claw Bear for dwarves, Nightsaber Stalker for night elves, Dire Mottled
Boar for orcs, Armored Scorpid for trolls, Prairie Stalker for tauren, Elder Springpaw for blood elves, Nightstalker
for draenei), made the way the core makes a tamed pet (`Unit::CreateTamedPetFrom`); a hunter that has a pet, also a
stabled or dismissed one, gets none. mod-playerbots' hunter strategies then call, feed, mend and revive it. The leader
gets nothing: he plays his class quests himself.

**The good pet at 60**. Rows of `ga_class_ability` with `pet_kind` 1 (the good pet: a Bloodaxe Worg, a wolf) and 2
(the exotic pet: a Devilsaur), both at level 60. Once per hunter (`ga_bot_pet_upgrade` in the characters database, so
a pet the guild leader chose afterwards is left alone): a hunter with the Beast Mastery talent
(`Player::HasTalent(53270)`; a talent is no entry of the spell book) gets the exotic pet; a hunter whose talent
template takes that talent with the points of the server's level cap waits for it; every other hunter gets the good
pet. The built-in Beast Mastery templates take the talent at point 51 = level 60 (docs/specs.md). The new pet replaces
the hunter's pet, wherever it is: at its side, put away while the hunter rides (a level-60 bot rides nearly all the
time; it is taken off its mount for the moment), dismissed or dead; stabled pets stay. Not in a fight, on a flight or
a ship; a hunter that is due its pet is looked at every 30 seconds.

**Pet talents**. mod-playerbots spends pet talent points only in its level-up auto pick
(`AutoMaintenanceOnLevelupAction::AutoPickTalents` -> `PlayerbotFactory::InitPetTalents`), behind
`Playerbots.AutoPickTalentsForPlayerControlledBots`, which is 0 for guild bots since their talents follow the talent
templates (docs/specs.md); its premade pet builds (`Playerbots.PremadeHunterPetLink.<tree>.16/20`) are endgame lists
that it sorts with an unstable sort over equal keys, so they give no reliable order. As built
(`ClassAbilities::SpendPetTalents`, bot setting `ClassAbilities.PetTalents`, on): the order planner looks every 10
seconds at the pet of a hunter it plays, out of combat, and spends free points along a fixed build of the pet's tree,
in an order that keeps the tree's rules at every step (3 points per row above, dependencies at the rank they ask for):

| Tree | Build (points 1-16; 17-20 with the hunter's Beast Mastery talent) |
|---|---|
| Ferocity (damage) | Cobra Reflexes 2, Dash 1, Spiked Collar 3, Culling the Herd 3, Spider's Bite 3, Call of the Wild, Rabid, Bloodthirsty 1, Wild Hunt 1; Bloodthirsty 2, Heart of the Phoenix, Shark Attack 2 |
| Tenacity (tanking) | Great Stamina 3, Natural Armor 2, Blood of the Rhino 2, Guard Dog 2, Thunderstomp, Cobra Reflexes 2, Taunt, Last Stand, Pet Barding 1; Silverback 2, Pet Barding 2, Great Resistance 2 |
| Cunning (damage) | Cobra Reflexes 2, Dash 1, Spiked Collar 3, Culling the Herd 3, Feeding Frenzy 2, Mobility 1, Wolverine Bite, Roar of Recovery, Mobility 2, Wild Hunt 1; Wild Hunt 2, Cornered 2, Bullheaded |

A pet has its first point at level 20 and one more every four levels (11 at level 60). Diving pets (bats, birds of
prey, carrion birds, wind serpents, dragonhawks, nether rays, sporebats, chimaeras, moths, wasps: the families
Talent.dbc's pet mask allows Dive for, the core does not read that mask) take Dive and the diving Mobility in place of
Dash and its Mobility. Each list also names, after its twentieth point, what mod-playerbots' premade builds take, so a
pet tamed through mod-playerbots counts as one of the build. A pet with a talent outside its build is the owner's
choice and is left alone (said once per pet: `leaves the talents of its pet ... as they are`); nothing is touched
while the owner plays the hunter himself (the planner does not run for it), and the leader's pet only while the AI
plays him. Log line (`GuildAdventure.log`): `<hunter> (level N) spent N talent points of its pet <name> (level N,
<tree>): <talent> <rank>, ...; N left`. Who chooses pet builds is an open point for the owner.

**Rogue poisons**. As built (`RoguePoisons.h/.cpp`, bot settings `Poisons.Enable`, `.Stock`, `.Pair`):

- From level 20 a rogue the AI plays keeps `Poisons.Stock` doses (10; one dose lasts an hour) per weapon hand of the
  kinds of its pair (`Poisons.Pair`: Instant on the main hand and Deadly on the off hand, Instant on both, or Deadly on
  both; Deadly from level 30, Instant on both before that; the pairs are the ones mod-playerbots plays), every rank it
  can use counted.
- The guild storage first: below its stock it takes what the storage holds of its kinds, the best rank first, once a
  minute with the other supplies (`Poisons::TakeFromStorage`; a line per take: `<rogue> (level N) took N x <poison> out
  of the guild storage for its weapons (N doses of <kind> now, it keeps N; N left there)`).
- Otherwise it buys at a poison vendor on its normal shopping stop: at any vendor it visits that sells them, and at a
  hub after a hand-in a poison vendor within 200 yd when it carries less than half its stock and the storage holds
  none. Only the visit itself (or a hub without such a vendor) starts the 10-minute pause before the next look; a trip
  something else cut short is taken up again at the next plan while the bot is within 400 yd of that vendor, for up to
  20 minutes. The poison vendor comes before the ordinary vendor trip of the same hub stop, and that visit sells and
  repairs too when it is due.
- A rogue that carries no poison of its kinds at all and has a bare weapon (`Poisons::Bare`) takes the poison vendor
  of the town it stands in at any stop between two tasks, not only after a hand-in (`OrderService::PlanPoisonStop`,
  every 15 s at most): a vendor within 300 yd of it with an innkeeper or a flight master within 250 yd of the vendor.
  Line: `<rogue> goes to a vendor (<vendor>, N yd): it carries no poison and a weapon is bare, a poison vendor stands
  in this town; ...`. The best rank the vendor sells that its level allows, up to the stock; its own money first, the
  guild's budget (`GuildBudget`) for what it cannot pay. Line: `<rogue> bought poisons for its weapons from <vendor>:
  ...`.
- The module never puts a poison on or takes one off: mod-playerbots applies them, and the dungeon preparation
  (`DungeonSupplies`) coats a weapon only when it has no temporary enchantment either, so the two never fight over a
  weapon; a run's storage poisons and these stocks are separate.
- `.ga admin poisons <character> [take | buy]` (administrator, console, SOAP): what the rogue uses, carries, finds in
  the storage and has on its weapons; `take` and `buy` are test aids (the storage now; the poison vendor it stands at).

Not built: pets do not learn new ranks by themselves beyond what the core gives a pet on level-up; the quests
themselves stay undone (their XP and reward items are not given).

### Death knights

**Before.** The Death Knight unlock is a guild member (the leader or a roster bot) at level 55
(`ProgressionService::IsDeathKnightUnlocked`). The core's own death knight rules (`HeroicCharactersPerRealm = 1`, a
level-55 character on the account, `CharacterCreating.MinLevelForHeroicCharacter`) live in the character screen's
create handler, which recruitment does not use (`RosterService::Recruit` calls `Player::Create`), so a guild can have
several. `Player::Create` makes a death knight at `StartHeroicPlayerLevel` (55) in Acherus (map 609, the
`playercreateinfo` row), with the green Acherus starting gear (item level 60), 20 silver, no hearthstone, no Death Gate.
There the core gives it the talent points of its rewarded campaign quests only (`Player::CalculateTalentsPoints`: 0 for
a fresh one), and `Player::TeleportTo` refuses every far teleport out of Acherus to a death knight without Death Gate
(50977). The order planner has no zone in Acherus (`GetRegionAt` returns none for map 609), so the bot stood there; the
campaign (the Eye of Acherus, the stolen horse, the duels, the battle at Light's Hope) is vehicles and script events the
planner does not play.

**mod-skip-dk-starting-area** (read 2026-11-14, `src/SkipDK.cpp`): a `PlayerScript::OnPlayerFirstLogin` for any
character in area 4342 with player security; it adds the hearthstone and three reward items, adds and rewards the 33
campaign quests (`AddQuest` + `RewardQuest`: their experience, gold, item choice 0 and scripts), raises the level to
`Skip.Deathknight.Start.Level` (58), teaches nine spells, saves, teleports to Stormwind or Orgrimmar and binds the
hearthstone there, sets the gold to `StartHeroicPlayerMoney` and puts Rune of Cinderglacier on the reward weapons. It
would act on our recruits (their first login goes through `HandlePlayerLoginFromDB` with the first-login flag), but its
experience, its gold (taxed by the guild tax, then taken away again), its fixed item choice and its teleport during the
login do not fit, so its effect is built into the module instead (`DeathKnights.h/.cpp`), no further module.

**As built.** The guild's bot setting `DeathKnights.SkipStart` (guild-wide, default 1):

- *Recruitment:* `DeathKnights::PlaceRecruit` appends two statements to the new character's save transaction: its
  position in its side's capital (Stormwind's trade district, Orgrimmar's valley of strength; the places the module
  above uses) and its hearthstone row at the inn there (without a row `Player::_LoadHomeBind` binds it in Acherus). No
  teleport: it enters the world in the capital.
- *First plan* (`OrderService::UpdateBot`, roster bots the AI plays, alive and out of a fight):
  `DeathKnights::FinishStart` counts the campaign as done. The 31 quests of the chain plus "The Scarlet Apocalypse",
  "The Lich King's Command", the race's "A Special Surprise" and the side's "Where Kings Walk" / "Warchief's Blessing"
  are marked rewarded (`Player::SetRewardedQuest`: no experience, so it stays at the core's level, no gold, no quest
  scripts or source spells), their reputation is given (`RewardReputation`), and what their reward spells teach is
  learned (the "learn spell" effects of each quest's reward spell: Death Gate, the Acherus Deathcharger, runeforging);
  Death Gate and Runeforging are learned in any case. With 1 the campaign's item rewards follow (blue, item level 65-70:
  the fixed ones and, of a quest with a choice, the one the bot's playerbots rating prefers), best item level first:
  each piece goes on where it beats what is worn by that rating (rings and trinkets against the weaker of the two), the
  Acherus starting piece it replaces is destroyed (soulbound, a few copper), anything else goes into the bags (by mail
  when they are full). With 2 it keeps the starting gear. A hearthstone if it has none. Outside Acherus the core counts
  the talent points of its level (46 at 55), which its talent template spends at once (`SpecService::Maintain`). An
  activity line names it all, the owner gets an `INFO` event ("... skipped the death knight starting area and begins in
  Stormwind").
- With 0 the death knight begins in Acherus as the core makes it and does not get out: 0 talent points, and the
  autopilot picks a zone "across the sea" whose travel from map 609 leads nowhere.

**Runes.** A death knight enchants its weapons at a runeforge (Acherus, Ebon Hold), which bots never visit. Every five
minutes, after a login and right after `FinishStart`, a death knight the AI plays puts the best rune it knows on a
weapon it wears that has no permanent enchantment (`DeathKnights::Runeforge`, bot setting `ClassAbilities.Runeforging`,
per guild and per bot), the way `Spell::EffectEnchantItemPerm` does: Fallen Crusader, Razorice, Cinderglacier, Lichbane
in that order, and while its dungeon set as a tank is on Stoneskin Gargoyle, Nerubian Carapace, Swordshattering or
Swordbreaking first; a rune a weapon cannot take (the spell's item requirements) is passed over, a weapon with any
enchantment is left alone.

### Squads

Two or three guild bots level together (`Squads.h`, `OrderSquads.cpp`). The bot quality work found that a single bot
loses about every second fight against two foes of its level and almost every fight against three, and that the gear it
finds keeps it below its level; a squad turns those fights into fights it wins.

- **What a squad is.** One **leader**, a roster bot that plays its own order (any order; normally `AUTO` or
  `LEVEL_ZONE`), and up to `GuildAdventure.Squads.MaxSize - 1` **members** that follow it: playerbots master = the
  leader (another bot, not the owner's character), strategy profile *follow*, all in the leader's party. Table
  `ga_bot_squad` (member -> leader; the leader has no row). A member's own order stays stored and waits; it plays it
  again when it leaves the squad, while its leader is benched or not in the world, and while their levels are more than
  `MaxLevelGap` apart (BOT `sqs` says which). A leader follows nobody and a member leads nobody (no chains). The owner
  playing the leader himself is fine: the members then follow the character he plays.
- **Its group is its own.** A leader stands in a party it leads itself, one that a member of its squad leads, or the
  group of a dungeon run it belongs to. It leaves any other within ten seconds (`LeadsSquadInOldGroup`, checked with the
  rest of its state), and so it does with a raid group that no raid run holds any more, even its own (the core cannot
  turn a raid group into a party again); its members follow it into a new party. Without that a squad stayed in the
  group of a raid after the run: the next raid of that leader had members that played elsewhere, and a character in a
  raid group gets no credit for the kills of a normal quest (`Quests.IgnoreRaid = 0`). The party of the
  character the owner plays by hand is no exception: only `FOLLOW` sits in it, and a squad whose leader has another
  order leaves it. Line: `leaves an old group of ... members: it leads a squad of its own`.
- **A squad that follows the owner.** With the order `FOLLOW` a squad's leader stands in the owner's party and its
  members with it. There mod-playerbots makes the owner's character the master of every bot, so the members keep it as
  their master too as long as they are in that party (`OrderService::Reconcile`).
- **Who forms them.** The owner, per bot, in the addon's Orders sub-tab ("Squad: follow ...", GADV `SQUAD_SET g l`,
  applied at once); `.ga admin squad <bot> <leader | none>` for tests. With `GuildAdventure.Squads.Auto = 1` bots
  without a squad on `AUTO` / `LEVEL_ZONE` that stand in the same zone within 400 yards and two levels of each other
  form squads by themselves once a minute (the highest level leads); such automatic links (`automatic` = 1) end by
  themselves when the bots are in different zones and far apart.
- **XP, kills, loot.** By the core's party rules: XP is shared, kill credit goes to every member in reach. The party
  loots free for all (the member sets it while the AI plays the leader), so the module's auto loot of every member
  empties the squad's kills; quest items drop for each member that needs them, whatever the loot method. On a dungeon
  run of its leader the party rolls instead (group loot from uncommon up, "Dungeon runs" above).
- **Quests.** A member plans no quests. Every two seconds it looks at its leader's quest log: a quest the leader has
  and it has not, whose giver (creature or object) stands within 15 yards of the member, it takes too
  (`CanTakeQuest` / `CanAddQuest`, so the quests AI-played characters leave alone stay left alone, core patch CP-9,
  then `AddQuestAndCheckCompletion` with the giver, as the client's accept does, scripts included). A completed quest
  in its log whose ender stands within 15 yards it hands in (the reward playerbots rates best for it, else the one that
  sells for most; the ender's scripts run as for a client). A shared quest the leader abandoned it abandons too; one
  the leader handed in while the member's part is not done stays, unless fewer than four quest log slots are free.
  Lines: `took quest ... with its squad leader ...`, `turned in quest ... beside its squad leader ...`,
  `gave up quest ...`.
- **The leader waits** (its task clocks stand still, profile *hold*, why line "Squad: waiting (...)") while a member
  within `WaitYards` (80) rests, is dead and its corpse lies within that distance (it runs back), or fights within 40
  yards (the leader joins that fight), and while a member lags more than 50 yards behind (but not farther than
  `CatchUpYards`). A wait ends after `MaxWaitSeconds` (120); then the leader goes on for a minute before it waits
  again. Never during a voyage. Lines: `waits for its squad: ...`, `waited N s for its squad (...): goes on`.
- **Why the leader waits, shown on its members**. A member's why line was "Squad: following <leader>" whenever the
  leader's own line began with "Squad:", which its wait line "Squad: waiting (...)" does, so the reason never reached
  the member (the watch bar and the Details window show the member's line). Now the member's line is "Squad: following
  <leader>; <leader>: <what the leader does>" (`OrderService::LeaderWhyForMember`): the leader's line without "In
  <dungeon>: ", its "Squad: waiting (...)" as "waiting for its squad (...)"; nothing for the leader's other squad
  lines. Inside a dungeon run the leader's own wait line reads "In <dungeon>: waiting for its squad (...)". The
  Details window (GADV `GET what=plan`) of a member has a line of the kind `lead` with what its leader does, one line per
  reason of the wait ("Mira drinks: mana 40%, goes on at 95%"), and its leader's goal and next steps (docs/protocol.md "The
  plan of a guild character").
- **No rest while the squad fights**: a leader or member out of a fight, at 30 % health or more, starts no rest (and
  ends one, `ended by: its squad fights`) while one of its squad within 40 yd is in a fight with attackers on it; it
  helps instead. A leader rested twice in half a minute, walking 59 and 44 yd away to a quieter place, while its
  member fought two Razormane centaurs alone, could not get away and died.
- **Catching up.** A member more than `CatchUpYards` (250) behind its leader, or on another map (the leader took a
  flight, a ship, a portal, or revived at a spirit healer), travels after it after 15 seconds as a player would: on
  another land mass the next ship, zeppelin or portal of its side towards the leader's (`NextTravelLink`, a voyage),
  on the same one a travel to where the leader stands with its flights, the last 300 yd a walk to it, until it is
  within 60 yd and follows again. Not while the leader flies, rides a ship, is dead or fights, nor while the member
  fights. Lines: `is N yd behind its squad leader ...: it travels after it as a player would`, `travels after its
  squad leader ... to <land>: <ship> from .. to ..`, `is back near its squad leader`. A way that finds nothing (no
  link for its side, a refused route, stuck, the ship that did not come) first gets a meeting point: the flight master
  of its side nearest to its leader, within 3000 yd of it and nearer to it than the member is; the member travels
  there and waits (up to 15 min), and its leader comes to fetch it, by flight when far, the last 250 yd on foot
  (`OrderService:: ChooseMeetingPoint`, the leader's task `fetchSquad`; ten minutes at most). Lines: `finds no way of
  its own to its squad leader .. it goes to <the flight master> and waits there for its leader to fetch it`, `waits at
  .. for its squad leader .. to fetch it`, `goes to fetch its squad member ..`, `is back near its squad leader ..,
  which fetched it at ..`. A member that leaves the map after its leader gives the meeting point up (`gives up its meeting
  point at ..`). When that finds nothing either it waits two minutes; only then, with the bot setting
  `Squads.CatchUpFallback` (313, guild-wide, on), is the member put beside its leader (`found no way to its squad
  leader ... by road, flight, ship, zeppelin or portal: it is put beside it`). With the setting off it retries later.
  Combat anywhere in the group blocks this fallback, including in the open world. The 15-second distance check starts
  again after combat. Dungeon and raid runs also have their own rules above. A member 8 yd or more above or below its
  leader, 20 yd and more from it, with no way on foot to it walks to it along the roads, a lift included; not while it
  or its leader swims or dives.
- **Fights.** A member fights beside its leader (playerbots' group combat; the planner also points an idle member at
  its leader's foe and an idle leader at a member's foe). `FightEscape` counts the squad: the foes of the squad
  characters within 30 yards are the bot's foes, their health and mana count beside its own, and the "this many foes
  and it leaves" rule (`Escape.MaxFoes`) is multiplied by the characters that stand together. Members do not judge a
  fight themselves; when the leader runs they stop fighting and run at its heels. A member's death counts for the
  leader's risk model as if the leader had died there (places set aside, playing it safe).
- **Spots.** The fight-cost limit of a quest spot and of a grind target (`Risk.MaxFightCostPercent`, in
  `Risk::SaferSpot` and `Risk::CanFight`) is multiplied by the characters of the squad within 120 yards of the
  leader: a squad of three works packs and grinds foes a lone bot leaves for later.
- **Ground, roads, rescue.** A member that follows close moves with the core's follow movement, which CP-10's ground
  guard does not see; a member far behind walks with playerbots' point movement, which the guard checks. The leader's
  routes over the road map become the members' way as they walk behind it. The rescue of a bot under the ground works
  for members as for any bot; a member that is stranded (it has no task that walks) is caught by the wait and the
  catch-up.

Settings (`GuildAdventure.Squads.*`): `Enable` (1), `MaxSize` (5, the leader included: a squad is also the group of a
dungeon run), `MaxLevelGap` (3), `Auto` (0), `WaitYards` (80), `MaxWaitSeconds` (120), `CatchUpYards` (250). Commands:
`.ga squad [character]` (the squads of that character's guild; GM, also console), `.ga admin squad <bot> <leader | none>`;
`.ga bot plan` has a `squad:` line.

### Quest partners

Guild bots that have the same hard quest team up to finish it (`QuestPartners.h/.cpp`, the squad links of `Squads.h`,
`OrderSquads.cpp`). The owner, 2026-11-13: bots with the same quest may join up to finish it, but only for hard quests
(where guild members die several times) and for elite and group quests; when nobody else has the same quest it is kept
for now, but skipped for as long.

- **Hard.** (a) An elite or group quest by its data: quest type *Group* (1), more than one suggested player, or a kill
  objective that is an elite, rare elite or boss creature. Dungeon and raid quests (types 62, 81, 85, 88, 89) are the
  dungeon runs' and do not count. (b) A quest guild characters died on (the planner's task was its objective, an
  interaction or its event, or a quest partner died while its leader worked it) `PartnerDeaths` (2) times within
  `PartnerHours` (6). (c) With `PartnerTooHard` (1): a quest whose every spot near was too much for a guild character
  at its level (the line `leaves quest ... every spot of it near is too much for it`), and only when a second
  character beside it would make one of the nearest spots workable and the straight way there passes no creature the
  walk gate would refuse for it (`Walks.MaxLevelsAbove`; the gate judges the way for the bot alone, partner or not).
  (b) and (c) count for guild characters up to the level they happened at, as the planner's death rest does; the
  guild's marks live in memory (a restart forgets them). *The developers' choice:* (c) belongs to it. Line: `quest N
  "..." is hard for the guild now (...): guild bots up to that level do it with a partner`.
- **Without a partner** the quest stays in the log and the planner skips it: no objective task (`CollectLogTasks`), not
  counted as work that keeps the bot in a zone; it is not given back for its deaths or for no progress while it waits
  (`FailQuest`'s reasons `deaths` and `no_progress`: line `keeps quest ... instead of giving it back (...)`); the quest
  log care gives it up only when nothing else without progress is left; the grey rule (`Quests.AbandonGrey`) still
  applies. A bot that has partners beside it (two or more of its squad within 120 yards, a quest partner squad or the
  owner's) does not skip it. Line, once per quest: `keeps quest N "..." (why) until another guild member has it too`.
- **Pickups.** The planner does not walk to a quest giver for a hard quest, unless the bot is in a squad of two or more,
  or the giver stands within 150 yards and another guild character that could be its partner (on `AUTO` /
  `LEVEL_ZONE`, within `MaxLevelGap` levels, in the same zone within `PartnerYards`) keeps that quest. Quests NewRpg takes in
  passing at a giver it visits are kept as above.
- **Pairing** (every 20 seconds per guild): AI-played roster bots on `AUTO` or `LEVEL_ZONE`, in no squad, not on a
  dungeon run, with the same hard quest unfinished, within `Squads.MaxLevelGap` levels of each other, in one zone
  within `PartnerYards`, and only when the quest's zone is the one the leader plans for (its order's or the
  autopilot's target zone; the zone it stands in only while it has none: the planner leaves the quests of a zone it
  passes through alone): the higher level leads, the others (up to `Squads.MaxSize`) follow it. The link is a squad
  link held in memory only (never in `ga_bot_squad`; after a restart the pairing forms it again). Both look at the
  quest anew (a "too much" set-aside of either ends, so the risk model judges it with both). Line: `M (level a) and L
  (level b) team up for quest N "..." (why): M walks to L (d yd)`.
- **Meeting.** The member walks to its leader along the road map (a travel task, `StepPartnerMeet`), not with
  playerbots' follow and not with the squad's catch-up teleport (that one is for a way the leader has just taken); the
  leader stands and waits for it (why line `Squad: waiting (M comes to team up for "..." (d yd))`, without the usual
  two-minute limit). Within 30 yards they have met (line `met its quest partner ...`) and the member follows as in any
  squad. Partners that have not met within `PartnerMeetMinutes` (8), or whose member finds no way (a stuck walk),
  part.
- **Together.** The leader's planner works the partner quest first (its tasks before any other); the member follows,
  fights beside it, takes the quests its leader takes at a giver they stand at and hands in beside it, as any squad
  member (why line `Squad: following L, its quest partner for "..."`). When the leader's part is finished (complete,
  or handed in) and its only member's is not, the roles turn round at once, before the leader walks off to its hand-ins
  and errands with its member in tow: the member leads and the other helps it (line `... is done with
  quest ... and ... is not: ... leads now and ... helps it`); a member whose quest is complete but not handed in hands
  it in by itself.
- **Parting.** The link goes when the quest is done for both, when one of them is not in the world, has another order
  or was benched, when quest partners are switched off for one of them, after `PartnerMaxMinutes` (60), and when the
  leader sets the quest aside although both stand together (deaths, every spot too much even for both). In the last
  three cases, and when they did not meet, the quest is not paired again for `PartnerRetryMinutes` (30); also when the
  owner takes a partner out of its squad. When the leader left the quest until a level (`leaves quest ... until level
  N`), the quest is not paired again before one of its holders is that level (at most two hours: `..., and it waits
  until one of them is level N`). Line: `M and L part after quest N "...": why`. Neither is left standing in a place it
  cannot take alone: with hostile creatures within 28 yards both go back the way they came first (line `... backs out
  of the place as its quest pair parts: ...`); a level-19 partner left in the Blackrock orc camp of Redridge had died
  twice within 93 seconds.
- **The switch.** The bot setting `Squads.QuestPartners` (category "Questing and travel"; per guild and per bot): off,
  or `Squads.Enable = 0`, and the bot tries hard quests alone as before. The guild leader (no roster bot, no squad takes
  it in) keeps the old ways.
- **What the owner sees.** BOT `sqq` / `sqqn` (the quest of the partner squad) and `qw` / `qwn` (the quests kept for a
  partner, docs/protocol.md section 6); the Orders sub-tab's squad line says "Quest partner of L for "..."" or "Leads a
  quest partner squad for "..."" and "Waits for a guild partner: ...". `.ga squad` lists the guild's hard quests and
  what its bots keep for a partner, `.ga bot plan` has a `quest partners:` line.

Settings (`GuildAdventure.Squads.*`): `QuestPartners` (1, a bot setting), `PartnerDeaths` (2), `PartnerHours` (6),
`PartnerTooHard` (1), `PartnerYards` (400), `PartnerMeetMinutes` (8), `PartnerMaxMinutes` (60), `PartnerRetryMinutes`
(30).

### Why line, events, rates

The roster's `why` field is the planner's line ("Travelling to Westfall (1240 yd)", "Questing in Elwynn Forest:
\"Kobold Camp Cleanup\" (Kobold Vermin)", "Picking up … from …", "Turning in … at …", "Grinding in …", "On the way to
…: 2 new spells", "Idle at the inn in Goldshire", "Following a bot", "Cannot reach …", "Dead: running back to the
corpse"). Events: `ZONE_CHANGE` (arrived in the target zone), `ZONE_DONE` (out-levelled the ordered zone), `ORDER`
(auto-advance); `LEVEL_UP`, `QUEST_DONE`, `DEATH` come from the hooks of M2 and feed the "while you were away"
summary. `xph` and `gph` are rolling one-hour rates from one sample a minute (0 during the first five minutes).

### Activity log

What each guild bot did, for reading afterwards (a test run, a night of offline play): its own logger
`module.ga.activity`, which `tools\configure-server.ps1` sends to `logs\GuildAdventure.log` only (appended, every line
with a timestamp). Without that logger line in `worldserver.conf` the lines go to the `module` logger. Lines, all
starting with `activity: <bot>`:

| Line | When | Content |
|---|---|---|
| `entered the world` | the planner first sees the bot after a login | level, zone, position, order |
| `starts <task>` | every task but holds (pickup, objective, turn-in, travel, voyage, vendor, train, discover, grind, safe spot) | quest id and title, objective, target, distance, zone |
| `ends <task>` | when the task ends | quest id, seconds, deaths during it, whether the target was reached, the outcome ("quest in the log", "objective done", "turned in", "NewRpg left the quest", "stuck", "jumped", "order changed", ...) |
| `quest <id> "<title>" not_offered` / `cannot_turn_in` | a quest NPC in sight did not give or take the quest within 45 s | NPC in sight, distance, reached (NewRpg's visit), whether the NPC has the quest, can take / can add / worth doing (or can reward), NewRpg status, in combat, quest status, seconds since the login |
| `died` | the bot died | level, zone, position, in or under water, what it died of when no fight did (`not in a fight`, `of fatigue in deep water`, `drowned`), the creature it last fought (name and level, with `N s / min before` when that fight ended more than 20 s earlier), the task and quest, durability |
| `fight` | a fight ended (`GuildAdventure.ActivityLog.Fights`) | seconds, the most foes on the bot at the same time, the highest-level foe, health at its start (the last value seen out of combat) and end and the lowest in between, mana at start and end, won or died; for its own pull what the pull check expected (`its own pull (2 expected, 1 more possible)`), also when fewer came |
| `does not pull <creature>` / `waits with <creature>` | the bot's AI turned to a creature it cannot afford now (the pull check) | the creatures that would join, the estimate, what the bot has, the limit; "waits": one foe, it rests first |
| `does not rise where it fell` | the bot died with a soulstone or Reincarnation and hostile creatures at its corpse | how many within 30 yards |
| `plays a healing / tank spec` | with the gear warning (two minutes after a login, then every half hour), for a bot outside a squad | what a fight costs it |
| `leaves its <form> to fight` | an AI-played character was attacked in aquatic form, travel form or as a ghost wolf | the form |
| `plays by its talents again` | at a login or after a level-up the combat strategies playerbots had stored did not fit the talents (docs/specs.md "Stored strategies") | the strategies that went and those that came |
| `water fight` | every three seconds of a fight in the water, only with `GuildAdventure.Debug` | form, power, depth, movement, the spell being cast; the target with its health, distance (flat and up), melee range, line of sight, whom it attacks |
| `rested` | a rest ended (same setting) | seconds, health and mana before and after, what it ate and drank ("no food", "no drink"), what ended it (rested, time over, a fight, died, moved on) |
| `status` | every five minutes | level and xp %, zone, position, how far it moved in those five minutes, hp, durability, free bag slots, money, xp/h, since the last status line: fights (how many against two or more foes at once, how many begun below half health), rests and their seconds, deaths; pieces of food and drink in the bags; how active it was (below); task and its age, alive / in combat / dead, the why line |

A bot whose status lines show the same position for several five-minute steps stands still; `ends` lines with "NewRpg
left the quest" every few seconds show a loop.

**How active a bot is**. The status line carries, for its five minutes (`OrderService::TrackActivity`, at every step
of the planner): `stood still N s` (no step of half a yard since the last look, out of a fight, a rest and a cast; a
bot that crafts or enchants counts as busy), `(N s with a walk to do)` (of that, with a task that walks, its target
more than 10 yd away and nothing it waits for on purpose: away from a creature, for one on its way, the planner's own
wait), `walked N yd` (the yards it went on its own, teleports, flights and ships left out; against `moved`, which is a
straight line, a ratio far above 1 is a walk to and fro), `N turns back` (stretches of 15 yd out of a fight that
turned back more than 150 degrees on the one before), `N tasks begun (N ended within 10 s)` (a task begun again and
again), `N target switches` (in a fight it turned to another creature while the one before was alive and fighting)
and, since 2026-11-27, `stood most while: hold 40 s, turn-in 12 s` (the tasks it stood still with, the longest first,
up to three of 5 s or more; `waiting on purpose` for the waits named above). `tools/analysis/bot_activity.py <log>
[--since ..] [--who a,b] [--sort ..]` sums them per bot over a window, with the lines of walks that did not work (`is
stuck`, `does not get on with its walk`, refused ways, keep-aways, rescues, hearthstones), tasks that ended within 2
s, quests handed in and deaths; on a log from before the counters it reports those lines alone.

### Paved roads, pool-aware gathering, bag upgrades, oscillation breaker, black box telemetry and local debug HTTP RPC

- **Paved-road weighting, anti-shortcut and Stormwind canal unlinks** (`RoadMap.h/.cpp`, `ga_road_link.sql`): at load time
  `RoadMap::Load` indexes friendly/neutral humanoid patrol waypoints (open-world maps 0, 1, 530, 571, non-triggers, not
  hostile to both factions, 28-yd cells with 20-yd segment interpolation) from in-memory `ObjectMgr` + `WaypointMgr` data.
  Walking links receive a `roadWeight` (`0.68x` when >= 65 % of sampled points overlap patrol cells, linear ramp from
  `1.03x` down to `0.68x` for partial overlap, `1.05x` off-road). In `FindRoute`: when a close end node exists
  (`<= 130 yd`), end legs longer than `160 yd` pay a `5.0x` penalty to prevent far off-road shortcuts; off-road links
  with hostiles get a mild `1.25x`/`1.55x` nudge; non-camp paved-road crowds at or below `level + 3` pay `4.0x` instead of
  the full `CrowdRefusedFactor` (`20.0x`), while camps and higher-level crowds keep the full penalty. Three Stormwind gate
  canal links (`(78, 3464)`, `(3464, 382)`, `(2557, 2465)`) are added to `ga_road_unlink`.
- **Map-wide pool-aware and respawn check** (`OrderService.cpp`, `IsSpawnDown`): always active. Before applying the
  400-yd loaded-grid check, `IsSpawnDown` queries `Map::GetGORespawnTime` / `Map::GetCreatureRespawnTime` and
  `sPoolMgr->IsPartOfAPool` + `map->GetPoolData().IsSpawnedObject` across the whole map so gathering and objective spot
  selection never walk across a zone to an inactive pool slot or dead respawn timer.
- **Automatic bag upgrades** (`OrderService.cpp`): `EquipBagFromInventory`, `TakeBagFromStorage` and `BuyBagAt` now
  replace the smallest equipped plain bag with a strictly larger plain bag even when all four bag slots are occupied,
  checking free space in the backpack and the remaining plain bags first (`CanRelocateBag`), moving items out safely
  (`EmptyBagIntoOthers`), unequipping the smaller bag to inventory, equipping the upgrade, and restoring the previous bag
  if equipping or buying fails.
- **Active oscillation breaker and side/goal commitment locks** (`OrderService.h/.cpp`, `OrderRoutes.cpp`,
  `FightEscape.cpp`): `StartPackDetour` locks its chosen left/right detour side for 7 seconds (`osc.detourSide`); `WalkTo`
  applies a 6-second goal-commitment hysteresis and tracks 20-second A-B-A-B goal ping-pongs; `StepOscillationBreaker`
  detects 3 heading reversals (`dot < -0.5` within 9 s inside a 30-yd box) or 3 goal ping-pongs, holds calmly for 1.5 s
  (`osc.holdUntil`), records an `oscillation` Black Box incident, and escalates progressively per task (break #1 replans
  the route, break #2 forces `ownSteps`, break #3 sets `noWay = true`).
- **Per-Bot Black Box flight recorder and auto death triage** (`BotTelemetry.h/.cpp`, `JsonUtil.h`, `ga_telemetry.sql`):
  every AI-played bot keeps in-memory ring buffers for 90 s of 1-Hz position/movement/writer samples, 80 planner
  decisions and 80 combat events. On death (captured before `EndFight` clears fight state), oscillation breaks, or stuck
  events, `BotTelemetry::RecordIncident` writes a JSON black-box snapshot (including a 60-yd live creature/player radar
  and automatic root-cause tag such as `add_pull`, `overleveled_mob`, `elite_or_boss`, `low_hp_pull`,
  `potion_ready_unused`, `drowned_or_fatigue`, or `combat_loss`) into `ga_bot_incident` (pruned after 30 days at startup
  and every 6 hours). Level-ups record progression snapshots in `ga_bot_level_milestone`.
- **Local test-only Debug HTTP RPC and zero-token watchdog** (`DebugHttpServer.h/.cpp`, `GuildAdventureSettings.*`,
  `conf/mod_guild_adventure.conf.dist`, `tools/analysis/watch_bots.py`): disabled by default
  (`GuildAdventure.DebugHttp.Port = 0`, valid 1024-65535). When enabled locally, a Boost.Beast server binds strictly to
  `127.0.0.1` loopback and marshals all world-state reads onto the world thread via `ProcessWorldQueue()` (`GET
  /debug/health`, `/debug/bots`, `/debug/bot/<guid>`, `/debug/bot/<guid>/blackbox`, `/debug/incidents`, `POST
  /debug/route`). `tools/analysis/watch_bots.py` (Python stdlib only) polls the local endpoint and dumps blackbox JSON
  files automatically on deaths, oscillation spikes or stuck bots.

### 3D cave solver, overland dry-bias, camp flanking and generic combat safety guards

- **Proactive 3D cave solver and overland dry-bias** (`PathProbe.h/.cpp`, `OrderService.h`, `OrderRoutes.cpp`):
  `ApplyDryBias` raises `NAV_WATER` traversal cost (`12.0f`) and excludes `NAV_MAGMA | NAV_SLIME` on overland
  `PathGenerator` walks (`PathEndsAt`, `ComputeWalkReaches`, `PathPointAhead`, `NavmeshStart`, `BridgeGap`,
  `ChainReaches`, `OwnStep`) whenever the bot is not swimming/diving and not in a dungeon, steering bots across bridges
  and dry roads instead of cutting through rivers or canals. `IsUnderRoof` detects underground/roofed destinations;
  `FindCaveNavRoute` runs a cached Detour polygon-graph Dijkstra outward from the target's indoor polygon across
  intra-tile and cross-tile links until reaching two consecutive genuine open-sky polygons (filtering ceiling holes),
  with a radial `PathGenerator` fallback, and returns an ordered outdoor-entrance → tunnel → target waypoint chain.
  `OrderService::StepCaveWay` invokes it ahead of `ViaDungeonPath` in `WalkTo`, routing bots into cave mouths and
  enforcing `ownSteps` inside tunnels so NewRpg does not climb back onto the roof.
- **Outer-edge spawn selection, 12-bearing camp flanking and outside-in guard peeling** (`RiskModel.cpp`,
  `OrderService.h`, `OrderRoutes.cpp`, `OrderInteraction.cpp`, `OrderService.cpp`): `Risk::SaferSpot` computes the
  centroid and median radius of local spawn clusters (`>= 4` spawns within `120 yd`) and applies an interior-cluster
  penalty (`+45 yd`) so bots pick perimeter spawns on their approach side instead of walking into camp centers. For
  guarded open-world `Interact`, `TurnIn`, `Pickup` and `Objective` destinations (`44-95 yd`, solo/duo),
  `OrderService::StepCampApproach` evaluates 12 bearings on a 40-yd staging ring, picks the safest reachable bearing
  (refusing spots where every bearing has lethal or `> 3` unmanageable linked guards) and orbits along the safer CW or
  CCW 55-yd arc; `OrderService::FindCampGuardToPeel` peels the closest isolated outer guard blocking the approach via
  `Escape::BeginPull` / `BotDriver::Attack` before stepping in.
- **Generic combat safety layer** (`GroundGuard.h/.cpp`, `BotDriver.cpp`): `GroundGuard::MayLeap` refuses open-world
  `Charge` / `Intercept` / `Feral Charge` casts when unengaged non-trivial packmates stand within `16 yd` of the
  landing spot; `GroundGuard::MayCastOffensiveAoe` hooks `ALLSPELLHOOK_ON_SPELL_CHECK_CAST` for all open-world AI
  characters and blocks harmful AoE / cone / chain casts that would hit unengaged bystanders, break damage-breakable
  crowd control (`HasBreakableByDamageCrowdControlAura`), or whiff a PB-AoE with no engaged enemy in range;
  `GuildStableTargetAction` wraps `dps aoe`, `attack least hp target`, `dps assist`, `tank assist` and
  `aggressive target` in `BotDriver::GuardConsumables` to suppress combat target switches within `5 %` HP of a valid,
  reachable, un-CC'd target (exempting urgent caster interrupts and dungeon tanks).

### Deeprun Tram travel, optional Vanilla balance curve and BRD door/brazier fixes

- **Real Deeprun Tram travel across Map 369** (`WorldIndex.h/.cpp`, `OrderService.h/.cpp`): Alliance bots on Eastern
  Kingdoms crossing the Searing Gorge / Burning Steppes divide (`X < -6800` ↔ `X > -6200`) now select
  `WorldIndex::DeeprunTramLink` (`OrderService::TryDeeprunTram`) whenever no flight path is booked (and during dock
  walks in `StepVoyage::ToDock` or after dangerous-walk refusal), while `ChooseZone` scores cross-divide zones by
  their tram-adjusted distance. `OrderService::StepDeeprunTram` walks to the Stormwind/Ironforge portal on Map 0,
  enters Map 369, walks to the East-track platform (`X = 14`), waits for and boards an East-track subway car
  (`176081`/`176080`/`176085`), rides to the destination station, disembarks and exits back onto Map 0 (with a 3-min
  safety timeout, `CheckStranded` + `StepStrayLiftPassenger` exemptions for Map 369, and automatic recovery if a bot
  starts inside Map 369 without a tram task).
- **Optional Vanilla balance smoothstep curve** (`GuildAdventureSettings.h/.cpp`, `GuildAdventureWorldScript.cpp`,
  `conf/mod_guild_adventure.conf.dist`): adds `GuildAdventure.Balance.DamageMultiplier` (default `1.0`),
  `HealMultiplier` (default `1.0`), `CurveStartLevel` (`15`) and `CurveEndLevel` (`60`). Disabled by default (fast
  no-op at `1.0`); when set below `1.0` (e.g. `0.75`/`0.80`), `GuildAdventureVanillaBalanceScript` (`UnitScript`)
  scales player/pet outgoing PvE damage and healing smoothly along a cubic smoothstep S-curve up to level 60 and
  reloads live on `.reload config`.
- **Blackrock Depths door and Lyceum brazier fixes** (`OrderDungeons.cpp`, `ga_dungeon_events.sql`):
  `OpenDungeonDoor` (used by `OpenDoorsInTheWay` and `StepThroughDoor`) properly opens BRD Grim Guzzler Bar Door
  (`170571`) via `GO_STATE_ACTIVE_ALTERNATIVE` + `TYPE_BAR = DONE`, triggers `Giant Door Mechanism` (`161461`) for
  East Garrison `Giant Doors` (`157923`), and lights both Lyceum `Shadowforge Braziers` (`174744`/`174745`) +
  `TYPE_LYCEUM = DONE` for the Golem Room doors (`170573`/`170574`). `useObjects` now calls
  `GameObjectAI::GossipHello(player, false)` before `GameObject::Use(player)` (matching client
  `HandleGameObjectUseOpcode`), and `ga_dungeon_events.sql` registers the Lyceum Shadowforge Braziers (`174744,174745`)
  for Magmus (`9938`) in BRD Upper City (`276`).

## Playerbots settings

Written by `tools\configure-server.ps1`; the module warns at startup when they differ:

| Setting | Value | Why |
|---|---|---|
| `Playerbots.RpgStatusProbWeight.*` | 0 (all nine) | NewRpg executes, the module plans |
| `Playerbots.BotCheats` | `""` | legitimate progress: no free food/water, no known flight paths, no raid cheats |
| `Playerbots.SummonWhenGroup` | 0 | a bot that joins the owner's party is not teleported to them |
| `Playerbots.AutoPickTalentsForPlayerControlledBots` | 0 (since the talent templates, docs/specs.md; 1 before) | the module spends the talent points along the bot's template; with 1 playerbots' premade specs would spend them first |

## Commands

| Command | Effect |
|---|---|
| `.ga bot plan <bot>` | planner state: order, why, task, zone, region, NewRpg status, master, party, quest log, bags, durability, money, rates, blocked quests (GM, also console) |
| `.ga admin login <leader>` | log in the leader's active guild bots without a master (tests without a client) |
| `.ga admin logout <leader>` | log out the leader's AI-driven guild bots |
| `.ga admin order <bot> <order> [zone]` | set a bot's order; for the leader also `HOLD` (its default, no order) |
| `.ga admin offline <leader> <minutes>` | set the offline window |
| `.ga admin recruit <leader> <race> <class> <gender> <name>` | recruit a bot for that leader's guild |
| `.ga admin kill <bot>` | kill an AI-driven guild bot where it stands (tests of the death rules) |
| `.ga admin hub <zone id>` | both teams' hubs of a zone, with the zone and region their spot lies in |
| `.ga admin order <bot> FARM <item id> [<target stock>]` | the farm order for that item (§ Farm orders), with a target stock it ends at; refused for an item no creature bots grind drops |
| `.ga admin farm <character> <item id>` | where that character would farm the item: the creatures that drop it, the ones at or below its level limit, the best hunting grounds with the risk model's verdict, or why it has none (reads only) |
| `.ga admin path <character> <x> <y> <z> [<from x> <from y> [<from z>]]` | the path the core would move that character along to the point (from where it stands, or from the given spot; without a height from the surface there), and how much of it leaves the ground |
| `.ga admin walk <character> <x> <y> <z>` | starts the point movement playerbots uses for a walk, for an AI-played character (test aid for the ground guard) |
| `.ga admin route <character> <x> <y> <z> [<level>] [<from x> <from y>]` | the route of the road map that character would walk to the point (from where it stands or from the given spot, at its own or the given level): length, nodes, strongest hostile creatures on it and on the straight line |
| `.ga admin quests [forget \| scripted \| <quest id>]` | the quests AI-played characters leave alone (counts, the learned ones) and the quest events the planner plays; `forget` deletes every block the planner learned; `scripted` lists the zone quests up to level 60 left alone as script events; with a quest id: its event plans, its verdict, its escort NPC |
| `.ga admin questscan <character> [min] [max]` | The character must be in the world |
| `.ga admin takequest <character> <quest id>` | test aid for quest events: with a giver of the quest within 100 yd the character accepts it there like a client (first call puts it next to the giver, second call accepts, with every script that reacts to the accept); else the quest is put into its log directly |
| `.ga squad [character]` | the squads of that character's guild: leader, members with level and squad state (GM, also console) |
| `.ga admin squad <bot> <leader \| none>` | the bot follows that guild bot of its guild as a squad member, or leaves its squad (§ Squads) |
| `.ga admin boost <character> <level>` | Never for a guild bot in play |
| `.ga admin blackbox <bot> [json \| save]` | inspects the bot's live Black Box flight recorder summary (or dumps raw JSON / persists a manual snapshot row in `ga_bot_incident`) |

The `admin` commands are administrator-only and run from the console / SOAP.
