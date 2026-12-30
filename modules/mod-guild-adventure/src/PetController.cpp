/*
 * PetController implementation. See PetController.h.
 */

#include "PetController.h"
#include "AiFactory.h"
#include "Bag.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "CharmInfo.h"
#include "CombatData.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "Group.h"
#include "GuildAdventureUtil.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include <algorithm>
#include <limits>
#include <unordered_map>
#include <vector>

namespace GuildAdventure::PetController
{
    namespace
    {
        constexpr char const* ActivityLog = "module.ga.activity";

        // Timers & backoffs (ms)
        constexpr uint32 AutocastRecheckMs   = 10 * IN_MILLISECONDS;
        constexpr uint32 AttackSwitchMs      = 500;
        constexpr uint32 TauntReuseMs        = 1500;
        constexpr uint32 SpecialReuseMs      = 750;
        constexpr uint32 FeedReuseMs         = 5 * IN_MILLISECONDS;
        constexpr uint32 SummonGraceMs       = 2 * IN_MILLISECONDS;
        constexpr uint32 SummonWaitMs        = 15 * IN_MILLISECONDS;
        constexpr uint32 SummonFailBackoffMs = 120 * IN_MILLISECONDS;

        // First-rank pet spell IDs
        constexpr uint32 PetGrowl           = 2649;
        constexpr uint32 PetTorment         = 3716;
        constexpr uint32 PetSuffering       = 17735;
        constexpr uint32 PetAnguish         = 33698;
        constexpr uint32 PetCower           = 1742;
        constexpr uint32 PetProwl           = 24450;

        constexpr uint32 PetBite            = 17253;
        constexpr uint32 PetClaw            = 16827;
        constexpr uint32 PetSmack           = 49966;
        constexpr uint32 PetDash            = 61684;
        constexpr uint32 PetDive            = 23145;
        constexpr uint32 PetFuriousHowl     = 24604;
        constexpr uint32 PetRabid           = 53401;
        constexpr uint32 PetCallOfTheWild   = 53434;
        constexpr uint32 PetShellShield     = 26064;
        constexpr uint32 PetLastStand       = 53478;

        constexpr uint32 PetFirebolt        = 3110;
        constexpr uint32 PetBloodPact       = 6307;
        constexpr uint32 PetFireShield      = 2947;
        constexpr uint32 PetPhaseShift      = 4511;
        constexpr uint32 PetFelIntelligence = 54424;
        constexpr uint32 PetShadowBite      = 54049;
        constexpr uint32 PetSpellLock       = 19244;
        constexpr uint32 PetDevourMagic     = 19505;
        constexpr uint32 PetConsumeShadows  = 17767;
        constexpr uint32 PetSacrifice       = 7812;
        constexpr uint32 PetCleave          = 30213;
        constexpr uint32 PetIntercept       = 30151;

        constexpr uint32 PetGhoulClaw       = 47468;
        constexpr uint32 PetGhoulGnaw       = 47481;
        constexpr uint32 PetGhoulLeap       = 47482;
        constexpr uint32 PetGhoulHuddle     = 47484;

        constexpr uint32 PetWaterbolt       = 31707;
        constexpr uint32 PetFreeze          = 33395;

        // Owner spells & items
        constexpr uint32 SpellFeedPet         = 6991;
        constexpr uint32 AuraFeedPetEffect    = 1539;
        constexpr uint32 SpellCallPet         = 883;
        constexpr uint32 SpellRevivePet       = 982;
        constexpr uint32 SpellSummonImp       = 688;
        constexpr uint32 SpellSummonVoidwalker = 697;
        constexpr uint32 SpellSummonFelhunter = 691;
        constexpr uint32 SpellSummonFelguard  = 30146;
        constexpr uint32 SpellRaiseDead       = 46584;
        constexpr uint32 TalentMasterOfGhouls = 52143;
        constexpr uint32 ItemSoulShard        = 6265;

        // Warlock demon creature entries
        constexpr uint32 EntryImp        = 416;
        constexpr uint32 EntryVoidwalker = 1860;
        constexpr uint32 EntryFelhunter  = 417;
        constexpr uint32 EntryFelguard   = 17252;

        struct PetState
        {
            uint64 autocastPetGuid = 0;
            bool calledBack = false;                // it had nearly the threat of whom its foe strikes
            ObjectGuid calledFrom;
            ReactStates reactBefore = REACT_DEFENSIVE;
            bool autocastInGroup = false;
            bool autocastNoArea = false;
            uint32 nextAutocastAt = 0;

            uint32 lastAttackSwitchAt = 0;
            uint32 lastTauntAt = 0;
            uint32 lastSpecialAt = 0;
            uint32 lastFeedAt = 0;

            bool petSeen = false;
            uint32 vanishedAt = 0;
            uint32 summonedAt = 0;
            uint32 failedAt = 0;
            bool usingImpFallback = false;
        };

        std::unordered_map<uint64, PetState>& States()
        {
            static std::unordered_map<uint64, PetState> states;
            return states;
        }

        uint32 FirstRank(uint32 spellId)
        {
            uint32 const first = sSpellMgr->GetFirstSpellInChain(spellId);
            return first ? first : spellId;
        }

        // Finds the highest known rank of a pet spell (by first-rank ID) in pet->m_spells.
        uint32 KnownPetSpell(Pet const* pet, uint32 firstRankId)
        {
            uint32 best = 0;
            uint8 bestRank = 0;
            for (auto const& [spellId, info] : pet->m_spells)
            {
                if (info.state == PETSPELL_REMOVED)
                    continue;
                if (spellId != firstRankId && FirstRank(spellId) != firstRankId)
                    continue;
                uint8 const rank = sSpellMgr->GetSpellRank(spellId);
                if (!best || rank > bestRank || (rank == bestRank && spellId > best))
                {
                    best = spellId;
                    bestRank = rank;
                }
            }
            return best;
        }

        bool PetHasAuraFirstRank(Pet const* pet, uint32 firstRankId)
        {
            for (auto const& [auraId, app] : pet->GetAppliedAuras())
                if (app && (auraId == firstRankId || FirstRank(auraId) == firstRankId))
                    return true;
            return false;
        }

        bool IsPetSpellAutocast(Pet const* pet, uint32 spellId)
        {
            return std::find(pet->m_autospells.begin(), pet->m_autospells.end(), spellId) != pet->m_autospells.end();
        }

        bool PetSpellReady(Pet* pet, uint32 spellId)
        {
            if (!spellId || !pet->HasSpell(spellId) || pet->HasSpellCooldown(spellId))
                return false;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                return false;
            if (pet->IsNonMeleeSpellCast(false))
                return false;
            Powers const ptype = Powers(info->PowerType);
            int32 const cost = info->CalcPowerCost(pet, info->GetSchoolMask());
            if (cost > 0 && int32(pet->GetPower(ptype)) < cost)
                return false;
            return true;
        }

        bool CastPetSpell(Pet* pet, Unit* target, uint32 firstRankId)
        {
            uint32 const spellId = KnownPetSpell(pet, firstRankId);
            if (!PetSpellReady(pet, spellId))
                return false;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                return false;
            Unit* castTarget = target ? target : pet;
            if (castTarget != pet)
            {
                float const maxRange = info->GetMaxRange(!castTarget->IsHostileTo(pet), pet);
                if (maxRange > 0.0f && pet->GetDistance(castTarget) > maxRange + 1.5f)
                    return false;
                if (!pet->IsWithinLOSInMap(castTarget))
                    return false;
            }
            return pet->CastSpell(castTarget, spellId, false) == SPELL_CAST_OK;
        }

        void CommandPetAttack(Pet* pet, Unit* target)
        {
            if (!pet || !target || !target->IsAlive() || !pet->IsAIEnabled)
                return;
            CharmInfo* charm = pet->GetCharmInfo();
            if (pet->GetVictim() == target && (!charm || charm->IsCommandAttack()))
                return;
            pet->ClearUnitState(UNIT_STATE_FOLLOW);
            if (pet->GetVictim() && pet->GetVictim() != target)
                pet->AttackStop();
            if (charm)
            {
                charm->SetIsCommandAttack(true);
                charm->SetIsAtStay(false);
                charm->SetIsFollowing(false);
                charm->SetIsCommandFollow(false);
                charm->SetIsReturning(false);
            }
            pet->AI()->AttackStart(target);
        }

        bool IsInterruptibleCast(Unit const* unit)
        {
            if (!unit || !unit->IsAlive())
                return false;
            Spell const* generic = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            Spell const* channel = unit->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
            return (generic && (generic->GetSpellInfo()->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT)) ||
                (channel && (channel->GetSpellInfo()->ChannelInterruptFlags & CHANNEL_INTERRUPT_FLAG_INTERRUPT));
        }

        void CollectCombatHostiles(Player* owner, std::vector<Unit*>& out)
        {
            auto addUnique = [&](Unit* unit)
            {
                if (!unit || !unit->IsAlive() || !unit->IsInWorld() || !owner->IsValidAttackTarget(unit))
                    return;
                if (unit->HasBreakableByDamageCrowdControlAura())
                    return;
                if (std::find(out.begin(), out.end(), unit) == out.end())
                    out.push_back(unit);
            };
            for (Unit* attacker : owner->getAttackers())
                addUnique(attacker);
            if (Pet* pet = owner->GetPet(); pet && pet->IsAlive())
            {
                for (Unit* attacker : pet->getAttackers())
                    addUnique(attacker);
                if (Unit* pv = pet->GetVictim())
                    addUnique(pv);
            }
            if (Unit* ov = owner->GetVictim())
                addUnique(ov);
            if (Group const* group = owner->GetGroup())
            {
                for (GroupReference const* ref = group->GetFirstMember(); ref; ref = ref->next())
                {
                    Player const* member = ref->GetSource();
                    if (!member || member == owner || !member->IsInWorld() || !member->IsAlive() ||
                        member->GetMapId() != owner->GetMapId() || !owner->IsWithinDistInMap(member, 45.0f))
                        continue;
                    for (Unit* attacker : member->getAttackers())
                        addUnique(attacker);
                }
            }
        }

        bool HasPartyMemberNear(Player const* owner, Unit const* target, float yards)
        {
            Group const* group = owner->GetGroup();
            if (!group)
                return false;
            for (GroupReference const* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                Player const* member = ref->GetSource();
                if (!member || member == owner || !member->IsInWorld() || !member->IsAlive() ||
                    member->GetMapId() != owner->GetMapId())
                    continue;
                if (target->IsWithinDistInMap(member, yards))
                    return true;
            }
            return false;
        }

        bool IsEliteOrBoss(Unit const* unit)
        {
            Creature const* c = unit ? unit->ToCreature() : nullptr;
            return c && (c->isElite() || c->IsDungeonBoss() || c->isWorldBoss() ||
                CombatData::IsClassicBossEntry(c->GetEntry()));
        }

        // Returns 1 = force ON, -1 = force OFF, 0 = leave alone.
        int DesiredAutocast(uint32 firstRankId, bool inGroup)
        {
            switch (firstRankId)
            {
                // Single-target taunts: ON solo, strictly OFF in party/dungeon/raid.
                case PetGrowl:
                case PetTorment:
                case PetAnguish:
                    return inGroup ? -1 : 1;

                // Always manual / disabled on autocast so the pet never wastes mana/CDs or breaks CC.
                case PetSuffering:
                case PetCower:
                case PetProwl:
                case PetFireShield:
                case PetConsumeShadows:
                case PetSpellLock:
                case PetDevourMagic:
                case PetIntercept:
                case PetGhoulGnaw:
                case PetGhoulLeap:
                case PetGhoulHuddle:
                case PetFreeze:
                    return -1;

                // Imp Phase Shift: ON in groups to survive AoE, OFF solo.
                case PetPhaseShift:
                    return inGroup ? 1 : -1;

                // Core pet damage & passive/aura utility: always ON.
                case PetFirebolt:
                case PetBloodPact:
                case PetFelIntelligence:
                case PetShadowBite:
                case PetCleave:
                case PetBite:
                case PetClaw:
                case PetSmack:
                case PetDash:
                case PetDive:
                case PetFuriousHowl:
                case PetRabid:
                case PetCallOfTheWild:
                case PetGhoulClaw:
                case PetWaterbolt:
                    return 1;

                default:
                    return 0;
            }
        }

        // In a raid a pet strikes a boss without a look at the tank's threat, and its owner's bursts are its own: a
        // hunter's wolf took Grobbulus off the tank, he turned round, and his spray made seven slimes in the middle of the raid,
        // 2026-12-27. Its owner calls it back in time, until the tank is well ahead again. True while it is kept back.
        bool StepPetThreat(Player* owner, Pet* pet, PetState& st)
        {
            // (Until a boss's tank has some threat no pet touches it: a Devilsaur had Grobbulus three seconds after the pull, he turned to
            // it and sprayed fourteen of the raid, which wiped, 2026-12-28.)
            constexpr float CallAt = 0.85f, SendAt = 0.70f, LeastThreat = 1500.0f, TankThreat = 2500.0f;
            auto release = [&]()
            {
                st.calledBack = false;
                st.calledFrom.Clear();
                if (pet->GetReactState() == REACT_PASSIVE)
                    pet->SetReactState(st.reactBefore);
            };
            auto fresh = [&](Creature* foe)
            {
                Unit* const struck = foe->GetVictim();
                return struck && struck->IsPlayer() && struck != owner && foe->GetHealthPct() > 95.0f && foe->GetThreatMgr().GetThreat(struck) < TankThreat;
            };
            auto share = [&](Creature* foe)
            {
                if (fresh(foe))
                    return 1.0f;
                Unit* const struck = foe->GetVictim();
                if (!struck || struck == pet)
                    return struck ? 1.0f : 0.0f;
                float const has = foe->GetThreatMgr().GetThreat(struck), own = foe->GetThreatMgr().GetThreat(pet);
                return own > LeastThreat ? own / std::max(has, 1.0f) : 0.0f;
            };
            if (st.calledBack)
            {
                Creature* const foe = ObjectAccessor::GetCreature(*owner, st.calledFrom);
                if (foe && foe->IsAlive() && foe->IsInCombat() && (owner->GetVictim() == foe || fresh(foe)) && share(foe) > SendAt)
                    return true;
                release();
                return false;
            }
            Creature* const foe = pet->GetVictim() ? pet->GetVictim()->ToCreature() : nullptr;
            if (!foe || !foe->isWorldBoss() || pet->GetReactState() == REACT_PASSIVE || share(foe) < CallAt)
                return false;
            st.calledBack = true;
            st.calledFrom = foe->GetGUID();
            st.reactBefore = pet->GetReactState();
            pet->SetReactState(REACT_PASSIVE);
            pet->AttackStop();
            pet->InterruptNonMeleeSpells(false);
            if (CharmInfo* charm = pet->GetCharmInfo())
            {
                charm->SetCommandState(COMMAND_FOLLOW);
                charm->SetIsCommandAttack(false);
                charm->SetIsCommandFollow(true);
                charm->SetIsAtStay(false);
                charm->SetIsReturning(true);
                charm->SetIsFollowing(false);
            }
            pet->GetMotionMaster()->MoveFollow(owner, PET_FOLLOW_DIST, pet->GetFollowAngle());
            LOG_INFO(ActivityLog, "activity: {} calls {} back from {}: it has nearly the tank's threat", owner->GetName(), pet->GetName(), foe->GetName());
            return true;
        }

        void StepPetTarget(Player* owner, Pet* pet, bool inGroup, PetState& st, std::vector<Unit*> const& hostiles, uint32 now)
        {
            if (pet->GetReactState() == REACT_PASSIVE)
                return;
            if (st.lastAttackSwitchAt && getMSTimeDiff(st.lastAttackSwitchAt, now) < AttackSwitchMs)
                return;

            // Respect active dungeon pull-hold window during tank careful pulls.
            if (inGroup)
            {
                BotDriver::DungeonCombatHold hold;
                if (BotDriver::GetDungeonCombatHold(owner, hold))
                {
                    if (hold.holdDps)
                        return;
                    // (A Felguard's Cleave strikes a mind-controlled member beside its target.)
                    if (hold.avoidFriendlyFire && pet->GetEntry() == 17252)
                    {
                        pet->AttackStop();
                        return;
                    }
                }
            }

            Unit* desired = nullptr;
            if (!inGroup)
            {
                // Solo priority: lowest-HP attacker targeting owner (peel) -> lowest-HP targeting pet (hold) -> owner's target.
                float bestHp = std::numeric_limits<float>::max();
                for (Unit* foe : hostiles)
                    if (foe->GetVictim() == owner && foe->GetHealthPct() < bestHp)
                    {
                        bestHp = foe->GetHealthPct();
                        desired = foe;
                    }
                if (!desired)
                    for (Unit* foe : hostiles)
                        if (foe->GetVictim() == pet && foe->GetHealthPct() < bestHp)
                        {
                            bestHp = foe->GetHealthPct();
                            desired = foe;
                        }
            }
            if (!desired)
            {
                Unit* main = owner->GetVictim();
                if (main && main->IsAlive() && main->IsInWorld() && owner->IsValidAttackTarget(main) &&
                    !main->HasBreakableByDamageCrowdControlAura())
                {
                    if (!inGroup || !pet->GetVictim() || !pet->GetVictim()->IsAlive())
                        desired = main;
                }
            }
            if (desired && desired != pet->GetVictim())
            {
                CommandPetAttack(pet, desired);
                st.lastAttackSwitchAt = now;
            }
        }

        void StepSoloTaunt(Player* owner, Pet* pet, PetState& st, std::vector<Unit*> const& hostiles, uint32 now)
        {
            if (st.lastTauntAt && getMSTimeDiff(st.lastTauntAt, now) < TauntReuseMs)
                return;
            Unit* victim = pet->GetVictim();
            if (!victim || !victim->IsAlive() || !victim->IsInCombat())
                return;

            uint8 const cls = owner->getClass();
            if (cls == CLASS_HUNTER)
            {
                if (victim->GetVictim() != pet && CastPetSpell(pet, victim, PetGrowl))
                    st.lastTauntAt = now;
                return;
            }
            if (cls == CLASS_WARLOCK)
            {
                if (pet->GetEntry() == EntryVoidwalker)
                {
                    uint32 nearPet = 0;
                    uint32 looseNearPet = 0;
                    for (Unit* foe : hostiles)
                        if (pet->IsWithinDistInMap(foe, 10.0f))
                        {
                            ++nearPet;
                            if (foe->GetVictim() != pet)
                                ++looseNearPet;
                        }
                    if (nearPet >= 2 && looseNearPet >= 1 && CastPetSpell(pet, pet, PetSuffering))
                    {
                        st.lastTauntAt = now;
                        return;
                    }
                    if (victim->GetVictim() != pet && CastPetSpell(pet, victim, PetTorment))
                        st.lastTauntAt = now;
                }
                else if (pet->GetEntry() == EntryFelguard)
                {
                    if (victim->GetVictim() != pet && CastPetSpell(pet, victim, PetAnguish))
                        st.lastTauntAt = now;
                }
            }
        }

        void StepCombatSpecials(Player* owner, Pet* pet, bool inGroup, PetState& st, std::vector<Unit*> const& hostiles, uint32 now)
        {
            if (st.lastSpecialAt && getMSTimeDiff(st.lastSpecialAt, now) < SpecialReuseMs)
                return;

            uint8 const cls = owner->getClass();
            Unit* victim = pet->GetVictim();

            if (cls == CLASS_HUNTER)
            {
                // Pet survivability
                if (pet->GetHealthPct() < 40.0f)
                {
                    if (CastPetSpell(pet, pet, PetShellShield) || CastPetSpell(pet, pet, PetLastStand))
                    {
                        st.lastSpecialAt = now;
                        return;
                    }
                }
                // Gap closer when chasing a distant mob
                if (victim && victim->IsAlive() && pet->GetDistance(victim) > 12.0f)
                {
                    if (CastPetSpell(pet, pet, PetDash) || CastPetSpell(pet, pet, PetDive))
                    {
                        st.lastSpecialAt = now;
                        return;
                    }
                }
                // Offensive pet CDs on elites/bosses or multi-mob fights
                if (victim && victim->IsAlive() && pet->IsWithinMeleeRange(victim) &&
                    (IsEliteOrBoss(victim) || hostiles.size() >= 2))
                {
                    if (CastPetSpell(pet, pet, PetFuriousHowl) || CastPetSpell(pet, pet, PetCallOfTheWild) ||
                        CastPetSpell(pet, pet, PetRabid))
                    {
                        st.lastSpecialAt = now;
                        return;
                    }
                }
                return;
            }

            if (cls == CLASS_WARLOCK)
            {
                if (pet->GetEntry() == EntryVoidwalker)
                {
                    // Solo emergency Voidwalker Sacrifice shield when owner is critically low.
                    if (!inGroup && owner->GetHealthPct() < 25.0f && CastPetSpell(pet, owner, PetSacrifice))
                    {
                        st.lastSpecialAt = now;
                        return;
                    }
                    return;
                }
                if (pet->GetEntry() == EntryFelhunter)
                {
                    // Reactive Spell Lock: interrupt ANY live casting enemy within 30 yd of Felhunter.
                    for (Unit* foe : hostiles)
                    {
                        if (!IsInterruptibleCast(foe) || !pet->IsWithinDistInMap(foe, 30.0f))
                            continue;
                        if (CastPetSpell(pet, foe, PetSpellLock))
                        {
                            st.lastSpecialAt = now;
                            return;
                        }
                    }
                    // Reactive Devour Magic: cleanse curated priority magic debuffs on owner or party members.
                    auto tryDevour = [&](Player* ally) -> bool
                    {
                        if (!ally || !ally->IsAlive() || !pet->IsWithinDistInMap(ally, 30.0f))
                            return false;
                        for (auto const& [auraId, app] : ally->GetAppliedAuras())
                        {
                            if (!app || app->IsPositive())
                                continue;
                            Aura const* aura = app->GetBase();
                            if (!aura || aura->IsExpired() || aura->IsPassive())
                                continue;
                            SpellInfo const* sInfo = aura->GetSpellInfo();
                            if (sInfo && sInfo->Dispel == DISPEL_MAGIC && CombatData::IsPriorityDispelSpell(sInfo))
                                return CastPetSpell(pet, ally, PetDevourMagic);
                        }
                        return false;
                    };
                    if (tryDevour(owner))
                    {
                        st.lastSpecialAt = now;
                        return;
                    }
                    if (Group const* group = owner->GetGroup())
                    {
                        for (GroupReference const* ref = group->GetFirstMember(); ref; ref = ref->next())
                            if (Player* member = ref->GetSource(); member && member != owner &&
                                member->GetMapId() == owner->GetMapId() && tryDevour(member))
                            {
                                st.lastSpecialAt = now;
                                return;
                            }
                    }
                    return;
                }
                return;
            }

            if (cls == CLASS_DEATH_KNIGHT)
            {
                if (pet->GetHealthPct() < 35.0f && CastPetSpell(pet, pet, PetGhoulHuddle))
                {
                    st.lastSpecialAt = now;
                    return;
                }
                // Reactive Gnaw: interrupt nearby casting foe in melee, or stun solo attacker on owner.
                for (Unit* foe : hostiles)
                {
                    if (!pet->IsWithinDistInMap(foe, 6.0f))
                        continue;
                    if (IsInterruptibleCast(foe) || (!inGroup && foe->GetVictim() == owner))
                    {
                        if (CastPetSpell(pet, foe, PetGhoulGnaw))
                        {
                            st.lastSpecialAt = now;
                            return;
                        }
                    }
                }
                // Safe Leap gap-closer (in groups only onto targets already near a party member).
                if (victim && victim->IsAlive())
                {
                    float const d = pet->GetDistance(victim);
                    if (d >= 10.0f && d <= 28.0f && (!inGroup || HasPartyMemberNear(owner, victim, 7.0f)))
                    {
                        if (CastPetSpell(pet, victim, PetGhoulLeap))
                        {
                            st.lastSpecialAt = now;
                            return;
                        }
                    }
                }
            }
        }

        Item* FindDietFoodInBags(Player* owner, Pet* pet)
        {
            Item* best = nullptr;
            uint32 bestBenefit = 0;
            auto consider = [&](Item* item)
            {
                if (!item || item->GetCount() == 0)
                    return;
                ItemTemplate const* proto = item->GetTemplate();
                if (!proto || !pet->HaveInDiet(proto))
                    return;
                // Avoid eating high-value quest or non-food/trade items outside standard food/meat/fish/bread/fruit/cheese.
                if (proto->Class != ITEM_CLASS_CONSUMABLE && proto->Class != ITEM_CLASS_TRADE_GOODS)
                    return;
                if (proto->Bonding == BIND_QUEST_ITEM)
                    return;
                uint32 const benefit = pet->GetCurrentFoodBenefitLevel(proto->ItemLevel);
                if (!benefit)
                    return;
                if (!best || benefit > bestBenefit)
                {
                    best = item;
                    bestBenefit = benefit;
                }
            };
            for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
                consider(owner->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
            for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
                if (Bag* bag = owner->GetBagByPos(bagSlot))
                    for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                        consider(bag->GetItemByPos(slot));
            return best;
        }

        bool StepHunterFeed(Player* owner, Pet* pet, PetState& st, uint32 now)
        {
            if (owner->getClass() != CLASS_HUNTER || !pet || !pet->IsAlive() || pet->getPetType() != HUNTER_PET)
                return false;
            if (!owner->HasSpell(SpellFeedPet) || owner->HasSpellCooldown(SpellFeedPet))
                return false;
            if (pet->GetHappinessState() >= HAPPY)
                return false;
            if (PetHasAuraFirstRank(pet, AuraFeedPetEffect))
                return false;
            if (st.lastFeedAt && getMSTimeDiff(st.lastFeedAt, now) < FeedReuseMs)
                return false;

            Item* food = FindDietFoodInBags(owner, pet);
            if (!food)
                return false;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(SpellFeedPet);
            if (!info)
                return false;
            Spell* spell = new Spell(owner, info, TRIGGERED_NONE);
            SpellCastTargets targets;
            targets.SetItemTarget(food);
            if (spell->prepare(&targets) == SPELL_CAST_OK)
            {
                st.lastFeedAt = now;
                LOG_INFO(ActivityLog, "activity: {} feeds pet {} with {} (happiness {})",
                    owner->GetName(), pet->GetName(), food->GetTemplate()->Name1, uint32(pet->GetHappinessState()));
                return true;
            }
            return false;
        }

        uint32 DesiredWarlockSummonSpell(Player* owner, bool inGroup)
        {
            uint8 const tab = AiFactory::GetPlayerSpecTab(owner);
            if (inGroup)
            {
                if (tab == 1 && owner->HasSpell(SpellSummonFelguard))
                    return SpellSummonFelguard;
                if (tab == 0 && owner->HasSpell(SpellSummonFelhunter))
                    return SpellSummonFelhunter;
                return owner->HasSpell(SpellSummonImp) ? SpellSummonImp : 0;
            }
            if (owner->HasSpell(SpellSummonFelguard))
                return SpellSummonFelguard;
            if (owner->HasSpell(SpellSummonVoidwalker))
                return SpellSummonVoidwalker;
            return owner->HasSpell(SpellSummonImp) ? SpellSummonImp : 0;
        }

        uint32 EntryForWarlockSummon(uint32 summonSpell)
        {
            switch (summonSpell)
            {
                case SpellSummonImp:        return EntryImp;
                case SpellSummonVoidwalker: return EntryVoidwalker;
                case SpellSummonFelhunter:  return EntryFelhunter;
                case SpellSummonFelguard:   return EntryFelguard;
                default:                    return 0;
            }
        }

        bool StepPetUpkeep(Player* owner, Pet* pet, bool inGroup, PetState& st, uint32 now)
        {
            if (owner->IsMounted() || owner->IsNonMeleeSpellCast(false) || owner->isMoving())
                return false;

            // Voidwalker OOC free heal: Consume Shadows when below 80% HP.
            if (owner->getClass() == CLASS_WARLOCK && pet && pet->IsAlive() && !pet->IsInCombat() &&
                pet->GetEntry() == EntryVoidwalker && pet->GetHealthPct() < 80.0f &&
                !PetHasAuraFirstRank(pet, PetConsumeShadows))
            {
                if (CastPetSpell(pet, pet, PetConsumeShadows))
                    return true;
            }

            // Do not stand the owner up while eating/drinking during rest.
            if (owner->getStandState() != UNIT_STAND_STATE_STAND)
                return false;

            // Hunter diet-aware Feed Pet.
            if (StepHunterFeed(owner, pet, st, now))
                return true;

            uint8 const cls = owner->getClass();
            if (cls != CLASS_HUNTER && cls != CLASS_WARLOCK && cls != CLASS_DEATH_KNIGHT)
                return false;

            // Update mount-grace / summon-wait / backoff tracking.
            if (pet)
            {
                st.petSeen = true;
                st.vanishedAt = 0;
                if (pet->IsAlive())
                {
                    st.failedAt = 0;
                    if (cls != CLASS_WARLOCK)
                    {
                        st.summonedAt = 0;
                        return false;
                    }
                    uint32 const desired = DesiredWarlockSummonSpell(owner, inGroup);
                    uint32 const desiredEntry = EntryForWarlockSummon(desired);
                    if (!desired || pet->GetEntry() == desiredEntry)
                    {
                        st.summonedAt = 0;
                        if (desiredEntry != EntryImp)
                            st.usingImpFallback = false;
                        return false;
                    }
                    // Asymmetric swap-back: only swap from fallback Imp back to the desired demon once a Soul Shard
                    // is available again (or when switching solo <-> dungeon demon with shards available).
                    bool const needsShard = (desired != SpellSummonImp);
                    if (needsShard && owner->GetItemCount(ItemSoulShard) == 0)
                    {
                        st.summonedAt = 0;
                        return false;
                    }
                    if (!st.usingImpFallback && !inGroup)
                    {
                        st.summonedAt = 0;
                        return false;
                    }
                }
            }
            else if (st.petSeen)
            {
                if (!st.vanishedAt)
                    st.vanishedAt = now;
                if (getMSTimeDiff(st.vanishedAt, now) < SummonGraceMs)
                    return false;
            }

            if (st.summonedAt)
            {
                if (getMSTimeDiff(st.summonedAt, now) < SummonWaitMs)
                    return false;
                st.summonedAt = 0;
                st.failedAt = now;
                return false;
            }
            if (st.failedAt)
            {
                if (getMSTimeDiff(st.failedAt, now) < SummonFailBackoffMs)
                    return false;
                st.failedAt = 0;
            }

            uint32 spellToCast = 0;
            if (cls == CLASS_HUNTER)
            {
                if (pet && !pet->IsAlive())
                {
                    spellToCast = SpellRevivePet;
                }
                else if (!pet)
                {
                    PetStable const* stable = owner->GetPetStable();
                    if (!stable || (!stable->CurrentPet && stable->UnslottedPets.empty()))
                    {
                        // Untamed hunter: back off cleanly so we never hammer Call Pet.
                        st.failedAt = now;
                        return false;
                    }
                    if (stable->CurrentPet && stable->CurrentPet->Health == 0)
                        spellToCast = SpellRevivePet; // dead-pet-corpse-gone recovery
                    else
                        spellToCast = SpellCallPet;
                }
            }
            else if (cls == CLASS_WARLOCK)
            {
                uint32 const desired = DesiredWarlockSummonSpell(owner, inGroup);
                if (!desired)
                    return false;
                bool const needsShard = (desired != SpellSummonImp);
                if (needsShard && owner->GetItemCount(ItemSoulShard) == 0)
                {
                    // Shard-safe Imp fallback so a shard-less Warlock still fights with a pet.
                    if (pet && pet->IsAlive() && pet->GetEntry() == EntryImp)
                        return false;
                    if (!owner->HasSpell(SpellSummonImp))
                        return false;
                    spellToCast = SpellSummonImp;
                    st.usingImpFallback = true;
                }
                else
                {
                    spellToCast = desired;
                }
            }
            else if (cls == CLASS_DEATH_KNIGHT)
            {
                // Permanent Unholy Ghoul only (Master of Ghouls talent); checks Corpse Dust / nearby corpse via CastSpell.
                if (!pet && owner->HasSpell(TalentMasterOfGhouls) && owner->HasSpell(SpellRaiseDead))
                    spellToCast = SpellRaiseDead;
            }

            if (!spellToCast || !owner->HasSpell(spellToCast) || owner->HasSpellCooldown(spellToCast))
                return false;

            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellToCast);
            if (!info)
                return false;
            Powers const ptype = Powers(info->PowerType);
            int32 const cost = info->CalcPowerCost(owner, info->GetSchoolMask());
            if (cost > 0 && int32(owner->GetPower(ptype)) < cost)
                return false;

            if (owner->CastSpell(owner, spellToCast, false) == SPELL_CAST_OK)
            {
                st.summonedAt = now;
                LOG_INFO(ActivityLog, "activity: {} casts {} for pet upkeep{}", owner->GetName(),
                    GuildAdventure::DbcText(info->SpellName, "?"),
                    (cls == CLASS_WARLOCK && spellToCast == SpellSummonImp && st.usingImpFallback)
                        ? " (shard-safe Imp fallback)" : "");
                return true;
            }
            // If Corpse Dust / corpse is missing for Raise Dead or Call Pet failed, back off cleanly.
            st.failedAt = now;
            return false;
        }
    }

    bool SyncAutocast(Player* owner, Pet* pet, bool inGroup, bool force)
    {
        if (!owner || !pet || !pet->IsAlive())
            return false;
        uint32 const now = getMSTime();
        PetState& st = States()[owner->GetGUID().GetRawValue()];
        uint64 const petGuid = pet->GetGUID().GetRawValue();
        // (Where its owner strikes no area, the Felguard does not cleave: it killed a member whose mind The Prophet Skeram had
        // taken, 2026-12-26.)
        BotDriver::DungeonCombatHold hold;
        bool const noArea = BotDriver::GetDungeonCombatHold(owner, hold) && hold.holdPackAoe;
        if (!force && st.autocastPetGuid == petGuid && st.autocastInGroup == inGroup && st.autocastNoArea == noArea &&
            st.nextAutocastAt && int32(now - st.nextAutocastAt) < 0)
            return false;

        // Prune stale autospells that the pet no longer knows.
        std::vector<uint32> stale;
        for (uint32 id : pet->m_autospells)
            if (!pet->HasSpell(id))
                stale.push_back(id);
        for (uint32 id : stale)
            pet->m_autospells.erase(std::remove(pet->m_autospells.begin(), pet->m_autospells.end(), id), pet->m_autospells.end());

        bool changed = false;
        for (auto const& [spellId, spellState] : pet->m_spells)
        {
            if (spellState.state == PETSPELL_REMOVED)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info || !info->IsAutocastable())
                continue;
            int const want = noArea && FirstRank(spellId) == PetCleave ? -1 : DesiredAutocast(FirstRank(spellId), inGroup);
            if (want == 0)
                continue;
            bool const shouldOn = want > 0;
            if (IsPetSpellAutocast(pet, spellId) != shouldOn)
            {
                pet->ToggleAutocast(info, shouldOn);
                changed = true;
            }
        }

        st.autocastPetGuid = petGuid;
        st.autocastInGroup = inGroup;
        st.autocastNoArea = noArea;
        st.nextAutocastAt = now + AutocastRecheckMs;
        return changed;
    }

    void Step(Player* owner)
    {
        if (!owner || !owner->IsInWorld() || !owner->IsAlive() ||
            owner->IsBeingTeleported() || owner->IsInFlight() || owner->GetTransport())
            return;

        uint8 const cls = owner->getClass();
        if (cls != CLASS_HUNTER && cls != CLASS_WARLOCK && cls != CLASS_DEATH_KNIGHT && cls != CLASS_MAGE)
            return;

        if (!sBotSettings.IsOn(owner, Setting::FightPetControl))
            return;

        bool const inGroup = owner->GetGroup() != nullptr || (owner->FindMap() && owner->FindMap()->IsDungeon());
        uint32 const now = getMSTime();
        PetState& st = States()[owner->GetGUID().GetRawValue()];
        Pet* pet = owner->GetPet();

        if (pet && pet->IsAlive())
            SyncAutocast(owner, pet, inGroup, false);
        if (pet && pet->IsAlive() && (st.calledBack || (owner->FindMap() && owner->FindMap()->IsRaid())) && StepPetThreat(owner, pet, st))
            return;

        if (owner->IsInCombat())
        {
            if (!pet || !pet->IsAlive() || owner->IsMounted())
                return;
            std::vector<Unit*> hostiles;
            CollectCombatHostiles(owner, hostiles);
            if (hostiles.empty())
                return;
            StepPetTarget(owner, pet, inGroup, st, hostiles, now);
            if (!inGroup)
                StepSoloTaunt(owner, pet, st, hostiles, now);
            StepCombatSpecials(owner, pet, inGroup, st, hostiles, now);
            return;
        }

        StepPetUpkeep(owner, pet, inGroup, st, now);
    }

    void Forget(ObjectGuid ownerGuid)
    {
        States().erase(ownerGuid.GetRawValue());
    }
}
