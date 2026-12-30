-- Authentic Level-60 Classic Naxxramas (40-player, map 533) loot tables, EPL entrance portal, and Tier 3 restoration.
--
-- Non-destructive by design:
--   * Stock WotLK Naxxramas loot (creature_loot_template 15928..16061, 100003..100004 and gameobject_loot_template
--     25192..25193) stays untouched so servers running MaxPlayerLevel > 60 or GuildAdventure.ClassicNaxx40.Enable = 0
--     keep 100% stock WotLK level-80 loot and Dragonblight entrances/exits.
--   * When GuildAdventure.ClassicNaxx40.Enable = 1 and MaxPlayerLevel <= 60, ClassicNaxx.cpp swaps Naxxramas boss,
--     Four Horsemen Chest, and trash loot via LootScript::OnAfterLootTemplateProcess to Entries 915900..916063.
--   * Every loot entry has an unspawned creature_template or gameobject_template anchor so AzerothCore's startup
--     loot validation emits zero unused-entry warnings.
--   * Light's Hope Chapel Tier 3 exchange quests (9034..9118) are gated by CONDITION_ITEM on their matching
--     Desecrated token (22349..22372) so they never clutter Light's Hope Chapel on Level-80 servers or before a
--     player/bot actually loots a Classic Tier 3 token.
--   * Reference data verified against GA_world.item_template, Spell.dbc, and ZhengPeiRu21/mod-individual-progression (MIT).

-- ---------------------------------------------------------------------------------------------------------------
-- 1. Reference loot pools: Tier 3 Desecrated tokens, KT Rings, Sapphiron Shoulder Enchants, Wartorn Scraps,
--    and all 15 bosses + trash Classic Naxxramas 40-man non-tier epics (GroupId = 1, Chance = 0 -> equal weight).
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `reference_loot_template` WHERE `Entry` BETWEEN 9159010 AND 9159116;

INSERT INTO `reference_loot_template` (`Entry`, `Item`, `Reference`, `Chance`, `QuestRequired`, `LootMode`, `GroupId`, `MinCount`, `MaxCount`, `Comment`) VALUES
-- 9159010: T3 Bracers (Anub'Rekhan, Grand Widow Faerlina)
(9159010, 22355, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Bracers (Warrior/Rogue)'),
(9159010, 22362, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Wristguards (Paladin/Hunter/Shaman/Druid)'),
(9159010, 22369, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Bindings (Mage/Priest/Warlock)'),

-- 9159011: T3 Belt (Noth the Plaguebringer, Heigan the Unclean)
(9159011, 22356, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Waistguard'),
(9159011, 22363, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Girdle'),
(9159011, 22370, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Belt'),

-- 9159012: T3 Boots (Instructor Razuvious, Gothik the Harvester)
(9159012, 22358, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Sabatons'),
(9159012, 22365, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Boots'),
(9159012, 22372, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Sandals'),

-- 9159013: T3 Shoulders (Patchwerk, Grobbulus)
(9159013, 22354, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Pauldrons'),
(9159013, 22361, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Spaulders'),
(9159013, 22368, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Shoulderpads'),

-- 9159014: T3 Gloves (Maexxna)
(9159014, 22357, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Gauntlets'),
(9159014, 22364, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Handguards'),
(9159014, 22371, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Gloves'),

-- 9159015: T3 Legs (Loatheb)
(9159015, 22352, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Legplates'),
(9159015, 22359, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Legguards'),
(9159015, 22366, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Leggings'),

-- 9159016: T3 Head (Thaddius)
(9159016, 22353, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Helmet'),
(9159016, 22360, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Headpiece'),
(9159016, 22367, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Circlet'),

-- 9159017: T3 Chest (Four Horsemen Chest)
(9159017, 22349, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Breastplate'),
(9159017, 22350, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Tunic'),
(9159017, 22351, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Desecrated Robe'),

-- 9159018: T3 Rings (Kel'Thuzad, all 9 Classic classes)
(9159018, 23059, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Ring of the Dreadnaught'),
(9159018, 23060, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Bonescythe Ring'),
(9159018, 23061, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Ring of Faith'),
(9159018, 23062, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Frostfire Ring'),
(9159018, 23063, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Plagueheart Ring'),
(9159018, 23064, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Ring of the Dreamwalker'),
(9159018, 23065, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Ring of the Earthshatterer'),
(9159018, 23066, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Ring of Redemption'),
(9159018, 23067, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 T3 - Ring of the Cryptstalker'),

-- 9159019: Sapphiron Shoulder Enchants
(9159019, 23545, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 - Power of the Scourge'),
(9159019, 23547, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 - Resilience of the Scourge'),
(9159019, 23548, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 - Might of the Scourge'),
(9159019, 23549, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 - Fortitude of the Scourge'),

-- 9159020: Gluth Random T3 Token pool (Bracers, Belt, Boots, Shoulders, Gloves, Legs, Head)
(9159020, 22352, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Legplates'),
(9159020, 22353, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Helmet'),
(9159020, 22354, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Pauldrons'),
(9159020, 22355, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Bracers'),
(9159020, 22356, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Waistguard'),
(9159020, 22357, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Gauntlets'),
(9159020, 22358, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Sabatons'),
(9159020, 22359, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Legguards'),
(9159020, 22360, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Headpiece'),
(9159020, 22361, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Spaulders'),
(9159020, 22362, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Wristguards'),
(9159020, 22363, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Girdle'),
(9159020, 22364, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Handguards'),
(9159020, 22365, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Boots'),
(9159020, 22366, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Leggings'),
(9159020, 22367, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Circlet'),
(9159020, 22368, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Shoulderpads'),
(9159020, 22369, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Bindings'),
(9159020, 22370, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Belt'),
(9159020, 22371, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Gloves'),
(9159020, 22372, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth T3 - Desecrated Sandals'),

-- 9159021: Wartorn Scraps (T3 turn-in crafting materials)
(9159021, 22373, 0, 0, 0, 1, 1, 1, 2, 'Classic Naxx40 - Wartorn Leather Scrap'),
(9159021, 22374, 0, 0, 0, 1, 1, 1, 2, 'Classic Naxx40 - Wartorn Chain Scrap'),
(9159021, 22375, 0, 0, 0, 1, 1, 1, 2, 'Classic Naxx40 - Wartorn Plate Scrap'),
(9159021, 22376, 0, 0, 0, 1, 1, 1, 2, 'Classic Naxx40 - Wartorn Cloth Scrap'),

-- 9159101: Anub'Rekhan non-tier Epics
(9159101, 22935, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Anub''Rekhan - Touch of Frost'),
(9159101, 22936, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Anub''Rekhan - Wristguards of Vengeance'),
(9159101, 22937, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Anub''Rekhan - Gem of Nerubis'),
(9159101, 22938, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Anub''Rekhan - Cryptfiend Silk Cloak'),
(9159101, 22939, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Anub''Rekhan - Band of Unanswered Prayers'),

-- 9159102: Grand Widow Faerlina non-tier Epics
(9159102, 22806, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Faerlina - Widow''s Remorse'),
(9159102, 22940, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Faerlina - Icebane Pauldrons'),
(9159102, 22941, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Faerlina - Polar Shoulder Pads'),
(9159102, 22942, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Faerlina - The Widow''s Embrace'),
(9159102, 22943, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Faerlina - Malice Stone Pendant'),

-- 9159103: Maexxna non-tier Epics
(9159103, 22804, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Maexxna - Maexxna''s Fang'),
(9159103, 22807, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Maexxna - Wraith Blade'),
(9159103, 22947, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Maexxna - Pendant of Forgotten Names'),
(9159103, 22954, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Maexxna - Kiss of the Spider'),
(9159103, 23220, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Maexxna - Crystal Webbed Robe'),

-- 9159104: Noth the Plaguebringer non-tier Epics
(9159104, 22816, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Hatchet of Sundered Bone'),
(9159104, 23005, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Totem of Flowing Water'),
(9159104, 23006, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Libram of Light'),
(9159104, 23028, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Hailstone Band'),
(9159104, 23029, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Noth''s Frigid Heart'),
(9159104, 23030, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Cloak of the Scourge'),
(9159104, 23031, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Noth - Band of the Inevitable'),

-- 9159105: Heigan the Unclean non-tier Epics
(9159105, 23019, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Icebane Helmet'),
(9159105, 23020, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Polar Helmet'),
(9159105, 23032, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Glacial Headdress'),
(9159105, 23033, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Icy Scale Coif'),
(9159105, 23035, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Preceptor''s Hat'),
(9159105, 23036, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Necklace of Necropsy'),
(9159105, 23068, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Heigan - Legplates of Carnage'),

-- 9159106: Loatheb non-tier Epics
(9159106, 22800, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Loatheb - Brimstone Staff'),
(9159106, 23037, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Loatheb - Ring of Spiritual Fervor'),
(9159106, 23038, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Loatheb - Band of Unnatural Forces'),
(9159106, 23039, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Loatheb - The Eye of Nerub'),
(9159106, 23042, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Loatheb - Loatheb''s Reflection'),

-- 9159107: Instructor Razuvious non-tier Epics
(9159107, 23004, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Razuvious - Idol of Longevity'),
(9159107, 23009, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Razuvious - Wand of the Whispering Dead'),
(9159107, 23014, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Razuvious - Iblis, Blade of the Fallen Seraph'),
(9159107, 23017, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Razuvious - Veil of Eclipse'),
(9159107, 23018, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Razuvious - Signet of the Fallen Defender'),
(9159107, 23219, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Razuvious - Girdle of the Mentor'),

-- 9159108: Gothik the Harvester non-tier Epics
(9159108, 23021, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gothik - The Soul Harvester''s Bindings'),
(9159108, 23023, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gothik - Sadist''s Collar'),
(9159108, 23069, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gothik - Necro-Knight''s Garb'),
(9159108, 23073, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gothik - Boots of Displacement'),

-- 9159109: Four Horsemen Chest non-tier Epics
(9159109, 22691, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Four Horsemen - Corrupted Ashbringer'),
(9159109, 22809, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Four Horsemen - Maul of the Redeemed Crusader'),
(9159109, 22811, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Four Horsemen - Soulstring'),
(9159109, 23025, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Four Horsemen - Seal of the Damned'),
(9159109, 23027, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Four Horsemen - Warmth of Forgiveness'),
(9159109, 23071, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Four Horsemen - Leggings of Apocalypse'),

-- 9159110: Patchwerk non-tier Epics
(9159110, 22815, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Patchwerk - Severance'),
(9159110, 22818, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Patchwerk - The Plague Bearer'),
(9159110, 22820, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Patchwerk - Wand of Fates'),
(9159110, 22960, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Patchwerk - Cloak of Suturing'),
(9159110, 22961, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Patchwerk - Band of Reanimation'),

-- 9159111: Grobbulus non-tier Epics
(9159111, 22803, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Grobbulus - Midnight Haze'),
(9159111, 22810, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Grobbulus - Toxin Injector'),
(9159111, 22967, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Grobbulus - Icy Scale Spaulders'),
(9159111, 22968, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Grobbulus - Glacial Mantle'),
(9159111, 22988, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Grobbulus - The End of Dreams'),

-- 9159112: Gluth non-tier Epics
(9159112, 22813, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth - Claymore of Unholy Might'),
(9159112, 22981, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth - Gluth''s Missing Collar'),
(9159112, 22983, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth - Rime Covered Mantle'),
(9159112, 22994, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth - Digested Hand of Power'),
(9159112, 23075, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Gluth - Death''s Bargain'),

-- 9159113: Thaddius non-tier Epics
(9159113, 22801, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Thaddius - Spire of Twilight'),
(9159113, 22808, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Thaddius - The Castigator'),
(9159113, 23000, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Thaddius - Plated Abomination Ribcage'),
(9159113, 23001, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Thaddius - Eye of Diminution'),
(9159113, 23070, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Thaddius - Leggings of Polarity'),

-- 9159114: Sapphiron non-tier Epics
(9159114, 23040, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Glyph of Deflection'),
(9159114, 23041, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Slayer''s Crest'),
(9159114, 23043, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - The Face of Death'),
(9159114, 23045, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Shroud of Dominion'),
(9159114, 23046, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - The Restrained Essence of Sapphiron'),
(9159114, 23047, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Eye of the Dead'),
(9159114, 23048, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Sapphiron''s Right Eye'),
(9159114, 23049, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Sapphiron''s Left Eye'),
(9159114, 23050, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Cloak of the Necropolis'),
(9159114, 23072, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Fists of the Unrelenting'),
(9159114, 23242, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Sapphiron - Claw of the Frost Wyrm'),

-- 9159115: Kel'Thuzad iconic Epics
(9159115, 22798, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Might of Menethil'),
(9159115, 22799, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Soulseeker'),
(9159115, 22802, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Kingsfall'),
(9159115, 22812, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Nerubian Slavemaker'),
(9159115, 22819, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Shield of Condemnation'),
(9159115, 22821, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Doomfinger'),
(9159115, 23053, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Stormrage''s Talisman of Seething'),
(9159115, 23054, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Gressil, Dawn of Ruin'),
(9159115, 23056, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Hammer of the Twisting Nether'),
(9159115, 23057, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - Gem of Trapped Innocents'),
(9159115, 23577, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Kel''Thuzad - The Hungering Cold'),

-- 9159116: Classic Naxx40 Trash Epics
(9159116, 23044, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Trash - Harbinger of Doom'),
(9159116, 23221, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Trash - Misplaced Servo Arm'),
(9159116, 23226, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Trash - Ghoul Skin Tunic'),
(9159116, 23237, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Trash - Ring of the Eternal Flame'),
(9159116, 23238, 0, 0, 0, 1, 1, 1, 1, 'Classic Naxx40 Trash - Stygian Buckler');

-- ---------------------------------------------------------------------------------------------------------------
-- 2. Unspawned creature_template & gameobject_template loot anchors (915900..916063) -> zero Errors.log warnings
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `creature_template_model` WHERE `CreatureID` IN (915900, 915928, 915931, 915932, 915936, 915952, 915953, 915954, 915956, 915989, 915990, 916011, 916028, 916060, 916061);
DELETE FROM `creature_template` WHERE `entry` IN (915900, 915928, 915931, 915932, 915936, 915952, 915953, 915954, 915956, 915989, 915990, 916011, 916028, 916060, 916061);

INSERT INTO `creature_template` (`entry`, `name`, `minlevel`, `maxlevel`, `exp`, `faction`, `rank`, `unit_class`, `lootid`, `skinloot`, `HealthModifier`, `DamageModifier`, `ArmorModifier`) VALUES
(915900, 'Naxxramas Trash (Classic 40 Loot Anchor)',            61, 61, 0, 14, 1, 1, 915900, 0,   8,  6, 1),
(915956, 'Anub''Rekhan (Classic 40 Loot Anchor)',               63, 63, 0, 14, 3, 1, 915956, 0, 480, 22, 1),
(915953, 'Grand Widow Faerlina (Classic 40 Loot Anchor)',       63, 63, 0, 14, 3, 2, 915953, 0, 560, 22, 1),
(915952, 'Maexxna (Classic 40 Loot Anchor)',                    63, 63, 0, 14, 3, 1, 915952, 0, 750, 22, 1),
(915954, 'Noth the Plaguebringer (Classic 40 Loot Anchor)',     63, 63, 0, 14, 3, 2, 915954, 0, 720, 22, 1),
(915936, 'Heigan the Unclean (Classic 40 Loot Anchor)',         63, 63, 0, 14, 3, 1, 915936, 0, 580, 22, 1),
(916011, 'Loatheb (Classic 40 Loot Anchor)',                    63, 63, 0, 14, 3, 1, 916011, 0, 1500, 22, 1),
(916061, 'Instructor Razuvious (Classic 40 Loot Anchor)',       63, 63, 0, 14, 3, 1, 916061, 0, 620, 24, 1),
(916060, 'Gothik the Harvester (Classic 40 Loot Anchor)',       63, 63, 0, 14, 3, 2, 916060, 0, 280, 22, 1),
(916028, 'Patchwerk (Classic 40 Loot Anchor)',                  63, 63, 0, 14, 3, 1, 916028, 0, 1150, 26, 1),
(915931, 'Grobbulus (Classic 40 Loot Anchor)',                  63, 63, 0, 14, 3, 1, 915931, 0, 630, 22, 1),
(915932, 'Gluth (Classic 40 Loot Anchor)',                      63, 63, 0, 14, 3, 1, 915932, 0, 660, 22, 1),
(915928, 'Thaddius (Classic 40 Loot Anchor)',                   63, 63, 0, 14, 3, 1, 915928, 0, 1120, 24, 1),
(915989, 'Sapphiron (Classic 40 Loot Anchor)',                  63, 63, 0, 14, 3, 1, 915989, 0, 1020, 24, 1),
(915990, 'Kel''Thuzad (Classic 40 Loot Anchor)',                63, 63, 0, 14, 3, 2, 915990, 0, 1200, 24, 1);

INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`, `VerifiedBuild`) VALUES
(915900, 0, 15945, 1, 0, 0),
(915956, 0, 15931, 1, 0, 0),
(915953, 0, 15940, 1, 0, 0),
(915952, 0, 15928, 1, 0, 0),
(915954, 0, 16590, 1, 0, 0),
(915936, 0, 16309, 1, 0, 0),
(916011, 0, 16110, 1, 0, 0),
(916061, 0, 16582, 1, 0, 0),
(916060, 0, 16279, 1, 0, 0),
(916028, 0, 16174, 1, 0, 0),
(915931, 0, 16035, 1, 0, 0),
(915932, 0, 16064, 1, 0, 0),
(915928, 0, 16137, 1, 0, 0),
(915989, 0, 16033, 1, 0, 0),
(915990, 0, 15945, 1, 0, 0);

-- Unspawned GameObject anchor 916063 for Classic Four Horsemen Chest loot, plus clickable EPL Entrance Portal 915900.
DELETE FROM `gameobject` WHERE `guid` = 9159001;
DELETE FROM `gameobject_template` WHERE `entry` IN (915900, 916063);

INSERT INTO `gameobject_template` (`entry`, `type`, `displayId`, `name`, `IconName`, `castBarCaption`, `unk1`, `size`, `Data0`, `Data1`, `Data3`, `ScriptName`, `VerifiedBuild`) VALUES
(915900, 10, 6787, 'Naxxramas Entrance', 'Interact', '', '', 1.5, 0, 0, 0, 'ga_classic_naxx_portal', 0),
(916063, 3,  1387, 'Four Horsemen Chest (Classic 40 Loot Anchor)', '', '', '', 1.0, 1634, 916063, 1, '', 0);

-- Clickable Classic Naxxramas entrance portal at the Plaguewood Ziggurat clearing in Eastern Plaguelands (map 0).
-- Automatically hides itself in ClassicNaxx.cpp when MaxPlayerLevel > 60 or GuildAdventure.ClassicNaxx40.Enable = 0.
INSERT INTO `gameobject` (`guid`, `id`, `map`, `zoneId`, `areaId`, `spawnMask`, `phaseMask`, `position_x`, `position_y`, `position_z`, `orientation`, `rotation0`, `rotation1`, `rotation2`, `rotation3`, `spawntimesecs`, `animprogress`, `state`, `Comment`) VALUES
(9159001, 915900, 0, 139, 2268, 1, 1, 3111.5, -3686.0, 135.5, 3.8, 0, 0, 0.9463, -0.3233, 120, 255, 1, 'Classic Naxxramas 40-man EPL Plaguewood entrance portal');

-- ---------------------------------------------------------------------------------------------------------------
-- 3. Classic Naxxramas 40-man Creature & Four Horsemen Chest Loot Tables (915900..916063)
--    Note: all reference rows keep MinCount == MaxCount to satisfy AzerothCore LootMgr validation with zero warnings.
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `creature_loot_template` WHERE `Entry` IN (915900, 915928, 915931, 915932, 915936, 915952, 915953, 915954, 915956, 915989, 915990, 916011, 916028, 916060, 916061);

INSERT INTO `creature_loot_template` (`Entry`, `Item`, `Reference`, `Chance`, `QuestRequired`, `LootMode`, `GroupId`, `MinCount`, `MaxCount`, `Comment`) VALUES
-- Naxx40 Trash (915900): Wartorn Scraps, Frozen Rune, Runecloth, rare Naxx40 trash epics
(915900, 1,     9159021, 35,  0, 1, 0, 1, 1, 'Classic Naxx40 Trash - Wartorn Scrap'),
(915900, 2,     9159116, 2,   0, 1, 0, 1, 1, 'Classic Naxx40 Trash - Naxx40 Epic'),
(915900, 22682, 0,       8,   0, 1, 0, 1, 1, 'Classic Naxx40 Trash - Frozen Rune'),
(915900, 14047, 0,       45,  0, 1, 0, 1, 3, 'Classic Naxx40 Trash - Runecloth'),

-- Anub'Rekhan (915956): 2x T3 Bracers + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915956, 1,     9159010, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Anub''Rekhan - 2x T3 Bracers Token'),
(915956, 2,     9159101, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Anub''Rekhan - 1st Epic'),
(915956, 3,     9159101, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Anub''Rekhan - bonus 2nd Epic'),
(915956, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Anub''Rekhan - Wartorn Scraps'),
(915956, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Anub''Rekhan - Splinter of Atiesh'),

-- Grand Widow Faerlina (915953): 2x T3 Bracers + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915953, 1,     9159010, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Faerlina - 2x T3 Bracers Token'),
(915953, 2,     9159102, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Faerlina - 1st Epic'),
(915953, 3,     9159102, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Faerlina - bonus 2nd Epic'),
(915953, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Faerlina - Wartorn Scraps'),
(915953, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Faerlina - Splinter of Atiesh'),

-- Maexxna (915952): 2x T3 Gloves + 2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915952, 1,     9159014, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Maexxna - 2x T3 Gloves Token'),
(915952, 2,     9159103, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Maexxna - 2x Epics'),
(915952, 3,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Maexxna - Wartorn Scraps'),
(915952, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Maexxna - Splinter of Atiesh'),

-- Noth the Plaguebringer (915954): 2x T3 Belt + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915954, 1,     9159011, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Noth - 2x T3 Belt Token'),
(915954, 2,     9159104, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Noth - 1st Epic'),
(915954, 3,     9159104, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Noth - bonus 2nd Epic'),
(915954, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Noth - Wartorn Scraps'),
(915954, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Noth - Splinter of Atiesh'),

-- Heigan the Unclean (915936): 2x T3 Belt + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915936, 1,     9159011, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Heigan - 2x T3 Belt Token'),
(915936, 2,     9159105, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Heigan - 1st Epic'),
(915936, 3,     9159105, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Heigan - bonus 2nd Epic'),
(915936, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Heigan - Wartorn Scraps'),
(915936, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Heigan - Splinter of Atiesh'),

-- Loatheb (916011): 2x T3 Legs + 2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(916011, 1,     9159015, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Loatheb - 2x T3 Legs Token'),
(916011, 2,     9159106, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Loatheb - 2x Epics'),
(916011, 3,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Loatheb - Wartorn Scraps'),
(916011, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Loatheb - Splinter of Atiesh'),

-- Instructor Razuvious (916061): 2x T3 Boots + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(916061, 1,     9159012, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Razuvious - 2x T3 Boots Token'),
(916061, 2,     9159107, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Razuvious - 1st Epic'),
(916061, 3,     9159107, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Razuvious - bonus 2nd Epic'),
(916061, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Razuvious - Wartorn Scraps'),
(916061, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Razuvious - Splinter of Atiesh'),

-- Gothik the Harvester (916060): 2x T3 Boots + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(916060, 1,     9159012, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Gothik - 2x T3 Boots Token'),
(916060, 2,     9159108, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Gothik - 1st Epic'),
(916060, 3,     9159108, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Gothik - bonus 2nd Epic'),
(916060, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Gothik - Wartorn Scraps'),
(916060, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Gothik - Splinter of Atiesh'),

-- Patchwerk (916028): 2x T3 Shoulders + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(916028, 1,     9159013, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Patchwerk - 2x T3 Shoulders Token'),
(916028, 2,     9159110, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Patchwerk - 1st Epic'),
(916028, 3,     9159110, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Patchwerk - bonus 2nd Epic'),
(916028, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Patchwerk - Wartorn Scraps'),
(916028, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Patchwerk - Splinter of Atiesh'),

-- Grobbulus (915931): 2x T3 Shoulders + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915931, 1,     9159013, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Grobbulus - 2x T3 Shoulders Token'),
(915931, 2,     9159111, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Grobbulus - 1st Epic'),
(915931, 3,     9159111, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Grobbulus - bonus 2nd Epic'),
(915931, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Grobbulus - Wartorn Scraps'),
(915931, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Grobbulus - Splinter of Atiesh'),

-- Gluth (915932): 2x Random T3 Token + 1-2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915932, 1,     9159020, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Gluth - 2x Random T3 Token'),
(915932, 2,     9159112, 100, 0, 1, 0, 1, 1, 'Classic Naxx40 Gluth - 1st Epic'),
(915932, 3,     9159112, 50,  0, 1, 0, 1, 1, 'Classic Naxx40 Gluth - bonus 2nd Epic'),
(915932, 4,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Gluth - Wartorn Scraps'),
(915932, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Gluth - Splinter of Atiesh'),

-- Thaddius (915928): 2x T3 Head + 2x Epics + Wartorn Scraps + 25% Splinter of Atiesh
(915928, 1,     9159016, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Thaddius - 2x T3 Head Token'),
(915928, 2,     9159113, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Thaddius - 2x Epics'),
(915928, 3,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Thaddius - Wartorn Scraps'),
(915928, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Thaddius - Splinter of Atiesh'),

-- Sapphiron (915989): 2x Shoulder Enchants + 2x Epics + 2-4x Frozen Rune + 30% Splinter of Atiesh
(915989, 1,     9159019, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Sapphiron - 2x Shoulder Enchant'),
(915989, 2,     9159114, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Sapphiron - 2x Epics'),
(915989, 22682, 0,       100, 0, 1, 0, 2, 4, 'Classic Naxx40 Sapphiron - Frozen Rune'),
(915989, 22726, 0,       30,  0, 1, 0, 1, 1, 'Classic Naxx40 Sapphiron - Splinter of Atiesh'),

-- Kel'Thuzad (915990): 2x T3 Rings + 2x KT Epics + 100% The Phylactery of Kel'Thuzad
(915990, 1,     9159018, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Kel''Thuzad - 2x Tier 3 Ring'),
(915990, 2,     9159115, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Kel''Thuzad - 2x Iconic Epics'),
(915990, 22520, 0,       100, 0, 1, 0, 1, 1, 'Classic Naxx40 Kel''Thuzad - The Phylactery of Kel''Thuzad');

-- Four Horsemen Chest (gameobject_loot_template 916063): 2x T3 Chest + 2x Epics (incl. Corrupted Ashbringer) + 25% Splinter of Atiesh
DELETE FROM `gameobject_loot_template` WHERE `Entry` = 916063;

INSERT INTO `gameobject_loot_template` (`Entry`, `Item`, `Reference`, `Chance`, `QuestRequired`, `LootMode`, `GroupId`, `MinCount`, `MaxCount`, `Comment`) VALUES
(916063, 1,     9159017, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Four Horsemen Chest - 2x T3 Chest Token'),
(916063, 2,     9159109, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Four Horsemen Chest - 2x Epics'),
(916063, 3,     9159021, 100, 0, 1, 0, 2, 2, 'Classic Naxx40 Four Horsemen Chest - Wartorn Scraps'),
(916063, 22726, 0,       25,  0, 1, 0, 1, 1, 'Classic Naxx40 Four Horsemen Chest - Splinter of Atiesh');

-- ---------------------------------------------------------------------------------------------------------------
-- 4. Restore Light's Hope Chapel Tier 3 exchange quests (9034..9118) and The Fall of Kel'Thuzad (9120).
--    Gated by CONDITION_ITEM (Type 2) on holding the matching Desecrated token so Level-80 servers and characters
--    without Classic Naxx40 tokens never see extra quest markers at Light's Hope Chapel.
-- ---------------------------------------------------------------------------------------------------------------
DELETE FROM `disables` WHERE `sourceType` = 1 AND `entry` IN (
    9034, 9036, 9037, 9038, 9039, 9040, 9041, 9042,
    9043, 9044, 9045, 9046, 9047, 9048, 9049, 9050,
    9054, 9055, 9056, 9057, 9058, 9059, 9060, 9061,
    9068, 9069, 9070, 9071, 9072, 9073, 9074, 9075,
    9077, 9078, 9079, 9080, 9081, 9082, 9083, 9084,
    9086, 9087, 9088, 9089, 9090, 9091, 9092, 9093,
    9095, 9096, 9097, 9098, 9099, 9100, 9101, 9102,
    9103, 9104, 9105, 9106, 9107, 9108, 9109, 9110,
    9111, 9112, 9113, 9114, 9115, 9116, 9117, 9118
);

DELETE FROM `creature_queststarter` WHERE `quest` IN (
    9034, 9036, 9037, 9038, 9039, 9040, 9041, 9042,
    9043, 9044, 9045, 9046, 9047, 9048, 9049, 9050,
    9054, 9055, 9056, 9057, 9058, 9059, 9060, 9061,
    9068, 9069, 9070, 9071, 9072, 9073, 9074, 9075,
    9077, 9078, 9079, 9080, 9081, 9082, 9083, 9084,
    9086, 9087, 9088, 9089, 9090, 9091, 9092, 9093,
    9095, 9096, 9097, 9098, 9099, 9100, 9101, 9102,
    9103, 9104, 9105, 9106, 9107, 9108, 9109, 9110,
    9111, 9112, 9113, 9114, 9115, 9116, 9117, 9118
);

DELETE FROM `creature_questender` WHERE `quest` IN (
    9034, 9036, 9037, 9038, 9039, 9040, 9041, 9042,
    9043, 9044, 9045, 9046, 9047, 9048, 9049, 9050,
    9054, 9055, 9056, 9057, 9058, 9059, 9060, 9061,
    9068, 9069, 9070, 9071, 9072, 9073, 9074, 9075,
    9077, 9078, 9079, 9080, 9081, 9082, 9083, 9084,
    9086, 9087, 9088, 9089, 9090, 9091, 9092, 9093,
    9095, 9096, 9097, 9098, 9099, 9100, 9101, 9102,
    9103, 9104, 9105, 9106, 9107, 9108, 9109, 9110,
    9111, 9112, 9113, 9114, 9115, 9116, 9117, 9118,
    9120
);

INSERT INTO `creature_queststarter` (`id`, `quest`) VALUES
-- Warrior (Korfax, Champion of the Light 16112)
(16112, 9034), (16112, 9036), (16112, 9037), (16112, 9038), (16112, 9039), (16112, 9040), (16112, 9041), (16112, 9042),
-- Paladin (Commander Eligor Dawnbringer 16115)
(16115, 9043), (16115, 9044), (16115, 9045), (16115, 9046), (16115, 9047), (16115, 9048), (16115, 9049), (16115, 9050),
-- Hunter (Huntsman Leopold 16132)
(16132, 9054), (16132, 9055), (16132, 9056), (16132, 9057), (16132, 9058), (16132, 9059), (16132, 9060), (16132, 9061),
-- Shaman (Rimblat Earthshatter 16134)
(16134, 9068), (16134, 9069), (16134, 9070), (16134, 9071), (16134, 9072), (16134, 9073), (16134, 9074), (16134, 9075),
-- Rogue (Rohan the Assassin 16131)
(16131, 9077), (16131, 9078), (16131, 9079), (16131, 9080), (16131, 9081), (16131, 9082), (16131, 9083), (16131, 9084),
-- Druid (Rayne 16135)
(16135, 9086), (16135, 9087), (16135, 9088), (16135, 9089), (16135, 9090), (16135, 9091), (16135, 9092), (16135, 9093),
-- Mage (Archmage Angela Dosantos 16116)
(16116, 9095), (16116, 9096), (16116, 9097), (16116, 9098), (16116, 9099), (16116, 9100), (16116, 9101), (16116, 9102),
-- Warlock (Mataus the Wrathcaster 16133)
(16133, 9103), (16133, 9104), (16133, 9105), (16133, 9106), (16133, 9107), (16133, 9108), (16133, 9109), (16133, 9110),
-- Priest (Father Inigo Montoy 16113)
(16113, 9111), (16113, 9112), (16113, 9113), (16113, 9114), (16113, 9115), (16113, 9116), (16113, 9117), (16113, 9118);

INSERT INTO `creature_questender` (`id`, `quest`) VALUES
-- Warrior (16112)
(16112, 9034), (16112, 9036), (16112, 9037), (16112, 9038), (16112, 9039), (16112, 9040), (16112, 9041), (16112, 9042),
-- Paladin (16115)
(16115, 9043), (16115, 9044), (16115, 9045), (16115, 9046), (16115, 9047), (16115, 9048), (16115, 9049), (16115, 9050),
-- Hunter (16132)
(16132, 9054), (16132, 9055), (16132, 9056), (16132, 9057), (16132, 9058), (16132, 9059), (16132, 9060), (16132, 9061),
-- Shaman (16134)
(16134, 9068), (16134, 9069), (16134, 9070), (16134, 9071), (16134, 9072), (16134, 9073), (16134, 9074), (16134, 9075),
-- Rogue (16131)
(16131, 9077), (16131, 9078), (16131, 9079), (16131, 9080), (16131, 9081), (16131, 9082), (16131, 9083), (16131, 9084),
-- Druid (16135)
(16135, 9086), (16135, 9087), (16135, 9088), (16135, 9089), (16135, 9090), (16135, 9091), (16135, 9092), (16135, 9093),
-- Mage (16116)
(16116, 9095), (16116, 9096), (16116, 9097), (16116, 9098), (16116, 9099), (16116, 9100), (16116, 9101), (16116, 9102),
-- Warlock (16133)
(16133, 9103), (16133, 9104), (16133, 9105), (16133, 9106), (16133, 9107), (16133, 9108), (16133, 9109), (16133, 9110),
-- Priest + The Fall of Kel'Thuzad (Father Inigo Montoy 16113)
(16113, 9111), (16113, 9112), (16113, 9113), (16113, 9114), (16113, 9115), (16113, 9116), (16113, 9117), (16113, 9118),
(16113, 9120);

DELETE FROM `conditions` WHERE `SourceTypeOrReferenceId` = 19 AND `SourceEntry` BETWEEN 9034 AND 9118;

INSERT INTO `conditions` (`SourceTypeOrReferenceId`, `SourceGroup`, `SourceEntry`, `SourceId`, `ElseGroup`, `ConditionTypeOrReference`, `ConditionTarget`, `ConditionValue1`, `ConditionValue2`, `ConditionValue3`, `NegativeCondition`, `ErrorType`, `ErrorTextId`, `ScriptName`, `Comment`)
SELECT 19, 0, q.`ID`, 0, 0, 2, 0, q.`RequiredItemId1`, 1, 0, 0, 0, 0, '', CONCAT('Classic Naxx40 T3 - requires token ', q.`RequiredItemId1`)
FROM `quest_template` q
WHERE q.`ID` IN (
    9034, 9036, 9037, 9038, 9039, 9040, 9041, 9042,
    9043, 9044, 9045, 9046, 9047, 9048, 9049, 9050,
    9054, 9055, 9056, 9057, 9058, 9059, 9060, 9061,
    9068, 9069, 9070, 9071, 9072, 9073, 9074, 9075,
    9077, 9078, 9079, 9080, 9081, 9082, 9083, 9084,
    9086, 9087, 9088, 9089, 9090, 9091, 9092, 9093,
    9095, 9096, 9097, 9098, 9099, 9100, 9101, 9102,
    9103, 9104, 9105, 9106, 9107, 9108, 9109, 9110,
    9111, 9112, 9113, 9114, 9115, 9116, 9117, 9118
) AND q.`RequiredItemId1` BETWEEN 22349 AND 22372;

-- Maexxna: "Web Wrap - Kill Webs" (52512) is an instant kill on the nearest unit by entry, and without a condition that was
-- the nearest player: six raiders beside a web died at once when its victim died. It kills Web Wraps (16486).
DELETE FROM `conditions` WHERE `SourceTypeOrReferenceId` = 13 AND `SourceEntry` = 52512;
INSERT INTO `conditions` (`SourceTypeOrReferenceId`, `SourceGroup`, `SourceEntry`, `SourceId`, `ElseGroup`, `ConditionTypeOrReference`, `ConditionTarget`, `ConditionValue1`, `ConditionValue2`, `ConditionValue3`, `NegativeCondition`, `ErrorType`, `ErrorTextId`, `ScriptName`, `Comment`)
VALUES (13, 1, 52512, 0, 0, 31, 0, 3, 16486, 0, 0, 0, 0, '', 'Web Wrap - Kill Webs targets Web Wrap');

-- Heigan's Eruption (29371) comes from the fissures themselves: its damage is scaled to level 60 by a spell script.
DELETE FROM `spell_script_names` WHERE `spell_id` = 29371 AND `ScriptName` = 'spell_ga_classic_naxx_eruption';
INSERT INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES (29371, 'spell_ga_classic_naxx_eruption');
-- Patchwerk's Hateful Strike goes to the one with the most health of three (ClassicNaxx.cpp).
DELETE FROM `spell_script_names` WHERE `spell_id` = 41926 AND `ScriptName` = 'spell_ga_classic_naxx_hateful_strike';
INSERT INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES (41926, 'spell_ga_classic_naxx_hateful_strike');

-- Loatheb's spores (29234) come every twelve seconds for forty players.
DELETE FROM `spell_script_names` WHERE `spell_id` = 29234 AND `ScriptName` = 'spell_ga_classic_naxx_spores';
INSERT INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES (29234, 'spell_ga_classic_naxx_spores');
