# Changelog

All notable changes to Guild Adventure are documented here.

## v0.3.3

Version 0.3.2 has a crash of the world server that this release fixes. Updating is recommended for everybody.

### Crash fix

- The server no longer crashes when a bot that is far behind its squad has a meeting point on a continent it has left since. This could happen on any server with squads that travel by ship or zeppelin.

### Orders

- **Order several...** on the **Roster** tab gives many bots the same order at once: Autopilot, Professions, Level in zone, Idle or Follow. **All shown** ticks what the search and the filter leave in the list. Bots on a dungeon run and bots with a dungeon, farm or follow order are left out unless you tick them yourself.

### Watching a bot

- The **Details** window of the control bar now shows what the bot does this moment, what it waits for and at which value it goes on, what it works towards, and its next planned steps. The quest log, the squad's list of names and the upkeep line are gone. It updates every two seconds while it is open.

### Preparing a raid

- **Prepare the guild** on the Dungeons tab: choose a raid and the number of runs, and the guild works out what it needs (elixirs, potions, scrolls, stones, oils, materials for enchantments, ammunition), gathers, buys and crafts what is missing, and keeps at it until everything is in the guild storage. The window shows what is ready, what is ordered and what nobody can make.
- Bots get enchantments for their shoulders (signets from Yojamba Isle, for coins of Zul'Gurub) and for head and legs (from Zanza the Restless at the end of a Zul'Gurub run), with what the guild storage holds.
- The default limits for buying are higher: recipes up to 10 gold (before 1), 50 gold per shopping trip (before 5) and 500 gold per day (before 50). The one-click installer writes them into its configuration when it updates; a server you set up by hand keeps the values of its own configuration file.
- Hunters stock 8000 rounds for a raid. They buy them while the guild prepares, and keep what is left afterwards. The setting is **... for a raid** under **Settings**, **Bot behaviour**, **Class specific** (`GuildAdventure.Ammo.HunterStockRaid`).
- Farm orders no longer look for materials on continents beyond the server's level cap.

### Raids

- Bots have tactics of their own for the bosses and the hard packs of the Temple of Ahn'Qiraj and of the level 60 Naxxramas. A test guild of 40 cleared both completely, four times each, without a death. Expect some tries to go wrong: many of its runs did.
- After a wipe a raid goes on from the last boss it defeated, not from the entrance.
- Before a hard boss everybody whose elixir or flask ends within 15 minutes drinks a new one from the guild storage. These are all bosses of Blackwing Lair, the Temple of Ahn'Qiraj and Naxxramas, and Majordomo Executus, Ragnaros, Onyxia, Hakkar and Ossirian.
- Some abilities of the level 60 Naxxramas do less damage than before, for example Hateful Strike, Frost Aura, Locust Swarm, Slime Spray and Poison Cloud.
- A raid no longer waits outside for its last few members. It goes in once its leader, all tanks and healers and 80 % of its members are ready. Bots that are still on a flight, in a fight or dead follow on their own, and bosses wait for them. Change the share under **Settings**, **Dungeon runs**; at 100 % the raid waits for everybody, as before.

### Professions

- Bots fish with the best fishing pole they can use. A pole above their Fishing skill no longer stops them from fishing, and a better pole in the bags replaces the one in hand between two casts. Thanks to lshestov ([#2](https://github.com/Shoro2/guild-adventure-server/pull/2)).

### Fixes

- A hunter that is nearly out of ammunition goes for new rounds again after three minutes when something interrupts its way to the vendor. Before, it waited half an hour and went on with an empty quiver.
- A bot that crafts travels across the sea when the vendor it needs is over there. Before, it could wait at the flight master for hours. The auction house no longer sells what the guild's open craft orders still need.
- Bots find the road out of Booty Bay through the tunnel again.
- A creature that stands beside its target no longer evades every attack and heals itself up because the path finder found no way over the last yard. This is a change of the core.
- A bot that a boss throws back flies like a player does: it stops at walls and lands on the floor below, and the fall can hurt it. Before, it could end up in another part of the cave. This is a change of the core.
- A stealthed creature that attacks from where it stands is now visible at once. Before, it could hit a character unseen for the whole fight in the open world. This is a change of the core.
- Melee characters and tanks no longer run from an enemy whose fire shield or disease cloud moves along with it, such as a Searing Infernal, Firemane dragonkin or Glutton in Razorfen Downs. They stay and fight. Ground effects and short area attacks are still avoided.
- In a five-player dungeon the tank leads the party up the stairs to enemies on a balcony. In the Emperor's room of Blackrock Depths the party turned back below the balcony, or fought everybody up there together with the Emperor.
- Squads leave the raid group after a raid. Before, their members stayed in it, joined the next raid's group without taking part and got no credit for the kills of their normal quests.
- The resurrection dialog closes by itself when the character you watch has been resurrected.
- Your chat no longer fills with whispers about what your bots equip and loot while you watch or play the leader of a group. They still answer what you tell them. **Settings**, **Bot behaviour**, **Guild chat** brings the reports back.
- When you play a member of a squad by hand, the squad keeps following its own leader. Before, the other bots took you for their leader many times a minute, whispered "Hi" or "Hello" each time and lost their combat setup for a moment. The same happened with a whole squad in your own party. A squad whose leader you no longer let follow you now leaves your party.
- The buttons of a running raid no longer cover its status text, and **While you were away**, the gear plan and **Details** no longer mix their text when they lie over each other.

### Updating

Update the server and the addon together, and restart the game client: the addon has new files that a `/reload` does not load. Source builds need the updated core patch. The databases are updated at the first start; back them up before.

## v0.3.2

### Watching and managing a raid

- Use **Watch tank** on an active raid to follow the lead tank in your own game client while the AI keeps playing. The addon shows the current target, boss progress, health, mana, deaths, wipes and recent epic drops. Closing the panel keeps Watch active.
- Use **View** in the roster to inspect another bot. You can follow a nearby bot with the camera when conditions allow.
- Stopping a raid now reports the final boss count. A wipe can regroup the raid at its last safe approach.

### Gear and loot

- Set separate gear plans for normal play and group roles. Pin individual slots, choose sets and reuse a plan across bots.
- Bots compare the wearable rewards of raid tokens before rolling. A matching gear plan takes priority, then the bot compares the upgrade for its current specialization. A winning bot exchanges one token immediately.
- Tanks evaluate defensive trinkets for their role and use them under pressure.

### Raids and combat

- Level 60 servers get 40-player versions of Onyxia's Lair and Naxxramas. Review the raid guide before entering with an existing group.
- Tanks face large packs during short retreats. Damage dealers wait for threat on each enemy. Bots avoid returning to dangerous ground while the effect lasts.
- Improved encounter handling in Molten Core, Zul'Gurub, both Ahn'Qiraj raids and Blackwing Lair. In Blackwing Lair the raid waits for Razorgore's gate, sends rogues to disarm devices and coordinates tank changes.
- Added optional server-side raid recordings and a local review tool. Recordings can include character names and positions. Keep them private.

### Travel, orders and dungeons

- Groups stay mounted when waiting for stragglers and catch up on foot during combat.
- Improved pulls around linked enemies, patrols and doorways. Fixed several dungeon stalls, including encounters in Dire Maul and Upper Blackrock Spire.
- Fixed competing stance and aura changes, crafting during travel, escort pacing, quest item limits and several routes through towers, tunnels and coastal terrain.

### Updating

The installer now loads the Windows PowerShell ZIP module explicitly so that a PowerShell 7 installation cannot interfere with extraction.

Update the server and addon together. Restart the game client to load the new addon files. Source builds require the updated core patch and the full set of playerbots patches. Back up your databases before updating.

## v0.3.1 (2026-12-16)

### Addon UI hotfix
- **Fixed Settings screen number and search inputs:** background UI refreshes in `v0.3.0` hid the active Settings subview before re-showing it, which immediately cleared keyboard focus in 3.3.5a and reverted typed numbers back to the server value. Settings (**Bot behaviour**, **Stat weights**) and **Report a Bug** context inputs now keep focus cleanly while typing across live updates, backed by new focus-preservation regression tests.

### Dungeons and raids
- **Encounter and room-clear fixes:** cleared post-wipe event-object deadlocks (such as Razorfen Downs *Tuten'kash* gong waves); triggered neutral-until-approached bosses (Zul'Farrak *Witch Doctor Zum'rah*); added LoS/doorway escape for Scarlet Monastery Library *Arcanist Doan* Detonation and improved ranged caster uptime in *Herod*'s arena; added Sunken Temple *Shade of Eranikus* room clear and Blackrock Depths *Emperor Dagran Thaurissan* throne-room clear; added Dire Maul West *Tendris Warpwood* formation room clear (7× *Ironbark Protector*); extended UBRS *Pyroguard Emberseer* altar wake-up grace while the group fights Incarcerators or the boss animates.
- **Safer group pulls, healers and pets:** prevented tank rescues and melee DPS switches from charging through unpulled trash packs (e.g. Scholomance *Chamber of Summoning*) and added doorway step-back for approaching patrols; fixed healer AoE spell parameter handling and tightened dungeon pet leash recovery.

### Questing, escorts and events
- **Escort and follower reliability:** tracked transforming escort NPCs by live GUID across template swaps (*Rescue From Jaedenar*); disabled oscillation breaks, out-of-combat roamer detours/pauses and away-walking rests during active escorts (*Chasing A-Me 01*, *Bodyguard for Hire*) with direct catch-up movement when follow stalls; fixed *A Little Help From My Friends* follower recovery after combat flees.
- **Scripted events, container quests and timed quests:** fixed same-tick event tracking on direct quest accepts (*Gerenzo's Orders*) and brawl event reset retries (*The Missing Diplomat*); added self-serve chest opening for spell-reagent combine quests (*Pamela's Doll*); added an authentic event plan for *Freedom for All Creatures* (Sprite Darter Cage Door) and Priest *Garments of the Light* heals; skipped cross-zone timed quests during passing pickups and capital sweeps (*A Meal Served Cold*); unlocked container-object camp quests (*The Forgotten Heirloom*); preserved same-continent completed grey quests while quest-log slots allow; fixed Cooking fire stand-off errors and unique-item loot loops.

### Navigation, flights and open-world stability
- **Hostile town avoidance and bypass roads:** scaled faction-guard reach and outer-gate detection (Camp Mojache, Hammerfall) and added curated navmesh bypass links in Feralas and Arathi Highlands, plus Searing Gorge broken-node cleanup and Slag Pit cave-overhang filtering.
- **Goblin Inns, cities, caves and islands:** added and deepened verified navmesh bridges (`ga_path_bridge.sql`) for Mudsprocket, Gadgetzan and Everlook Goblin Inns alongside endpoint reach checks; eliminated Stormwind Trade District/Canal bridge oscillation; fixed Booty Bay multi-level decks, underwater wreck-mob freezes, mining catch-up stuck counters, and squad level-gap follow stalls; added full-navmesh underground cave walkouts (e.g. Silithus Hive'Regal) before falling back to rescues; improved starter-zone capital flight reach and offshore-island cross-continent flights (Feathermoon Stronghold).
- **Storage log clarity:** BoP reputation turn-ins and raid set tokens deposited into Guild Storage now log clearly as reputation turn-ins / raid set tokens.

### Installer (`guild-adventure-local`)
- Updated `installer/release.json` for `v0.3.1`; preserves server defaults (`InstantFlightPaths = 0`, `AllFlightPaths = 0`, `PreventAFKLogout = 2`, `Playerbots.AltMaintenanceGlyphs = 0`), accounts, characters, databases and saved rates across updates.

## v0.3.0 (2026-12-13)

### Combat, fight profiles, pets and racials
- **56 Classic-60 fight templates:** rebuilt all 24 Solo, 4 Tank and 5 Healer templates for authentic level-60 spell sets and added **23 dedicated Group DPS templates** (with threat drops, party-safe AoE and zero solo fears/knockbacks/taunts), plus Death Knight **Dark Command** unlocked at level 57.
- **Fight profile engine and editor upgrades:** raised the condition limit to 8 per rule across 64 conditions, added **best cluster** targeting for group heals and ground AoEs, added **Interrupt own cast (emergency)** (`forceCast`) for urgent interrupts and saves, added automatic mid-cast overheal and resurrection cancellation, made profile **Tree** editable, expanded the spell catalog to all Cap-60 class/talent spells plus known racials and professions, made out-of-combat healer top-off heals editable in **Between fights**, and fixed Paladin **Exorcism** to cast only on *The Art of War* proc.
- **Centralized pet control (`Fight.PetControl`) and CC-break racials (`Fight.Racials`):** pet taunts (*Growl*, *Torment*, *Anguish*) stay ON solo and strictly OFF in dungeons and raids; pets use reactive interrupts, dispels, sacrifices and diet-aware feeding; Warlocks automatically swap to dungeon-safe demons with shard-safe Imp fallback; bots break hard CC with racials (*Will of the Forsaken*, *Every Man for Himself*, *Escape Artist*, *Stoneform*) and redirect target off enemy pets onto their owners.

### Dungeons, raids and Run Chronicle UI
- **Dungeon & Raid Run Chronicle and Loot UI:** switch to **History & Loot** on the **Dungeons** tab (or click **Log** on an active run) to inspect live and past runs — duration, hoverable roster, visual boss-kill timeline with split markers, dropped loot with full WoW item tooltips, Shift-click links, winner/roll vs. Guild Storage/disenchant/sold status and filters (*All*, *Won*, *Storage*, *Green+*), gross looted gold, trash count, and Deaths & Wipes with deadliest mobs and killing abilities.
- **Post-wipe rebuff hold and combat hazard mastery:** after deaths or a wipe, bots hold out-of-combat party and raid rebuffing until every member is alive and regrouped; fixed mid-fight combat-resurrections on fake-alive states (*Spirit of Redemption*, *Feign Death*, *Divine Intervention*, *Stealth*, *Invisibility*); added multi-hazard AoE avoidance with 2.5 s pulsing-AoE memory and generic tank boss-drag onto clear floor; upgraded multi-healer spacing, priority dispels, group-pull safety intercepts, and **Pull heal below** (`30–100%`).
- **Raid and dungeon encounters:** fixed Molten Core Majordomo Executus boss credit, Ragnaros event summon, and Baron Geddon; fixed UBRS Rend wait and Dire Maul Tribute; added BWL raid-prep teleport hold so members stop chaining flights/ships once a raid starts; added Blackfathom Deeps 4-brazier wave event, Deadmines Sneed detection, proactive Mage conjured water sharing, smarter group-leader priority, and cleared stale open-world backtrack trails on dungeon/squad entry so healers drink reliably.

### Permanent guild storage, stat weights and authentic bot glyphs
- **Permanent guild storage and per-bot access:** retired the *Material Haulers* perk (automatically refunding spent guild points or gold on startup) so guild storage is permanently unlocked from the start; added **Access to the guild storage** (`Storage.Access`) per guild or per bot.
- **Dedicated Set tokens category and expanded Reputation turn-ins:** added a **Set tokens** storage category for Zul'Gurub, Ahn'Qiraj, Naxxramas and Tier 4–10 raid tokens alongside expanded **Reputation turn-ins** (ZG coins and Hakkari bijous, Qiraji insignias/artifacts, Argent Dawn), stored automatically for bots and fresh leader loot alike.
- **Configurable Gear Stat-Weights UI:** adjust 19 gear stats per class, specialization and leveling/cap-60 phase under **Settings > Stat weights** or per bot under **Bot detail > Behaviour > Stat weights**; changes apply immediately across loot rolls, storage upgrades, vendor buys and equipping, paired with `mod-playerbots` patch `0012` for cloaks and On-Equip-only spell-power gear.
- **Authentic Classic-60 bot glyphs (`Professions.Glyphs`):** Scribes run 20-hour *Minor Inscription Research*, mill herbs and craft Classic-60 Major and Minor glyphs into the **Glyphs** storage category; bots withdraw glyphs above reserves and socket them with real 5-second casts as slots unlock at levels 15, 30 and 50 (including Dual-Spec dungeon roles). Fixed level-60 Inscription leveling stalls and same-continent cross-region vendor trips (e.g. Kalimdor mainland to Darnassus for parchment).

### Farm orders and professions
- **Expanded Farm Orders:** open-world farm orders now cover patrolling creatures (such as Devilsaurs), pool-aware spawns, **gathering nodes** (mining veins and herbs with by-products), **fishing schools** and open water (despawning fished-out schools cleanly), and **openable containers** (clams and fished trunks), with explicit source overrides (*Mobs*, *Nodes*, *Fish*, *Vendor*, *Dungeon*), strict profession-skill checks (never auto-teaching professions), and visible worker/status notes.
- **Hunter ammunition and provisions:** added a **Class specific** settings category with configurable Hunter ammunition mode, and honored the guild leader's food/drink setting over bag caps.

### Questing, navigation, survival and stability
- **Auto-accept shared quests (`Quests.AutoAcceptShared`):** bots automatically accept shared group quests cleanly without leaving dialogue locks.
- **Stability and performance (`mod-playerbots` patches `0010`–`0013`):** added packet-action bounds guards preventing malformed-packet crashes, free group buffs without reagents, short item-push packet handling, and an urgency-weighted turn scheduler for smoother server ticks.
- **Open-world combat, questing and pathing hardening:** calibrated pull risk and mana-cost learning, added indoor cave Z/LOS separation, ranged careful-pull openers and melee cave-slope reach fallback, guarded quest-summon wave fights against instant fleeing, added Resurrection Sickness safe-inn holds, stitched multi-floor spiral-ramp seams (`ga_path_bridge.sql`), fixed river-loop rerouting, closed escort idle-patrol loops and hub-crafting escort interruptions, fixed cave-ledge quest-object oscillation, added active ward-defense peeling and dead-ward detection for defense quests, fixed unreachable elevated-target pull loops, and respected Timbermaw Hold and other reputation-faction standings.

### Installer (`guild-adventure-local`)
- Updated `installer/release.json` for `v0.3.0` and set `Playerbots.AltMaintenanceGlyphs = 0` so bots use the module's authentic guild-crafted glyphs.
- Preserves server defaults `InstantFlightPaths = 0`, `AllFlightPaths = 0`, `PreventAFKLogout = 2` and saved rates across updates.

## v0.2.3 (2026-12-04)

### Travel and pathing
- **Smarter way finding:** a blocked road is checked against the navmesh before it is cut, and a walk with no road asks the whole navmesh before it gives up, so bots find their way where they used to stand still or turn back.
- **Out of tight spots:** bots walk out from under the Undercity's lifts and off cave floors instead of waiting for a rescue; cave routes hold until the target.
- **Timbermaw Hold tunnel:** walkable again, so Moonglade and Winterspring reach Felwood on foot.
- **Lifts:** any two stops of one lift are one ride, and a passenger stays on at a stop no walk leads from.
- **Booty Bay:** bots reach Gringer's deck and the town end of the land tunnel; a navmesh crossing is only used when the way goes on from its landing.
- **No walking into walls:** the last stretch of a path is refused when it runs through a wall or ends in a pocket of the navmesh; Blink never lands on ground without navmesh.
- **Teleporters and portals:** no teleporter into a room a walk already leads into; a walk to a portal looks for a flight first.
- **Ships and Hearthstone:** the landing spot is moved off a docked ship's hull (no endless shore-leave loop), the Hearthstone is not bound at an errand's quest ender but where the walk leaves the inn (Mudsprocket, Gadgetzan, Everlook), and a zone set aside for its creatures stays set aside across a Hearthstone trip.
- **Lone patrols:** a creature that walks a long round alone is avoided where it is, not along its whole route.

### Questing
- **Gated kills and special items:** kills that only give credit beside a planted totem, items that work only in certain areas, and spawns with their own credit script are handled; a kill objective without credit in ten fights rests half an hour.
- **What objects summon:** objects a quest item puts down are judged by what they summon, and no second one is used while one stands.
- **Shapeshift forms:** a quest item or helpful spell first leaves a form it cannot be used in.
- **Under water and sub-quests:** bots dive to objectives under water, and a sub-quest's spot only counts as reached with a real walk there.
- **Content within the level cap:** no quests, errands or vendors beyond the level cap's content.
- **Reputation and cloth quests:** neither taken nor worked by AI-played characters, and dropped from the log (`Quests.SkipReputation`).
- **Repeatable gathering quests:** bots no longer crowd one spawn; at most `Quests.RepeatableWorkers` of a zone work one repeatable quest.
- **Zone choice:** a zone with quests already in the log only wins when it is not much farther than the best other zone (`Quests.ActiveZoneWeight`).
- **Rewards that do not fit:** a hand-in whose reward does not fit makes the bot clear its bags, say so, and visit a vendor first.
- **Fewer loops:** quests with no way to their spots rest an hour, a cautious or grey retry rests a quarter of an hour, three greetings without progress rest the quest, and escorts walk after the NPC instead of following it off the ground.
- **Quest partners:** never paired while flying, sailing or travelling; a blocked meeting walk is fetched by the leader.

### Combat
- **Pull check:** crowds of four or more are judged like a spot's camp, and a fight won at 15 % health or with a potion counts as a struggle.
- **Targets:** ordinary civilian beasts (such as goretusks) are fought, service NPCs stay bystanders, and creatures other players took or that drop a needed key are left alone by the target nudge.
- **Fight profiles:** a rule's spell waits until the bot can pay for it (no Battle Shout spam without rage).

### Professions, farming and storage
- **Gathering by colour and distance:** gathering rounds go by colour band and distance; an orange node is only chosen when it is at most `Professions.GatherBandFactor` times as far as the nearest yellow one, and a gathering catch-up rides.
- **Supply orders follow real demand:** the guild's farm orders follow a need tree of the guild's own craft orders.
- **Guild farm orders:** workers are picked by the way to a source, levelling bots only within `Farm.GuildLevellingReach`; a worker that keeps failing gives the order back (`Farm.GuildGiveBackFailures`); poor grounds and very rare drops are skipped (`Farm.PoorGroundShare`, `Farm.MinDropChance`).
- **Worn storage gear:** soulbound gear that came out of the guild storage and was worn is sold or disenchanted like other worn gear (`LootFilter.WornStorageGear`).

### Dungeons
- **Group play:** the tank walks the dungeon's way to a creature that attacks a member out of its sight, and a fight in which nothing happens no longer holds the group.
- **Event objects:** the object phase of a sleeping boss continues wherever the walk to the object leads (Sunken Temple).
- **Corrosion Prevention:** oozes are zapped from 15 yards on the line from the power core, and a channel without credit is tried again once.

### Installer (`guild-adventure-local`)
- Updated `installer/release.json` for `v0.2.3`; installer defaults and saved rates are preserved.

## v0.2.2 (2026-12-02)

### Non-English client locale support
- **Non-`enUS` DBC support (`mod-playerbots` patch `0009` + module `DbcText`):** clients extracted from `deDE`, `frFR`, `esES`, `ruRU`, `zhCN` and other non-`enUS` 3.3.5a locales now resolve spells, auras, dispels, conjures, fight profiles, quest items and professions cleanly without missing entries or empty names, with zero overhead on `enUS`.

### Travel, flight paths, swimming and Hearthstone
- **Proactive flight-master discovery and Shared Maps:** travelling bots detour up to 250 yards to learn nearby unknown flight masters (and followers learn nearby flight masters passively), sharing newly discovered paths guild-wide when **Shared Maps** is unlocked.
- **Realistic flight-vs-ride costing and stale-zone guard:** flight-vs-overland travel now prices riding speed accurately door-to-door, caps same-zone departure walks at 2,400 yards, and re-checks empty or out-levelled target zones before boarding a cross-zone flight.
- **Authentic 10-second Hearthstone cast and cooldown display:** bots now dismount and cast the real 10-second Hearthstone spell (interrupted cleanly if attacked in combat) and sync the 60-minute cooldown straight to the client bag/action-bar display.
- **Smoother backtracking, shore mounting and fatigue-safe swimming:** `StepTrailOut` chains navmesh-verified lookahead splines continuously without stop-and-go pauses between breadcrumbs; `StepSwim` mounts up for dry-land approaches (`>= 45 yd`) to the coast, avoids open-sea fatigue water (`MAP_LIQUID_TYPE_DARK_WATER`), and chooses the nearest bot-facing shore landing; added city canal bridge links (`ga_path_bridge.sql`).
- **Reputation-aware NPC and mob checks:** `WorldIndex::IsFriendlyFaction` and `IsAttackableFaction` now honor per-player reputation standing and forced reactions so bots skip Unfriendly/Hostile/Hated neutral-template factions (such as Timbermaw Hold vendors, Bloodsail Buccaneers, or Gelkis/Magram clans) until reaching Neutral.

### Questing, combat and professions
- **Quest hardening:** bots now defend friendly summoned quest wards, abandon unrecoverable quest interactions cleanly, keep distant-zone active quests counted accurately, honor transit piers (*Rut'theran Village*, *Sardor Isle*) without false sea cooldowns, and price capital quest pickups along real road distance.
- **Smoother default levelling (`Risk.Enable`):** *Careful quest and grind spots* now defaults to **OFF** for brisk levelling and activates automatically for individual bots that start struggling or die repeatedly.
- **Combat and class fixes:** fixed level 16+ Hunter Auto Shot deadzone paralysis, added level 1–9 default fight profile rules and solo healer mana fillers (`ga_fight_template.sql`), improved multi-mob flee/potion/add evaluation, and fixed melee combat stalls.
- **Gathering and ammo upkeep:** gatherers prefer dry-land nodes over submerged ones, squad members pause following while their leader catches up on gathering, cliff fishing spots validate real path length, and the ammo vendor guard no longer blocks quest or recipe purchases.

### Dungeons and group play
- **Boss mechanics and healer positioning:** added boss Whirlwind avoidance (Herod, Bloodlord Mandokir) with wall-escape fallback and generic healer step-back during boss fights (`< 10 -> 18 yd`).
- **Wave-event reliability:** object-triggered dungeon events (such as the Razorfen Downs gong) now clear reachable surrounding courtyard trash before ringing the gong, delegate pulls to Tank/DPS so healer leaders never stall when healer DPS is off, and actively hunt orphaned wave adds after wipes.
- **Dungeon pathing and prep:** paused dungeon prep gather timeouts while a member is in flight, plus pathing, multi-level room-clear, stair, and boss-interaction fixes across Deadmines, Wailing Caverns, Shadowfang Keep, Blackfathom Deeps, Stormwind Stockade, Razorfen Kraul, Gnomeregan, Scarlet Monastery, and Razorfen Downs.

### Addon and UI
- **Bug Reporter form reset:** submitting a bug report now clears the form and saved draft cleanly so reopening starts fresh, while unsent drafts remain preserved if you close without submitting.
- **Resilient addon transport and polish:** `Transport.lua` now drains queues using `GetTime()` so monitor sleep or D3D9 pauses no longer stall addon communication; Bug Reporter auto-fetches the dungeon list; layout and text polish across ControlBar, Roster, Overview, Perks, Storage, and AwaySummary.

### Installer (`guild-adventure-local`)
- Updated `installer/release.json` for `v0.2.2` while preserving server defaults `InstantFlightPaths = 0`, `AllFlightPaths = 0`, `PreventAFKLogout = 2` and `GuildAdventure.BugReport.ScreenshotsDir`.
- Hardened local MySQL shutdown (`Stop-GaDatabase` waits for `mysqld.exe` exit so `ibdata1` is released before rapid restarts) and scoped stale-MySQL cleanup strictly to the installation's own `my.ini`.

## v0.2.1 (2026-12-01)

### In-game bug reporter and UI improvements
- **In-game Bug Reporter (`Report a Bug` / `/ga bug`):** draggable button beside the control bar and key binding that freezes a live telemetry snapshot (character, squad/dungeon peers, target, orders, navmesh, gear, quest log), slices recent or past-day server logs and recorded bot incidents into one redacted `.zip` archive in `bugreports/`, and shows a copyable file path.
- **Optional screenshot capture and packing:** added an **Include screenshot** checkbox at the bottom of the bug-report dialog (on by default when auto-screenshot is enabled in **Settings > Addon**). Checked reports pack the screenshot directly into the `.zip` (`GuildAdventure.BugReport.ScreenshotsDir`); unchecking omits and deletes the newly taken screenshot on submit or cancel; turning auto-screenshot off takes no screenshot at all.
- **Guild perks reset:** added a **Reset perks** button on the **Perks** tab to refund spent guild perk points.
- **Events & Attention clear buttons and safe window resize:** added right-aligned **Clear** buttons to both the Overview Events and Attention lists, and clamped main window resizing inside the screen so the bottom tabs and resize grip stay reachable.

### Questing, dungeon quests and crafting
- **Expanded 1–60 quest coverage and `DUNGEON_QUESTS` order (mod-playerbots patch 0008):** added the **Dungeon quests** order to gather open-world prequests and dungeon quests for an instance before a run (advancing the order queue or returning to Autopilot), enabled open-world group/elite quests (up to 5 players) via `QuestPartners`, protected dungeon/raid and permanent class/profession quests from log cleanup, and auto-queued affordable crafted quest items as Guild Craft Orders.
- **Quest edge-case fixes:** repeatable writs and reputation turn-ins now run only once in Auto/Quest mode; bots check unique quest rewards before picking up quests, support death-summon gossip credits, step inside small `GAMEOBJECT_TYPE_SPELL_FOCUS` radii (2–5 yd, e.g. *Red Snapper - Very Tasty!*), route local-portal errands and flights (e.g. Stormwind Wizard's Sanctum) through teleporter entrances first, only block NPC quests once the bot actually reached the NPC's floor (`OtherLevelYards` 6 yd), and block unplayable scripted quests (*Plagued Lands* 2118, *Kodo Roundup* 5561, *The Battle of Darrowshire* 5721, *The Kessel Run* 9663).
- **Gathering filters and crafting fixes:** added guild/bot settings to skip indoor/cave gathering nodes and skip grey nodes; `CraftService` now checks bag space (with a bag sweep fallback), drops Druid/Ghost Wolf shapeshift before each craft cast, skips repeatable craft orders, and avoids rapid 1 Hz smelting retries.

### Travel, pathing, caves and dungeons
- **Travel mob detour:** travelling bots now steer around hostile creatures on their path instead of pulling them (enabled by default while mounted; optional setting for on-foot travel as well).
- **Proactive travel mounting with 20-yd lookahead:** bots promptly mount up for outdoor travel (`>= 45 yd`) unless the next 20 yards along the route enter a building/cave, deep water or hostile aggro range, and `WalkTo` no longer interrupts active mount casts.
- **Cave and under-map floor prevention and recovery:** tightened `StandsOnNavmesh` 3D/Z proximity so overhead cave floors no longer mask under-floor clips, lifted stranded under-floor bots onto the walkable cave/WMO floor `1–18 yd` directly above before falling back to open-world terrain, lowered the under-floor threshold, and refused cave under-floor drops in `GroundGuard` and `FightEscape`.
- **Roamer wait-loop breaker and cleanup:** lingering roamers (such as Stitches) no longer trap bots indefinitely — lingering detection switches objectives or routes around them, and dead or despawned roamers are cleared immediately once their grid is loaded.
- **Dungeon stair pathing fixes:** fixed stair pacing loops in `ViaDungeonPath` (e.g. Shadowfang Keep), excluded cross-floor room mobs from way-blocker checks, and refused timed-out blockers.
- **Guild Attention stuck false-positives:** cleared stale `stuckSince` timers on task arrival, transport phase transitions and Deeprun Tram crossings, and suppressed stalled alerts while bots are dead, flying, on a transport, waiting for a lift/roamer or actively working at their spot.

### Watch mode, control swap, flights and auto-equip
- **Flight path preservation and Take over on landing:** logout, shutdown and AI handoffs preserve active taxi flights and safely recover mid-air logins; clicking **Take over** while watching a flying character shows *"Taking over when the flight lands..."* (with **Cancel**) and hands back control automatically on landing.
- **Watch-on-login sync, logout handoff and root desync fixes (mod-playerbots patch 0007):** delayed auto watch mode until exit from the loading screen, cleared 20-second logout countdown sit/root/stun flags on AI handoff, restricted synthetic root/unroot and knockback updates to headless bots, added periodic `ClearStaleRoot`, and skipped `OwnStep` splines while rooted.
- **Weapon, off-hand and trinket auto-equip fixes (mod-playerbots patch 0006):** eliminated phantom equip whispers and swap loops (in combat, under 2H weapons, unique-equipped items and profession tools), compared 2H weapons against combined main-hand + off-hand value, and enforced `EquipUpgradeThreshold` on jewelry, trinkets and off-hands.

### Installer (`guild-adventure-local`)
- Automatically configures `GuildAdventure.BugReport.ScreenshotsDir` to `<Client>/Screenshots` so local bug reports pack screenshots straight into the `.zip` archive.
- Preserves server defaults `InstantFlightPaths = 0`, `AllFlightPaths = 0` and `PreventAFKLogout = 2`.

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
