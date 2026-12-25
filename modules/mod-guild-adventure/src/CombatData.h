/*
 * CombatData: Classic-60 curated combat reference tables (boss entries, priority dispels, fear-cast names,
 * and hunter pet diet foods) shared by FightProfiles, BotDriver, and Phase-4 PetController.
 */

#ifndef MOD_GUILD_ADVENTURE_COMBAT_DATA_H
#define MOD_GUILD_ADVENTURE_COMBAT_DATA_H

#include "Define.h"
#include "GuildAdventureUtil.h"
#include "SpellInfo.h"
#include <string_view>
#include <unordered_set>

namespace GuildAdventure::CombatData
{
    // Classic dungeon and raid boss creature entries (RFC through Naxxramas-60 + Heroic Training Dummy 31146),
    // ensuring `tboss` and boss heuristics recognize Classic bosses even when CREATURE_FLAG_EXTRA_INSTANCE_BIND
    // / IsDungeonBoss() is not set on mini-bosses.
    inline bool IsClassicBossEntry(uint32 entry)
    {
        static std::unordered_set<uint32> const bosses = {
            31146, // Heroic Training Dummy
            // Ragefire Chasm
            11517, 11520, 11518, 11519, 17830,
            // The Deadmines
            644, 3586, 643, 642, 1763, 646, 645, 647, 639, 596, 626, 599,
            // Wailing Caverns
            5775, 3670, 3673, 3669, 3654, 3674, 3653, 3671, 5912, 3672, 3655, 3652,
            // Shadowfang Keep
            3914, 3886, 4279, 3887, 4278, 4274, 3927, 14682, 4275, 3872,
            // Blackfathom Deeps
            4887, 4831, 12902, 6243, 12876, 4830, 4832, 4829,
            // Stormwind Stockade
            1716, 1663, 1717, 1666, 1696, 1720,
            // Razorfen Kraul
            4421, 4420, 4422, 4428, 4424, 6168, 4425, 4842,
            // Gnomeregan
            7800, 7079, 7361, 6235, 6229, 6228, 6231,
            // Scarlet Monastery (GY / Library / Armory / Cathedral)
            3983, 6488, 6490, 6489, 14693, 4543, 23682, 23800,
            3974, 6487, 3975, 4542, 3976, 3977,
            // Razorfen Downs
            7355, 14686, 7356, 7357, 8567, 7354, 7358,
            // Uldaman
            7057, 6910, 7228, 7023, 7206, 7291, 4854, 2748, 6906,
            // Zul'Farrak
            10082, 10080, 7272, 8127, 7271, 7274, 7275, 7796, 7797, 7267, 10081, 7795, 7273, 7608, 7606, 7604,
            // Maraudon
            13742, 13741, 13740, 13739, 12236, 13738, 13282, 12258, 12237, 12225, 12203, 13601, 13596, 12201,
            // Sunken Temple
            1063, 5400, 5713, 5715, 5714, 5717, 5712, 5716, 5399, 5401, 8580, 8443, 5711, 5710,
            5721, 5720, 5719, 5722, 5709,
            // Blackrock Depths
            9018, 9025, 9319, 9031, 9029, 9027, 9028, 9032, 9030, 16059,
            9024, 9041, 9042, 9476, 9056, 9017, 9016, 9033, 8983,
            9543, 9537, 9502, 9499, 23872,
            9156, 8923, 17808, 9039, 9040, 9037, 9034, 9038, 9036, 9938, 10076, 8929, 9019,
            // Dire Maul (Arena / East / North / West)
            11447, 11498, 11497,
            14354, 14327, 14349, 13280, 11490, 11492, 16097,
            14326, 14322, 14321, 14323, 14325, 14324, 11501,
            11489, 11487, 11467, 11488, 14690, 11496, 14506, 11486,
            // Lower Blackrock Spire
            10263, 9218, 9219, 9217, 9196, 9236, 9237, 16080, 9596, 10596, 10376, 10584, 9736, 10220, 10268, 9718, 9568,
            // Stratholme
            10393, 14684, 11058, 10558, 10516, 16387, 11143, 10808, 11032, 11120, 10997, 10811, 10813, 16101, 16102,
            10809, 10437, 10436, 11121, 10438, 10435, 10439, 10440,
            17913, 17911, 17910, 17914, 17912,
            // Scholomance
            14861, 10506, 14695, 10503, 11622, 14516, 10433, 10432, 16118, 10508, 10505, 11261, 10901, 10507, 10504, 10502, 1853,
            // Upper Blackrock Spire
            9816, 10264, 10509, 10899, 10339, 10429, 10430, 16042, 10363,
            // Zul'Gurub
            14517, 14507, 14510, 11382, 15114, 14509, 14515, 11380, 14834, 15082, 15083, 15084, 15085,
            // Onyxia's Lair
            10184,
            // Molten Core
            12118, 11982, 12259, 12057, 12056, 12264, 12098, 11988, 12018, 11502,
            // Blackwing Lair
            12435, 13020, 12017, 11983, 14601, 11981, 14020, 11583, 12557, 10162,
            // Ruins of Ahn'Qiraj (AQ20)
            15348, 15341, 15340, 15370, 15369, 15339,
            // Temple of Ahn'Qiraj (AQ40)
            15263, 15511, 15543, 15544, 15516, 15510, 15299, 15509, 15276, 15275, 15517, 15727, 15589,
            // Naxxramas
            30549, 16803, 15930, 15929, 15956, 15953, 15952, 16028, 15931, 15932, 15928,
            15954, 15936, 16011, 16061, 16060, 16065, 16064, 16062, 16063, 15989, 15990, 25465,
            // Classic World Bosses (Azuregos, Lord Kazzak, Emerald Dragons)
            6109, 12397, 14887, 14888, 14889, 14890
        };
        return bosses.count(entry) != 0;
    }

    // Curated Classic/WotLK fear casts that may lack a clean top-level MECHANIC_FEAR flag on the casting wrapper spell
    // (augments the mechanic/aura check in FightProfiles::IsFearSpellInfo).
    inline bool IsSpecialFearSpell(SpellInfo const* info)
    {
        if (!info)
            return false;
        std::string_view const name(info->SpellName[0] ? info->SpellName[0] : "");
        if (name.empty())
            return false;
        static std::unordered_set<std::string_view> const fearNames = {
            "Aura of Fear", "Bellowing Roar", "Corrupted Fear", "Cowering Roar", "Dreadful Fright",
            "Fear", "Flash Bomb", "Frightening Shriek", "Howl of Terror", "Intimidating Roar",
            "Intimidating Shout", "Panic", "Presence of Death", "Psychic Scream", "Repulsive Gaze",
            "Run Away!", "Scare Beast", "Terrify", "Terrifying Howl", "Terrifying Roar",
            "Terrifying Screech", "Warlock Terror", "Wings of Despair"
        };
        return fearNames.count(name) != 0;
    }

    // Curated high-priority dungeon/raid debuffs (Magic, Curse, Disease, Poison) prioritized by
    // GuildPartyMemberToDispelValue above generic nuisance debuffs.
    inline bool IsPriorityDispelSpell(SpellInfo const* info)
    {
        if (!info || info->IsPositive())
            return false;
        std::string_view const name(info->SpellName[0] ? info->SpellName[0] : "");
        if (name.empty())
            return false;
        switch (info->Dispel)
        {
            case DISPEL_MAGIC:
            {
                static std::unordered_set<std::string_view> const magic = {
                    "Hammer of Justice", "Polymorph", "Crystalline Slumber", "Wavering Will", "Chains of Ice",
                    "Enveloping Winds", "Mind Tremor", "Petrify", "Mark of Shadow", "Hex", "Psychic Scream",
                    "Sleep", "Pacify", "Amplify Damage", "Slow", "Cripple", "Freeze Solid",
                    "Ignite Mana", "Impending Doom", "Panic", "Magma Shackles", "Dominate Mind",
                    "Brood Affliction: Blue",
                    "Living Bomb", "Immolate", "Arcane Bomb", "Shazzrah's Curse", "Lucifron's Curse"
                };
                return magic.count(name) != 0;
            }
            case DISPEL_CURSE:
            {
                static std::unordered_set<std::string_view> const curse = {
                    "Veil of Shadow", "Curse of Tongues", "Curse of Tuten'kash", "Curse of the Deadwood",
                    "Dark Energy", "Curse of Blood", "Shrink", "Curse of the Firebrand", "Curse of Weakness",
                    "Cursed Blood", "Aural Shock", "Curse of Impotence", "Call of the Grave",
                    "Curse of the Darkmaster", "Piercing Shadow", "Gehennas' Curse", "Lucifron's Curse",
                    "Shazzrah's Curse", "Curse of Recklessness", "Brood Affliction: Black",
                    "Curse of the Plaguebringer", "Life Drain"
                };
                return curse.count(name) != 0;
            }
            case DISPEL_DISEASE:
            {
                static std::unordered_set<std::string_view> const disease = {
                    "Diseased Shot", "Plague Cloud", "Ghoul Rot", "Noxious Catalyst", "Wandering Plague",
                    "Brood Affliction: Red", "Decrepit Fever", "Mortal Wound"
                };
                return disease.count(name) != 0;
            }
            case DISPEL_POISON:
            {
                static std::unordered_set<std::string_view> const poison = {
                    "Venom Sting", "Leech Poison", "Slowing Poison", "Deadly Poison", "Poison Bolt",
                    "Poison", "Poison Bolt Volley", "Brood Affliction: Green", "Noxious Poison", "Viper Sting",
                    "Venom Spit", "Corrosive Poison", "Hive'Zara Catalyst", "Necrotic Poison"
                };
                return poison.count(name) != 0;
            }
            default:
                return false;
        }
    }
}

#endif
