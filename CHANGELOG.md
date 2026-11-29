# Changelog

All notable changes to Guild Adventure are documented here.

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
