# Dungeons and raids

Bots never go into a dungeon by themselves. You send them, on the **Dungeons** tab (or with the order **Dungeon** in a
bot's Orders sub-tab, which leads that bot's squad in).

## The dungeon run window

The **Dungeons** tab takes you through four steps; the list on the right shows the runs that are going.

### 1. The dungeon

Choose a dungeon or a raid. Your guild plays the dungeons **in their order** (by level): at the start only the first
dungeon of your faction's order is open, and a run that brings its last boss down opens the next one for good. A locked
dungeon says which one to finish first. The raids are at the end of the list and always open.

### 2. The group

Click the bots of the group, up to five (up to 40 for a raid). The list shows each bot's level, role and readiness
(how well its gear fits the dungeon). There are no level limits: an over-levelled bot is welcome, a low one is shown so
you can decide.

- A tank and a healer by their dungeon role ([Talents, roles and combat](talents-roles-combat.md#dungeon-roles)) make the
  run safe; the first tank leads the group.
- Your own character is the first row: see [Playing along](#playing-along).
- For a raid, **Whole guild** puts you and every bot that is in the world and not on another run into it.

### 3. Preparation

Nothing here has to be changed.

- **Talents for the run:** per bot, as it levels, or tank or healer with a talent template (this sets its dungeon role).
- **From the guild storage:** every elixir, flask, scroll, sharpening stone, oil, poison and scope the storage holds is
  ticked; click a kind to keep it out of the run. Each character uses only what fits it (one battle and one guardian
  elixir and one scroll, the best for its role; what its weapons take), once at the start of a run and once after a
  wipe. In a raid, whoever's elixir or flask ends within 15 minutes drinks a new one before a hard boss. Reserves you set in
  the storage are kept.
- **How it fights:** how long the others wait while the tank takes the creatures, below which health the healer breaks
  the pull wait to heal (**Pull heal below**, 30–100 %; out-of-combat top-off heals are controlled in the healer's Fight
  Profile **Between fights** tab), from how many creatures the tank pulls carefully, whether everybody turns to a creature
  that runs away.

### 4. How often, and how

- **How often:** 1 to 10 runs, or until you stop it.
- **How much it fights on its way:**
  - *Bosses:* only what stands in the way to the bosses;
  - *Clear:* every room on the way;
  - *Clear in big pulls:* rooms in bigger pulls (you set how far and how many);
  - *Tribute run* (Dire Maul North only): the group frees King Gordok's guards instead of killing them and gets their
    tribute and buffs (see below).

**Start**: the group is taken into the dungeon from wherever its bots are. Tanks and healers change to their role at the
entrance. Thirty seconds after the last boss the group leaves to each bot's hearthstone place. With more runs it
repairs where it stands, empties its bags into the storage and goes into a fresh instance. The game lets a character
into five different instances an hour; a group that farms faster waits for the next.

The list of running runs has **Log** (inspect live loot, boss timeline, gold and deaths), **Last run** (finish this run, then stop) and **Stop**.

### Run history & loot

Switch to **History & Loot** in the top right of the **Dungeons** tab (or click **Log** on an active run) to inspect both live runs and completed/wiped past runs:

- **Summary & KPIs:** run duration, bosses killed, trash mobs killed, total deaths/wipes, looted gold, and a hoverable roster list.
- **Boss timeline:** visual timeline bar with gold markers for every boss kill (hover for kill time, split time, and wipes before that boss).
- **Loot:** dropped items (hover for full WoW item tooltips, Shift-click to link in chat), showing which bot won each item (Need/Greed) or whether it went to **Guild Storage**, was disenchanted, or sold — filterable by *All*, *Won*, *Storage*, and *Green+*.
- **Deaths & Wipes:** deadliest-mob ranking plus chronological deaths and wipes with killer mob and killing ability.

### How bots roll on raid tokens

A bot checks what a token would give its class and current specialization. It rolls **Need**
if the best wearable choice improves its gear or fills a slot requested by its active gear plan.
It checks the plan first, then compares the improvement for its current role. If no eligible
reward fits, it passes. If a token can buy boots
or shoulders, for example, the bot compares each option against the piece it would replace.

The winning bot gets the selected item immediately. One token is consumed. The exchange uses
no reputation, extra materials or quest credit. The run log shows the resulting item and winner.
A player controlling a character manually can keep the token for a normal turn-in. Tokens already
in storage stay there. Scarabs, idols and scraps are collected as usual.

## How a dungeon group plays

- The tank leads along the way through the dungeon, the others follow close behind it.
- While anyone in the group or a pet is fighting, the group can only catch up on foot.
  A knockback or a long fight never triggers a catch-up teleport. The same rule applies outdoors.
- On long, clear routes the raid tries to mount together. A mounted tank waits for a member who falls behind.
- A bot that falls behind can finish a cast, drink or loot before catching up. At tight bends
  the raid follows the tank's path in single file to avoid getting stuck on ledges.
- Once the raid moves on, bots can leave distant trash loot behind to stay with the tank.
  They can still loot nearby enemies, collect boss loot and roll on items.
- When the tank pulls, the healer can break the wait for an emergency and starts healing normally at contact.
- For ordinary raid packs of two or more, the damage dealers check that a tank has built threat on each enemy.
  Off-tanks can pick up adds immediately. While a linked enemy has almost no threat on a tank,
  healers defer topping off a healthy group. Once the opening wait ends, a damage dealer can hit a safe target while
  still holding back area damage. If a target is unsafe, a damage dealer prefers a safe one within reach.
  With the default four-second lead and no safe target, single attacks can resume after eight seconds per enemy.
  For a distant wave, up to eight seconds of running into range can come first.
  While several enemies remain, area damage still needs enough tank threat on all of them.
  The check also applies to the guards of Lucifron, Gehennas and Majordomo. Setting the lead to zero
  disables the pack check. At Golemagg the damage dealers focus him and keep area attacks off the Core Ragers.
- At Garr, the off-tanks try to keep their backs to a nearby wall when the Firesworn explode.
  The main tank brings Garr close enough to keep the adds from enraging. The raid only uses a wall
  when the route is clear and healers can reach it.
- The tank pulls carefully after a wipe and for big groups at its level; a member under attack gets help first.
- The group rests together, buffs all party members (Fortitude, Arcane Intellect, Mark of the Wild, Thorns, Paladin
  blessings, Focus Magic, Vigilance and totems), and waits until everybody is ready before a boss or a big pull. A
  boss's room is cleared before the boss. If the tank cannot pull a group down from a balcony,
  it can lead the party up the stairs to fight there.
- Bots automatically restore their combat weapons before entering a dungeon (never fighting with a fishing pole) and
  field-repair out of combat if durability drops low during long clears or after a wipe.
- Bosses that an event or an object brings are played: talks, escorts, gongs, levers, altars (clearing nearby courtyard
  mobs first before triggering wave events). Bots remember and step out of boss Whirlwinds and persistent ground hazards,
  and tanks drag bosses out of ground AoE onto clear floor so melee can fight safely.
- The dead are brought back only after the fight has truly ended (never mid-fight on a priest's Spirit of Redemption or
  a feigned/vanished survivor). After deaths or a wipe, bots hold out-of-combat group and raid rebuffing until every
  member is alive and regrouped so buffs are not cast multiple times. After a full wipe a raid goes on
  from the boss it defeated last, a dungeon group from the entrance. While no boss has fallen, or when enemies stand near that
  place, the raid starts at the entrance too. Two wipes end a dungeon run and five end a raid.
- On long, clear stretches the group follows the tank's trail in tighter rows. The tank gives moving stragglers
  a little more room. Near enemies and at pull points it waits for the group as usual.
- **Loot:** bots roll on what is an upgrade for them; everything else goes into the guild storage through the loot
  filter.

## Playing along

Pick your own character in the group step and it comes along as a member; a bot always leads.

- **Played by hand:** the group goes its pace and waits for you when you fall behind, rest, fight or die; a dead
  character is offered a resurrection. The run's teleports take you along (in, after a wipe, out).
- **Watch:** the AI plays your character like any bot of the group. **Take over** gives it back to you at any time.

When the run ends while you are in a fight, your character follows the group out once the fight is over.

## The Dire Maul tribute run

In Dire Maul North the tribute run keeps King Gordok's six guards alive and kills only the king, which crowns your group
and gives every member the guards' buffs and the tribute chest. The group needs materials from the guild storage for
the guards' tasks (the window says which ones are missing; the shopping list and craft orders can get them). The inner
door is opened by a rogue with high lockpicking, an engineer with a seaforium charge or a blacksmith with a skeleton key
of the storage, otherwise one guard's key is taken from him.

## Raids

Press **Watch tank** in the list of active runs to watch from the raid leader's
perspective. The tank plays on automatically. You can use the guild window while
watching. See [Watching a raid from the tank](taking-control.md#watching-a-raid-from-the-tank).

The raids of level 60 (in progression order): **Molten Core**, **Onyxia's Lair** (restored to Level 60 / 40 players on
Cap-60 servers), **Zul'Gurub**, the **Ruins of Ahn'Qiraj**, **Blackwing Lair** (through Upper Blackrock Spire), the
**Temple of Ahn'Qiraj**, and **Naxxramas** (restored to Level 60 / 40 players via Eastern Plaguelands on Cap-60 servers).

- A raid group holds up to 40 characters (20 for Zul'Gurub and the Ruins of Ahn'Qiraj). It wants several tanks (the
  first leads) and a healer for every four or five others, by their dungeon roles, and the mode *Clear*.
- A raid does not wait outside for its last few members. It goes in once its leader, all tanks and healers and 80 % of
  its members are ready. Bots that are still on a flight, in a fight or dead follow on their own when they are ready. The
  raid clears the way without them, but **bosses wait for them**. You can change the share under *Settings*, *Dungeon
  runs*; at 100 % the raid waits for everybody. If you play a member yourself, the raid always waits for you.
- **Onyxia's Lair before Blackwing Lair:** Level-60 Onyxia drops Tier 2 helms, Classic weapons and jewellery, Onyxia
  Hide Backpacks, Level-60 Head of Onyxia, and **Scales of Onyxia**. Your guild's Leatherworkers can learn the
  **Onyxia Scale Cloak** pattern (at Leatherworking 300 or via the Onyxia Head quest chain) and craft real cloaks that
  raid members automatically equip for Blackwing Lair's Shadow Flame dragons.
- **Classic Naxxramas (40 players, Eastern Plaguelands):** On Cap-60 servers, Naxxramas is restored to a
  Level-60 40-player version (a few abilities do less damage than they did in Classic) with its entrance portal at the Plaguewood Ziggurat clearing in Eastern Plaguelands (no
  Northrend needed). All 15 bosses and the Four Horsemen Chest drop authentic Classic Tier 3 Desecrated tokens, Wartorn
  Scraps, Frozen Runes, Splinters of Atiesh, Sapphiron shoulder enchants, Corrupted Ashbringer, Kel'Thuzad's Phylactery,
  and Naxx40 weapons/armor, with all 72 Tier 3 armor turn-ins restored at Light's Hope Chapel.
- A raid saves its progress for the week (5 days for Onyxia's Lair): a raid run goes into the saved instance and counts
  what fell this lockout. One run per order.
- The raid buffs need reagents (Sacred Candles, Symbols of Kings, Wild Thornroot, Arcane Powder); keep them in the
  storage, for example with the shopping list.
- The raids want epic gear; in rare gear early bosses wipe the raid.

State of the raids: a raid of bots has cleared each of the seven completely in tests, the Temple of Ahn'Qiraj and the
Level-60 Naxxramas with 40 bots in epic gear, four times each without a death. Those two forgive little: many tries of the same
raid failed on the way. Dedicated Classic raid mechanics (Rogue Disarm Trap in BWL, Tranquilizing Shot, Living Bomb/Inferno, Chromaggus
Breaths, Buru Eggs, Mandokir Gaze, Onyxia Deep Breath, Heigan Safety Dance, Loatheb Necrotic Aura, Thaddius Polarity
Shift, Sapphiron Ice Block LoS, Kel'Thuzad Shadow Fissures & Interrupts, and more) are built in.
The Twin Emperors count as two bosses in the Temple progress display.

### Prepare the guild

Click **Prepare the guild** on the Dungeons tab (above the list of runs), choose the raid and for how many runs, and start
it. The guild then works out what the raid would use and gets it by itself:

- elixirs, scrolls, sharpening stones, weightstones and weapon oils that fit each member's role,
- healing, mana, armour and protection potions,
- the materials for enchantments that are still missing on the members' gear,
- a signet for the shoulders of every member that is exalted with the Zandalar Tribe: it fetches it on Yojamba Isle for
  coins of Zul'Gurub from the guild storage,
- 8000 rounds of ammunition for each hunter, which the hunters buy themselves (**Settings**, **Bot behaviour**, **Class
  specific**, **... for a raid** changes the number).

Enchantments for head and legs come from Zul'Gurub itself: at the end of a run your raid passes by Zanza the Restless and
hands in Primal Hakkari Idols and Punctured Voodoo Dolls from the guild storage.

The bots gather, buy and craft what is missing, several at the same time, and everything goes into the guild storage. The
window shows for each item how much is ready and how much is ordered; red lines are things nobody in the guild can make.
It can take hours or days, and it goes on while you are offline, as long as your offline window lasts. The guild tells
you in the event feed when it is ready. Stop it at any time with the same button.

### Preparing for the Twin Emperors

Bring a Mana Tide shaman for each side if you have them. The raid puts each one with nearby healers
before the pull. Druids use Innervate on a low-mana healer on their side when the tank is stable.
Stock the guild storage with mana potions and Dark Runes. Keep a reserve for later runs if needed.

Healers check for a potion between spells below 40% mana during this fight. With no potion available,
a healthy healer can use a Demonic Rune from its own bags or a Dark Rune. Both runes cost health
and share a 15-minute cooldown here. Set **Mana potion in a fight below mana** to zero to disable
both uses. The storage access and potion supply settings control automatic withdrawals.
