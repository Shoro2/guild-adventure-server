/*
 * ClassicNaxx: native Level-60 40-player Naxxramas (map 533).
 *
 * Authentic Vanilla Level-60 stats, Spell.dbc-verified spell scaling, EPL entrance/exit routing, and non-destructive
 * Classic Naxx40 loot cross-referenced against GA_world, Spell.dbc, and ZhengPeiRu21/mod-individual-progression (MIT).
 */

#include "ClassicNaxx.h"
#include "Chat.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "GameObjectAI.h"
#include "GameTime.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureSettings.h"
#include "Log.h"
#include "LootMgr.h"
#include "Map.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"
#include "ThreatManager.h"
#include "World.h"
#include <algorithm>
#include <array>

using namespace GuildAdventure;

namespace
{
    struct ClassicNaxxStatEntry
    {
        uint32 entry;
        uint8 level;
        uint32 health;
        int32 armor;
        float meleeScale; // relative to stock WotLK DamageModifier (35 on bosses, 7.5 on elites)
    };

    // Explicit Classic Level-60 40-man tuning for all 15 Naxxramas bosses, sub-bosses, and key encounter adds.
    // All other Map 533 creatures >= Lv 70 are scaled generically to Vanilla exp=0 via creature_classlevelstats.
    constexpr std::array<ClassicNaxxStatEntry, 44> ClassicNaxxStats = {{
        // Arachnid Quarter
        { 15956, 63, 1600000, 4641, 0.62f }, // Anub'Rekhan
        { 15953, 63, 1650000, 4641, 0.62f }, // Grand Widow Faerlina
        { 15952, 63, 2500000, 4641, 0.65f }, // Maexxna
        { 16573, 61,  135000, 4100, 0.65f }, // Crypt Guard
        { 16698, 60,    6500, 3400, 0.65f }, // Corpse Scarab
        { 16506, 61,   42000, 3800, 0.65f }, // Naxxramas Worshipper
        { 16505, 61,   75000, 4000, 0.65f }, // Naxxramas Follower
        { 16486, 60,    5800, 3200, 1.00f }, // Web Wrap (must be breakable quickly by Lv 60 raiders)
        { 17055, 60,    6800, 3400, 0.65f }, // Maexxna Spiderling

        // Plague Quarter
        { 15954, 63, 1850000, 4641, 0.60f }, // Noth the Plaguebringer
        { 15936, 63, 1950000, 4641, 0.60f }, // Heigan the Unclean
        { 16011, 63, 4900000, 4641, 0.62f }, // Loatheb (Fungal Creep +50% crit compensates high HP)
        { 16984, 60,   38000, 3800, 0.65f }, // Plagued Warrior
        { 16983, 61,   52000, 4000, 0.65f }, // Plagued Champion
        { 16981, 61,   58000, 4000, 0.65f }, // Plagued Guardian
        { 16286, 60,    1200, 1000, 1.00f }, // Spore

        // Military Quarter
        { 16061, 63, 2050000, 4641, 0.65f }, // Instructor Razuvious
        { 16803, 62,  310000, 4300, 0.65f }, // Death Knight Understudy
        { 16060, 63,  950000, 4641, 0.58f }, // Gothik the Harvester
        { 16124, 60,   16000, 3600, 0.65f }, // Unrelenting Trainee
        { 16125, 61,   38000, 4000, 0.65f }, // Unrelenting Death Knight
        { 16126, 61,   48000, 4100, 0.65f }, // Unrelenting Rider
        { 16127, 60,   14000, 3600, 0.65f }, // Spectral Trainee
        { 16148, 61,   32000, 4000, 0.65f }, // Spectral Death Knight
        { 16149, 61,   22000, 3800, 0.65f }, // Spectral Horse
        { 16150, 61,   38000, 4000, 0.65f }, // Spectral Rider
        { 16063, 63,  680000, 4641, 0.58f }, // Sir Zeliek
        { 16064, 63,  680000, 4641, 0.60f }, // Thane Korth'azz
        { 16065, 63,  680000, 4641, 0.58f }, // Lady Blaumeux
        { 30549, 63,  680000, 4641, 0.60f }, // Baron Rivendare

        // Construct Quarter
        { 16028, 63, 3850000, 4641, 0.72f }, // Patchwerk
        { 15931, 63, 2100000, 4641, 0.62f }, // Grobbulus
        { 16290, 61,   55000, 4000, 0.65f }, // Fallout Slime
        { 15932, 63, 2200000, 4641, 0.62f }, // Gluth
        { 16360, 60,   36000, 3600, 0.60f }, // Zombie Chow (5% HP after Decimate -> ~1,800)
        { 15928, 63, 3750000, 4641, 0.65f }, // Thaddius (Polarity Shift damage bonus)
        { 15929, 63,  720000, 4641, 0.62f }, // Stalagg
        { 15930, 63,  720000, 4641, 0.62f }, // Feugen

        // Frostwyrm Lair
        { 15989, 63, 3400000, 4641, 0.65f }, // Sapphiron
        { 15990, 63, 3200000, 4641, 0.65f }, // Kel'Thuzad
        { 16427, 60,    7500, 3400, 0.60f }, // Soldier of the Frozen Wastes
        { 16428, 61,   65000, 4100, 0.65f }, // Unstoppable Abomination
        { 16429, 61,   42000, 3800, 0.65f }, // Soul Weaver
        { 16441, 63,  320000, 4500, 0.65f }, // Guardian of Icecrown
    }};

    ClassicNaxxStatEntry const* FindStatEntry(uint32 entry)
    {
        for (ClassicNaxxStatEntry const& stat : ClassicNaxxStats)
            if (stat.entry == entry)
                return &stat;
        return nullptr;
    }

    struct LootSwapPair
    {
        uint32 wotlkId;
        uint32 classicId;
    };

    constexpr std::array<LootSwapPair, 16> CreatureLootSwaps = {{
        { 15956, 915956 }, // Anub'Rekhan
        { 15953, 915953 }, // Grand Widow Faerlina
        { 15952, 915952 }, // Maexxna
        { 15954, 915954 }, // Noth the Plaguebringer
        { 15936, 915936 }, // Heigan the Unclean
        { 16011, 916011 }, // Loatheb
        { 16061, 916061 }, // Instructor Razuvious
        { 16060, 916060 }, // Gothik the Harvester
        { 16028, 916028 }, // Patchwerk
        { 15931, 915931 }, // Grobbulus
        { 15932, 915932 }, // Gluth
        { 15928, 915928 }, // Thaddius
        { 15989, 915989 }, // Sapphiron
        { 15990, 915990 }, // Kel'Thuzad
        { 100003, ClassicNaxxTrashLootId }, // Naxxramas trash (general)
        { 100004, ClassicNaxxTrashLootId }, // Naxxramas trash (arachnid)
    }};

    void ApplyClassicStats(Creature* creature)
    {
        if (!creature || !creature->FindMap() || creature->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive())
            return;

        CreatureTemplate const* cInfo = creature->GetCreatureTemplate();
        if (!cInfo)
            return;

        // Leave critters, combat dummies, Mr. Bigglesworth, and non-combat triggers untouched unless >= Lv 70.
        uint8 targetLevel = 0;
        uint32 targetHealth = 0;
        int32 targetArmor = 0;

        if (ClassicNaxxStatEntry const* explicitStat = FindStatEntry(creature->GetEntry()))
        {
            targetLevel = explicitStat->level;
            targetHealth = explicitStat->health;
            targetArmor = explicitStat->armor;
        }
        else if (creature->GetLevel() >= 70 || cInfo->minlevel >= 70)
        {
            uint32 const rawLevel = std::max<uint32>(creature->GetLevel(), cInfo->minlevel);
            targetLevel = uint8(std::clamp<uint32>(rawLevel > 20 ? rawLevel - 20 : 60, 60, 63));
            CreatureBaseStats const* baseStats = sObjectMgr->GetCreatureBaseStats(targetLevel, cInfo->unit_class);
            if (!baseStats)
                return;
            targetHealth = std::max<uint32>(500, uint32(float(baseStats->BaseHealth[0]) * std::max(0.1f, cInfo->ModHealth)));
            targetArmor = std::max<int32>(100, int32(float(baseStats->BaseArmor) * std::max(0.1f, cInfo->ModArmor)));
        }
        else
        {
            return;
        }

        if (creature->GetLevel() != targetLevel)
            creature->SetLevel(targetLevel);

        float const healthPct = creature->IsAlive() && creature->GetMaxHealth() > 0 ? creature->GetHealthPct() : 100.0f;
        creature->SetCreateHealth(targetHealth);
        creature->SetStatFlatModifier(UNIT_MOD_HEALTH, BASE_VALUE, float(targetHealth));
        creature->SetMaxHealth(targetHealth);
        if (creature->IsAlive())
            creature->SetHealth(std::max<uint32>(1, uint32(float(targetHealth) * healthPct / 100.0f)));

        creature->SetStatFlatModifier(UNIT_MOD_ARMOR, BASE_VALUE, float(targetArmor));
        creature->SetArmor(targetArmor);

        if (CreatureBaseStats const* stats = sObjectMgr->GetCreatureBaseStats(targetLevel, cInfo->unit_class))
        {
            float const baseDmg = stats->BaseDamage[0];
            creature->SetBaseWeaponDamage(BASE_ATTACK, MINDAMAGE, baseDmg);
            creature->SetBaseWeaponDamage(BASE_ATTACK, MAXDAMAGE, baseDmg * 1.5f);
            creature->SetBaseWeaponDamage(OFF_ATTACK, MINDAMAGE, baseDmg);
            creature->SetBaseWeaponDamage(OFF_ATTACK, MAXDAMAGE, baseDmg * 1.5f);
            creature->SetBaseWeaponDamage(RANGED_ATTACK, MINDAMAGE, baseDmg);
            creature->SetBaseWeaponDamage(RANGED_ATTACK, MAXDAMAGE, baseDmg * 1.5f);
            creature->SetStatFlatModifier(UNIT_MOD_ATTACK_POWER, BASE_VALUE, stats->AttackPower);
            creature->SetStatFlatModifier(UNIT_MOD_ATTACK_POWER_RANGED, BASE_VALUE, stats->RangedAttackPower);
            creature->UpdateDamagePhysical(BASE_ATTACK);
        }
    }

    // What a boss makes a raider do to itself or to the raid: the caster is a player, the spell is the boss's, and it is
    // scaled like the others. (Maexxna's Web Wrap is cast by its victim: 2700 to 3100 a tick at level 60, a healer dead at
    // the second, 2026-12-27.)
    bool IsBossSpellOfPlayer(SpellInfo const* spellInfo)
    {
        switch (spellInfo ? spellInfo->Id : 0)
        {
            case 28622: // Maexxna Web Wrap
            case 28206: // Grobbulus Mutagen Explosion
            case 28062: // Thaddius Positive Charge
            case 28085: // Thaddius Negative Charge
                return true;
            default:
                return false;
        }
    }

    // Spell.dbc-verified Level-60 multipliers for WotLK-inflated Naxxramas spells on map 533.
    float ClassicNaxxSpellMultiplier(SpellInfo const* spellInfo, int32 rawDamage)
    {
        if (!spellInfo)
            return 1.0f;

        switch (spellInfo->Id)
        {
            // Keep iconic wipe/percentage mechanics authentic (unscaled)
            case 28524: // Sapphiron Frost Breath (Ice Block LoS check)
            case 27812: // Kel'Thuzad Void Blast (Shadow Fissure dodge check)
            case 28375: // Gluth Decimate (sets targets to 5% HP)
            case 27808: // Kel'Thuzad Frost Blast (percentage-based ice tomb)
            case 27820: // Kel'Thuzad Mana Detonation (scales from target's own Lv 60 mana pool)
                return 1.0f;

            // Arachnid Quarter
            case 28783: return 0.38f; // Anub'Rekhan Impale (4.8k-6.2k -> ~1.8k-2.3k)
            case 28786: return 0.50f; // Anub'Rekhan Locust Swarm (1.3k-1.7k -> ~650-840/tick)
            case 28796: return 0.38f; // Faerlina Poison Bolt Volley (2.6k-3.4k -> ~1.0k-1.3k)
            case 28794: return 0.40f; // Faerlina Rain of Fire (2.3k-2.7k -> ~925-1075)
            case 29484: return 0.65f; // Maexxna Web Spray (1.75k-2.25k -> ~1.1k-1.5k)
            case 28741: return 0.40f; // Maexxna Poison Shock (3.5k-4.5k -> ~1.4k-1.8k)
            case 28622: return 0.25f; // Maexxna Web Wrap DoT (2.9k-3.6k -> ~730-890/tick)

            // Plague Quarter
            case 29214: return 0.40f; // Noth Wrath of the Plaguebringer (3.7k-4.3k -> ~1.5k-1.7k)
            case 29998: return 0.17f; // Heigan Decrepit Fever (3.0k -> ~510/tick, 500 at level 60)
            case 29371: return 0.55f; // Heigan Eruption (6.65k-7.35k -> ~3.65k-4.04k)
            case 30122: return 0.50f; // Heigan Plague Cloud (7.5k -> ~3.75k)
            // (Both together what his Poison Aura did at level 60, about 800 in half a minute. With 200 a second, a third of a
            // raider's health each time, the raid had half its health left when the first Doom came, 2026-12-27.)
            case 29865: return 0.40f; // Loatheb Deathbloom (200 -> 80/s)
            case 55594: return 0.27f; // Loatheb Deathbloom final tick (1.2k -> ~320)
            case 29204: return 0.64f; // Loatheb Inevitable Doom (4.0k -> ~2.56k)

            // Military Quarter
            case 55543: return 0.40f; // Razuvious Disrupting Shout (4.3k-4.7k -> ~1.7k-1.9k)
            case 29107: return 0.25f; // Razuvious Disrupting Shout alt (7.1k-7.9k -> ~1.8k-2.0k)
            case 55550: return 0.35f; // Razuvious Jagged Knife (5.1k-5.9k + 2k -> ~1.8k-2.1k + 700)
            case 29317: return 0.42f; // Gothik Shadow Bolt (2.9k-3.5k -> ~1.2k-1.5k)
            case 27831: return 0.40f; // Gothik Shadow Bolt Volley (3.8k-4.2k -> ~1.5k-1.7k)
            case 27994: return 0.38f; // Gothik Drain Life (1.2k -> ~456)
            case 27993: return 0.42f; // Gothik Stomp (2.3k-2.7k -> ~970-1130)
            case 28836: return 0.55f; // Four Horsemen Mark Damage
            case 28884: return 0.62f; // Thane Korth'azz Meteor (13.8k-15.2k split -> ~8.5k-9.4k)
            case 57374: // Lady Blaumeux Shadow Bolt (2.4k-2.6k -> ~1.0k-1.2k)
            case 57376: return 0.44f; // Sir Zeliek Holy Bolt
            case 57381: // Lady Blaumeux Unyielding Pain (5.7k-6.3k -> ~2.4k-2.7k)
            case 57377: return 0.43f; // Sir Zeliek Condemnation
            case 28882: return 0.50f; // Baron Rivendare Unholy Shadow (2.2k-2.6k -> ~1.1k-1.3k)

            // Construct Quarter
            case 41926: return 0.65f; // Patchwerk Hateful Strike (27.7k-32.2k -> ~18k-21k pre-armor -> ~6k-7.5k on tank)
            case 28308: return 0.85f; // Patchwerk Hateful Strike alt
            case 32309: return 0.40f; // Patchwerk Slime Bolt (8.3k-9.7k -> ~3.3k-3.9k)
            case 28206: return 0.30f; // Grobbulus Mutagen Explosion (9.5k-10.5k -> ~2.85k-3.15k)
            case 28157: return 0.35f; // Grobbulus Slime Spray (6.3k-7.7k -> ~2.2k-2.7k)
            case 28241: return 0.40f; // Grobbulus Poison Cloud (2.8k-3.2k -> ~1.1k-1.3k)
            case 28137: return 0.40f; // Grobbulus Slime Stream (2.0k -> ~800)
            case 28099: return 0.40f; // Thaddius Tesla Shock (6.6k-8.4k -> ~2.6k-3.4k)
            case 28135: return 0.10f; // Feugen Static Field (2.5k every 3 s; at level 60 500 every 6 s -> 250)
            case 28299: return 0.43f; // Thaddius Ball Lightning (17.5k-22.5k -> ~7.5k-9.7k)
            case 28167: return 0.46f; // Thaddius Chain Lightning (4.2k-4.8k -> ~1.9k-2.2k)
            case 28062: // Thaddius Positive Charge (4.5k -> ~2.0k)
            case 28085: return 0.45f; // Thaddius Negative Charge
            case 28433: return 0.22f; // Living Poison Explode (28.1k-31.9k -> ~6.2k-7.0k)

            // Frostwyrm Lair
            // (At level 60 it was 600 every 2 s, and every raid stood there in frost resistance gear that took half of it. This
            // raid has none and plays without: 600 would ask 12 000 healing a second for seven minutes.)
            case 28531: return 0.25f; // Sapphiron Frost Aura (1.2k -> ~300/2s)
            case 55697: return 0.58f; // Sapphiron Tail Sweep (1.5k-2.5k -> ~870-1450)
            case 28547: return 0.40f; // Sapphiron Chill / Blizzard (3.5k-4.5k -> ~1.4k-1.8k)
            case 28542: return 0.50f; // Sapphiron Life Drain (2.2k-2.8k -> ~1.1k-1.4k)
            case 28522: return 0.37f; // Sapphiron Icebolt (7.1k-7.9k -> ~2.6k-2.9k)
            case 28478: return 0.40f; // Kel'Thuzad Frostbolt Single (10.1k-12.9k -> ~4.0k-5.2k)
            case 28479: return 0.40f; // Kel'Thuzad Frostbolt Volley (4.5k-5.5k -> ~1.8k-2.2k)
            case 55807: return 0.40f; // Kel'Thuzad Frostbolt alt (7.2k-8.8k -> ~2.9k-3.5k)

            default:
                break;
        }

        // Generic fallback for WotLK Level-80 Naxxramas trash spells (IDs >= 50000) and heavy unscaled nukes.
        if (spellInfo->Id >= 50000)
            return 0.38f;
        if (rawDamage > 1800)
            return 0.50f;
        return 1.0f;
    }

    class ClassicNaxxWorldScript : public WorldScript
    {
    public:
        ClassicNaxxWorldScript() : WorldScript("GuildAdventureClassicNaxxWorldScript") { }

        void OnStartup() override
        {
            if (!IsClassicNaxxActive())
                return;

            // Restore authentic 40-player raid cap and 7-day Classic reset timer on Map 533 (Naxxramas),
            // and lower the in-memory dungeon_access_template minimum level from WotLK 80 to Classic 55
            // (non-destructive: GA_world.dungeon_access_template stays untouched for Cap-80 servers).
            constexpr uint32 ClassicNaxxResetSecs = 7 * DAY;
            sMapDifficultyMap[MAKE_PAIR32(ClassicNaxxMapId, RAID_DIFFICULTY_10MAN_NORMAL)] =
                MapDifficulty(ClassicNaxxResetSecs, 40, false);
            sMapDifficultyMap[MAKE_PAIR32(ClassicNaxxMapId, RAID_DIFFICULTY_25MAN_NORMAL)] =
                MapDifficulty(ClassicNaxxResetSecs, 40, false);
            for (Difficulty diff : { RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL })
                if (DungeonProgressionRequirements const* req = sObjectMgr->GetAccessRequirement(ClassicNaxxMapId, diff))
                    const_cast<DungeonProgressionRequirements*>(req)->levelMin = 55;

            LOG_INFO("module", "mod-guild-adventure: Classic Naxxramas enabled (level 60, min-level 55, 40-player cap, EPL Plaguewood entrance, Classic loot 915900..916063)");
        }
    };

    class ClassicNaxxPlayerScript : public PlayerScript
    {
    public:
        ClassicNaxxPlayerScript() : PlayerScript("GuildAdventureClassicNaxxPlayerScript") { }

        bool OnPlayerNotAvoidSatisfy(Player* player, DungeonProgressionRequirements const* /*ar*/,
            uint32 targetMap, bool /*report*/) override
        {
            if (targetMap == ClassicNaxxMapId && IsClassicNaxxActive() && player && player->GetLevel() >= 55)
                return false;
            return true;
        }

        bool OnPlayerBeforeTeleport(Player* player, uint32 mapid, float /*x*/, float /*y*/, float /*z*/,
            float /*orientation*/, uint32 options, Unit* /*target*/) override
        {
            // Redirect stock WotLK Naxxramas exit portals (map 533 -> Northrend Dragonblight map 571) back to the
            // authentic Eastern Plaguelands Plaguewood entrance on Cap-60 servers.
            if (IsClassicNaxxActive() && player && player->GetMapId() == ClassicNaxxMapId && mapid == 571)
            {
                player->TeleportTo(ClassicNaxxEntranceMap, ClassicNaxxEntranceX, ClassicNaxxEntranceY,
                    ClassicNaxxEntranceZ, ClassicNaxxEntranceO, options);
                return false;
            }
            return true;
        }
    };

    class ClassicNaxxCreatureScript : public AllCreatureScript
    {
    public:
        ClassicNaxxCreatureScript() : AllCreatureScript("GuildAdventureClassicNaxxCreatureScript") { }

        void OnBeforeCreatureSelectLevel(CreatureTemplate const* cinfo, Creature* creature, uint8& level) override
        {
            if (!cinfo || !creature || !creature->FindMap() || creature->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive())
                return;
            if (ClassicNaxxStatEntry const* stat = FindStatEntry(cinfo->Entry))
                level = stat->level;
            else if (level >= 70)
                level = uint8(std::clamp<uint32>(level > 20 ? level - 20 : 60, 60, 63));
        }

        void OnCreatureSelectLevel(CreatureTemplate const* /*cinfo*/, Creature* creature) override
        {
            ApplyClassicStats(creature);
        }

        void OnCreatureAddWorld(Creature* creature) override
        {
            ApplyClassicStats(creature);
        }
    };

    class ClassicNaxxUnitScript : public UnitScript
    {
    public:
        ClassicNaxxUnitScript() : UnitScript("GuildAdventureClassicNaxxUnitScript") { }

        void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
        {
            if (!target || !attacker || attacker->IsPlayer() || !target->FindMap() ||
                target->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive() || damage == 0)
                return;

            // Keep Death Knight Understudy damage against Instructor Razuvious balanced.
            if (attacker->GetEntry() == 16803)
                return;

            float scale = 0.68f;
            if (ClassicNaxxStatEntry const* stat = FindStatEntry(attacker->GetEntry()))
                scale = stat->meleeScale;
            if (scale < 0.999f)
                damage = std::max<uint32>(1, uint32(float(damage) * scale));
        }

        void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* spellInfo) override
        {
            if (!target || !target->FindMap() || target->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive())
                return;
            if (attacker && attacker->IsPlayer() && !IsBossSpellOfPlayer(spellInfo))
                return;
            if (damage <= 0)
                return;

            float const mult = ClassicNaxxSpellMultiplier(spellInfo, damage);
            if (mult < 0.999f)
                damage = std::max<int32>(1, int32(float(damage) * mult));
        }

        void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo) override
        {
            if (!target || !target->FindMap() || target->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive())
                return;
            if (attacker && attacker->IsPlayer() && !IsBossSpellOfPlayer(spellInfo))
                return;
            if (damage == 0)
                return;

            float const mult = ClassicNaxxSpellMultiplier(spellInfo, int32(damage));
            if (mult < 0.999f)
                damage = std::max<uint32>(1, uint32(float(damage) * mult));
        }
    };

    // Non-destructive Classic Naxxramas loot swap inside Loot::FillLoot (fires before group loot rolls and client packets).
    class ClassicNaxxLootScript : public MiscScript
    {
    public:
        ClassicNaxxLootScript()
            : MiscScript("GuildAdventureClassicNaxxLootScript", { MISCHOOK_ON_AFTER_LOOT_TEMPLATE_PROCESS })
        { }

        void OnAfterLootTemplateProcess(Loot* loot, LootTemplate const* tab, LootStore const& store,
            Player* lootOwner, bool /*personal*/, bool /*noEmptyError*/, uint16 lootMode) override
        {
            if (!loot || !tab || !lootOwner || !lootOwner->FindMap() ||
                lootOwner->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive())
                return;

            if (&store == &LootTemplates_Creature)
            {
                for (LootSwapPair const& pair : CreatureLootSwaps)
                {
                    if (tab != LootTemplates_Creature.GetLootFor(pair.wotlkId))
                        continue;
                    if (LootTemplate const* classicTab = LootTemplates_Creature.GetLootFor(pair.classicId))
                    {
                        loot->items.clear();
                        loot->quest_items.clear();
                        loot->unlootedCount = 0;
                        classicTab->Process(*loot, LootTemplates_Creature, lootMode, lootOwner, 0, true);
                    }
                    return;
                }
            }
            else if (&store == &LootTemplates_Gameobject)
            {
                if (tab == LootTemplates_Gameobject.GetLootFor(25192) || tab == LootTemplates_Gameobject.GetLootFor(25193))
                {
                    if (LootTemplate const* classicTab = LootTemplates_Gameobject.GetLootFor(ClassicNaxxHorsemenChestLootId))
                    {
                        loot->items.clear();
                        loot->quest_items.clear();
                        loot->unlootedCount = 0;
                        classicTab->Process(*loot, LootTemplates_Gameobject, lootMode, lootOwner, 0, true);
                        if (loot->gold == 0)
                            loot->generateMoneyLoot(1250000, 1550000);
                    }
                }
            }
        }
    };

    // Clickable EPL Plaguewood Naxxramas entrance portal (GO 915900). Hides itself when MaxPlayerLevel > 60.
    class ClassicNaxxPortalScript : public GameObjectScript
    {
    public:
        ClassicNaxxPortalScript() : GameObjectScript("ga_classic_naxx_portal") { }

        struct ClassicNaxxPortalAI : public GameObjectAI
        {
            explicit ClassicNaxxPortalAI(GameObject* go) : GameObjectAI(go) { }

            void UpdateAI(uint32 /*diff*/) override
            {
                if (!_checkedPhase)
                {
                    _checkedPhase = true;
                    if (!IsClassicNaxxActive())
                        me->SetPhaseMask(0x80000000u, true);
                }
            }

            bool _checkedPhase = false;
        };

        GameObjectAI* GetAI(GameObject* go) const override
        {
            return new ClassicNaxxPortalAI(go);
        }

        bool OnGossipHello(Player* player, GameObject* /*go*/) override
        {
            if (!player || !IsClassicNaxxActive())
                return false;

            if (player->GetLevel() < 55)
            {
                ChatHandler(player->GetSession()).SendSysMessage("You must be at least level 55 to enter Naxxramas.");
                return true;
            }

            player->TeleportTo(ClassicNaxxMapId, ClassicNaxxInsideX, ClassicNaxxInsideY,
                ClassicNaxxInsideZ, ClassicNaxxInsideO);
            return true;
        }
    };
}

bool GuildAdventure::IsClassicNaxxActive()
{
    return IsModuleEnabled() && GetSettings().classicNaxx40Enable &&
        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) <= 60;
}

uint32 GuildAdventure::ClassicNaxxCreatureLootId(uint32 creatureEntry, uint32 defaultLootId)
{
    if (!IsClassicNaxxActive())
        return defaultLootId;
    for (LootSwapPair const& pair : CreatureLootSwaps)
        if (creatureEntry == pair.wotlkId || (defaultLootId && defaultLootId == pair.wotlkId))
            return pair.classicId;
    return defaultLootId;
}

uint32 GuildAdventure::ClassicNaxxGameObjectLootId(uint32 goEntry, uint32 defaultLootId)
{
    if (!IsClassicNaxxActive())
        return defaultLootId;
    if (goEntry == ClassicNaxxHorsemenChestEntry || defaultLootId == 25192 || defaultLootId == 25193)
        return ClassicNaxxHorsemenChestLootId;
    return defaultLootId;
}

// 29371 Eruption (Heigan's floor) is cast by the fissures themselves, game objects without an owner: the core deals such
// damage without asking ModifySpellDamageTaken, and at level 60 it killed at the first one (2026-12-27).
class spell_ga_classic_naxx_eruption : public SpellScript
{
    PrepareSpellScript(spell_ga_classic_naxx_eruption);

    void Scale()
    {
        Unit const* target = GetHitUnit();
        if (target && target->GetMapId() == ClassicNaxxMapId && IsClassicNaxxActive() && GetHitDamage() > 0)
            SetHitDamage(std::max(1, int32(GetHitDamage() * ClassicNaxxSpellMultiplier(GetSpellInfo(), GetHitDamage()))));
    }

    void Register() override
    {
        OnHit += SpellHitFn(spell_ga_classic_naxx_eruption::Scale);
    }
};

// 41926 Hateful Strike (Patchwerk): at level 60 it goes to the one with the most health among the three highest on his threat
// list, besides his victim, that stand within his reach, and comes every 1.2 s. The script of the later version, with ten
// players' numbers, hit the second on the list every second, and nobody else as long as that one lived.
class spell_ga_classic_naxx_hateful_strike : public SpellScript
{
    PrepareSpellScript(spell_ga_classic_naxx_hateful_strike);

    static bool Active(Unit const* caster)
    {
        return caster && caster->GetMapId() == ClassicNaxxMapId && IsClassicNaxxActive() && caster->ToCreature();
    }

    SpellCastResult Skip()
    {
        // (Five of six.)
        Unit* caster = GetCaster();
        if (Active(caster) && caster->GetVictim() && GameTime::GetGameTime().count() % 6 == 0)
            return SPELL_FAILED_DONT_REPORT;
        return SPELL_CAST_OK;
    }

    void Choose(WorldObject*& target)
    {
        Unit* caster = GetCaster();
        if (!Active(caster))
            return;
        constexpr uint32 Among = 3;
        constexpr float ReachYards = 5.0f;
        Unit* chosen = nullptr;
        uint32 seen = 0;
        for (ThreatReference const* ref : caster->GetThreatMgr().GetSortedThreatList())
        {
            Unit* one = ref->IsOffline() ? nullptr : ref->GetVictim();
            if (!one || !one->IsPlayer() || !one->IsAlive() || one == caster->GetVictim() || !caster->IsWithinCombatRange(one, ReachYards))
                continue;
            if (!chosen || one->GetHealth() > chosen->GetHealth())
                chosen = one;
            if (++seen >= Among)
                break;
        }
        if (chosen)
            target = chosen;
    }

    void Register() override
    {
        OnCheckCast += SpellCheckCastFn(spell_ga_classic_naxx_hateful_strike::Skip);
        OnObjectTargetSelect += SpellObjectTargetSelectFn(spell_ga_classic_naxx_hateful_strike::Choose, EFFECT_0, TARGET_UNIT_TARGET_ENEMY);
    }
};

// 29234 Summon Spore (Loatheb): for forty players one every twelve seconds. The later version's script, made for ten, casts it
// every 35 s: two more follow each of its casts.
class spell_ga_classic_naxx_spores : public SpellScript
{
    PrepareSpellScript(spell_ga_classic_naxx_spores);

    void More()
    {
        Creature* caster = GetCaster() ? GetCaster()->ToCreature() : nullptr;
        // (Not after one of ours: these are cast without this flag.)
        if (!caster || caster->GetMapId() != ClassicNaxxMapId || !IsClassicNaxxActive() ||
            !GetSpell()->HasTriggeredCastFlag(TRIGGERED_IGNORE_SET_FACING))
            return;
        for (Milliseconds const after : { 11700ms, 23400ms })
            caster->m_Events.AddEventAtOffset([caster]()
            {
                if (caster->IsAlive() && caster->IsInCombat())
                    caster->CastSpell(caster, SummonSpore, TriggerCastFlags(TRIGGERED_FULL_MASK & ~TRIGGERED_IGNORE_SET_FACING));
            }, after);
    }

    void Register() override
    {
        AfterCast += SpellCastFn(spell_ga_classic_naxx_spores::More);
    }

    static constexpr uint32 SummonSpore = 29234;
};

void AddGuildAdventureClassicNaxxScripts()
{
    new ClassicNaxxWorldScript();
    new ClassicNaxxPlayerScript();
    new ClassicNaxxCreatureScript();
    new ClassicNaxxUnitScript();
    new ClassicNaxxLootScript();
    new ClassicNaxxPortalScript();
    RegisterSpellScript(spell_ga_classic_naxx_eruption);
    RegisterSpellScript(spell_ga_classic_naxx_hateful_strike);
    RegisterSpellScript(spell_ga_classic_naxx_spores);
}
