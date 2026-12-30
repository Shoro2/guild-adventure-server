# Orders

Every bot has exactly one order: what it is doing right now. You give it in the bot's **Orders** sub-tab (choose the
order, set its options, **Apply order**). New recruits start on the **Autopilot**. The bot's "why" line on the roster and
in its header says what the order makes it do at the moment.

## The orders

| Order | What the bot does |
|---|---|
| **Autopilot** | Plans its own next step: picks the best zone for its level, quests, grinds when no quest is left, visits vendors and trainers, follows its profession plan. The default, and the best order for levelling |
| **Level in zone** | Travels to the zone you pick and levels there with quests and grinding. The zone list marks which zones fit the bot's level. With **auto-advance** it moves on by itself once it has out-levelled the zone |
| **Idle** | Goes to a safe spot (an inn) and stays there |
| **Follow** | Follows the character you are playing and joins your party, like a companion |
| **Professions** | The profession mode: works on the professions of its plan until they reach their targets, then goes back to the Autopilot ([Professions](professions.md#the-profession-mode)) |
| **Dungeon** | Leads its squad into a dungeon and from boss to boss. The **Dungeons** tab does the same with more choices ([Dungeons and raids](dungeons-and-raids.md)) |
| **Dungeon quests** | Collects open-world prequests and dungeon quests for a chosen instance before a run, then advances the order queue or returns to the Autopilot |
| **Farm item** | Farms one item for the guild storage (see below) |

Orders shown greyed out (Grind, Quest, Gather, Train, Vendor) are not available yet.

## One order for several bots

On the **Roster** tab, **Order several...** puts a check box in front of every bot. Tick the bots (a click on the row does
it too), choose Autopilot, Professions, Level in zone, Idle or Follow in the bar below the list and press **Give order**.
**All shown** ticks every bot the search and the state filter leave in the list.

- A new order ends the old one. Bots on a dungeon run, on a dungeon, dungeon quests or farm order, and bots that follow
  you are therefore left out by **All shown**. Tick one by hand to take it along; the bar warns you first.
- A bot that already has the order is skipped, so its work is not interrupted.
- The orders go out one bot after the other, and **Stop** ends the rest. A line at the end says how many bots got the order;
  a bot that did not get it keeps its tick.
- Autopilot limits, the order queue and the profession plan of each bot stay as they are. Your guild leader is not part of it.
- **Professions** takes a bot out of its squad and works on all professions of its plan, then it goes back to the Autopilot.

## The Autopilot

A bot on the Autopilot:

- **chooses its zone** by its level and the quests it can take there, and moves on when the zone runs dry or it has
  out-levelled it;
- **quests**: takes the quests of the givers it meets, works their objectives (killing, collecting, using items and
  objects, escorts and quest events), hands them in, and leaves alone quests it cannot finish;
- **grinds** when no quest for its level is left nearby, on creatures of about its level or a little below;
- **travels** like a player: on foot along paved roads and city bridges, mounted up to the shoreline before swimming,
  by flight path (proactively detouring to discover nearby unknown flight masters as it passes through zones), ship,
  zeppelin, portal and Deeprun Tram (between Stormwind and Ironforge when no flight path is known), and by casting its
  10-second Hearthstone when far from home; it makes the inn of a hub it hands quests in at its home;
- **looks after itself**: rests and eats and drinks between fights, sells and repairs at a hub after handing in quests
  (or at once when its bags are full or its gear is breaking), buys food and drink from level 8, takes better gear and
  consumables out of the guild storage;
- **learns** the spells its class trainer would teach it on every level-up, where it stands, for free; weapon skills,
  riding at 20 and an epic mount at 40 come by themselves too;
- **is careful**: it avoids places and camps that are too much for it, leaves fights it would lose, and remembers where
  it died.

**Autopilot limits** (unlocked at renown level 3) keep a bot below a level cap or on one continent.

**At level 60** a bot does its remaining quests, then goes into the profession mode until both primary professions of
its plan reach their target (300 if you set none), and after that grinds creatures of level 50 to 60. It looks at its
professions again every half hour.

## Order queue

Each bot can hold a queue of up to **five** follow-up orders in its **Orders** sub-tab, each with an optional timeout in
minutes.

- Add the current order choice to the queue instead of replacing what the bot is doing right now.
- When the active order finishes (for example a zone is out-levelled, a farm stock is reached, professions hit their
  target or a dungeon run ends) or its timeout expires, the bot automatically promotes the next queued step.
- **Skip** moves to the next queued order at once; individual steps can be removed or the whole queue cleared.

## Farm item

You can farm items either on one bot (in the bot's **Orders** sub-tab) or as a **guild-wide farm order** (in the
**Storage** tab's **Farm orders** view, or via the inline **Farm** / **Buy** buttons on storage items and recipes):

- **Sources:** open-world farm orders automatically cover **creatures & elites** (including **skinning** and patrolling
  creatures hunted along their patrol paths), **gathering nodes** (mining veins and herbs, including by-products like
  *Arcane Crystal*), **fishing** (schools of fish first, then open water), and **openable containers** (clams and fished
  trunks, opened automatically). When an item has several open-world sources, you can let bots pick the best rate
  automatically or lock the order to **Mobs only**, **Ore veins / Herbs only**, **Fishing only**, **Vendor** (routes
  the nearest bot or uses the Shopping list with live vendor stock caps), or **Dungeon** (targeted dungeon item runs
  that exit and reset automatically once the target drops or all sources in the instance are cleared).
- **Professions are never auto-taught for farm orders:** a mining vein, herb, or fishing water only counts for a bot
  that already has the profession and required skill. If no free bot has the skill, the order's status note tells you
  which profession and skill are missing.
- **Low-yield sources:** creatures with a drop chance below **Farm.MinDropChance** (default 1 %) are ignored whenever a
  better source exists. Items whose only sources are rare drops stay selectable and are marked as *low yield*.
- **Multiple orders:** you can run several concurrent guild farm orders, even for the same item, each with its own
  persisted progress toward its target count.
- **Target stock:** when the target count is reached, the order finishes and the bot returns to its previous order or
  the Autopilot. Setting 0 farms continuously.

When nothing provides the item within a bot's reach, you get a `FARM` event that says why, and the bot waits at an inn.

A guild farm order picks the bots with the best expected hourly yield first, prefers nearby sources and bots that are
not levelling (a levelling bot is only taken for a source near it), and spreads multiple gatherers or fishers apart. A
bot that keeps failing at its ground (packs in the way, no way there) gives the order back and returns to its own order,
and grounds that yield almost nothing are not chosen.

## Squads

Two to five bots can level together as a **squad**: one leads and plays its order, the others follow it. In a bot's
Orders sub-tab, **Squad: follow** picks the bot it follows.

- The members fight beside their leader, take the quests it takes and hand them in with it.
- The leader waits for members that rest, are dead or fall behind; a member far behind travels after it.
- The members of a squad should be no more than three levels apart; a member too far apart plays its own order until
  the levels fit again.
- A squad is much safer than a bot alone, at the cost of some experience per kill.

A squad is also the group of a dungeon run.

## Quest partners

Elite quests, group quests (up to five suggested players) and quests your guild's characters died on several times are
hard for a bot alone. A bot keeps such a quest in its log and skips it until enough guild bots in its level band have
the same quest; then they team up for it, meet, finish it together and part again (green elites five or more levels
below the bot can also be soloed). When a quest asks for an affordable crafted item a guild crafter can make, bots
automatically queue a guild craft order for it. The bot setting **Squads.QuestPartners** switches quest teaming off for
the guild or one bot.

## Your leader

Your own character can have an order too, on the **Overview** tab's leader panel:

- **Hold position** (the default): your leader stays where it is while you play a bot, and logs out with you.
- **Autopilot**, **Level in zone**, **Idle** or **Follow**: the AI plays your leader with that order whenever you are
  not playing it yourself: while you play a bot, in watch mode, and in the offline window after you log out.

When you log in to your leader or switch back to it while it has an active order (anything other than **Hold
position**), watch mode starts automatically so the AI keeps playing until you press **Take over**.

## Offline play

When you log out, your bots keep playing their orders for the length of your guild's **offline window**: one hour at
the start, up to eight hours with renown ([Progression](progression.md)). Then they log out. If you log in again within
the window, they are simply still there. The "While you were away" window tells you what they did.

If you log out while you are playing a bot, the bot goes back to its order and plays on.
