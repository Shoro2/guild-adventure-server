# Technical documentation

How Guild Adventure works inside, system by system: for people who run the server or read the code. The code is the last
word where a document and the code differ.

**Playing the game?** The [player guide](../guide/README.md) explains every feature from the player's side: the window,
orders, taking control, progression, storage and gold, professions, talents and fight profiles, dungeons and raids.

| File | Content |
|---|---|
| [`server-setup.md`](server-setup.md) | Setting up, building and running the server on Windows, extracting the server data from your own client, ports, updating |
| [`../docker/README.md`](../docker/README.md) | The server with Docker Compose |
| [`core-patches.md`](core-patches.md) | Every change to the AzerothCore core and to mod-playerbots: files, reason, how the module uses it |
| [`guild-management.md`](guild-management.md) | The adventure guild: founding, bot accounts, recruitment, renown and unlocks, the offline window, achievements, perks, commands |
| [`orders.md`](orders.md) | What the bots do: the orders, the quest planner, travel, professions, upkeep, risk, fights, squads, quest partners, dungeon and raid runs |
| [`take-control.md`](take-control.md) | Playing a guild bot yourself without either character leaving the world; watch mode |
| [`storage.md`](storage.md) | The guild storage, the loot filter, auto loot, crafting from the storage, the guild bank and tax, the shopping list |
| [`bot-settings.md`](bot-settings.md) | Bot behaviour settings the guild leader changes in game |
| [`specs.md`](specs.md) | Talent templates and how bots spend their talent points |
| [`dungeon-roles.md`](dungeon-roles.md) | Tank and healer roles, the dungeon set a bot collects, the change at a dungeon's entrance |
| [`fight-profiles.md`](fight-profiles.md) | Fight profiles: the bots' rotations as profiles the guild leader reads and edits in game |
| [`raid-telemetry.md`](raid-telemetry.md) | Recording a raid pull and reviewing it |
| [`protocol.md`](protocol.md) | The `GADV` protocol between the addon and the module |
| [`protocol-vectors.txt`](protocol-vectors.txt) | Test data for the protocol codec, read by the addon tests and `tools\test-gadv-codec.ps1` |
| [`performance.md`](performance.md) | Server performance with many bots: profiles, findings, optimisations, capacity tests |
| [`quest-item-gaps.md`](quest-item-gaps.md) | Quest items of levelling quests that have no source the planner knows |

More: [`../addon/README.md`](../addon/README.md) (addon), [`../tools/README.md`](../tools/README.md) (scripts),
[`../modules/mod-guild-adventure/README.md`](../modules/mod-guild-adventure/README.md) (module).

## Notes for readers

- Test logs, plans and open points are kept in the developers' internal documentation. Section numbers can therefore have
  gaps, and a comment in the code can cite a section that is not here.
- **The design log** and decision ids (`§7`, `DQ9`, `WG1`) in the code and in the READMEs refer to that internal
  documentation. The documents here say what was built and why.
- **Evidence tiers** in comments: `T0` = written, not compiled or run; `T1` = compiles (or the addon loads without Lua
  errors); `T2` = seen working in the world on a test server.
- **The owner** is the player who leads the guild; where a text tells how a rule came about, it is the project's author
  on his test server. `<bot>` stands for a character's name in a log line.
