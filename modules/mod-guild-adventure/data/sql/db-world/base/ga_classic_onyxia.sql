-- Authentic Level-60 Classic Onyxia's Lair (40-player) loot table and Onyxia Scale Cloak recipe restoration.
--
-- Non-destructive by design:
--   * Stock WotLK Onyxia (creature_loot_template Entry = 10184) stays untouched so servers running MaxPlayerLevel > 60
--     or GuildAdventure.ClassicOnyxia.Enable = 0 keep 100% stock WotLK level-80 loot.
--   * When GuildAdventure.ClassicOnyxia.Enable = 1 and MaxPlayerLevel <= 60, ClassicOnyxia.cpp fills Onyxia's corpse
--     loot from Entry = 910184 (Reference 9101841 = 2x Tier 2 Helms, Reference 9101842 = 1-2x Classic Epics,
--     Onyxia Hide Backpack 17966, 2-4x Scale of Onyxia 15410, faction-gated Head of Onyxia 18422/18423,
--     Mature Black Dragon Sinew 18705, and Draconic for Dummies 21108).
--   * Reference data cross-checked against GA_world.item_template and ZhengPeiRu21/mod-individual-progression (MIT).

-- ---------------------------------------------------------------------------------------------------------------
-- Reference loot 9101841: Tier 2 Helms (all 9 Classic classes, equal weight; rolled 2x per kill)
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `reference_loot_template` WHERE `Entry` IN (9101841, 9101842);

INSERT INTO `reference_loot_template` (`Entry`, `Item`, `Reference`, `Chance`, `QuestRequired`, `LootMode`, `GroupId`, `MinCount`, `MaxCount`, `Comment`) VALUES
(9101841, 16900, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Stormrage Cover (Druid T2)'),
(9101841, 16908, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Bloodfang Hood (Rogue T2)'),
(9101841, 16914, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Netherwind Crown (Mage T2)'),
(9101841, 16921, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Halo of Transcendence (Priest T2)'),
(9101841, 16929, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Nemesis Skullcap (Warlock T2)'),
(9101841, 16939, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Dragonstalker''s Helm (Hunter T2)'),
(9101841, 16947, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Helmet of Ten Storms (Shaman T2)'),
(9101841, 16955, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Judgement Crown (Paladin T2)'),
(9101841, 16963, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Helm of Wrath (Warrior T2)'),

-- Reference loot 9101842: Classic Onyxia non-set Epics (equal weight; rolled 1-2x per kill)
(9101842, 17064, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Shard of the Scale'),
(9101842, 17067, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Ancient Cornerstone Grimoire'),
(9101842, 17068, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Deathbringer'),
(9101842, 17075, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Vis''kag the Bloodletter'),
(9101842, 17078, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Sapphiron Drape'),
(9101842, 18205, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Eskhandar''s Collar'),
(9101842, 18813, 0, 0, 0, 1, 1, 1, 1, 'Classic Onyxia 60 - Ring of Binding');

-- ---------------------------------------------------------------------------------------------------------------
-- Unspawned creature_template anchor 910184 so LoadLootTemplates_Creature recognizes Entry 910184 with zero warnings
-- while leaving stock WotLK Onyxia (10184) untouched.
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `creature_template_model` WHERE `CreatureID` = 910184;
DELETE FROM `creature_template` WHERE `entry` = 910184;

INSERT INTO `creature_template` (`entry`, `name`, `minlevel`, `maxlevel`, `exp`, `faction`, `rank`, `unit_class`, `lootid`, `skinloot`, `HealthModifier`, `DamageModifier`, `ArmorModifier`) VALUES
(910184, 'Onyxia (Classic 60 Loot Anchor)', 63, 63, 0, 103, 3, 1, 910184, 0, 330, 22, 1);

INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`, `VerifiedBuild`) VALUES
(910184, 0, 8570, 1, 0, 0);

-- ---------------------------------------------------------------------------------------------------------------
-- Creature loot 910184: Classic Level-60 Onyxia 40-man corpse loot
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `creature_loot_template` WHERE `Entry` = 910184;

INSERT INTO `creature_loot_template` (`Entry`, `Item`, `Reference`, `Chance`, `QuestRequired`, `LootMode`, `GroupId`, `MinCount`, `MaxCount`, `Comment`) VALUES
(910184, 1,     9101841, 100, 0, 1, 0, 2, 2, 'Classic Onyxia 60 - 2x Tier 2 Helm'),
(910184, 2,     9101842, 100, 0, 1, 0, 1, 1, 'Classic Onyxia 60 - 1st Classic Epic'),
(910184, 3,     9101842, 50,  0, 1, 0, 1, 1, 'Classic Onyxia 60 - bonus 2nd Classic Epic'),
(910184, 17966, 0,       100, 0, 1, 0, 1, 1, 'Classic Onyxia 60 - Onyxia Hide Backpack (18-slot bag)'),
(910184, 15410, 0,       100, 0, 1, 0, 2, 4, 'Classic Onyxia 60 - Scale of Onyxia (plus bonus 315 skinning)'),
(910184, 18422, 0,       100, 0, 1, 0, 1, 1, 'Classic Onyxia 60 - Head of Onyxia (Horde)'),
(910184, 18423, 0,       100, 0, 1, 0, 1, 1, 'Classic Onyxia 60 - Head of Onyxia (Alliance)'),
(910184, 18705, 0,       100, 1, 1, 0, 1, 1, 'Classic Onyxia 60 - Mature Black Dragon Sinew (Hunter epic quest)'),
(910184, 21108, 0,       100, 0, 1, 0, 1, 1, 'Classic Onyxia 60 - Draconic for Dummies');

DELETE FROM `conditions` WHERE `SourceTypeOrReferenceId` = 1 AND `SourceGroup` = 910184;

INSERT INTO `conditions` (`SourceTypeOrReferenceId`, `SourceGroup`, `SourceEntry`, `SourceId`, `ElseGroup`, `ConditionTypeOrReference`, `ConditionTarget`, `ConditionValue1`, `ConditionValue2`, `ConditionValue3`, `NegativeCondition`, `ErrorType`, `ErrorTextId`, `ScriptName`, `Comment`) VALUES
(1, 910184, 18422, 0, 0, 6, 0, 67,   0, 0, 0, 0, 0, '', 'Classic Onyxia 60 - Head of Onyxia (Horde only)'),
(1, 910184, 18423, 0, 0, 6, 0, 469,  0, 0, 0, 0, 0, '', 'Classic Onyxia 60 - Head of Onyxia (Alliance only)'),
(1, 910184, 21108, 0, 0, 9, 0, 8620, 0, 0, 0, 0, 0, '', 'Classic Onyxia 60 - Draconic for Dummies requires quest 8620');

-- ---------------------------------------------------------------------------------------------------------------
-- Onyxia Scale Cloak (15138 / spell 19093) authentic Classic learnability:
--   1) Restore PrevQuestID on "The Journey Has Just Begun" (7493 Horde -> 7491, 7497 Alliance -> 7496) so turning
--      in the Level-60 Head of Onyxia unlocks the recipe quest instead of WotLK's Level-80 quests (24428/24429).
--   2) Teach spell 19093 at Artisan Leatherworking trainers (TrainerId 61, skill 300) so guild Leatherworkers can
--      learn the cloak recipe cleanly while still requiring real farmed Scale of Onyxia (15410) from Onyxia 60.
-- ---------------------------------------------------------------------------------------------------------------
UPDATE `quest_template_addon` SET `PrevQuestID` = 7491 WHERE `ID` = 7493 AND `PrevQuestID` = 24429;
UPDATE `quest_template_addon` SET `PrevQuestID` = 7496 WHERE `ID` = 7497 AND `PrevQuestID` = 24428;

DELETE FROM `trainer_spell` WHERE `TrainerId` = 61 AND `SpellId` = 19093;
INSERT INTO `trainer_spell` (`TrainerId`, `SpellId`, `MoneyCost`, `ReqSkillLine`, `ReqSkillRank`, `ReqAbility1`, `ReqAbility2`, `ReqAbility3`, `ReqLevel`, `VerifiedBuild`) VALUES
(61, 19093, 50000, 165, 300, 0, 0, 0, 0, 0);

-- ---------------------------------------------------------------------------------------------------------------
-- Unspawned Classic-60 trash loot anchor 912129 (Onyxian Warder): authentic Level-60 Runecloth, Major Potions,
-- and Classic raid gems instead of WotLK Level-80 Frostweave Cloth / Runic Healing Potions.
-- Non-destructive: stock WotLK creature_loot_template Entry 12129 stays untouched for Cap-80 servers.
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `creature_template_model` WHERE `CreatureID` = 912129;
DELETE FROM `creature_template` WHERE `entry` = 912129;

INSERT INTO `creature_template` (`entry`, `name`, `minlevel`, `maxlevel`, `exp`, `faction`, `rank`, `unit_class`, `lootid`, `skinloot`, `HealthModifier`, `DamageModifier`, `ArmorModifier`) VALUES
(912129, 'Onyxian Warder (Classic 60 Loot Anchor)', 62, 62, 0, 103, 1, 1, 912129, 0, 32, 7.5, 1);

INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`, `VerifiedBuild`) VALUES
(912129, 0, 8711, 1, 0, 0);

DELETE FROM `creature_loot_template` WHERE `Entry` = 912129;

INSERT INTO `creature_loot_template` (`Entry`, `Item`, `Reference`, `Chance`, `QuestRequired`, `LootMode`, `GroupId`, `MinCount`, `MaxCount`, `Comment`) VALUES
(912129, 14047, 0, 45, 0, 1, 0, 1, 3, 'Classic Onyxia 60 Warder - Runecloth'),
(912129, 13446, 0, 18, 0, 1, 0, 1, 1, 'Classic Onyxia 60 Warder - Major Healing Potion'),
(912129, 13444, 0, 18, 0, 1, 0, 1, 1, 'Classic Onyxia 60 Warder - Major Mana Potion'),
(912129, 12364, 0, 10, 0, 1, 1, 1, 1, 'Classic Onyxia 60 Warder - Huge Emerald'),
(912129, 12800, 0, 10, 0, 1, 1, 1, 1, 'Classic Onyxia 60 Warder - Azerothian Diamond'),
(912129, 12361, 0, 10, 0, 1, 1, 1, 1, 'Classic Onyxia 60 Warder - Blue Sapphire'),
(912129, 12799, 0, 10, 0, 1, 1, 1, 1, 'Classic Onyxia 60 Warder - Large Opal');
