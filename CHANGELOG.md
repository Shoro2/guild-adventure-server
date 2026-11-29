# Changelog

All notable changes to Guild Adventure are documented here.

## v0.2.0 (2026-11-30)

### Guild-wide farming, crafting supply and guild bank
- **Guild-wide farm orders:** launch guild farm orders across **World**, **Vendor** and **Dungeon** sources directly from Storage, recipes or Bot Details, with inline **Farm** / **Buy** buttons, live vendor stock tooltips, Shopping list vendor routing, elite/skinning/cross-continent fallback, targeted dungeon farming with automatic early exit and reset, and multiple concurrent farm orders with independent persisted progress.
- **Craft-order auto-supply (`Professions.CraftOrderAutoSupply`):** missing crafting materials for guild craft orders can automatically resolve through sub-crafts, farm orders and guild disenchanting.
- **Automatic excess-gold deposit (`Guild.DepositAbove`):** new per-guild and per-bot money setting so bots automatically deposit any gold above the configured threshold straight into the guild bank.
- **Smelting and gathering polish:** miners smelt ore until grey and batch distant catch-up forge trips; gatherers prioritize highest-tier skill nodes and skip grey nodes while leveling.

### Questing, leveling and guild leader
- **Active quest commitment and respawn waits:** bots stay committed to their active quest through temporary detours and wait up to 2 minutes for respawning quest targets instead of abandoning quests early.
- **Hub batching, color priority and 50-yd quest stopovers:** bots batch doable hub turn-ins and yellow/green/orange pickups, rank quests by color (`yellow > green > orange > red`), keep active yellow/green zones, intercept patrolling quest NPCs (e.g. *The Road to Darnassus*), and stop within 50 yards to turn in or accept passing quests (`QuestDetour`).
- **Recursive provider sub-quests:** quests requiring items from direct turn-in or prerequisite sub-quests (creatures or chests) resolve transitively, filtering key/skill-locked containers and loot conditions.
- **Spell-teaching class quests and leader parity:** unlearned spell-teaching class quests take top priority; AI-played guild leaders receive class abilities/pets, spend talent points on *Class default*, and work in fight-profile and crafting handlers.
- **Low-level questing and overseas routing:** fixed quest-item interact ranges/loops, ranged pre-rest corpse looting, idle mob nudges, goober-summon quest objectives, and overseas zone/portal travel scoring.

### Movement, water routing and terrain
- **Seamless overland travel:** eliminated mid-stride waypoint pauses on mounted and on-foot travel splines (`MoveFarTo`, `ViaDungeonPath`, `OwnStep`) and fixed swim-exit speed transitions back to full run speed on land.
- **Water-objective routing and safe pier jumps:** fixed `RoadMap` transport-node detection for `Ship, ...` and `Zeppelin, ...` docks, clamped submerged endpoint heights, and unified `StepSwim` to pick the fastest route between safe unobstructed pier/low-ledge water jumps (`<= 15 yd` drop into deep water) and the closest walkable dry beach.
- **Deep-lake swim exits and spline safety (mod-playerbots patch 0004):** prevented `appendPackXYZ` spline-span overflows, kept deep-lake swimmers at the surface to dry shore, and tightened swimmer ground checks.
- **Steep terrain and travel hardening:** preserved 50-degree `NAV_GROUND_STEEP` filters with a runtime fallback for stock AzerothCore mmaps, added reverse-A\* escape off dead-end piers, zeppelin tower Z-band landing checks, elevated-lake road avoidance (e.g. *The Loch*), and Deeprun Tram track fall-off recovery.

### Combat, buffs, fishing and dungeons
- **Dungeon party buffs restored:** fixed `FightProfiles` stripping `mod-playerbots` party/tank buffs and Paladin's coordinated `cast blessing` planner when fight profiles or default templates are active, restoring Fortitude, Divine Spirit, Shadow Protection, Arcane Intellect/Brilliance, Focus Magic, Mark/Gift of the Wild, Thorns, Vigilance, and coordinated single/Greater Blessings across groups and dungeons.
- **Combat polish:** added basic attack rules and pull-only engagement ranges to fight profiles, fixed low-level solo rotation gaps across 10 class templates, and restricted Rogue Stealth to active combat initiation only.
- **Fishing-pole and dungeon durability protection (mod-playerbots patch 0005):** fishing poles no longer trigger downgrade weapon swaps, bots restore combat weapons and off-hands before combat or dungeons, `mod-playerbots` can no longer equip fishing poles as broken-weapon replacements or fish autonomously during dungeon clears (`Playerbots.EnableFishingWithMaster = 0`), and bots field-repair out of combat at `<= 20%` durability and after 5-man wipes.
- **Watch mode crafting:** cleared stale movement flags and settled dismount acks before crafting or enchanting casts.

### Installer (`guild-adventure-local`)
- Fixed stale `realmlist` flags (`flag = 3` / abnormal offline flags) before `authserver` startup when the world is already running.
- Disabled `Playerbots.EnableFishingWithMaster` and random bot guilds/arena teams in server and installer templates.

## v0.1.3 (2026-11-29)

### Navigation, pathing and travel
- **Stormwind and city pathing overhaul (CP-14, CP-15, mod-playerbots patch 0003):** watched characters now use the strict bot navmesh filter, `mmaps-config.yaml` prevents the Stormwind polygon overflow on self-extracted mmaps, indoor dead-end road nodes (King Varian's throne room, Barber Shop) are unlinked in favor of a direct Trade District to Stormwind Harbor street route, and backwards jitter during short city steps is fixed.
- **Dry bridges and dry pier boarding:** bots route over Stormwind canal bridges on dry ground (`FindDryWay`) instead of swimming through canals, board ships from dry piers instead of jumping into harbor water, and keep cross-map voyages intact across loading screens in watch mode.
- **Smooth city movement:** fixed 2-20 second travel pauses in capital cities and inns caused by resting AI delays.
- **Overland travel and caves:** bots prefer paved roads, avoid water on overland walks, use the **Deeprun Tram** between Stormwind and Ironforge when no flight path is known (with known flight paths always taking priority), navigate out of caves using 3D navmesh exit paths, and recover cleanly from heading oscillations.

### New features
- **Per-bot order queue:** queue up to 5 follow-up orders per bot in the Orders sub-tab with optional per-step timeouts; orders advance automatically on completion, out-levelling or timeout.
- **Guild Attention inbox:** the Overview right panel flags bots needing attention (stuck/oscillating, blocked quests, stalled farms, low durability, under-levelled gear) with one-click actions.
- **Daily zone bounties:** 3 daily faction- and level-matched kill/quest contracts on the Overview tab that reward guild renown and guild bank gold, with Send bot and daily Reroll.
- **Auto watch mode:** watch mode now activates automatically on login and on every switch to a bot or to the guild leader (except when the leader is set to **Hold position**).
- **Docker Compose stack:** added a self-contained `docker/` setup (MySQL 8.4 + AzerothCore Clang/Ninja/ccache build) for self-hosting.

### Combat, upkeep and dungeons
- **Camp flanking and pack-safe combat:** bots prefer outer-edge spawns, flank camps along safe bearings, peel isolated outer guards, hold back open-world AoE and Charge near unengaged packs or crowd-controlled targets, and avoid rapid target ping-ponging.
- **Upkeep and gathering:** bots automatically upgrade smaller equipped bags from inventory, guild storage or vendors, and check map-wide pool/respawn state before walking to depleted gathering nodes.
- **Blackrock Depths and balance:** fixed BRD Grim Guzzler Bar Door, East Garrison Giant Doors and Lyceum Braziers; added optional Vanilla PvE damage/healing balance scaling (`GuildAdventure.Balance.*`, neutral `1.0` by default).
- **Black Box incident telemetry:** per-bot flight recorder and automatic death triage (`.ga admin blackbox <bot>`).

### Addon and UI fixes
- Fixed the Roster tab appearing empty after `/reload` (guild leader row decoding).
- Fixed selecting the guild leader in the Dungeon and Raid group window.
- Unified addon and server version display (`Guild Adventure v0.1.3` in the window header).

### Installer (`guild-adventure-local`)
- `Start.cmd` now checks and asks about an available update on every start (no longer suppressing future prompts after choosing No).
- Fresh installs prompt for XP, loot, gold and renown rates (defaults `2`, `2`, `2`, `1.0`; CLI overrides `-XpRate`, `-LootRate`, `-GoldRate`, `-RenownRate`), preserved across resumes and updates.
- Server defaults remain `InstantFlightPaths = 0`, `AllFlightPaths = 0`, and `PreventAFKLogout = 2`.

## v0.1.2 (2026-11-28)

- Guild leader can be steered and configured like a bot from the Roster tab.
- Added **Shared Maps** guild perk and gold purchase option for guild perks.
- Early-game bot questing, navmesh step, wall guard and dungeon takeover wait improvements.
- Set `PreventAFKLogout = 2`, `AllFlightPaths = 0` and `InstantFlightPaths = 0` in the local installer.

## v0.1.1 (2026-11-28)

- Added bot dismissal (non-soulbound items to guild storage, gold to guild bank).
- Fixed low-level fight templates, hunter Auto Shot / Raptor Strike, and Pilgrim's Bounty turkeys.
- Added update check on `Start.cmd` in `guild-adventure-local`.

## v0.1.0 (2026-11-27)

- Initial public release of `guild-adventure-server` and `guild-adventure-local`.
