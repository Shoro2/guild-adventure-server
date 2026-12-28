# Talents, roles and combat

## Talent templates

Each bot spends its talent points by a **talent template**, in its **Talents** sub-tab:

- **Class default** (where you start): a levelling template of its class.
- **Built-in templates** of its class for levelling, dungeons and raids, and PvP. Each takes the talents its spec is
  played with as early as their tier allows.
- **Your guild's own templates:** play a character, set its talents as you like and press **Save as template**.
- **Manual:** the bot keeps the talents it has and spends nothing by itself.

**Assign** resets the bot's talents for free and spends its points by the new template at once (it asks first). From then
on the bot spends a new point at every level-up. Its fighting follows its talent tree by itself.

## Class abilities and pets

Abilities that the game hands out through class quests come by themselves when a bot reaches the level: a warrior's
stances, a warlock's demons, a druid's bear form, a shaman's totems, a paladin's resurrection, and a death knight's
**Dark Command** taunt at level 57. A hunter gets its first
pet at level 10 and a strong one at 60 (an exotic Devilsaur if it has the Beast Mastery talent); its pet spends its own
talent points. Centralized pet control (**Fight.PetControl**) keeps pet taunts (**Growl**, **Torment**, **Anguish**)
on while levelling solo and strictly off inside dungeons and raids, manages reactive pet abilities (interrupts, dispels,
sacrifices and Hunter pet feeding), and automatically swaps Warlocks to a group-appropriate demon in instances. Bots
also use crowd-control-breaking racials (**Fight.Racials**) even while stunned or feared. A rogue keeps a stock of
poisons from level 20, out of the guild storage or bought at a poison vendor. A death knight puts runes on its weapons.

## Dungeon roles

Bots level as damage dealers. For dungeons and raids you can give a bot the role **tank** or **healer** (as far as its
class can), in its **Dungeon role** sub-tab:

- It gets a second talent spec for the role, by a template you choose. The change is free and happens at the dungeon's
  entrance; after the run it changes back.
- While it levels it collects a **dungeon set** for the role: loot, quest rewards and pieces of the guild storage that
  are better for the role than what it has. The set is kept in a role store of its own, outside its bags; the sub-tab
  lists it piece by piece with its gear level and readiness.
- At the entrance it puts the set on, afterwards it puts its levelling gear back on.
- The set includes both trinket slots. With gear supply enabled, bots check guild stock for trinkets before entry.
  A tank saves Lifegiving Gem for low health and Zandalarian Hero Badge for melee pressure from a boss or a pack.
- Pieces of the set that are better for levelling than what it wears it also wears while it levels.

The Roster's role column shows the role in bright letters when you gave one, in grey when it only comes from the
talents.

## Gear plans

Open a bot in **Roster**. **Character → Gear plan** opens its main gear.
**Dungeon role → Gear plan** opens its dungeon and raid gear. The two plans are independent.
Bots without a plan keep choosing upgrades automatically.

1. Select a slot on the left. **Keep equipped** fixes the current item by item ID.
   To plan ahead, search by name or ID, or focus the search field and Shift-click an item link.
   **Automatic** clears the fixed choice. A set can still use that slot.
   Fixing the same item in two slots requires two copies and a type you can equip twice.
2. Under **Sets**, add up to four different sets. Search for a tier such as **T2**, a set name
   or a set ID. Select one set to see its bonus thresholds. Choose **At least** or **Exactly**,
   set the piece count and tick only the slots that must belong to this set.
3. Check the preview and click **Save plan**. The server counts a matching fixed item once
   and chooses the remaining slots together using the bot's stat weights. If two sets require
   the same slot, clear one requirement. **Revert** restores the last saved plan.

For example, set **T1** to at least three pieces including the head and fix **Arcanist Crown**.
Add exactly two **T2** pieces including the shoulders. The crown counts as one T1 piece.
You can also fix **Trinket 1** and **Trinket 2** separately, even if neither belongs to a set.

Automatic upgrades leave enough available copies in guild storage for outstanding fixed
slots. The bot can use one item in both profiles. Other bots may take spare copies.
The guild's storage reserves still apply, and you can still withdraw items by hand.

The preview distinguishes worn items, bags, the role store, available guild storage and
missing pieces. Hover over a set for the worn count. The bot keeps a fallback until it can
equip the planned item. An exact count can take time if a surplus piece needs a replacement.
For a missing item with a supported source, **Farm → Confirm** requests one in guild storage.
Saving a plan alone creates no farm orders, unless you switch on the bot setting **Professions.CraftPlanned**: then the
guild gathers the materials for fixed slots its crafters can fill. With **Professions.CraftGear** they make those pieces first
([Professions](professions.md#what-crafters-make-for-the-guild-by-themselves)).

**Templates** saves a copy of the draft for bots of this class and profile. Pick a template,
press **Load copy**, adjust the draft and **Save plan** on the receiving bot. Deleting a
template leaves every bot's saved plan intact. Each class can have 20 templates per profile.

## Fight profiles

How a bot fights, which spell it casts when, is its **fight profile**. Its **Combat** sub-tab shows what it fights by and
why.

- **By default** a bot plays one of 56 Classic-60 templates matching its class, talent tree and role: a **Solo** damage
  rotation while levelling alone, or a dedicated **Tank**, **Healer** or **Group DPS** rotation (with threat drops,
  safe AoE and no solo knockbacks/fears) inside dungeons and raids.
- Every bot has two slots: **Solo** (while it levels) and **Group** (in a dungeon or raid). Put a profile into each, or
  leave a slot to its default.
- **Copy as new profile** makes an editable copy of a template for your guild; **Copy to bots...** gives this bot's
  profiles (and its own option values) to other bots of its class.
- **Options for this bot:** a profile can have options (a health threshold, a switch for a burst spell); each bot can
  have its own values.

**Edit...** opens the fight profile editor:

- the profiles of the class on the left (templates are locked; **New copy**, **Delete**);
- at the top: name, **Tree** (the talent specialization the profile belongs to — changeable on any guild profile), note,
  and **Options**;
- the two lists **Fight** and **Between fights** (out-of-combat buffs and healer top-off heals), in the order the bot
  tries them, with dividers for the priority bands (emergency, dispel, interrupt, high, normal, rotation);
- per rule: **Up**, **Down**, **On / off**, **Remove**, and **Add spell** (all active class and talent spells up to level
  60 — unlearned spells shown in grey — plus the bot's racials and profession skills) or **Add item** (a usable item, a
  trinket);
- for the selected rule: its target (its current target, itself, its pet, the weakest member of its group, the tank, an
  enemy that meets the conditions, or **best cluster** for group heals and ground AoE), its band, an interval, "once per
  target", "not twice in a row", **Interrupt own cast (emergency)** for urgent interrupts or saves, and up to eight
  conditions in words (health, mana, auras, how many enemies, the group, the profile's options);
- **Save** (the server checks the profile and marks a rule it refuses), **Discard**, **Assign solo** / **Assign group**.

Limits: 20 profiles per class, 60 rules per profile, eight conditions per rule. If a profile's talent tree does not match
the bot's active talents, the bot plays its default template instead and shows a warning in the **Combat** sub-tab until
you change the profile's **Tree** or assign a matching one. If a profile makes a bot do nothing for 10 seconds in a fight,
it falls back to the default rotation and you get a message.

Some things stay with the bots' own rules whatever the profile says: healing themselves in an emergency, potions and
bandages, leaving a fight they would lose, careful pulls, rest, pets, poisons, and the dungeon group's rules. The editor
shows them as "handled by guild rules".
