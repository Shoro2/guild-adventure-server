# The window

Everything you manage is in one window. Open and close it with `/ga`, the minimap button or a key binding. It can be
moved, resized (clamped to the screen so the bottom tabs and resize grip stay reachable) and scaled (Settings, Addon).
Features your guild has not unlocked yet are greyed out and say what unlocks them.

## Tabs

| Tab | What you do there |
|---|---|
| **Overview** | Your guild at a glance: renown and its bar, bot slots, offline window, guild bank, the next unlocks, the latest events (with a **Clear** button), the **Attention** inbox (bots that are stuck, have blocked quests, stalled farms, low durability or under-levelled gear, with quick action buttons and a **Clear** button) and **Daily bounties** (three daily zone contracts with **Send bot** and **Reroll**). The **leader panel** gives your own character an order (see [Orders](orders.md#your-leader)) |
| **Roster** | All bots in a sortable, searchable table: name, level, gear level (iLvl), dungeon role, the two primary professions with their skill, zone, order, state and experience. **Play** takes a bot over. Free slots and the next slot step are listed at the end. Click a row for the bot's details |
| **Recruitment** | Recruit a bot into a free slot ([Getting started](getting-started.md#your-first-bots)) |
| **Progression** | The renown track and every unlock with what it needs; **Buy** for unlocks that cost gold ([Progression](progression.md)) |
| **Achievements** | The guild's tiered achievements: every series with its value, the next tier and its reward |
| **Perks** | Guild points and the perks they buy for every member of the guild |
| **Storage** | The guild storage, the loot filter, recent loot, craft orders and the shopping list ([Storage and gold](storage-and-gold.md)) |
| **Dungeons** | The dungeon run window: send a group or a raid into an instance and follow its runs; **Prepare the guild** has it gather and craft for a raid ([Dungeons and raids](dungeons-and-raids.md)) |
| **Map** | Not built yet; it stays locked |
| **Settings** | **Bot behaviour** (how your bots behave, [Bot behaviour](bot-behaviour.md)) and **Addon** (scale, minimap button, chat output, the away popup, the connection) |

### Roster tips

- Click a column title to sort by it. The search box finds names, zones, orders, professions and roles ("mining",
  "tank").
- The gear level turns yellow when it lies three levels below the bot's level and red at eight.
- The role is bright when you gave the bot a dungeon role, grey when it only comes from its levelling talents.
- A benched bot shows the values of when it was last seen, in grey.
- **Order several...** gives many bots the same order at once: tick them in the list, or **All shown** for everything the
  search and the state filter leave ("mining"), choose the order and press **Give order**
  ([Orders](orders.md#one-order-for-several-bots)).

## The bot's details

Click a bot on the roster (your guild leader is its first row and has the same details, without Bench and Dismiss).
The header shows its "why" line and the buttons **Take control**, **Bench** /
**Activate** (a benched bot logs out and keeps its slot) and **Dismiss** (see below). The sub-tabs:

| Sub-tab | What you do there |
|---|---|
| **Orders** | Give the bot an order, manage its **order queue** (up to five queued orders with optional timeouts), set its squad, its autopilot limits, the dungeon it leads or the item it farms ([Orders](orders.md)) |
| **Professions** | Its profession plan: two primary professions with a target rank, the secondary ones, its skill bars and which professions the guild already covers ([Professions](professions.md)) |
| **Crafting** | Its recipes and how often its bags and the guild storage allow each; **Craft** makes them now |
| **Character** | Its gear, gear level, readiness for the dungeons in its reach, its wand if it is a caster |
| **Talents** | The talent template it plays by ([Talents, roles and combat](talents-roles-combat.md)) |
| **Combat** | Its fight profiles and the fight profile editor |
| **Dungeon role** | Tank, healer or none, the talents for the role, its dungeon set and role store |
| **Behaviour** | Its own values of the bot settings, where they differ from the guild's |

### Dismissing a bot

**Dismiss** in the bot's header lets a bot go for good, to free its slot for another recruit. You are asked first and
have to type the bot's name. Then:

- everything it carries that is not soulbound goes into the guild storage (its bags, its bank, its dungeon set's role
  store; worn and soulbound pieces and quest items go with it),
- its gold goes into the guild bank,
- the character is deleted, and its slot is free at once,
- your renown, unlocks, guild achievements and perks stay: they belong to the guild.

**This cannot be undone.** A benched bot logs in for a moment to hand its things over. You cannot dismiss the bot you
play right now or one on a dungeon run. In chat, `.ga bot dismiss <name> confirm` does the same (GM accounts).

## The control bar

While you play a bot, a bar at the top of the screen shows "Playing: *bot*" and the bot's "why" line, with:

- **Return to leader** and a quick switch to another bot;
- **Watch / Take over**: let the AI play the bot while you watch, or take the controls back
  ([Taking control](taking-control.md#watch-mode));
- **Assist**: you move and pick the target, the AI casts ([Taking control](taking-control.md#rotation-assist));
- **Details**: a window that says what is going on, updated every two seconds while it is open:
  - **Now**: what the bot does this moment, and what it waits for with the value that ends the wait ("Mira drinks: mana 40%,
    goes on at 95%"). For a member of a squad or a dungeon group also what its leader does.
  - **Goal**: what this is for and how far it is: the quest with its open objectives, the dungeon run with its bosses, the
    order.
  - **Next**: the planned steps in their order, such as the next pull, the next bosses, a flight, or where a quest is handed
    in. A grey line says what the bot has not decided yet. The plan can change after every step.

## Reporting a bug

A small **Report a Bug** button sits permanently at the top of your screen beside the control bar (you can drag it,
hide it under **Settings → Addon**, or open the dialog anytime with `/ga bug` or a key binding).

- Clicking **Report a Bug** immediately freezes a live snapshot of your character, bots, target and active dungeon run,
  and (unless disabled in **Settings → Addon**) takes an automatic screenshot before the dialog opens.
- Pick a **Category** and **Subcategory**, choose **Happening right now** (attaches the frozen live snapshot and the
  last 10 minutes of server logs) or **In the past** (pick a date, optional time window and optional recorded bot
  incident), write a short description (plus optional expected behavior, frequency and tags) and choose whether to
  **Include screenshot** at the bottom of the form (checked by default when auto-screenshot is enabled; unchecking it
  omits and deletes the newly captured screenshot on save or close, and turning off auto-screenshot in Settings skips
  taking one altogether).
- Click **Save Bug Report**: the server bundles everything — a readable `SUMMARY.md`, full telemetry (`report.json`),
  sliced server logs and (when included on a local install) the screenshot — into one compressed `.zip` file in your
  `bugreports/` folder (with personal paths stripped), shows the copyable file path so you can send it straight to the
  developer, and clears the form and saved draft cleanly for the next report (unsent drafts are kept if you close the
  dialog without saving).

## While you were away

After you log in, a window lists what your guild did while you were offline: levels, quests, deaths, zone changes,
renown and unlocks. The **Overview** tab opens it again.

## Slash commands

| Command | What it does |
|---|---|
| `/ga` | Open or close the window |
| `/ga roster`, `/ga overview`, `/ga recruit`, `/ga progression`, `/ga settings` | Open that tab |
| `/ga watch [on\|off]` | Watch mode on, off, or toggled |
| `/ga assist [on\|off]` | Rotation assist on, off, or toggled |
| `/ga bug` | Open the in-game bug reporter |
| `/ga reconnect` | Ask the server again when the window says it has no connection |
| `/ga mock on` / `/ga mock off` | A demo with a simulated server, to look around without one |

Key bindings (Key Bindings, section "Guild Adventure"): open the window, open the roster, return to your leader, watch
mode, rotation assist, open the bug reporter.

Chat commands that start with `.ga` are for the server's game masters; they are listed in the technical
documentation.
