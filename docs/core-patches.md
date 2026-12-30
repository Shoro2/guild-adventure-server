# Core patches

Every change Guild Adventure makes to the AzerothCore core. Rules:

- A core patch exists only where a module hook cannot do the job.
- One topic per commit, Conventional Commit title ending in `(GuildAdventure CP-n)`.
- Every changed spot carries a `// GuildAdventure:` comment, so `git grep "GuildAdventure"`
  in the core lists them all.
- This file lists every patch: file, reason, the module code that uses it, upstream status.

Design background: [take-control.md](take-control.md) §7 (the proposal these patches come from).

## Overview

| Id | Topic | Used by (module) |
|---|---|---|
| CP-1 | Logout-detach session hook | `ControlSwapService::OnLogoutDetach` |
| CP-2 | Instance lock times saved under the character's own account | — (core-internal fix) |
| CP-3 | Character-list session hook | `ControlSwapService::OnCharEnum` |
| CP-4 | `SendInitialPacketsAfterAddToMap(bool loginEffect = true)` | — (for the Path S resync, not written yet) |
| CP-5 | Two custom opcodes, `0x521` (client → server) and `0x522` (server → client) | `ClientChannel` (take-control.md §5.10) |
| CP-6 | Socket-close hook | — (the module polls the core's offline sessions each tick and hands a controlled bot back at once, take-control.md §5.7) |
| CP-7 | Reagents from outside the bags: `OnPlayerCheckReagent`, `OnPlayerTakeReagent` | `StorageService::OnCheckReagent` / `OnTakeReagent`: crafting from the guild storage (storage.md §5) |
| CP-8 | Player hooks for the guild perks: `OnPlayerUpdateSpeed`, `OnPlayerSpellCastTime`, `OnPlayerCheckWaterBreathing`, `OnPlayerFallDamage`; macro `GUILDADVENTURE_CP8_PERK_HOOKS` | `PerkService` (guild-management.md "Guild perks"): movement speed, crafting and gathering speed, breathing under water, no fall damage |
| CP-9 | Quest eligibility hook `OnPlayerCanTakeQuest` at the end of `Player::CanTakeQuest` | `QuestSupport::MayTake`: AI-played characters do not take quests the order planner cannot finish (orders.md "Quests the bots leave alone") |
| CP-10 | Point movement hook `OnPlayerCanStartPointMovement` in `PointMovementGenerator` | `GroundGuard::MayMove`: AI-played characters do not start a movement that leaves the ground (orders.md "Paths through the ground") |
| CP-11 | A character without a client is updated at a phase of its own every `Bots.UpdateInterval` ms (default 75) | — (performance, docs/performance.md §10) |
| CP-12 | A smaller grid activation range for a character without a client on a continent (`Bots.GridActivationRange`, default 0 = off) | — (performance, docs/performance.md §10) |
| CP-13 | A player's chase asks the point movement hook of CP-10 before its spline | `GroundGuard::MayMove`: the chase of a character the AI plays does not go through the ground |
| CP-14 | Watched characters on a real client session use the same strict bot navmesh filter as headless bots (`Player::UsesBotPathFilter`, `SetUseBotPathFilter`, macro `GUILDADVENTURE_CP14_BOT_PATH_FILTER`) | `GuildBotHolder::StartWatch` / `EndWatch`, `PathProbe::WalkReaches` (docs/orders.md "Stormwind city pathing") |
| CP-15 | `src/tools/mmaps_generator/mmaps-config.yaml`: restore `walkableClimb: 6` and `maxSimplificationError: 1.8` (matching `Config.h` and AC client-data v20.0) so Stormwind tile `0004830.mmtile` stays below Detour's 32,768-polygon `DT_EXT_LINK` limit | — (server data extractor config for self-extracted mmaps) |
| CP-16 | Optional combat observations for raid traces (`GuildAdventureCombatLog.h`) | `RunTrace` |
| CP-17 | The apex of a headless player's knockback stays below the ceiling | — (core-internal fix) |
| CP-18 | A creature that loses its last concealment is shown to clients at once | — (core-internal fix) |
| CP-19 | Ouro turns to his target before his Sand Blast | — (core-internal fix) |
| CP-20 | A headless player's knockback flies like a client's and ends with fall damage | — (core-internal fix) |
| CP-21 | A creature beside its target has reached it | — (core-internal fix) |

In-world since 2026-11-09/10: Path R swaps and logout while controlling a bot, the client channel and PLAYER_RECORD
(CP-5), take-control.md §5.7-§5.10 and §11.

**A module build needs the core at the same state.** The module uses the hooks of CP-1 and CP-3 and, since CP-5, the
opcode names `CMSG_GA_CLIENT_MESSAGE` / `SMSG_GA_SERVER_MESSAGE`: against a core without CP-5 it no longer compiles.
Update the core checkout of a build tree before building module commits that contain `ClientChannel`.

Path W (take-control.md §5.8, added 2026-11-09) needs no further patch: it uses the stock far
teleport (`Player::TeleportTo` with `newInstance = true`, `WorldSession::HandleMoveWorldportAck`)
and the stock `ServerScript::CanPacketReceive` hook (for `CMSG_UPDATE_ACCOUNT_DATA`), plus CP-1
for a logout during its loading screen.

## CP-1 — logout-detach session hook

| | |
|---|---|
| Files | `src/server/game/Server/WorldSession.cpp` (`LogoutPlayer`, right after the pending far teleport is finished); `Scripting/ScriptDefines/SessionScript.h/.cpp` (hook `SESSIONHOOK_ON_LOGOUT_DETACH`, virtual `OnSessionLogoutDetach`); `Scripting/ScriptMgr.h` |
| Hook | `[[nodiscard]] virtual bool SessionScript::OnSessionLogoutDetach(WorldSession* session, Player* player)`; default `false`; the first script that returns `true` wins (`CALL_ENABLED_BOOLEAN_HOOKS_WITH_DEFAULT_FALSE`) |
| Core behaviour when a script returns `true` and has moved the player to another session | Send `SMSG_LOGOUT_COMPLETE`, reset `m_playerLogout`, `m_playerSave`, set `m_playerRecentlyLogout`, clear the logout timer, return. The player is **not** saved, removed from the map or deleted. |
| Safety net | If a script returns `true` but the player is still attached, the core logs an error and logs the player out normally. Not called while redirecting (ToCloud9). |
| Why a core patch | `LogoutPlayer` is the single exit of a player from a client session (logout request, kick, disconnect after the 60 s tolerance, session deletion). No existing hook can stop it from removing the player from the world, and `m_playerRecentlyLogout` (needed so delayed packets of the old character are dropped silently) has no public setter. |
| Module use | Path R step 2 (the swap's own logout), logout and disconnect while the owner controls a guild bot (the bot goes back to its AI, D12), the owner's offline session being reclaimed. Returns `false` for headless sessions, during shutdown (`World::IsStopped()`) and for every character the module does not manage. |
| Upstream | Not proposed. Generic enough to offer upstream later ("let a module keep a player in the world on logout"). |

## CP-2 — instance lock times under the character's account

| | |
|---|---|
| Files | `src/server/game/Entities/Player/Player.h` (`GetCharacterAccountId()`, member `m_characterAccountId`); `Player.cpp` (constructor, `Create`, `GetCharacterAccountId`, `_SaveInstanceTimeRestrictions`); `PlayerStorage.cpp` (`LoadFromDB` stores `characters.account`) |
| Change | The player remembers the account it belongs to (`characters.account`, already read by `LoadFromDB` for its wrong-account check; for a new character the creating session's account). `_SaveInstanceTimeRestrictions` deletes and writes `account_instance_times` for that account instead of `GetSession()->GetAccountId()`. `GetCharacterAccountId()` falls back to the session's account if it was never set. |
| Why | Without the patch, saving the bot would replace the owner's "instances per hour" list with the bot's and the other way round (take-control.md §6.4). |
| Module use | `GuildBotHolder` and `ControlSwapService` use `GetCharacterAccountId()` to tell the leader (owner's account) from bots (bot accounts). |
| Behaviour without Guild Adventure | Unchanged: a character always plays on its own account, so both ids are equal. |
| Upstream | Not proposed. |

## CP-3 — character-list session hook

| | |
|---|---|
| Files | `src/server/game/Handlers/CharacterHandler.cpp` (`HandleCharEnum`, before the count is written); `Scripting/ScriptDefines/SessionScript.h/.cpp` (hook `SESSIONHOOK_ON_CHAR_ENUM`, virtual `OnSessionCharEnum`); `Scripting/ScriptMgr.h` |
| Hook | `virtual void SessionScript::OnSessionCharEnum(WorldSession* session, WorldPacket& data, uint8& characterCount)`; a script may append rows built with `Player::BuildEnumData` and must increase `characterCount` for each |
| Why a core patch | `ServerScript::CanPacketSend` gets the outgoing packet as `WorldPacket const&`, so no module can add a row to `SMSG_CHAR_ENUM`. |
| Module use | Path R step 3: while a swap waits at the character screen, the target bot (on a bot account) is appended to the owner's list. At most 10 rows in total (client limit). |
| Difference to the proposal | The proposal also marked the extra row as a "legitimate login" (`_legitCharacters`). Not needed: the module intercepts `CMSG_PLAYER_LOGIN` for guild characters in `CanPacketReceive` before the core's `IsLegitCharacterForAccount` check runs, so the core never sees that login. |
| Upstream | Not proposed. |

## CP-4 — optional login sparkle

| | |
|---|---|
| Files | `src/server/game/Entities/Player/Player.h` (declaration with the default), `Player.cpp` (`SendInitialPacketsAfterAddToMap`) |
| Change | New parameter `bool loginEffect = true`; the cast of spell 836 (`LOGINEFFECT`) runs only when it is `true`. Every existing caller keeps the default, so nothing changes without a caller that passes `false`. |
| Why a core patch | The sparkle is cast inside the function, and the Path S resync (take-control.md §5.3 step 7) has to call the function for a character that did not log in. |
| Module use | None yet: the Path S resync is not written. Path W's sparkle (take-control.md §5.8) does not go away with CP-4 alone: it comes from `WorldSession::HandleMoveWorldportAck` (`Handlers/MovementHandler.cpp:215`), which keeps the default. Removing it there would need one more small change in that handler (for example a per-player "skip the next login effect" flag); not planned while Path W is an experiment. |
| Upstream | Not proposed. |

## CP-5 — custom opcodes for the take-control client DLL

| | |
|---|---|
| Files | `src/server/game/Server/Protocol/Opcodes.h` (two enum values, `NUM_MSG_TYPES` `0x521` → `0x523`), `Opcodes.cpp` (two table entries), `Server/WorldSession.h/.cpp` (`HandleGuildAdventureClientMessage`) |
| Opcodes | `CMSG_GA_CLIENT_MESSAGE = 0x521`: `STATUS_AUTHED`, `PROCESS_THREADUNSAFE`. `SMSG_GA_SERVER_MESSAGE = 0x522`: server only (`STATUS_NEVER` as a client opcode). `0x51F`/`0x520` stay ToCloud9's. |
| Payload | Defined by the module: a `uint8` message type and its fields (take-control.md §5.10). |
| Why `STATUS_AUTHED` | The channel must work at the character screen, before any character is in the world; `STATUS_AUTHED` packets are also accepted while a character is in the world. The core calls `ServerScript::CanPacketReceive` for them (`WorldSession.cpp:506`). |
| Why `PROCESS_THREADUNSAFE` | The packet is handled in the world thread's pass over the session (`WorldSessionFilter`), where all of the module's swap state lives (take-control.md invariant I5). |
| Fallback handler | The module consumes every message in `CanPacketReceive` (returns `false`), so `HandleGuildAdventureClientMessage` only runs while the module is disabled or absent: it logs at debug level and discards the payload. `Handle_NULL` would log an error for each message. |
| Difference to the proposal | The proposal had four named opcodes (`SMSG_GA_ACTIVE_PLAYER_SWITCH`, `CMSG_GA_ACTIVE_PLAYER_SWITCH_ACK`, `CMSG_GA_CLIENT_HELLO`, `CMSG_GA_WORLD_LOADED`). Two generic ones with a type byte keep every message that P2 adds (switch, ack, world ready, telemetry) out of the core. |
| Why a core patch | The opcode table and `NUM_OPCODE_HANDLERS` are fixed at compile time. A core without the patch closes the connection on an opcode at or above `NUM_OPCODE_HANDLERS` (`WorldSocket::ReadHeaderHandler`, `WorldSocket.cpp:320-326`) and rejects an opcode without a table entry (`ReadDataHandler`, `:478-483`). |
| Client side | The 3.3.5a client's handler table has `NUM_MSG_TYPES = 0x51F` slots and drops higher ids quietly. A stock client therefore ignores `0x522`; the DLL has to take it in a hook of the packet loop (take-control.md §3.4, §5.10). That is also why the server speaks first (ANNOUNCE): a DLL that only answers never sends `0x521` to a core without CP-5. |
| Module use | `ClientChannel`: ANNOUNCE, HELLO / HELLO_ACK, PING / PONG; `.ga client`, `.ga client ping`. |
| Upstream | Not proposed. |

## CP-7 — reagents from outside the bags

| | |
|---|---|
| Files | `src/server/game/Spells/Spell.cpp` (`Spell::CheckItems`, `Spell::TakeReagents`, `Spell::WriteCastResultInfo`), `Scripting/ScriptDefines/PlayerScript.h/.cpp` (two hooks, `PLAYERHOOK_ON_CHECK_REAGENT`, `PLAYERHOOK_ON_TAKE_REAGENT`), `Scripting/ScriptMgr.h` |
| Hooks | `OnPlayerCheckReagent(Player*, uint32 itemId, uint32 count, bool& enough)`: called when the bags hold fewer of a reagent than the spell needs (the reagent check, and the missing item `SPELL_FAILED_REAGENTS` names); a script sets `enough` when its own store makes up the rest. `OnPlayerTakeReagent(Player*, uint32 itemId, uint32& count)`: called in `TakeReagents` right before the reagent is destroyed in the bags, when they hold fewer than the spell takes; a script takes the missing part from its store and lowers `count` by it. |
| Why | The owner: crafting must work straight out of the guild storage, for the bots and the leader. The reagent check and the consumption are inside `Spell`; no module hook reaches them. Without the patch the module could only consume the materials itself and cast the spell as triggered, which skips the spell's normal checks, or move the materials into the bags first (needs bag space, leaves leftovers on a failed cast). With it every server-side cast of a guild character, a bot's included, takes what its bags lack from the storage and is otherwise a normal cast. |
| Behaviour without a script | Unchanged: the hooks are only called on the paths that would fail or destroy anyway, and leave `enough` / `count` as they are. |
| Client side | The client checks its own bags before it sends a tradeskill cast; the addon's "Create (storage)" button lets the server start such a cast (storage.md §5). |
| Module use | `StorageService::OnCheckReagent` / `OnTakeReagent` (guild characters, `GuildAdventure.Storage.Reagents`). |
| Upstream | Not proposed. |
| Diff | 4 files, +60 / -1 lines. |

## CP-8 — player hooks for the guild perks

| | |
|---|---|
| Files | `src/server/game/Entities/Unit/Unit.cpp` (`Unit::UpdateSpeed`), `Spells/SpellInfo.cpp` (`SpellInfo::CalcCastTime`), `Entities/Player/Player.cpp` (`Player::getMaxTimer`, `Player::HandleFall`), `Scripting/ScriptDefines/PlayerScript.h/.cpp` (four hooks, `PLAYERHOOK_ON_UPDATE_SPEED`, `_ON_SPELL_CAST_TIME`, `_ON_CHECK_WATER_BREATHING`, `_ON_FALL_DAMAGE`, the macro `GUILDADVENTURE_CP8_PERK_HOOKS`), `Scripting/ScriptMgr.h` |
| Hooks | `OnPlayerUpdateSpeed(Player*, UnitMoveType, float& rate)`: before `Unit::UpdateSpeed` sets a player's speed rate, after every aura. `OnPlayerSpellCastTime(Player*, SpellInfo const*, int32& castTime)`: in `SpellInfo::CalcCastTime` after the core's own modifiers (haste, spell mods), for a player caster. `OnPlayerCheckWaterBreathing(Player*, bool& breathes)`: when the breath timer starts (`getMaxTimer(BREATH_TIMER)`); `true` acts as a water breathing aura. `OnPlayerFallDamage(Player*, uint32& damage)`: in `HandleFall` with the damage before it is dealt. |
| Why | The owner: guild perks for every guild member (movement speed, crafting and gathering speed, unlimited breath, no fall damage). The core takes these four only from auras; a module could add a real spell's aura and rewrite its amount, but that shows a buff, ends on death or dispel and stacks by the spell's rules. The hooks give a plain, permanent effect. Everything else the perks do needs no patch (module hooks for XP, gold, loot, drops, kills; the no-reagent update fields; teleports for instant flights). |
| Behaviour without a script | Unchanged: each hook passes its value through. |
| Module use | `PerkService` through `GuildAdventurePerkScripts.cpp`; built only when the macro is there, so the module still builds against a core without CP-8 (those four perks are then not offered). |
| Upstream | Not proposed. |
| Diff | 6 files, +94 lines. |

## CP-9 — quest eligibility hook

| | |
|---|---|
| Change | `PlayerScript::OnPlayerCanTakeQuest(Player*, Quest const*)` (hook id `PLAYERHOOK_ON_CAN_TAKE_QUEST`), called at the end of `Player::CanTakeQuest` after every check of the core passed; a script returns false to refuse the quest for that player |
| Files | `Scripting/ScriptDefines/PlayerScript.h`, `PlayerScript.cpp`, `Scripting/ScriptMgr.h`, `Entities/Player/PlayerQuest.cpp` |
| Why | mod-playerbots' NewRpg accepts every quest a giver offers that passes `bot->CanTakeQuest`. The module cannot keep it from taking quests the order planner cannot finish, and abandoning them afterwards makes NewRpg take them again at the same giver. No existing hook sits in the eligibility check |
| Module use | `QuestSupport::MayTake` (docs/orders.md "Quests the bots leave alone"): refuses listed, scripted-event and learned quests for characters the AI plays |
| Notes | `Player::CanTakeQuest` runs often and on map threads (quest giver status, quest menus, bot AI): a script must answer fast and guard what it reads. With no script registered for the hook the cost is one empty-vector check |
| Upstream | not offered; small and generic enough to offer later |

## CP-10 — point movement hook

| | |
|---|---|
| Change | `PlayerScript::OnPlayerCanStartPointMovement(Player*, PathGenerator const& path, bool usesPath, float x, float y, float z)` (hook id `PLAYERHOOK_ON_CAN_START_POINT_MOVEMENT`), called in `PointMovementGenerator<T>::DoInitialize` after the path was generated, and in `DoUpdate` when the start had been put off (the unit was rooted or casting). `usesPath` says whether the movement follows the path's points or falls back to `MoveSplineInit::MoveTo`. A script returns false to cancel the movement: nothing is launched and the generator ends |
| Files | `Scripting/ScriptDefines/PlayerScript.h`, `PlayerScript.cpp`, `Scripting/ScriptMgr.h`, `Movement/MovementGenerators/PointMovementGenerator.cpp` |
| Why | The path finder's result is not always a walkable path: for a destination it cannot reach from the start polygon it returns a two-point path that ends at the destination itself, and the point movement runs it as a straight spline, through a hill into the mine underneath. mod-playerbots moves bots with `MotionMaster::MovePoint`; a module has no other place to look at the path before the spline starts |
| Module use | `GroundGuard::MayMove` (docs/orders.md "Paths through the ground"): probes the movement for a floor under it and cancels it for characters the AI plays |
| Notes | Only for players (`unit->ToPlayer()`); creatures are not touched. A real player's client moves it, so the hook fires for server-driven movement only (bots; a charge or a scripted move of a real player goes through other generators). Cost with no script registered: one empty-vector check per point movement of a player. The module's check costs one height lookup per sampled yard: about 24 for a plain navmesh path (its two ends), the whole length for anything else. |
| Upstream | not offered; the hook is generic, the two-point path behaviour itself may be worth an upstream issue |

## CP-13 — a player's chase asks the point movement hook

| | |
|---|---|
| Change | `ChaseMovementGenerator<Player>::DispatchSplineToPosition` calls `sScriptMgr->OnPlayerCanStartPointMovement(owner, *i_path, usesPath, end)` (the hook of CP-10) after the path was generated and cut, before the chase spline is launched; `usesPath` as in CP-10, `end` the path's last point. A script that returns false stops the chase movement there (`StopMoving`, return false), as a failed path does; the generator stays and tries again on its next update |
| Files | `Movement/MovementGenerators/TargetedMovementGenerator.cpp`, `Scripting/ScriptDefines/PlayerScript.h` (comment) |
| Why | A chase towards a target the path finder cannot reach (a creature that flies over a slope, or one spawned under the terrain: Putrid Gargoyle 69692 in the Eastern Plaguelands stands 18 yd under the hill) runs the two-point path as a straight spline. A druid in cat form chased it into the hill and was rescued from under the ground ten seconds later; nine such rescues in two days. The owner: rescues are a workaround, core changes are allowed |
| Module use | `GroundGuard::MayMove` judges the chase as it judges a point movement; the refusal line then says "(its chase in a fight)", and three refusals in 45 s in a fight make the planner give up what the bot cannot get to (`OrderService::UpdateBot`, the fight branch) |
| Notes | Only players; creatures, pets and the follow movement are untouched. The hook was named for point movements; the comment in `PlayerScript.h` says that the chase asks it too. Cost: the module's check is the CP-10 one (a short chase path stays below `MinDistance` and is not probed) |
| Upstream | not offered |

## CP-11 — characters without a client updated at a phase of their own

| | |
|---|---|
| Change | `Map::Update`: a player whose session has no open socket (`WorldSession::IsSocketClosed()`: a bot's headless session) is updated once every `Bots.UpdateInterval` ms (worldserver.conf, default 75; `CONFIG_BOTS_UPDATE_INTERVAL`; 0 = every world tick as before) at a phase taken from its guid (`Player::TakeBotUpdate`: a per-player phase counter that the tick's diff advances; the diffs of the ticks it skips are summed in `m_deferredUpdateDiff` and handed to its next `Player::Update`). The phases spread the bots of a map over the ticks, so a tick carries about `tick / interval` of them. Every other player is updated on every tick with `s_diff + TakeDeferredUpdateDiff()`. The session's packets (`WorldSession::Update`) are handled every tick as before |
| Files | `Maps/Map.cpp`, `Entities/Player/Player.h`, `World/WorldConfig.h`, `World/WorldConfig.cpp`, `apps/worldserver/worldserver.conf.dist` |
| Why | docs/performance.md F5: every bot ran the whole `Player::Update` (all auras, position, regeneration, the modules' hooks, mod-playerbots' AI) on every world tick. Under load a world tick is 20-40 ms, so a bot was updated 25-50 times a second, more often than creatures (once per rotation of the continent's full update) and more often than its AI thinks (`ReactDelay` 100 ms) |
| Module use | none; mod-playerbots' AI (`OnPlayerAfterUpdate`) and the module's per-character hooks (auto loot) run inside `Player::Update` and get the summed diff |
| First version | — |
| Notes | A character its owner plays (take control, watch mode) has the client's socket and is updated every tick. Timers that count by diff (auras, cooldowns, regeneration, swing timers) lose nothing; a melee swing or a cast that finishes between two updates happens at the next one, at most 75 ms late (mod-playerbots' AI looks every 100 ms anyway). A bot that becomes client-controlled gets its collected diff at its next update |
| Upstream | not offered (mod-playerbots' fork would be the place: it is about bots) |
## CP-12 — a smaller activation range for characters without a client

| | |
|---|---|
| Change | `WorldObject::GetGridActivationRange()`: for a player whose session has no open socket, on a map that is not instanceable (a continent), `Bots.GridActivationRange` (worldserver.conf, `CONFIG_BOTS_GRID_ACTIVATION_RANGE`, reloadable; default 0 = the map's range as before; the plan proposed 60 yd) when that is below the map's visibility range. Clients, dungeons and battlegrounds keep the map's range |
| Files | `Entities/Object/Object.cpp`, `World/WorldConfig.h`, `World/WorldConfig.cpp`, `apps/worldserver/worldserver.conf.dist` |
| Why | docs/performance.md F6: `Map::MarkNearbyCellsOf` keeps the cells within the activation range of every player awake (creatures, game objects updated), 100 yd on continents: every bot kept a client's surroundings alive. Creatures, their sight checks and visibility were 44 % of the map threads' CPU at 1600 bots; a visibility distance of 60 yd (the measured stand-in, §7 E1) cut them by a third |
| Module use | none |
| Notes | What a client sees is woken by the client's own character (its range is unchanged), so nothing a player sees stands still. Creatures 60-100 yd from a bot and from every client stand still until someone comes near: a patrol there is seen where it stands by the risk model (`Escape::RoamerNear`, the pull check), which is what a player would see too. Dungeons are left out on purpose: the dungeon conductor waits for patrols that cross its way |
| Measured | Off by default. At 1600 bots with 60 yd the world tick was slower in both comparisons of the load test (docs/performance.md §10): with CP-11 mean 21 -> 30 ms, p95 40 -> 57 ms; without it mean 25 -> 28 ms, p95 45 -> 50 ms. The cell marking keeps few creatures awake that would sleep otherwise (a creature a bot sees stays in the map's update list anyway, `Creature::IsUpdateNeeded`), while the creatures it lets fall out of the list are added again by the next sight of a bot. The stress test may try it again; it is a config line |
| Upstream | not offered |

## CP-14 — bot navmesh filter for watched players

| | |
|---|---|
| Change | `Player::UsesBotPathFilter()` / `Player::SetUseBotPathFilter(bool)` (`bool m_useBotPathFilter = false;`, macro `GUILDADVENTURE_CP14_BOT_PATH_FILTER`). `PathGenerator::CreateFilter()` checks `((player->GetSession() && player->GetSession()->IsHeadless()) || player->UsesBotPathFilter())` so a watched character on a real client session excludes `NAV_GROUND_STEEP | NAV_MAGMA | NAV_SLIME` and weights `NAV_WATER` at `5.0f`, matching headless bots |
| Files | `src/server/game/Entities/Player/Player.h`, `src/server/game/Movement/MovementGenerators/PathGenerator.cpp` |
| Why | In Watch mode the AI drives a character that still sits on the owner's live client session (`!session->IsHeadless()`). Without CP-14 `PathGenerator` gave it the permissive player filter (allowing steep cliffs and cheap canal water), so watched bots in Stormwind climbed walls behind SI:7 or cut straight into the canals, where `GroundGuard` then cancelled the path and trapped them in loops |
| Module use | `GuildBotHolder::StartWatch` sets `SetUseBotPathFilter(true)`, `EndWatch` resets it to `false` (guarded by `#ifdef GUILDADVENTURE_CP14_BOT_PATH_FILTER`); `PathProbe::WalkReaches` includes `UsesBotPathFilter()` in its cache key |
| Behaviour without Guild Adventure | Unchanged: `m_useBotPathFilter` defaults to `false` |
| Upstream | Not proposed |

## CP-15 — mmaps-config.yaml Stormwind polygon-overflow fix

| | |
|---|---|
| Change | Restore `walkableClimb: 6` and `maxSimplificationError: 1.8` in `src/tools/mmaps_generator/mmaps-config.yaml` (matching `Config.h` and AC client-data v20.0) |
| Files | `src/tools/mmaps_generator/mmaps-config.yaml` |
| Why | Upstream `mod-playerbots` lowered `walkableClimb` to `4` and `maxSimplificationError` to `0.8`. `mmaps_generator` auto-loads `mmaps-config.yaml` from its own directory during self-extraction (used by the local installer). At `0.8`, Stormwind tile `0004830.mmtile` produces 35,857 polygons, silently overflowing Detour's 15-bit `dtPoly::neis` limit (`DT_EXT_LINK = 0x8000 = 32,768` in `DetourNavMesh.h`) and severing Cathedral Square (1-polygon island) and the Dwarven District (883-polygon island) from the Trade District; `walkableClimb: 4` also breaks a direct Stormwind canal-bridge step (+110 yd detour). Restoring `6` and `1.8` brings `0004830.mmtile` to 13,058 polygons with all of Stormwind and Stormwind Harbor in one connected 15,830-polygon mesh |
| Module use | None directly; affects every server running self-extracted mmaps |
| Upstream | Worth reporting upstream to `mod-playerbots/azerothcore-wotlk` |

## CP-16

**Optional combat observations for [raid traces](raid-telemetry.md)**.

| | |
|---|---|
| Change | A synchronous atomic callback in `GuildAdventureCombatLog.h`. The module registers the sink only for raid traces. No pointer is retained and no result is returned to the simulation. |
| Files under `src/server/game` | `Entities/Unit/GuildAdventureCombatLog.h`, `Entities/Unit/Unit.cpp`, `Entities/Player/Player.cpp`, `Spells/Spell.cpp`, `Spells/SpellEffects.cpp`, `Spells/Auras/SpellAuraEffects.cpp` |
| Why | The generic damage and healing notifications omit part of the spell, amount and mitigation context. A cast request cannot prove an interrupt, dispel or consumed shield. |
| Module use | `RunTrace.cpp` detects the header at build time. The static server build shares one sink. Without it, `cp16` is absent and the reviewer reports incomplete channels. |
| Source and upstream | Included in the [core patch](../patches/azerothcore/0001-guild-adventure-core.patch). |

## CP-17

**Headless knockback and ceilings** (2026-12-23, local build).

In `Movement/MotionMaster.cpp`, the server computes a headless player's
knockback landing using the ordinary horizontal collision check. Before
launching the spline it now also measures vertical headroom at 8 to 96
subdivisions of that segment. Static map geometry above the player limits
the parabola's apex by the clearance divided by `4t(1-t)` at each sample.
The spell, damage, horizontal speed, destination and travel time are unchanged.
An unobstructed trajectory keeps the original arc. Transport passengers,
creatures and clients with their own physics are outside the change.

This change also ships in the [core patch](../patches/azerothcore/0001-guild-adventure-core.patch). Check a charge underneath a solid floor, a knockback
in the open and a normal client's movement. This is a sampled approximation.
It does not model sliding collisions or dynamic geometry.

## CP-18

**A creature that loses its last concealment is shown at once.**

| | |
|---|---|
| Change | At the end of `AuraEffect::HandleModStealth` and `HandleModInvisibility` the visibility update is forced when the aura goes and no other aura of its kind is left, for every unit in the world. Before, it was forced only for players, their pets and everything in an instance |
| File | `src/server/game/Spells/Auras/SpellAuraEffects.cpp` |
| Why | In the open world the update of a creature is a delayed notice, and `Unit::ExecuteDelayedUnitRelocationEvent` drops it when the creature has moved less than a yard since its last one. A stealthed cat that respawned beside a standing character and struck from where it stood lost its stealth on the server, but no client was told: the character was hit by something it could not see for the whole fight, until one of them had moved |
| Module use | None. The AI-played characters read the server's own state |
| Upstream | A defect of AzerothCore, not reported yet |

## CP-19

**Ouro turns to his target.**

| | |
|---|---|
| Change | Ouro faces the target with the most threat right before he casts his Sand Blast |
| File | `src/server/scripts/Kalimdor/TempleOfAhnQiraj/boss_ouro.cpp` |
| Why | Ouro is rooted. A rooted creature has no movement that turns it, and setting its target changes only what the clients see. On the server he kept the direction he looked in when he came out of the ground, so his frontal Sand Blast went there, whoever held him, and hit the raid instead of the tank |
| Module use | None |
| Upstream | A defect of AzerothCore, not reported yet |

## CP-20

**A headless player's knockback flies like a client's, and the fall hurts.**

| | |
|---|---|
| Change | `MotionMaster::MoveKnockbackFrom` flies the arc of a player without a client step by step: it stops at walls and ceilings and comes down on the floor under it. Where the arc ends on a ledge without a short way back, the character jumps down to a floor it can walk from (thrown again in the air, the way back is measured to where the first throw would have ended); from a slope too steep to walk on it slides down likewise. At the landing `Player::HandleFall` runs with the highest point of the flight |
| In the air | `Unit::StopMoving`, `MoveSplineInit::Stop` and `Launch` do nothing for such a player until it is down (another knockback counts): an order in mid-air used to end the flight there, and the character hung over its group |
| Files | `src/server/game/Movement/MotionMaster.cpp`, `Movement/Spline/MoveSplineInit.cpp`, `Movement/Spline/MoveSpline.h` (`IsThrown`), `Entities/Unit/Unit.cpp` |
| Why | A client computes its own flight and reports its landing. The server's stand-in for a player without one was a single ray along the ground: in a cave it took the terrain above as the floor and put raiders through the rock onto another level, up to 137 yd away. Nothing reported a landing, so nobody without a client ever took fall damage from a knockback |
| Limits | Creatures, players on a transport and played characters keep the stock path. Dynamic objects are no walls. CP-17 still limits the apex where the flight cannot be computed |
| Module use | None. The perk "Feather Light" (CP-8) works for these landings too |
| Upstream | Matters only for players without a client |

## CP-21

**A creature beside its target has reached it.**

| | |
|---|---|
| Change | `Creature::SetCannotReachTarget` ignores a target within melee range and in line of sight; `ChaseMovementGenerator::DoUpdate` clears the state once the target is there |
| Files | `src/server/game/Entities/Creature/Creature.cpp`, `src/server/game/Movement/MovementGenerators/TargetedMovementGenerator.cpp` |
| Why | A creature that chases asks the path finder again when its target has moved. Where that found no path over the last yard, the creature was marked as unable to reach its target: it evaded every attack and, after five seconds, got a third of its health back per tick. Heigan the Unclean stood 1.6 yd from his tank and went from 34 % to 100 %. The other way round: the path failed while the target was away and the target then stepped up to the creature. In melee range no new path is asked for, so the state stayed. Princess Huhuran struck her tank for twenty seconds and evaded everything the raid did |
| Module use | None |
| Upstream | A defect of AzerothCore, not reported yet |

## mod-playerbots patches

Kept as patch files in this repository (`patches/mod-playerbots/*.patch`, against the pinned commit of
`tools/pins.json`), applied by `tools/apply-playerbots-patches.ps1`, which `tools/setup-server.ps1` calls after it
checked out the pinned commit. A rebuild of the worldserver follows.

| Patch | What | Switch | Why |
|---|---|---|---|
| `0013-packet-action-bounds-guard.patch` | Adds packet-size / `rpos(0)` guards to `QuestUpdateCompleteAction`, `QuestUpdateAddKillAction`, `QuestUpdateAddItemAction`, `QuestItemPushResultAction` (45 bytes), and `QuestUpdateFailedTimerAction` in `QuestAction.cpp`, and wraps `action->Execute(event)` in `Engine::ListenAndExecute` (`Engine.cpp`) in `try/catch (ByteBufferException const&)` logging an error and returning `false` | Always active (pure crash guard; no config toggle needed) | `worldserver.exe` crashed on 2026-12-13 at 05:24:14 in `QuestItemPushResultAction::Execute+A1` (`ObjectGuid.cpp:79`, uncaught `ByteBufferException` on a short `SMSG_ITEM_PUSH_RESULT` packet). Guarding both the 5 `QuestAction` packet handlers and the central `Engine::ListenAndExecute` dispatch prevents any malformed/short packet from taking down the server across all 60+ packet actions |
| `0012-cloak-and-spellstat-equip-guard.patch` | In `ItemUsageValue::QueryItemUsageForEquip`, excludes `INVTYPE_CLOAK` from `CanEquipArmor` and adds `armorAllowed` so armor pieces whose stats come solely from On-Equip spells (`StatsCount == 0` with `score > 0`, e.g. *Mageflame Cloak* `+18 Spell Power`) pass when their armor subclass matches the class's required armor material | Always active (pure bugfix; no config toggle needed) | `RandomItemMgr::CanEquipArmor` inspects only `proto->ItemStat[]`, returning `false` for *Mageflame Cloak* (`13007`) and every Classic On-Equip-only caster piece. While worn, `existingShouldEquip = false` completely bypassed `Playerbots.EquipUpgradeThreshold` (`1.1`), causing spurious swaps with *Frostweaver Cape* (`12968`) |
| `0010-free-group-buffs-without-reagents.patch` | `ai::buff::HasRequiredReagents` counts a spell the bot casts without its reagents (`Player::CanNoReagentCast`, the core's no-reagent mask) as having them; `UpgradeToGroupIfAppropriate` takes such a group variant whenever it is enabled, without the rule of three members missing the buff; `IsGroupVariantEnabled` allows it alone too (party buffs not off); the paladin's blessing planner may use such a greater blessing alone (`UsableGreaterBlessing`) | Only for spells the bot casts without reagents: on our server the guild perk Reagent-Free (`no_reagents`) sets the mask; without it nothing changes | A player's report: the bots never used Arcane Brilliance, Gift of the Wild, the prayers or the greater blessings, also with the perk, because the reagent check looks only into the bags; the owner: with the perk only the big buffs |
| `0011-short-item-push-packet.patch` | `EquipUpgradesPacketAction::Execute` reads a trade status or an item push result out of its event's packet only when the packet is long enough for it (4 bytes, 29 bytes), and takes an item id without an item template as no equipment | None: an event with a full packet goes on as before | The integration worldserver crashed on 2026-12-09 at 18:59: an item push result event of a bot with a short packet threw `ByteBufferException` (`ObjectGuid` read past the end) on a map thread, which nothing catches |
| `0009-non-enus-dbc-locale-lookup.patch` | Adds `PlayerbotSpellLocale` helpers (`SpellName`, `SpellRank`, `ResolveSearchWStr`, `NameMatches`) in `SpellIdValue.h`/`.cpp` and wires them into `SpellIdValue`, `VehicleSpellIdValue`, `PlayerbotAI::HasAura`, `PlayerbotAI::GetAura`, `PlayerbotAI::canDispel`, `SpellCastUsefulValue`, `GenericSpellActions` (`conjure food`/`conjure water`) and `ItemForSpellValue` (`disenchant`/`pick lock`). Uses `sWorld->GetDefaultDbcLocale()` (falling back to `LOCALE_enUS` and any populated slot), rejects empty spell/aura names, fixes UTF-8 wide-char length comparison (`strlen != wnamepart.length()` broke accented/umlaut/non-ASCII spell names) and `Rank[0]` parsing, and on non-`enUS` DBC servers lazily maps `mod-playerbots`'s 874 hardcoded English spell/aura literals via canonical WotLK 3.3.5a spell IDs to the server's own `Spell.dbc` locale | Always active (zero overhead on `enUS` DBC servers where `SpellName[LOCALE_enUS]` is populated) | On servers extracted from non-`enUS` clients (`frFR`, `deDE`, `esES`, `ruRU`, `zhCN`, ...), `SpellName[LOCALE_enUS]` is `""` for every spell: `SpellIdValue` matched `""` against every active spell in the spellbook and cast the lowest-ID buff/stance in an infinite loop while `HasAura` returned `false`, and all hardcoded English `mod-playerbots` actions (`windfury weapon`, `drink`, `food`, `resurrection`, `weakened soul`, ...) resolved to `spellid: 0` |
| `0008-green-group-and-dungeon-quests.patch` | Replaces `CONFIG_QUEST_LOW_LEVEL_HIDE_DIFF` (`4`) with `Acore::XP::GetGrayLevel(bot->GetLevel())` in `NewRpgHelpers::IsQuestWorthDoing` and `CleanQuestLogAction::DropQuestType`; allows open-world `QUEST_TYPE_ELITE` quests (up to 5 suggested players) in `NewRpgHelpers::IsQuestCapableDoing`; protects dungeon/raid quests and permanent non-seasonal `zoneOrSort < 0` class/profession quests from automatic drop in `NewRpgBaseAction::OrganizeQuestLog` | Always active (quest safety and solo-vs-partner gating are enforced by `mod-guild-adventure` `QuestPartners` / `OrderService` / CP-9) | `LowLevelHideDiff = 4` cut off all green quests up to 4 levels above WoW's real gray boundary (e.g. lv 52–55 quests at level 60); `IsQuestCapableDoing` hard-rejected all 87 open-world elite/group quests even with `QuestPartners`; `OrganizeQuestLog` dropped dungeon/raid and class/profession quests whenever fewer than 2 quest log slots remained |
| `0007-headless-only-root-and-knockback.patch` | In `PlayerbotAI::HandleBotOutgoingPacket`, returns early for `SMSG_FORCE_MOVE_ROOT`, `SMSG_FORCE_MOVE_UNROOT` and `SMSG_MOVE_KNOCK_BACK` unless `bot->GetSession()->IsHeadless()` | Always active (pure bugfix; no config toggle needed) | `PlayerbotsServerScript::OnPacketSent` calls `HandleBotOutgoingPacket` for every character with a `PlayerbotAI`, including real clients in watch mode or behind a placeholder AI. Mutating `MOVEMENTFLAG_ROOT` on the server before the real client ACKs made `WorldSession::HandleMoveRootAck` discard the real client's ACK (leaving client/server root flags desynced if an unroot packet was missed, causing `CMovement_C::OnSpline` to snap every 20–45 yd `OwnStep` spline as an instant teleport and locking WASD on take-over), and running `MoveKnockbackFrom` on a real client conflicted with client-side knockback physics |
| `0006-fix-equip-swaps-and-whispers.patch` | Hardens `EquipAction::EquipItem` (only whispers when `item->IsEquipped()`, skips non-weapon/off-hand swaps in combat, requires `!have2HWeaponEquipped` before off-hand equip or moving old MH to off-hand, compares non-Titan-Grip 2H weapons against `mainHandScore + offHandScore` via `2 * newItemScore`, blocks off-hand fallback under 2H, matches PvP stat weights) and `ItemUsageValue` (uses `HasItemOrGemWithIdEquipped` for unique-equipped items, skips `CanEquipArmor` on `ITEM_SUBCLASS_ARMOR_MISC` jewelry/trinkets/off-hands/relics so `EquipUpgradeThreshold` applies, excludes `INVTYPE_WEAPONMAINHAND` from off-hand comparison, accounts for off-hand score on 2H comparisons, and filters profession tools incl. `Philosopher's Stone` and quest starters out of `QueryItemUsageForEquip`) | Always active (pure bugfix; no config toggle needed) | Stock `mod-playerbots` spammed repeated `"Equipping ... [in offhand]"` whispers on every loot push: `EquipAction` whispered even when `HandleAutoEquipItemSlotOpcode` rejected swaps (combat, 2H equipped, unique-equipped); dual-wielders with a 2H tried equipping 1H weapons and mining picks (`Brann's Trusty Pick`) into off-hand; `GetItemCount(id, true) > GetItemCount(id, false)` checked bank instead of equipped slots; `CanEquipArmor` returned `false` for all `ITEM_SUBCLASS_ARMOR_MISC` trinkets/rings/off-hands, bypassing `EquipUpgradeThreshold`; and `ItemUpgradeValue` bypassed `IsItemNeededForSkill` |
| `0005-never-equip-fishing-pole.patch` | In `ItemUsageValue::QueryItemUsageForEquip`, returns `ITEM_USAGE_NONE` for `ITEM_SUBCLASS_WEAPON_FISHING_POLE` alongside `ITEM_SUBCLASS_WEAPON_MISC` | Always active (safety guard; `QueryItemUsageForNormal` still keeps fishing poles as tools) | `QueryItemUsageForEquip` previously only filtered `ITEM_SUBCLASS_WEAPON_MISC`. When a bot's combat weapon hit 0 durability during a long dungeon room-clear (e.g. Wailing Caverns), line 452 (`if (oldItemIsBroken && !itemIsBroken) return ITEM_USAGE_EQUIP;`) caused `mod-playerbots` to equip a fishing pole from the bags mid-dungeon; line 382 also overwrote `shouldEquipInSlot` for higher-DPS poles (`Strong`/`Big Iron Fishing Pole`) despite `CanEquipWeapon` returning `false` |
| `0004-safe-spline-span-and-swim-guard.patch` | In `NewRpgBaseAction::MoveFarTo`, caps the committed waypoint along `PathGenerator`'s smooth path to `<= 220 yd` along-path / `|dx|, |dy| <= 200 yd` / `|dz| <= 90 yd` from the start. In `MovementAction::MoveTo`, keeps `generatePath = !bot->IsFlying()` when swimming (while still skipping `SearchForBestPath` for swimmers via `|| bot->isSwimming()`) | Always active (pure protocol & safety guard; no config toggle needed) | With `MOD_PLAYERBOTS` doubling `MAX_POINT_PATH_LENGTH` from `74` (`~292 yd`) to `148` (`~588 yd`), uncapped `MoveFarTo` splines exceeded `512 yd` in X/Y and overflowed WoW 3.3.5a `SMSG_MONSTER_MOVE`'s 11-bit signed `ByteBuffer::appendPackXYZ` offsets (`[-256.0, +255.75] yd` from midpoint), wrapping intermediate waypoints by ±512 yd on clients (water-skimming / under-world flying glitch). Meanwhile `generatePath = false` while swimming bypassed CP-10 (`OnPlayerCanStartPointMovement` / `GroundGuard`) and left `PointMovementGenerator::m_precomputedPath` empty while line 100 still called `init.MoveTo(..., true)` unchecked |
| `0003-gocamp-direct-walk.patch` | `NewRpgBaseAction::SetDirectGoCamp(bool)` / `IsDirectGoCamp()` (static bool, default `false`, macro `PLAYERBOTS_DIRECT_GOCAMP_HOOK`); when enabled, `NewRpgGoCampAction::Execute()` skips `SearchQuestGiverAndAcceptOrReward()` (80-yd passing quest-giver detours) and skips the `MoveRandomNear(10.0f)` fallback when `MoveFarTo` returns `false` | Called once at startup by `BotDriver::ConfigureNewRpg()` (`SetDirectGoCamp(true)`); default `false` without the module | In dense cities (Stormwind Dwarven District), `MoveTo` sets `lastdelayTime = min(5000, dist/speed*1000)` while `IsDuplicateMove` blocks identical destinations for `MaxWaitForMove = 5000 ms`. On any leg under 35 yd on foot (56 yd mounted), `IsWaitingForLastMove` expires before 5 s, `MoveTo` returns `false` as a duplicate move, and `NewRpgGoCampAction` fell through to `MoveRandomNear(10.0f)` (random 360-degree steps backwards, producing "3 steps forward, 1 step back" and resetting the stall detector) |
| `0002-stat-weights-hook.patch` | `StatsWeightCalculator::SetBasicWeightsHook` (a static function pointer, nullptr by default) and its call in `GenerateWeights` after `GenerateBasicWeights`, before the talent extras and the fine-tune; the macro `PLAYERBOTS_STAT_WEIGHTS_HOOK` tells a module the hook is there | mod-guild-adventure's `GuildAdventure.StatWeights.Enable` (default 1); without a hook set nothing changes | The owner, 2026-11-26: the bots judge items by the stat weights of his wowbot335 research (docs/orders.md "Stat weights from wowbot335"); mod-playerbots picks and equips items itself, so its weights and the module's must be the same |
| `0001-skip-idle-triggers.patch` (PF-6) | `Trigger::IsIdle()` (virtual, default false); `ChatCommandTrigger` answers `!triggered`; `Engine::ProcessTriggers` skips an idle trigger before `needCheck`. The performance monitor's name (a `std::string` copy per trigger, action and value check) is built only while the monitor is on (`Engine.cpp`, `Value.cpp`). The triggers that fired in a pass are a small vector instead of a hash map built per pass | `Playerbots.SkipIdleTriggers` (playerbots.conf, default 1; the events are the same either way) | docs/performance.md F4: 97 % of all trigger checks were the 128 chat command triggers, checked five times a second per bot although no command was pending, each with a string copy for a monitor that is off |

## Settings the patches and the module rely on

| Setting | Value | Why |
|---|---|---|
| `Playerbots.BotAutologin` | `0` (default) | A `PlayerbotMgr` is created for every character the client controls; with autologin it would add every character of the session's account as an altbot (`PlayerbotMgr.cpp:1741-1763`). |
| `Playerbots.SelfBotLevel` | ≤ 2 (default 1) | Above 2, a new `PlayerbotMgr` turns its player into a self bot. |
| `Playerbots.KeepAltsInGroup` | `1` recommended | When a character is handed to the AI, `PlayerbotHolder::OnBotLogin` makes it leave a group that does not contain its master unless this is on (`PlayerbotMgr.cpp:529-563`). |
| `Warden.Enabled` | `0` | Needed for the Path S client DLL only. |
