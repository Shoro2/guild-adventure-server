/*
 * Rotation assist implementation. See RotationAssist.h and docs/take-control.md §5.15.
 */

#include "RotationAssist.h"
#include "AiFactory.h"
#include "AiObjectContext.h"
#include "BotDriver.h"
#include "Engine.h"
#include "FightProfiles.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MovementActions.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    // The rotation is asked this often (playerbots' own reaction time).
    constexpr uint32 StepMs = 100;
    // After a key of the owner's own the assist waits this long: his next press finds the global cooldown free.
    constexpr uint32 ManualHoldMs = 1500;
    // A healer helps party members that fight this near.
    constexpr float HealerYards = 40.0f;
    // An automatic swing or a rule's own swing (FightProfiles' SwingAt) turns a character that is not this well in front.
    constexpr float SwingArc = float(M_PI) / 2.0f;

    struct State
    {
        std::atomic<uint32> manualAt{0};   // getMSTime() of the owner's last own cast
        std::atomic<bool> gated{false};    // the gate sits on the combat engine; nothing runs without it
        std::atomic<uint32> steps{0};
        std::atomic<uint32> acted{0};
        std::atomic<uint32> refused{0};
        std::atomic<uint32> leaks{0};      // something moved, turned or retargeted the character after all
        uint32 wait = 0;
        uint32 gcdSpell = 0;               // a spell of the character that sets off the global cooldown
        uint64 signature = 0;              // level, talents, map: the strategies were made for these
    };

    std::atomic<uint32> stateCount{0};
    std::shared_mutex stateLock;
    std::unordered_map<ObjectGuid, std::shared_ptr<State>> states;
    thread_local ObjectGuid scoped;

    std::shared_ptr<State> Find(ObjectGuid guid)
    {
        if (!stateCount.load(std::memory_order_relaxed))
            return nullptr;
        std::shared_lock<std::shared_mutex> lock(stateLock);
        auto itr = states.find(guid);
        return itr != states.end() ? itr->second : nullptr;
    }

    // PlayerbotAI::engines is protected: read through a class derived from it (as BotDriver does).
    struct EnginePeek : PlayerbotAI
    {
        static Engine* Combat(PlayerbotAI* ai) { return (ai->*(&EnginePeek::engines))[BOT_STATE_COMBAT]; }
    };

    // The unit fights the owner's side already, or the owner attacks it himself. The assist never starts a fight.
    bool IsEngaged(Player* player, Unit* unit)
    {
        if (player->GetVictim() == unit || unit->IsInCombatWith(player))
            return true;
        if (Pet* pet = player->GetPet(); pet && unit->IsInCombatWith(pet))
            return true;
        if (Group* group = player->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource(); member && member != player && member->IsInMap(player) &&
                    unit->IsInCombatWith(member))
                    return true;
        return false;
    }

    bool IsFoe(Player* player, Unit* unit)
    {
        return unit && unit != player && unit->IsInWorld() && unit->IsAlive() && player->IsValidAttackTarget(unit);
    }

    bool HasFightingGroupNear(Player* player)
    {
        Group* group = player->GetGroup();
        if (!group)
            return false;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource(); member && member != player && member->IsAlive() && member->IsInCombat() &&
                member->IsInMap(player) && player->IsWithinDistInMap(member, HealerYards))
                return true;
        return false;
    }

    // Charge, Intercept, Blink, Disengage, Killing Spree and the like: where the character stands is the owner's business.
    bool Displaces(SpellInfo const* info, bool followTrigger = true)
    {
        // These two do it in a script, their effects do not show it.
        constexpr uint32 KillingSpree = 51690;
        constexpr uint32 DemonicCircleTeleport = 48020;
        if (info->Id == KillingSpree || info->Id == DemonicCircleTeleport)
            return true;
        for (SpellEffectInfo const& effect : info->GetEffects())
        {
            switch (effect.Effect)
            {
                case SPELL_EFFECT_CHARGE:
                case SPELL_EFFECT_CHARGE_DEST:
                case SPELL_EFFECT_JUMP:
                case SPELL_EFFECT_JUMP_DEST:
                case SPELL_EFFECT_LEAP:
                case SPELL_EFFECT_LEAP_BACK:
                case SPELL_EFFECT_TELEPORT_UNITS:
                    return true;
                default:
                    break;
            }
            if (followTrigger && effect.TriggerSpell)
                if (SpellInfo const* triggered = sSpellMgr->GetSpellInfo(effect.TriggerSpell); triggered && Displaces(triggered, false))
                    return true;
        }
        return false;
    }

    bool IsTrinketSpell(Player* player, uint32 spellId)
    {
        for (uint8 slot : { EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2 })
            if (Item const* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                for (auto const& spell : item->GetTemplate()->Spells)
                    if (spell.SpellId == int32(spellId) && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                        return true;
        return false;
    }

    // What the combat engine may do on a character its owner plays: spells, the auto attacks, trinkets.
    bool IsAllowed(PlayerbotAI* ai, Player* player, Action* action)
    {
        if (dynamic_cast<MovementAction*>(action))
            return false;

        bool basic = false;
        bool item = false;
        uint32 spellId = FightProfiles::ActionSpellId(player, action, &basic, &item);
        if (item)
            return IsTrinketSpell(player, spellId); // no potions: the owner's bags are his own
        if (!spellId)
        {
            if (auto* cast = dynamic_cast<CastSpellAction*>(action))
                spellId = ai->GetAiObjectContext()->GetValue<uint32>("spell id", cast->getSpell())->Get();
            else
                return action->getName() == "use trinket";
        }

        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info || Displaces(info) || info->HasEffect(SPELL_EFFECT_CREATE_ITEM) || info->HasEffect(SPELL_EFFECT_OPEN_LOCK))
            return false;

        // A pet's spell cast through playerbots switches its autocast on and off, except the warlock's two
        // (PlayerbotAI::CastSpell).
        if (Pet* pet = player->GetPet(); pet && !basic && pet->HasSpell(spellId))
        {
            constexpr uint32 SpellLock = 19244;
            constexpr uint32 DevourMagic = 19505;
            uint32 const first = sSpellMgr->GetFirstSpellInChain(spellId);
            if (first != SpellLock && first != DevourMagic)
                return false;
        }

        Unit* target = action->GetTarget();
        if (!IsFoe(player, target))
            return true;
        if (!IsEngaged(player, target) || target->HasBreakableByDamageCrowdControlAura())
            return false;
        // playerbots turns the character to a target that is not in front of it. The owner turns it, nobody else.
        if (player->IsWithinMeleeRange(target))
            return player->HasInArc(SwingArc, target);
        return !(info->FacingCasterFlags & SPELL_FACING_FLAG_INFRONT) || player->HasInArc(CAST_ANGLE_IN_FRONT, target);
    }

    // Sits on the combat engine and lives as long as it does (the engine owns its listeners).
    class Gate : public ActionExecutionListener
    {
    public:
        Gate(PlayerbotAI* ai, std::shared_ptr<State> state) : _ai(ai), _state(std::move(state)) { _state->gated = true; }
        ~Gate() override { _state->gated = false; }

        bool Before(Action* /*action*/, Event /*event*/) override { return true; }

        bool AllowExecution(Action* action, Event /*event*/) override
        {
            _refused = !IsAllowed(_ai, _ai->GetBot(), action);
            if (_refused)
                ++_state->refused;
            return !_refused;
        }

        // The engine counts a refused action as done and would stop there: it is a failed one, the next has its turn.
        bool OverrideResult(Action* /*action*/, bool executed, Event /*event*/) override { return executed && !_refused; }

        void After(Action* /*action*/, bool executed, Event /*event*/) override
        {
            if (executed)
                ++_state->acted;
        }

    private:
        PlayerbotAI* _ai;
        std::shared_ptr<State> _state;
        bool _refused = false;
    };

    // Any learned spell that sets off the global cooldown answers for all of them.
    uint32 FindGlobalCooldownSpell(Player* player)
    {
        constexpr uint32 GlobalCategory = 133;
        for (auto const& [spellId, spell] : player->GetSpellMap())
        {
            if (!spell || spell->State == PLAYERSPELL_REMOVED || !spell->Active)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (info && !info->IsPassive() && info->StartRecoveryCategory == GlobalCategory && info->StartRecoveryTime)
                return spellId;
        }
        return 0;
    }

    uint64 SignatureOf(Player* player)
    {
        Map const* map = player->FindMap();
        uint64 const place = map && (map->IsDungeon() || map->IsBattlegroundOrArena()) ? map->GetId() + 1 : 0;
        return uint64(player->GetLevel()) | uint64(player->GetActiveSpec()) << 8 | uint64(FightProfiles::TalentTree(player)) << 16 |
            uint64(player->GetGroup() ? 1 : 0) << 24 | place << 32;
    }
}

Assist::Scope::Scope(ObjectGuid guid) : _before(scoped) { scoped = guid; }
Assist::Scope::~Scope() { scoped = _before; }
bool Assist::InScope(ObjectGuid guid) { return !scoped.IsEmpty() && scoped == guid; }

void Assist::Set(ObjectGuid guid, bool on)
{
    std::unique_lock<std::shared_mutex> lock(stateLock);
    if (on)
        states.try_emplace(guid, std::make_shared<State>());
    else
        states.erase(guid);
    stateCount.store(uint32(states.size()), std::memory_order_relaxed);
}

bool Assist::IsSet(ObjectGuid guid) { return Find(guid) != nullptr; }

void Assist::NoteManualCast(ObjectGuid guid)
{
    if (std::shared_ptr<State> state = Find(guid))
        state->manualAt = std::max<uint32>(getMSTime(), 1);
}

void Assist::Prepare(Player* player)
{
    std::shared_ptr<State> state = player ? Find(player->GetGUID()) : nullptr;
    PlayerbotAI* ai = state ? GET_PLAYERBOT_AI(player) : nullptr;
    if (!ai || !player->IsInWorld() || player->IsBeingTeleported())
        return;

    Scope scope(player->GetGUID());
    bool const fresh = !state->gated;
    if (!fresh && player->IsInCombat())
        return;

    uint64 const signature = SignatureOf(player);
    if (fresh || state->signature != signature)
    {
        BotDriver::ResetAssistStrategies(player);
        // The engine an action or a value asks the AI for is the one that runs.
        ai->ChangeEngine(BOT_STATE_COMBAT);
        state->signature = signature;
        state->gcdSpell = FindGlobalCooldownSpell(player);
    }
    // The module's own guards on playerbots' actions (bystanders in an area spell, consumables), as for every bot.
    BotDriver::GuardConsumables(player);
    if (fresh)
        EnginePeek::Combat(ai)->AddActionExecutionListener(new Gate(ai, state));
    FightProfiles::Keep(player, player->GetMap()->IsDungeon(), fresh);
}

void Assist::Step(Player* player, uint32 diff)
{
    std::shared_ptr<State> state = Find(player->GetGUID());
    if (!state || !state->gated)
        return;
    if (state->wait > diff)
    {
        state->wait -= diff;
        return;
    }
    state->wait = StepMs;

    WorldSession const* session = player->GetSession();
    if (!session || session->IsLoggingOut() || !player->IsInWorld() || player->IsBeingTeleported() || !player->IsAlive() ||
        player->IsMounted() || player->IsInFlight() || player->GetVehicle() || player->IsCharmed() ||
        player->HasUnitState(UNIT_STATE_LOST_CONTROL | UNIT_STATE_STUNNED))
        return;

    // His own keys first: one that waits in the queue, one he just pressed, a cast that is running (his or the AI's).
    uint32 const manualAt = state->manualAt;
    if (!player->SpellQueue.empty() || (manualAt && getMSTimeDiff(manualAt, getMSTime()) < ManualHoldMs) ||
        player->IsNonMeleeSpellCast(false, false, true))
        return;
    if (SpellInfo const* gcd = state->gcdSpell ? sSpellMgr->GetSpellInfo(state->gcdSpell) : nullptr)
        if (player->GetGlobalCooldownMgr().HasGlobalCooldown(gcd))
            return;

    PlayerbotAI* ai = GET_PLAYERBOT_AI(player);
    Engine* engine = ai ? EnginePeek::Combat(ai) : nullptr;
    if (!engine)
        return;

    ObjectGuid const selected = player->GetTarget();
    Unit* target = player->GetSelectedUnit();
    if (!IsFoe(player, target) || !IsEngaged(player, target) || target->HasBreakableByDamageCrowdControlAura())
        target = nullptr;
    // Stealth is left by the owner's opener.
    if (!player->IsInCombat() && player->HasStealthAura())
        return;
    if (!target && !player->IsInCombat() && !(PlayerbotAI::IsHeal(player) && HasFightingGroupNear(player)))
        return;

    Scope scope(player->GetGUID());
    ++state->steps;
    ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(target);

    // The core lets a character cast at what stands in its front half; playerbots wants it more exactly and would turn
    // the character. For the length of this step the server looks straight at the target; the client hears nothing of it.
    float const orientation = player->GetOrientation();
    float looking = orientation;
    if (target && player->HasInArc(float(M_PI), target))
    {
        player->SetOrientation(player->GetAngle(target));
        looking = player->GetOrientation();
    }

    if (target && PlayerbotAI::IsMelee(player) && player->IsWithinMeleeRange(target) && player->HasInArc(SwingArc, target) &&
        (player->GetVictim() != target || !player->HasUnitState(UNIT_STATE_MELEE_ATTACKING)))
        player->Attack(target, true);

    MovementGeneratorType const movement = player->GetMotionMaster()->GetCurrentMovementGeneratorType();
    engine->DoNextAction(nullptr, 0, false);

    // The gate keeps all of this away; should something get past it, it is undone and counted.
    std::string leak;
    if (player->GetOrientation() != looking)
        leak = "turned it";
    player->SetOrientation(orientation);
    if (MovementGeneratorType const now = player->GetMotionMaster()->GetCurrentMovementGeneratorType();
        now != movement && !player->HasUnitState(UNIT_STATE_LOST_CONTROL))
    {
        leak += leak.empty() ? "moved it" : ", moved it";
        player->StopMoving();
        player->GetMotionMaster()->Clear();
    }
    if (player->GetTarget() != selected)
        player->SetSelection(selected);
    if (!leak.empty() && ++state->leaks <= 20)
        LOG_ERROR("module", "mod-guild-adventure: rotation assist of {}: an action {} ({})", player->GetName(), leak,
            engine->GetLastAction());
}

std::string Assist::Describe(ObjectGuid guid)
{
    std::shared_ptr<State> state = Find(guid);
    if (!state)
        return "not on this character now";
    return Acore::StringFormat("{}, {} looks at the rotation, {} actions, {} refused by the gate, {} got past it",
        state->gated ? "ready" : "not ready yet", state->steps.load(), state->acted.load(), state->refused.load(), state->leaks.load());
}
