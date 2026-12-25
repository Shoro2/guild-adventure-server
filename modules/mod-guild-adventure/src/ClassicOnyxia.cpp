/*
 * ClassicOnyxia: native Level-60 40-player Onyxia's Lair (map 249).
 *
 * Encounter structure and waypoint geometry adapted from AzerothCore's OnyxiasLair script with Classic Level-60
 * tuning, spell scaling, and loot cross-referenced against Spell.dbc and ZhengPeiRu21/mod-individual-progression (MIT).
 */

#include "ClassicOnyxia.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Group.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureSettings.h"
#include "InstanceScript.h"
#include "Log.h"
#include "LootMgr.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "ScriptedCreature.h"
#include "SpellInfo.h"
#include "World.h"
#include <algorithm>
#include <array>
#include <cstring>

using namespace GuildAdventure;

namespace
{
    enum ClassicOnyxiaData
    {
        DATA_ONYXIA               = 0,
        DATA_WHELP_SUMMONED       = 2,
        DATA_DEEP_BREATH_FAILED   = 3,
        ACTION_WHELP_SUMMONED     = 1,
        GO_ONYXIA_EGG             = 176511,
        NPC_WORLD_TRIGGER         = 22515,
    };

    enum ClassicOnyxiaSpells
    {
        SPELL_WINGBUFFET          = 18500,
        SPELL_FLAMEBREATH         = 18435,
        SPELL_CLEAVE_CLASSIC      = 19983,
        SPELL_TAILSWEEP_CLASSIC   = 15847,
        SPELL_KNOCK_AWAY          = 19633,
        SPELL_FIREBALL            = 18392,
        SPELL_BELLOWINGROAR       = 18431,
        SPELL_DEEP_BREATH_TIMER   = 68800,
        SPELL_HEATED_GROUND       = 22191,

        SPELL_BREATH_N_TO_S       = 17086,
        SPELL_BREATH_S_TO_N       = 18351,
        SPELL_BREATH_E_TO_W       = 18576,
        SPELL_BREATH_W_TO_E       = 18609,
        SPELL_BREATH_NE_TO_SW     = 18564,
        SPELL_BREATH_SE_TO_NW     = 18584,
        SPELL_BREATH_SW_TO_NE     = 18596,
        SPELL_BREATH_NW_TO_SE     = 18617,

        // Lava Fissure Eruption & Onyxian Warder spells
        SPELL_ERUPTION_1          = 17731,
        SPELL_ERUPTION_2          = 69294,
        SPELL_WARDER_FIRE_NOVA    = 20203,
        SPELL_WARDER_FLAME_LASH   = 18958,
    };

    enum ClassicOnyxiaEvents
    {
        EVENT_SPELL_WINGBUFFET    = 1,
        EVENT_SPELL_FLAMEBREATH   = 2,
        EVENT_SPELL_TAILSWEEP     = 3,
        EVENT_SPELL_CLEAVE        = 4,
        EVENT_SPELL_KNOCK_AWAY    = 5,
        EVENT_START_PHASE_2       = 6,
        EVENT_AIR_PHASE_ACTION    = 7,
        EVENT_DEEP_BREATH_TIMER   = 8,
        EVENT_SPELL_BREATH        = 9,
        EVENT_START_PHASE_3       = 10,
        EVENT_PHASE_3_ATTACK      = 11,
        EVENT_SPELL_BELLOWINGROAR = 12,
        EVENT_LIFTOFF             = 13,
        EVENT_FLY_S_TO_N          = 14,
    };

    enum ClassicOnyxiaPhases : uint8
    {
        PHASE_NONE = 0,
        PHASE_GROUNDED = 1,
        PHASE_AIRPHASE = 2,
        PHASE_LANDED = 3,
    };

    enum ClassicOnyxiaWaypoints : uint8
    {
        WP_GROUND_SOUTH = 0,
        WP_SOUTH        = 1,
        WP_NORTH        = 5,
        WP_SOUTH_EAST   = 8,
    };

    enum ClassicOnyxiaPoints
    {
        POINT_GROUND_SOUTH = 10,
        POINT_TAKEOFF      = 11,
        POINT_LAND         = 13,
    };

    enum ClassicOnyxiaYells
    {
        SAY_AGGRO         = 0,
        SAY_KILL          = 1,
        SAY_PHASE_2_TRANS = 2,
        SAY_PHASE_3_TRANS = 3,
        EMOTE_BREATH      = 4,
        SAY_EVADE         = 5,
    };

    struct OnyxiaMove
    {
        uint8 currId, destId;
        uint32 spellId;
        float x, y, z, o;
    };

    static OnyxiaMove const ClassicOnyxiaMoves[] =
    {
        { 0, 0, 0,                   -66.3589f,   -215.928f,   -84.23904f, 0.0f        }, // south ground
        { 1, 5, SPELL_BREATH_S_TO_N, -75.387505f, -215.21892f, -58.02298f, 0.0075448f  }, // south
        { 2, 6, SPELL_BREATH_SW_TO_NE, -64.04101f, -188.51236f, -59.439896f, 5.549744f }, // south-west
        { 3, 7, SPELL_BREATH_W_TO_E, -15.713689f, -181.3027f,  -62.038284f, 4.2037554f }, // west
        { 4, 8, SPELL_BREATH_NW_TO_SE, 11.944992f, -180.16212f, -60.27321f, 3.9242017f }, // north-west
        { 5, 1, SPELL_BREATH_N_TO_S,  25.16067f,  -216.08244f, -58.92215f, 3.2004213f  }, // north
        { 6, 2, SPELL_BREATH_NE_TO_SW, 12.422047f, -242.43831f, -60.561646f, 2.6292219f }, // north-east
        { 7, 3, SPELL_BREATH_E_TO_W, -14.978153f, -245.48346f, -60.375755f, 2.0324559f }, // east
        { 8, 4, SPELL_BREATH_SE_TO_NW, -63.786427f, -235.2712f, -60.19681f, 0.5779157f }, // south-east
    };

    static Position const ClassicWhelpPoints[] =
    {
        { -102.75786f, -198.85912f, -93.76155f,  5.131268f },
        { -107.54872f, -198.04468f, -93.883644f, 4.433136f },
        { -112.76325f, -196.49747f, -92.722244f, 0.261799f },
        { -117.191f,   -196.107f,   -92.73233f,  0.034907f },
        { -99.41064f,  -198.543f,   -93.59504f,  5.864306f },
        { -104.5892f,  -233.16988f, -94.13f,     6.248279f },
        { -107.39845f, -230.61523f, -93.882454f, 1.448623f },
        { -110.02973f, -233.42484f, -93.29275f,  4.694936f },
        { -113.6534f,  -231.24023f, -92.559586f, 2.565634f },
        { -115.66789f, -234.56912f, -92.65229f,  0.663225f },
    };

    static Position const ClassicWhelpLiftoffPoint = { -107.17814f, -232.05528f, -93.999115f, 6.248279f };
    constexpr uint32 GroupWhelpRespawn = 1;

    // Authentic Vanilla Level-60 40-man stats (creature_classlevelstats exp=0 verified against GA_world).
    void ApplyClassicStats(Creature* creature)
    {
        if (!creature || !creature->GetMap() || creature->GetMapId() != ClassicOnyxiaMapId || !IsClassicOnyxiaActive())
            return;

        CreatureTemplate const* cInfo = creature->GetCreatureTemplate();
        if (!cInfo)
            return;

        uint8 targetLevel = 0;
        uint32 targetHealth = 0;
        int32 targetArmor = 0;
        switch (creature->GetEntry())
        {
            case ClassicOnyxiaEntry:
                targetLevel = 63;
                targetHealth = 1099230; // 3331 * 330 (matches Vanilla 1.12 40-man Onyxia / Ragnaros)
                targetArmor = 4641;
                break;
            case ClassicOnyxiaWarderEntry:
                targetLevel = uint8(std::clamp<uint32>(creature->GetLevel(), 61, 62));
                targetHealth = 100608;  // 3144 * 32 (Classic 40-man tunnel Warder)
                targetArmor = 4195;
                break;
            case ClassicOnyxiaWhelpEntry:
                targetLevel = uint8(std::clamp<uint32>(creature->GetLevel(), 56, 57));
                targetHealth = 2750;    // Classic non-elite Onyxian Whelp
                targetArmor = 3300;
                break;
            default:
                return;
        }

        if (creature->GetLevel() != targetLevel)
            creature->SetLevel(targetLevel);

        CreatureBaseStats const* stats = sObjectMgr->GetCreatureBaseStats(targetLevel, cInfo->unit_class);
        float const healthPct = creature->IsAlive() && creature->GetMaxHealth() > 0 ? creature->GetHealthPct() : 100.0f;
        creature->SetCreateHealth(targetHealth);
        creature->SetStatFlatModifier(UNIT_MOD_HEALTH, BASE_VALUE, float(targetHealth));
        creature->SetMaxHealth(targetHealth);
        if (creature->IsAlive())
            creature->SetHealth(std::max<uint32>(1, uint32(float(targetHealth) * healthPct / 100.0f)));
        creature->SetStatFlatModifier(UNIT_MOD_ARMOR, BASE_VALUE, float(targetArmor));
        creature->SetArmor(targetArmor);

        if (stats)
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

    // Authentic Level-60 Classic Onyxia 40-man BossAI (3 phases, no WotLK Onyxian Lair Guards, Classic loot 910184).
    struct boss_onyxia_classic : public BossAI
    {
        explicit boss_onyxia_classic(Creature* creature) : BossAI(creature, DATA_ONYXIA)
        {
            scheduler.ClearValidator();
            Initialize();
        }

        void Initialize()
        {
            _phase = PHASE_NONE;
            _currentWP = WP_GROUND_SOUTH;
            _fireballsCast = 0;
            _fireballsBeforeMoving = 0;
            _landingPending = false;
            _whelpsRespawn = false;
            _pointWhelpGUIDs.fill(ObjectGuid::Empty);
        }

        void SetPhase(ClassicOnyxiaPhases phase)
        {
            events.Reset();
            _phase = phase;
            switch (phase)
            {
                case PHASE_GROUNDED:
                    events.ScheduleEvent(EVENT_SPELL_WINGBUFFET, 12s, 20s);
                    events.ScheduleEvent(EVENT_SPELL_FLAMEBREATH, 12s, 20s);
                    events.ScheduleEvent(EVENT_SPELL_TAILSWEEP, 15s, 20s);
                    events.ScheduleEvent(EVENT_SPELL_CLEAVE, 4s, 7s);
                    events.ScheduleEvent(EVENT_SPELL_KNOCK_AWAY, 18s, 26s);
                    break;
                case PHASE_AIRPHASE:
                    events.ScheduleEvent(EVENT_START_PHASE_2, 0ms);
                    break;
                case PHASE_LANDED:
                    events.ScheduleEvent(EVENT_START_PHASE_3, 0ms);
                    break;
                default:
                    break;
            }
        }

        void Reset() override
        {
            Initialize();
            me->SetReactState(REACT_AGGRESSIVE);
            me->SetCanFly(false);
            me->SetDisableGravity(false);
            BossAI::Reset();
            ApplyClassicStats(me);
        }

        void JustEngagedWith(Unit* who) override
        {
            Talk(SAY_AGGRO);
            SetPhase(PHASE_GROUNDED);
            BossAI::JustEngagedWith(who);

            ScheduleHealthCheckEvent(65, [&]
            {
                SetPhase(PHASE_AIRPHASE);
            });
            ScheduleHealthCheckEvent(40, [&]
            {
                _landingPending = true;
            });
        }

        void KilledUnit(Unit* victim) override
        {
            if (victim && victim->IsPlayer())
                Talk(SAY_KILL);
        }

        void JustDied(Unit* killer) override
        {
            // Swap Onyxia's corpse loot from WotLK (Entry 10184) to authentic Classic 60 loot (Entry 910184) before
            // any player or bot opens the corpse or starts group rolls.
            Player* looter = me->GetLootRecipient();
            if (!looter && killer)
                looter = killer->GetCharmerOrOwnerPlayerOrPlayerItself();
            if (looter)
            {
                Loot& loot = me->loot;
                loot.clear();
                loot.FillLoot(ClassicOnyxiaLootId, LootTemplates_Creature, looter, false, false, me->GetLootMode(), me);
                loot.generateMoneyLoot(1000000, 1500000); // 100-150g Classic 40-man raid gold drop
                if (!loot.isLooted())
                    me->SetDynamicFlag(UNIT_DYNFLAG_LOOTABLE);
                if (Group* group = me->GetLootRecipientGroup())
                {
                    group->SendLooter(me, looter);
                    if (!loot.empty())
                        group->UpdateLooterGuid(me);
                }
            }
            BossAI::JustDied(killer);
        }

        void EnterEvadeMode(EvadeReason why) override
        {
            if (why == EVADE_REASON_BOUNDARY)
                Talk(SAY_EVADE);
            BossAI::EnterEvadeMode(why);
            me->DespawnOnEvade(1min);
        }

        void JustSummoned(Creature* summon) override
        {
            summons.Summon(summon);
            if (summon->GetEntry() == ClassicOnyxiaWhelpEntry)
            {
                ApplyClassicStats(summon);
                GuidVector const eggGUIDs = GetEggsNearestFirst(summon);
                scheduler.Schedule(500ms, [this, eggGUIDs](TaskContext)
                {
                    HatchNearestEgg(eggGUIDs);
                });
            }
        }

        void SummonedCreatureDies(Creature* summon, Unit* /*killer*/) override
        {
            if (!_whelpsRespawn)
                return;
            for (uint8 point = 0; point < _pointWhelpGUIDs.size(); ++point)
            {
                if (_pointWhelpGUIDs[point] != summon->GetGUID())
                    continue;
                _pointWhelpGUIDs[point].Clear();
                scheduler.Schedule(35s, 60s, GroupWhelpRespawn, [this, point](TaskContext)
                {
                    SummonPointWhelp(point);
                });
                break;
            }
        }

        void MovementInform(uint32 type, uint32 id) override
        {
            if (type != POINT_MOTION_TYPE && type != EFFECT_MOTION_TYPE)
                return;

            if (id <= WP_SOUTH_EAST)
            {
                if (id >= WP_SOUTH && _phase == PHASE_AIRPHASE)
                {
                    me->SetFacingTo(ClassicOnyxiaMoves[id].o);
                    events.ScheduleEvent(EVENT_AIR_PHASE_ACTION, _currentWP == WP_GROUND_SOUTH ? 3250ms : 1400ms);
                    _currentWP = uint8(id);
                    _fireballsCast = 0;
                    _fireballsBeforeMoving = uint8(urand(3, 5));
                }
                return;
            }

            switch (id)
            {
                case POINT_GROUND_SOUTH:
                    if (_phase != PHASE_AIRPHASE)
                        break;
                    me->SetFacingTo(ClassicOnyxiaMoves[WP_GROUND_SOUTH].o);
                    events.ScheduleEvent(EVENT_LIFTOFF, 0ms);
                    break;
                case POINT_TAKEOFF:
                    if (_phase != PHASE_AIRPHASE)
                        break;
                    me->SetFacingTo(ClassicOnyxiaMoves[WP_SOUTH].o);
                    events.ScheduleEvent(EVENT_FLY_S_TO_N, 0ms);
                    break;
                case POINT_LAND:
                    me->SetCanFly(false);
                    me->SetDisableGravity(false);
                    events.ScheduleEvent(EVENT_PHASE_3_ATTACK, 2s);
                    break;
                default:
                    break;
            }
        }

        void MoveToWaypoint(uint8 wp, float speed)
        {
            OnyxiaMove const& pt = ClassicOnyxiaMoves[wp];
            me->GetMotionMaster()->MovePoint(wp, pt.x, pt.y, pt.z, FORCED_MOVEMENT_NONE, speed);
        }

        void SummonPointWhelp(uint8 point)
        {
            if (Creature* whelp = me->SummonCreature(ClassicOnyxiaWhelpEntry, ClassicWhelpPoints[point]))
                _pointWhelpGUIDs[point] = whelp->GetGUID();
        }

        GuidVector GetEggsNearestFirst(Creature* whelp) const
        {
            std::list<GameObject*> eggs;
            whelp->GetGameObjectListWithEntryInGrid(eggs, GO_ONYXIA_EGG, 4.0f);
            eggs.remove_if([whelp](GameObject* egg) { return whelp->GetExactDist(egg) > 4.0f; });
            eggs.sort(Acore::ObjectDistanceOrderPred(whelp));

            GuidVector eggGUIDs;
            for (GameObject* egg : eggs)
                eggGUIDs.push_back(egg->GetGUID());
            return eggGUIDs;
        }

        void HatchNearestEgg(GuidVector const& eggGUIDs)
        {
            for (ObjectGuid const& eggGUID : eggGUIDs)
            {
                GameObject* egg = ObjectAccessor::GetGameObject(*me, eggGUID);
                if (!egg || !egg->isSpawned())
                    continue;
                Position const eggPos = egg->GetPosition();
                egg->DespawnOrUnsummon();
                scheduler.Schedule(2s, [this, eggPos](TaskContext)
                {
                    me->SummonCreature(ClassicOnyxiaWhelpEntry, eggPos);
                });
                return;
            }
        }

        void UpdateAI(uint32 diff) override
        {
            if (!UpdateVictim() || !CheckInRoom())
                return;

            events.Update(diff);
            scheduler.Update(diff);

            if (me->HasUnitState(UNIT_STATE_CASTING))
                return;

            switch (events.ExecuteEvent())
            {
                case EVENT_SPELL_WINGBUFFET:
                    DoCastAOE(SPELL_WINGBUFFET);
                    events.Repeat(15s, 28s);
                    break;
                case EVENT_SPELL_FLAMEBREATH:
                    DoCastAOE(SPELL_FLAMEBREATH);
                    events.Repeat(12s, 20s);
                    break;
                case EVENT_SPELL_TAILSWEEP:
                    DoCastAOE(SPELL_TAILSWEEP_CLASSIC);
                    events.Repeat(15s, 20s);
                    break;
                case EVENT_SPELL_CLEAVE:
                    DoCastVictim(SPELL_CLEAVE_CLASSIC);
                    events.Repeat(4s, 7s);
                    break;
                case EVENT_SPELL_KNOCK_AWAY:
                    DoCastVictim(SPELL_KNOCK_AWAY);
                    events.Repeat(20s, 30s);
                    break;
                case EVENT_START_PHASE_2:
                    Talk(SAY_PHASE_2_TRANS);
                    me->AttackStop();
                    me->SetReactState(REACT_PASSIVE);
                    me->StopMoving();
                    DoResetThreatList();
                    me->GetMotionMaster()->MovePoint(POINT_GROUND_SOUTH, ClassicOnyxiaMoves[WP_GROUND_SOUTH].x,
                        ClassicOnyxiaMoves[WP_GROUND_SOUTH].y, ClassicOnyxiaMoves[WP_GROUND_SOUTH].z);
                    events.ScheduleEvent(EVENT_DEEP_BREATH_TIMER, 25s, 35s);
                    break;
                case EVENT_LIFTOFF:
                    me->SendMeleeAttackStop(me->GetVictim());
                    me->GetMotionMaster()->MoveIdle();
                    me->DisableSpline();
                    me->SetCanFly(true);
                    me->SetDisableGravity(true);
                    me->SetOrientation(ClassicOnyxiaMoves[WP_GROUND_SOUTH].o);
                    me->SendMovementFlagUpdate();
                    me->GetMotionMaster()->MoveTakeoff(POINT_TAKEOFF, ClassicOnyxiaMoves[WP_GROUND_SOUTH].x,
                        ClassicOnyxiaMoves[WP_GROUND_SOUTH].y, ClassicOnyxiaMoves[WP_GROUND_SOUTH].z + 20.0f, 10.0f);
                    _whelpsRespawn = true;
                    for (uint8 point = 0; point < std::size(ClassicWhelpPoints); ++point)
                        SummonPointWhelp(point);
                    me->SummonCreature(ClassicOnyxiaWhelpEntry, ClassicWhelpLiftoffPoint);
                    break;
                case EVENT_FLY_S_TO_N:
                    MoveToWaypoint(WP_NORTH, 8.0f);
                    break;
                case EVENT_DEEP_BREATH_TIMER:
                    DoCastSelf(SPELL_DEEP_BREATH_TIMER, true);
                    events.Repeat(37s, 62s);
                    break;
                case EVENT_AIR_PHASE_ACTION:
                    if (_landingPending && _fireballsCast > 0)
                    {
                        SetPhase(PHASE_LANDED);
                        break;
                    }
                    if (_fireballsCast >= _fireballsBeforeMoving)
                    {
                        if (urand(0, 1))
                            MoveToWaypoint(_currentWP == WP_SOUTH_EAST ? WP_SOUTH : _currentWP + 1, 8.0f);
                        else
                            MoveToWaypoint(_currentWP == WP_SOUTH ? WP_SOUTH_EAST : _currentWP - 1, 8.0f);
                        break;
                    }
                    if (_fireballsCast >= 2 && me->HasAura(SPELL_DEEP_BREATH_TIMER))
                    {
                        me->RemoveAurasDueToSpell(SPELL_DEEP_BREATH_TIMER);
                        Talk(EMOTE_BREATH);
                        me->SetFacingTo(ClassicOnyxiaMoves[_currentWP].o);
                        DoCastAOE(ClassicOnyxiaMoves[_currentWP].spellId);
                        events.ScheduleEvent(EVENT_SPELL_BREATH, 8250ms);
                        break;
                    }
                    if (Unit* target = SelectTarget(SelectTargetMethod::Random, 0, 200.0f, true))
                    {
                        me->SetFacingToObject(target);
                        DoCast(target, SPELL_FIREBALL);
                    }
                    ++_fireballsCast;
                    events.Repeat(3600ms);
                    break;
                case EVENT_SPELL_BREATH:
                    MoveToWaypoint(ClassicOnyxiaMoves[_currentWP].destId, 24.0f);
                    break;
                case EVENT_START_PHASE_3:
                {
                    Talk(SAY_PHASE_3_TRANS);
                    me->SendMeleeAttackStop(me->GetVictim());
                    DoResetThreatList();
                    me->StopMoving();
                    Position landPos = me->GetPosition();
                    float const groundZ = me->GetMapHeight(landPos.GetPositionX(), landPos.GetPositionY(), landPos.GetPositionZ());
                    if (groundZ > INVALID_HEIGHT)
                        landPos.m_positionZ = groundZ;
                    else
                        landPos.Relocate(ClassicOnyxiaMoves[WP_GROUND_SOUTH].x, ClassicOnyxiaMoves[WP_GROUND_SOUTH].y,
                            ClassicOnyxiaMoves[WP_GROUND_SOUTH].z);
                    me->GetMotionMaster()->MoveLand(POINT_LAND, landPos, 2.5f);
                    break;
                }
                case EVENT_PHASE_3_ATTACK:
                    _whelpsRespawn = false;
                    scheduler.CancelGroup(GroupWhelpRespawn);
                    me->SetReactState(REACT_AGGRESSIVE);
                    if (Unit* target = SelectTarget(SelectTargetMethod::MaxThreat, 0, 0, false))
                        AttackStart(target);
                    DoCastAOE(SPELL_BELLOWINGROAR);
                    events.ScheduleEvent(EVENT_SPELL_FLAMEBREATH, 12s, 20s);
                    events.ScheduleEvent(EVENT_SPELL_TAILSWEEP, 15s, 20s);
                    events.ScheduleEvent(EVENT_SPELL_CLEAVE, 4s, 7s);
                    events.ScheduleEvent(EVENT_SPELL_WINGBUFFET, 15s, 28s);
                    events.ScheduleEvent(EVENT_SPELL_BELLOWINGROAR, 22s, 26s);
                    break;
                case EVENT_SPELL_BELLOWINGROAR:
                    DoCastAOE(SPELL_BELLOWINGROAR);
                    events.Repeat(22s, 26s);
                    break;
                default:
                    break;
            }

            DoMeleeAttackIfReady();
        }

        void OnSpellCast(SpellInfo const* spell) override
        {
            BossAI::OnSpellCast(spell);
            if (spell->Id == ClassicOnyxiaMoves[_currentWP].spellId)
                DoCastSelf(SPELL_HEATED_GROUND, true);
        }

    private:
        ClassicOnyxiaPhases _phase = PHASE_NONE;
        uint8 _currentWP = WP_GROUND_SOUTH;
        uint8 _fireballsCast = 0;
        uint8 _fireballsBeforeMoving = 0;
        bool _landingPending = false;
        bool _whelpsRespawn = false;
        std::array<ObjectGuid, std::size(ClassicWhelpPoints)> _pointWhelpGUIDs;
    };

    // Scale WotLK-inflated Onyxia's Lair spell IDs down to exact Vanilla Level-60 damage (verified from Spell.dbc).
    float ClassicOnyxiaSpellMultiplier(SpellInfo const* spellInfo)
    {
        if (!spellInfo)
            return 1.0f;
        uint32 const id = spellInfo->Id;
        switch (id)
        {
            case SPELL_FLAMEBREATH:       return 0.21f;  // ~19k-21k -> ~3,950-4,440 Fire
            case SPELL_WINGBUFFET:        return 0.065f; // ~22k-24k -> ~1,410-1,580 Physical
            case SPELL_FIREBALL:          return 0.35f;  // ~4.7k-5.3k -> ~1,650-1,850 Fire AoE
            case SPELL_ERUPTION_1:
            case SPELL_ERUPTION_2:        return 0.28f;  // ~5.2k-7.9k -> ~1,450-2,200 Fire
            case SPELL_WARDER_FIRE_NOVA:  return 0.46f;  // ~3.1k-3.9k -> ~1,410-1,810 Fire
            case SPELL_WARDER_FLAME_LASH: return 0.33f;  // ~4.6k-5.4k -> ~1,525-1,775 Fire
            default:
                break;
        }
        // Heated Ground chain (22191..22202): ~4.1k-5.9k -> ~1,110-1,580 Fire.
        if (id >= 22191 && id <= 22202)
            return 0.27f;
        // High-damage WotLK Deep Breath sub-spells (21131..21139 excl. 21134 "Will of Ragnaros") or any Breath spell
        // with WotLK BasePoints > 15,000 (~21.9k-28.1k -> ~3,280-4,220 Fire, matching 17086..17097 Classic damage).
        if (id >= 21131 && id <= 21139 && id != 21134)
            return 0.15f;
        // Standard Deep Breath directional trigger chains (all named "Breath", 6.4k-8.6k -> ~3,060-4,140 Fire per tick).
        if ((id >= 17086 && id <= 17097) || (id >= 18351 && id <= 18362) || (id >= 18564 && id <= 18628) ||
            (spellInfo->SpellName[0] && std::strcmp(spellInfo->SpellName[0], "Breath") == 0))
            return spellInfo->Effects[EFFECT_0].BasePoints > 15000 ? 0.15f : 0.48f;
        return 1.0f;
    }

    class ClassicOnyxiaWorldScript : public WorldScript
    {
    public:
        ClassicOnyxiaWorldScript() : WorldScript("GuildAdventureClassicOnyxiaWorldScript") { }

        void OnStartup() override
        {
            if (!IsClassicOnyxiaActive())
                return;
            // Restore authentic 40-player raid cap and 5-day Classic reset timer on Map 249 (Onyxia's Lair),
            // and lower the in-memory dungeon_access_template minimum level from WotLK 80 to Classic 50
            // (non-destructive: GA_world.dungeon_access_template stays untouched for Cap-80 servers).
            constexpr uint32 ClassicOnyxiaResetSecs = 5 * DAY;
            sMapDifficultyMap[MAKE_PAIR32(ClassicOnyxiaMapId, RAID_DIFFICULTY_10MAN_NORMAL)] =
                MapDifficulty(ClassicOnyxiaResetSecs, 40, false);
            sMapDifficultyMap[MAKE_PAIR32(ClassicOnyxiaMapId, RAID_DIFFICULTY_25MAN_NORMAL)] =
                MapDifficulty(ClassicOnyxiaResetSecs, 40, false);
            for (Difficulty diff : { RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL })
                if (DungeonProgressionRequirements const* req = sObjectMgr->GetAccessRequirement(ClassicOnyxiaMapId, diff))
                    const_cast<DungeonProgressionRequirements*>(req)->levelMin = 50;
            // Point in-memory Onyxia's Lair creature loot & skinning templates to authentic Level-60 tables when
            // Classic Onyxia is active (non-destructive: DB stock WotLK entries stay untouched for Cap-80 servers).
            if (LootTemplates_Creature.HaveLootFor(ClassicOnyxiaLootId))
                if (CreatureTemplate const* tpl = sObjectMgr->GetCreatureTemplate(ClassicOnyxiaEntry))
                {
                    auto* mut = const_cast<CreatureTemplate*>(tpl);
                    mut->lootid = ClassicOnyxiaLootId;
                    mut->mingold = 1000000;
                    mut->maxgold = 1500000;
                }
            if (LootTemplates_Creature.HaveLootFor(ClassicOnyxiaWarderLootId))
                if (CreatureTemplate const* tpl = sObjectMgr->GetCreatureTemplate(ClassicOnyxiaWarderEntry))
                {
                    auto* mut = const_cast<CreatureTemplate*>(tpl);
                    mut->lootid = ClassicOnyxiaWarderLootId;
                    mut->mingold = 10000;
                    mut->maxgold = 25000;
                }
            if (CreatureTemplate const* tpl = sObjectMgr->GetCreatureTemplate(ClassicOnyxiaWhelpEntry))
            {
                auto* mut = const_cast<CreatureTemplate*>(tpl);
                mut->lootid = 0;
                // Replace WotLK Borean Leather skinning (100001) with Classic Rugged Leather / Dragonscale (12129).
                mut->SkinLootId = ClassicOnyxiaWarderEntry;
                mut->mingold = 0;
                mut->maxgold = 0;
            }
            LOG_INFO("module", "mod-guild-adventure: Classic Onyxia's Lair enabled (level 60, min-level 50, 40-player cap, Classic loot 910184 / trash 912129)");
        }
    };

    class ClassicOnyxiaPlayerScript : public PlayerScript
    {
    public:
        ClassicOnyxiaPlayerScript() : PlayerScript("GuildAdventureClassicOnyxiaPlayerScript") { }

        bool OnPlayerNotAvoidSatisfy(Player* player, DungeonProgressionRequirements const* /*ar*/,
            uint32 targetMap, bool /*report*/) override
        {
            // Allow Level-50+ characters (matching MC/ZG/AQ20 access requirements) into Classic Onyxia's Lair.
            if (targetMap == ClassicOnyxiaMapId && IsClassicOnyxiaActive() && player && player->GetLevel() >= 50)
                return false;
            return true;
        }
    };

    class ClassicOnyxiaCreatureScript : public AllCreatureScript
    {
    public:
        ClassicOnyxiaCreatureScript() : AllCreatureScript("GuildAdventureClassicOnyxiaCreatureScript") { }

        void OnBeforeCreatureSelectLevel(CreatureTemplate const* cinfo, Creature* creature, uint8& level) override
        {
            if (!cinfo || !creature || !creature->FindMap() || creature->GetMapId() != ClassicOnyxiaMapId || !IsClassicOnyxiaActive())
                return;
            switch (cinfo->Entry)
            {
                case ClassicOnyxiaEntry:       level = 63; break;
                case ClassicOnyxiaWarderEntry: level = uint8(urand(61, 62)); break;
                case ClassicOnyxiaWhelpEntry:  level = uint8(urand(56, 57)); break;
                default: break;
            }
        }

        void OnCreatureSelectLevel(CreatureTemplate const* /*cinfo*/, Creature* creature) override
        {
            ApplyClassicStats(creature);
        }

        void OnCreatureAddWorld(Creature* creature) override
        {
            if (!creature || !creature->FindMap() || creature->GetMapId() != ClassicOnyxiaMapId || !IsClassicOnyxiaActive())
                return;
            if (creature->GetEntry() == ClassicOnyxiaLairGuardEntry)
            {
                creature->DespawnOrUnsummon();
                return;
            }
            ApplyClassicStats(creature);
        }

        CreatureAI* GetCreatureAI(Creature* creature) const override
        {
            if (!creature || !creature->FindMap() || creature->GetMapId() != ClassicOnyxiaMapId ||
                creature->GetEntry() != ClassicOnyxiaEntry || !IsClassicOnyxiaActive())
                return nullptr;
            return new boss_onyxia_classic(creature);
        }
    };

    class ClassicOnyxiaUnitScript : public UnitScript
    {
    public:
        ClassicOnyxiaUnitScript() : UnitScript("GuildAdventureClassicOnyxiaUnitScript") { }

        void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
        {
            if (!target || !attacker || attacker->IsPlayer() || !target->FindMap() ||
                target->GetMapId() != ClassicOnyxiaMapId || !IsClassicOnyxiaActive())
                return;
            // Onyxia's creature_template has WotLK DamageModifier=35; scale down to authentic Vanilla 22.
            if (attacker->GetEntry() == ClassicOnyxiaEntry && damage > 0)
                damage = std::max<uint32>(1, uint32(float(damage) * (22.0f / 35.0f)));
        }

        void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* spellInfo) override
        {
            if (!target || !target->FindMap() || target->GetMapId() != ClassicOnyxiaMapId || !IsClassicOnyxiaActive())
                return;
            if (attacker && attacker->IsPlayer())
                return;
            if (damage <= 0)
                return;
            float const mult = ClassicOnyxiaSpellMultiplier(spellInfo);
            if (mult < 0.999f)
                damage = std::max<int32>(1, int32(float(damage) * mult));
        }

        void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo) override
        {
            if (!target || !target->FindMap() || target->GetMapId() != ClassicOnyxiaMapId || !IsClassicOnyxiaActive())
                return;
            if (attacker && attacker->IsPlayer())
                return;
            if (damage == 0)
                return;
            float const mult = ClassicOnyxiaSpellMultiplier(spellInfo);
            if (mult < 0.999f)
                damage = std::max<uint32>(1, uint32(float(damage) * mult));
        }
    };
}

bool GuildAdventure::IsClassicOnyxiaActive()
{
    return IsModuleEnabled() && GetSettings().classicOnyxiaEnable &&
        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) <= 60;
}

void AddGuildAdventureClassicOnyxiaScripts()
{
    new ClassicOnyxiaWorldScript();
    new ClassicOnyxiaPlayerScript();
    new ClassicOnyxiaCreatureScript();
    new ClassicOnyxiaUnitScript();
}
