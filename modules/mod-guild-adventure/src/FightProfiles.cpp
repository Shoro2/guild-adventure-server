/*
 * FightProfiles (FightProfiles.h, docs/fight-profiles.md): the strategies "ga rotation" and "ga buffs", their triggers
 * and actions, conditions and targets, the module's bookkeeping of which character plays which profile, the fallback
 * of FC9 and the counting of casts. The commands are FightProfileCommands.cpp.
 */

#include "FightProfiles.h"
#include "AiFactory.h"
#include "AiObjectContext.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "CellImpl.h"
#include "CharacterCache.h"
#include "CombatData.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DungeonRoles.h"
#include "Engine.h"
#include "FightEscape.h"
#include "GenericSpellActions.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "GuildEvents.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "SpecService.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace FP = GuildAdventure::FightProfiles;
namespace BotDriver = GuildAdventure::BotDriver;

namespace
{
    constexpr char const* ActivityLog = "module.ga.activity";
    constexpr uint32 FallbackMs = 10 * IN_MILLISECONDS;  // FC9
    constexpr float GroupReach = 40.0f;                  // who counts as a member near the character

    // The two engines a list can stand in: the fight (its rotation) and the time between fights (its buffs, FC2).
    struct EngineInfo
    {
        ::BotState state;
        char const* strategy;      // the profile's strategy in that engine
        char const* rulePrefix;    // the names of its rules' triggers in the bot's context
        char const* actionPrefix;  // and of its rules' own actions
        char const* list;          // what the lines call it
    };

    EngineInfo const& Info(uint8 engine)
    {
        static EngineInfo const infos[2] = {
            { BOT_STATE_COMBAT, "ga rotation", "ga rule c", "ga do c", "rotation" },
            { BOT_STATE_NON_COMBAT, "ga buffs", "ga rule n", "ga do n", "buffs" } };
        return infos[engine ? 1 : 0];
    }

    // The strategies the fight list stands for (AiFactory::AddDefaultCombatStrategies): each talent tree's own, and the
    // class's strategies for several foes, crowd control and cooldowns. Not: targeting and movement ("dps assist",
    // "tank assist", "pull", "pull back", "behind", "tank face", "formation"), buffs, the shaman's totems (the module
    // keeps them, BotDriver::KeepTotems), cures ("cure" stays, docs/fight-profiles.md section 4.3) and the generic ones
    // ("racials", "chat", "default", "cast time", "potions", "duel", "save mana", "healer dps", "avoid aoe").
    std::unordered_set<std::string> const& RotationSet()
    {
        static std::unordered_set<std::string> const set = {
            // the talent trees
            "arms", "fury", "prot", "holy heal", "disc", "shadow", "arcane", "fire", "frostfire", "frost", "ret",
            "holy", "balance", "resto", "cat", "bear", "bm", "mm", "surv", "combat", "assassin", "affli", "demo",
            "destro", "ele", "enh", "blood", "unholy",
            // what a tree adds to them
            "shadow debuff", "shadow aoe", "frost aoe", "unholy aoe", "holy dps", "caster aoe", "meta melee",
            "curse of agony", "curse of elements", "feral charge", "tranquility",
            // the class's rows for several foes, crowd control, healer solo dps and cooldowns
            "aoe", "cc", "boost", "healer dps" };
        return set;
    }

    // The strategies of the non-combat engine the buff list stands for (AiFactory::AddDefaultNonCombatStrategies): the
    // class's own ("nc": its buffs among other rows), the party buffs ("buff"), armour, auras and resistances. Not the
    // paladin's blessings ("bmight", "bwisdom", "bkings", "bsanc": the module's buff plan steers them in a group), cures
    // and the generic ones ("food", "loot", "mount" ...). Rows that are no buffs stay as they are (FC2).
    std::unordered_set<std::string> const& BuffSet()
    {
        static std::unordered_set<std::string> const set = { "nc", "buff", "bmana", "bdps", "bcast", "baoe", "bthreat",
            "barmor", "rshadow", "rfire", "rfrost", "rnature" };
        return set;
    }

    std::unordered_set<std::string> const& StandSet(uint8 engine)
    {
        return engine ? BuffSet() : RotationSet();
    }

    // Rows of the replaced strategies a profile does not own (docs/fight-profiles.md sections 4.3, 4.11): movement and
    // target housekeeping, the auto attacks ("melee", a hunter's "auto shot"), what the module's own rules do (the
    // wand, oils, stones, poisons, a caster's step back), and the pets'. ("auto shot" is the default action of the
    // hunter's tree strategies, and no template has it: a new level-1 hunter on the Beast Mastery template stood
    // beside its quest's Young Nightsaber with nothing it could do, Auto Shot gone and Raptor Strike out of reach,
    // 2026-11-28.)
    bool IsModuleRow(std::string const& action)
    {
        static std::unordered_set<std::string> const rows = { "reach spell", "reach melee",
            "reach party member to heal", "reach party member to resurrect", "drop target",
            "check mount state", "reset", "set facing", "set behind", "flee", "blink back", "apply oil", "apply stone",
            "apply poison", "shoot", "melee", "auto shot", "avoid aoe", "clean quest log" };
        return rows.count(action) || action.rfind("pet ", 0) == 0 || action.find(" pet") != std::string::npos;
    }

    // The objects a bot's context has made (AiObjectContext keeps the lists protected; a pointer to the member named
    // through a derived class is the language's own way to them, as in BotDriver.cpp).
    struct ContextAccess : AiObjectContext
    {
        static NamedObjectContextList<Strategy>& Strategies(AiObjectContext* context)
        {
            return context->*(&ContextAccess::strategyContexts);
        }
        static NamedObjectContextList<Action>& Actions(AiObjectContext* context)
        {
            return context->*(&ContextAccess::actionContexts);
        }
        static NamedObjectContextList<Trigger>& Triggers(AiObjectContext* context)
        {
            return context->*(&ContextAccess::triggerContexts);
        }
    };

    // Group/party/tank buff actions handled by mod-playerbots' party-buff & Paladin blessing planners: fight profile
    // templates only define self buffs (TargetKind has no "party member missing aura" target), so letting a profile
    // claim ownership of these strips Power Word: Fortitude, Divine Spirit, Shadow Protection, Arcane Intellect,
    // Focus Magic, Mark of the Wild, Thorns, Vigilance, and coordinated Paladin blessings from party members in
    // dungeons and squads.
    bool IsPartyBuffRow(AiObjectContext* context, std::string const& action)
    {
        if (action == "cast blessing" || action == "focus magic on party" || action == "vigilance" ||
            action.ends_with(" on party") || action.ends_with(" on main tank"))
            return true;
        Action* act = context ? context->GetAction(action) : nullptr;
        if (!act)
            return false;
        return dynamic_cast<BuffOnPartyAction*>(act) != nullptr ||
            dynamic_cast<GroupBuffOnPartyAction*>(act) != nullptr ||
            dynamic_cast<BuffOnMainTankAction*>(act) != nullptr ||
            dynamic_cast<PartyMemberActionNameSupport*>(act) != nullptr ||
            dynamic_cast<MainTankActionNameSupport*>(act) != nullptr;
    }

    bool IsPaladinBlessingSpell(uint32 spellId)
    {
        uint32 const first = sSpellMgr->GetFirstSpellInChain(spellId);
        switch (first ? first : spellId)
        {
            case 19740: // Blessing of Might
            case 19742: // Blessing of Wisdom
            case 20217: // Blessing of Kings
            case 20911: // Blessing of Sanctuary
            case 25782: // Greater Blessing of Might
            case 25894: // Greater Blessing of Wisdom
            case 25898: // Greater Blessing of Kings
            case 25899: // Greater Blessing of Sanctuary
                return true;
            default:
                return false;
        }
    }

    // Whether a profile owns a row of the template (the rest is emitted as it is).
    bool OwnsRow(uint8 engine, AiObjectContext* context, std::string const& action)
    {
        if (IsModuleRow(action))
            return false;
        if (!engine)
            return true;
        // Between fights: own self-buffs AND out-of-combat top-off heals (CastHealingSpellAction, e.g. renew/flash of
        // light/rejuvenation/lesser healing wave on party) so OOC top-off healing is cleanly controllable in the
        // Fight Profile "Between fights" tab rather than running invisibly behind the player's back. Resurrection
        // (ResurrectPartyMemberAction : CastSpellAction), party/tank buffs and Paladin's blessing planner stay hidden.
        Action* act = context ? context->GetAction(action) : nullptr;
        if (dynamic_cast<CastHealingSpellAction*>(act) != nullptr)
            return true;
        if (IsPartyBuffRow(context, action))
            return false;
        if (action == "conjure mana gem")
            return false;
        return dynamic_cast<CastBuffSpellAction*>(act) != nullptr;
    }

    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    }

    std::string SpellName(uint32 spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        char const* name = info ? GuildAdventure::DbcText(info->SpellName) : "";
        return name[0] ? std::string(name) : Acore::StringFormat("spell {}", spellId);
    }

    // Locale-independent aura lookup by spell ID / spell chain (with active-locale name fallback for unchained ranks
    // or triggered auras that share the spell name).
    // The group variant of a buff (the first rank of its chain), 0 for a spell that has none: Arcane Brilliance for
    // Arcane Intellect, Gift of the Wild, the priest's prayers, the paladin's greater blessings.
    uint32 GroupVariantOf(uint32 spellId)
    {
        uint32 const first = sSpellMgr->GetFirstSpellInChain(spellId);
        switch (first ? first : spellId)
        {
            case 1459: return 23028;  // Arcane Intellect -> Arcane Brilliance
            case 1126: return 21849;  // Mark of the Wild -> Gift of the Wild
            case 1243: return 21562;  // Power Word: Fortitude -> Prayer of Fortitude
            case 14752: return 27681; // Divine Spirit -> Prayer of Spirit
            case 976: return 27683;   // Shadow Protection -> Prayer of Shadow Protection
            case 19740: return 25782; // Blessing of Might -> Greater Blessing of Might
            case 19742: return 25894; // Blessing of Wisdom -> Greater Blessing of Wisdom
            case 20217: return 25898; // Blessing of Kings -> Greater Blessing of Kings
            case 20911: return 25899; // Blessing of Sanctuary -> Greater Blessing of Sanctuary
            default: return 0;
        }
    }

    Aura* FindAuraBySpellId(Unit* unit, uint32 spellId, Player const* ownerOnly = nullptr)
    {
        if (!unit || !spellId)
            return nullptr;
        uint32 const targetFirst = sSpellMgr->GetFirstSpellInChain(spellId);
        // The group variant of a buff covers it (a rule "while Arcane Intellect is missing" holds under Arcane
        // Brilliance too, else it would cast the single one again and again).
        uint32 const groupFirst = GroupVariantOf(spellId);
        SpellInfo const* wantedInfo = sSpellMgr->GetSpellInfo(spellId);
        std::string_view const wantedName = wantedInfo ? std::string_view(GuildAdventure::DbcText(wantedInfo->SpellName)) : std::string_view();
        for (auto const& [auraId, app] : unit->GetAppliedAuras())
        {
            Aura* aura = app ? app->GetBase() : nullptr;
            if (!aura || aura->IsExpired())
                continue;
            if (ownerOnly && aura->GetCasterGUID() != ownerOnly->GetGUID())
                continue;
            bool match = auraId == spellId;
            if (!match && targetFirst && sSpellMgr->GetFirstSpellInChain(auraId) == targetFirst)
                match = true;
            if (!match && groupFirst && sSpellMgr->GetFirstSpellInChain(auraId) == groupFirst)
                match = true;
            if (!match && !wantedName.empty())
                if (SpellInfo const* info = aura->GetSpellInfo())
                    match = std::string_view(GuildAdventure::DbcText(info->SpellName)) == wantedName;
            if (match)
                return aura;
        }
        return nullptr;
    }

    // Whether casting `info` on `auraTarget` would be bounced by a stronger SPELL_GROUP_STACK_RULE_EXCLUSIVE_HIGHEST
    // aura (e.g. Battle Shout under Greater Blessing of Might, Commanding Shout under Blood Pact, Horn of Winter under
    // Strength of Earth Totem) or would needlessly overwrite an equal-strength exclusive aura from another class or
    // another caster (e.g. Demoralizing Shout vs Demoralizing Roar ping-pong).
    // AzerothCore's Spell::CheckCast() skips IsHighestExclusiveAuraEffect() for area spells (IsTargetingArea() == true),
    // so without this guard area buffs/debuffs cast, spend rage/mana/GCD, are immediately removed by
    // Unit::_RemoveNoStackAurasDueToAura(), and re-trigger their !aura / !tdebuff rule every 1.5 s forever.
    bool IsAuraEffectCoveredOrOutranked(Player* bot, Unit* auraTarget, SpellInfo const* info, bool requirePureAura)
    {
        if (!bot || !auraTarget || !info)
            return false;
        uint8 auraMask = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            if (!info->Effects[i].IsAura())
            {
                if (requirePureAura)
                    return false;
                continue;
            }
            auraMask |= uint8(1u << i);
        }
        if (!auraMask)
            return false;

        uint32 const newFirstId = info->GetFirstRankSpell()->Id;
        int32 const newMaxDur = info->GetMaxDuration();
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!(auraMask & (1u << i)))
                continue;
            AuraType const auraType = info->Effects[i].ApplyAuraName;
            int32 const newAmount = info->Effects[i].CalcValue(bot);
            for (AuraEffect const* existing : auraTarget->GetAuraEffectsByType(auraType))
            {
                if (!existing)
                    continue;
                Aura const* base = existing->GetBase();
                if (!base || base->IsExpired())
                    continue;
                SpellInfo const* existingInfo = existing->GetSpellInfo();
                if (!existingInfo)
                    continue;
                if (sSpellMgr->CheckSpellGroupStackRules(info, existingInfo) != SPELL_GROUP_STACK_RULE_EXCLUSIVE_HIGHEST)
                    continue;
                int32 diff = std::abs(newAmount) - std::abs(existing->GetAmount());
                if (!diff)
                    for (uint8 j = 0; j < MAX_SPELL_EFFECTS; ++j)
                        diff += int32((auraMask & (1u << j)) >> j) - int32((base->GetEffectMask() & (1u << j)) >> j);
                bool const sameChain = newFirstId == existingInfo->GetFirstRankSpell()->Id;
                if (!diff && !sameChain)
                {
                    int32 const existingMaxDur = base->GetMaxDuration();
                    if (newMaxDur == -1 && existingMaxDur != -1)
                        diff = 1;
                    else if (newMaxDur != -1 && existingMaxDur == -1)
                        diff = -1;
                    else
                        diff = newMaxDur - existingMaxDur;
                }
                if (diff < 0)
                    return true;
                if (diff == 0 && (!sameChain || base->GetCasterGUID() != bot->GetGUID()))
                {
                    int32 const remaining = base->GetDuration();
                    if (remaining < 0 || remaining > 5000)
                        return true;
                }
            }
        }
        return false;
    }

    // Match Spell::CheckCast. Metamorphosis grants 54879, which permits the affected
    // warlock spells even though the base spell alone disallows a shifted caster.
    SpellCastResult ProfileFormCheck(Player const* bot, SpellInfo const* info)
    {
        SpellCastResult result = info->CheckShapeshift(bot->GetShapeshiftForm());
        if (result != SPELL_CAST_OK)
            for (AuraEffect const* effect : bot->GetAuraEffectsByType(SPELL_AURA_MOD_IGNORE_SHAPESHIFT))
                if (effect->IsAffectedOnSpell(info))
                    return SPELL_CAST_OK;
        return result;
    }

    // Whether `bot` is already in the exact ShapeshiftForm applied by `info` (stances, Druid forms, Shadowform,
    // Stealth): recasting an already-active stance/form either cancels it or burns a stance GCD in a loop.
    bool AlreadyInSpellShapeshiftForm(Player const* bot, SpellInfo const* info)
    {
        if (!bot || !info)
            return false;
        ShapeshiftForm const curForm = bot->GetShapeshiftForm();
        if (curForm == FORM_NONE)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].IsAura(SPELL_AURA_MOD_SHAPESHIFT) && info->Effects[i].MiscValue > 0 &&
                curForm == ShapeshiftForm(info->Effects[i].MiscValue))
                return true;
        return false;
    }

    // The highest rank of a spell's chain the character knows (0: none).
    uint32 HighestKnown(Player* player, uint32 spellId)
    {
        uint32 known = 0;
        for (uint32 id = sSpellMgr->GetFirstSpellInChain(spellId); id; id = sSpellMgr->GetNextSpellInChain(id))
            if (player->HasSpell(id))
                known = id;
        if (!known && player->HasSpell(spellId))
            known = spellId;
        return known;
    }

    // What a rule casts for its spell: the highest rank the character knows, or, for a buff whose group variant the
    // character casts without its reagent (the core's no-reagent mask: the guild perk Reagent-Free), that group
    // variant (the owner, 2026-12-09: with the perk the bots use only the big buffs, where a big one exists).
    uint32 SpellToCast(Player* player, uint32 spellId)
    {
        uint32 const known = HighestKnown(player, spellId);
        if (!known)
            return 0;
        if (uint32 const group = GroupVariantOf(spellId))
            if (uint32 const groupKnown = HighestKnown(player, group))
                if (SpellInfo const* info = sSpellMgr->GetSpellInfo(groupKnown))
                    if (player->CanNoReagentCast(info))
                        return groupKnown;
        return known;
    }

    bool HasWandEquipped(Player* bot)
    {
        Item* ranged = bot->GetWeaponForAttack(RANGED_ATTACK, true);
        return ranged && ranged->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_WAND;
    }

    bool HasRangedFirearm(Player* bot)
    {
        Item* ranged = bot->GetWeaponForAttack(RANGED_ATTACK, true);
        if (!ranged)
            return false;
        uint32 const sub = ranged->GetTemplate()->SubClass;
        if (sub != ITEM_SUBCLASS_WEAPON_BOW && sub != ITEM_SUBCLASS_WEAPON_GUN && sub != ITEM_SUBCLASS_WEAPON_CROSSBOW)
            return false;
        return bot->GetUInt32Value(PLAYER_AMMO_ID) != 0;
    }

    bool HasThrownEquipped(Player* bot)
    {
        Item* ranged = bot->GetWeaponForAttack(RANGED_ATTACK, true);
        return ranged && ranged->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_THROWN;
    }

    bool CanUseBasicAttackNow(Player* bot, uint32 ref)
    {
        switch (ref)
        {
            case FP::SpellAutoAttack:  return true;
            case FP::SpellShootWand:   return HasWandEquipped(bot);
            case FP::SpellAutoShot:    return HasRangedFirearm(bot);
            case FP::SpellShootRanged: return HasRangedFirearm(bot);
            case FP::SpellThrow:       return HasThrownEquipped(bot);
            default:                   return false;
        }
    }

    uint32 ResolveBasicAttackSpell(Player* bot, uint32 ref)
    {
        if (ref == FP::SpellShootRanged)
        {
            if (bot->HasSpell(FP::SpellShootRanged))
                return FP::SpellShootRanged;
            if (Item* ranged = bot->GetWeaponForAttack(RANGED_ATTACK, true))
            {
                uint32 const sub = ranged->GetTemplate()->SubClass;
                if (sub == ITEM_SUBCLASS_WEAPON_BOW && bot->HasSpell(2480))
                    return 2480;
                if (sub == ITEM_SUBCLASS_WEAPON_GUN && bot->HasSpell(7918))
                    return 7918;
                if (sub == ITEM_SUBCLASS_WEAPON_CROSSBOW && bot->HasSpell(7919))
                    return 7919;
            }
            return FP::SpellShootRanged;
        }
        return ref;
    }

    uint32 OnUseSpell(Item const* item)
    {
        if (!item)
            return 0;
        for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
        {
            _Spell const& spell = item->GetTemplate()->Spells[i];
            if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                return uint32(spell.SpellId);
        }
        return 0;
    }

    // The item a rule uses: by its entry, or whatever is worn in a trinket slot.
    Item* RuleItem(Player* player, FP::Rule const& rule)
    {
        if (rule.kind == FP::ActionKind::Trinket)
            return player->GetItemByPos(INVENTORY_SLOT_BAG_0, rule.ref == 2 ? EQUIPMENT_SLOT_TRINKET2 : EQUIPMENT_SLOT_TRINKET1);
        return rule.kind == FP::ActionKind::Item ? player->GetItemByEntry(rule.ref) : nullptr;
    }

    Unit* CurrentTarget(AiObjectContext* context)
    {
        Value<Unit*>* value = context->GetValue<Unit*>("current target");
        return value ? value->Get() : nullptr;
    }

    // The members of the character's group near it (itself included), alive and on its map.
    std::vector<Player*> MembersNear(Player* player)
    {
        std::vector<Player*> members;
        Group* group = player->GetGroup();
        if (!group)
        {
            members.push_back(player);
            return members;
        }
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            // A heal like Holy Shock becomes an attack if the chosen
            // party member is under hostile control.
            if (member && member->IsInWorld() && member->IsAlive() && member->GetMapId() == player->GetMapId() &&
                (member == player || (member->IsWithinDistInMap(player, GroupReach) &&
                    (!member->IsCharmed() || player->IsFriendlyTo(member)))))
                members.push_back(member);
        }
        return members;
    }

    Player* TankOf(Player* player)
    {
        Player* tank = nullptr;
        for (Player* member : MembersNear(player))
        {
            if (PlayerbotAI::IsMainTank(member))
                return member;
            if (!tank && PlayerbotAI::IsTank(member))
                tank = member;
        }
        return tank;
    }

    bool Compare(float measured, FP::CompareOp op, float value)
    {
        switch (op)
        {
            case FP::CompareOp::Less: return measured < value;
            case FP::CompareOp::LessEqual: return measured <= value;
            case FP::CompareOp::Equal: return std::fabs(measured - value) < 0.001f;
            case FP::CompareOp::GreaterEqual: return measured >= value;
            case FP::CompareOp::Greater: return measured > value;
            default: return measured != 0.0f;
        }
    }

    uint32 ParamNumber(FP::Condition const& condition)
    {
        try
        {
            return uint32(std::stoul(condition.param));
        }
        catch (...)
        {
            return 0;
        }
    }

    bool IsDirectHealSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].Effect == SPELL_EFFECT_HEAL)
                return true;
        return false;
    }

    bool IsResurrectSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].Effect == SPELL_EFFECT_RESURRECT ||
                info->Effects[i].Effect == SPELL_EFFECT_RESURRECT_NEW)
                return true;
        return false;
    }

    bool IsFearSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        if (info->Mechanic == MECHANIC_FEAR || GuildAdventure::CombatData::IsSpecialFearSpell(info))
            return true;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            if (info->Effects[i].Mechanic == MECHANIC_FEAR ||
                (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
                    info->Effects[i].ApplyAuraName == SPELL_AURA_MOD_FEAR))
                return true;
        }
        return false;
    }

    int32 EstimateHealAmount(Player* caster, SpellInfo const* info)
    {
        if (!caster || !info)
            return 0;
        int32 total = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].Effect == SPELL_EFFECT_HEAL)
                total += std::max<int32>(0, info->Effects[i].CalcValue(caster));
        if (total <= 0)
            return 0;
        int32 const bonus = caster->SpellBaseHealingBonusDone(info->GetSchoolMask());
        total += int32(float(std::max<int32>(0, bonus)) * 0.75f);
        return total;
    }

    // Effective health percentage of a group member, crediting 80% of any direct heal already being cast on them by
    // another alive group member so two healers do not pile onto the same target while another ally drops.
    float EffectiveHealthPct(Player* bot, Player* member)
    {
        if (!member)
            return 100.0f;
        float const maxHp = std::max(1.0f, float(member->GetMaxHealth()));
        float effHp = float(member->GetHealth());
        if (Group* group = bot ? bot->GetGroup() : nullptr)
        {
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                Player* other = ref->GetSource();
                if (!other || other == bot || !other->IsInWorld() || !other->IsAlive() ||
                    other->GetMapId() != member->GetMapId())
                    continue;
                Spell const* cast = other->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                if (!cast || cast->getState() != SPELL_STATE_PREPARING || !cast->m_spellInfo)
                    continue;
                if (cast->m_targets.GetUnitTargetGUID() != member->GetGUID())
                    continue;
                if (IsDirectHealSpellInfo(cast->m_spellInfo))
                    effHp += 0.8f * float(EstimateHealAmount(other, cast->m_spellInfo));
            }
        }
        return std::min(100.0f, (effHp / maxHp) * 100.0f);
    }

    // Matches AzerothCore Spell::CheckRange(true) + LoS so RuleSpellAction::isPossible() and target scanning never
    // pick an out-of-range, too-close, or LoS-blocked spell that PlayerbotAI::CanCastSpell would silently accept.
    bool SpellRangeAndLosOk(Player* bot, Unit* target, SpellInfo const* info)
    {
        if (!bot || !target || !target->IsInWorld() || target->GetMapId() != bot->GetMapId())
            return false;
        if (target == bot)
            return true;
        if (!info)
            return bot->IsWithinDistInMap(target, GroupReach) && bot->IsWithinLOSInMap(target);
        if (info->RangeEntry && info->RangeEntry->ID == 1)
            return true; // self-only / caster-centered AoE
        if ((info->Targets & TARGET_FLAG_SOURCE_LOCATION) && !(info->Targets & TARGET_FLAG_DEST_LOCATION))
            return true; // cast at caster's own position

        uint32 const rangeType = info->RangeEntry ? info->RangeEntry->Flags : 0u;
        float maxRange = bot->GetSpellMaxRangeForTarget(target, info);
        float const minRange = bot->GetSpellMinRangeForTarget(target, info);
        bot->ApplySpellMod(info->Id, SPELLMOD_RANGE, maxRange);

        if (info->Targets & TARGET_FLAG_DEST_LOCATION)
        {
            if (maxRange > 0.0f && !bot->IsWithinDist3d(target, maxRange))
                return false;
            if (minRange > 0.0f && bot->IsWithinDist3d(target, minRange))
                return false;
        }
        else
        {
            if (rangeType == SPELL_RANGE_MELEE)
            {
                float realMax = maxRange;
                realMax -= (bot->GetLeewayBonusRange(target) > 0.0f) ? MIN_MELEE_REACH : 2.0f * MIN_MELEE_REACH;
                if (!bot->IsWithinMeleeRange(target, std::max(realMax, 0.0f)))
                    return false;
            }
            else if (maxRange > 0.0f && !bot->IsWithinCombatRange(target, maxRange))
            {
                return false;
            }

            if (rangeType == SPELL_RANGE_RANGED)
            {
                if (bot->IsWithinRange(target, minRange + bot->GetMeleeRange(target)))
                    return false;
            }
            else if (minRange > 0.0f && bot->IsWithinCombatRange(target, minRange))
            {
                return false;
            }
        }
        if (!info->HasAttribute(SPELL_ATTR2_IGNORE_LINE_OF_SIGHT) && !bot->IsWithinLOSInMap(target))
            return false;
        return true;
    }

    bool HasReagentsFor(Player* bot, SpellInfo const* info)
    {
        if (!bot || !info)
            return false;
        if (bot->CanNoReagentCast(info))
            return true;
        for (uint32 i = 0; i < MAX_SPELL_REAGENTS; ++i)
        {
            if (info->Reagent[i] > 0 && info->ReagentCount[i] > 0)
                if (!bot->HasItemCount(uint32(info->Reagent[i]), uint32(info->ReagentCount[i])))
                    return false;
        }
        return true;
    }

    bool IsPartyAreaSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            if (info->Effects[i].TargetA.GetCheckType() == TARGET_CHECK_PARTY ||
                info->Effects[i].TargetB.GetCheckType() == TARGET_CHECK_PARTY)
                return true;
        }
        return false;
    }

    bool IsCasterPartyAreaSpellInfo(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            Targets const ta = info->Effects[i].TargetA.GetTarget();
            Targets const tb = info->Effects[i].TargetB.GetTarget();
            if (ta == TARGET_UNIT_CASTER_AREA_PARTY || ta == TARGET_UNIT_SRC_AREA_PARTY ||
                tb == TARGET_UNIT_CASTER_AREA_PARTY || tb == TARGET_UNIT_SRC_AREA_PARTY)
                return true;
        }
        return false;
    }

    float ClusterRadiusOf(Player* bot, SpellInfo const* info)
    {
        if (!info)
            return 12.0f;
        float radius = 0.0f;
        bool hasChain = false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            if (info->Effects[i].ChainTarget > 1)
                hasChain = true;
            float const r = info->Effects[i].CalcRadius(bot);
            if (r > radius)
                radius = r;
            if (uint32 const trigId = info->Effects[i].TriggerSpell)
                if (SpellInfo const* trig = sSpellMgr->GetSpellInfo(trigId))
                    for (uint8 j = 0; j < MAX_SPELL_EFFECTS; ++j)
                        if (trig->Effects[j].IsEffect())
                            radius = std::max(radius, trig->Effects[j].CalcRadius(bot));
        }
        if (radius < 1.0f)
            radius = hasChain ? 12.5f : 12.0f;
        return std::clamp(radius, 8.0f, 30.0f);
    }

    bool HasConditionKey(FP::Rule const& rule, char const* key)
    {
        for (FP::Condition const& cond : rule.conditions)
            if (cond.key == key && !cond.negate)
                return true;
        return false;
    }

    bool HasMissingAuraCondition(FP::Rule const& rule)
    {
        for (FP::Condition const& cond : rule.conditions)
        {
            if (cond.negate && (cond.key == "aura" || cond.key == "tdebuff" || cond.key == "taura"))
                return true;
            if (!cond.negate && (cond.key == "tdebuffleft" || cond.key == "auraleft") &&
                (cond.op == FP::CompareOp::Less || cond.op == FP::CompareOp::LessEqual))
                return true;
        }
        return false;
    }

    bool HasTargetMissingAuraCondition(FP::Rule const& rule)
    {
        for (FP::Condition const& cond : rule.conditions)
        {
            if (cond.negate && (cond.key == "tdebuff" || cond.key == "taura"))
                return true;
            if (!cond.negate && cond.key == "tdebuffleft" &&
                (cond.op == FP::CompareOp::Less || cond.op == FP::CompareOp::LessEqual))
                return true;
        }
        return false;
    }

    // Whether a rule checks for its own spell's aura (or group variant) to be missing/expiring on its target.
    bool RuleRequiresOwnAuraMissing(FP::Rule const& rule, uint32 spellId)
    {
        if (!spellId)
            return false;
        uint32 const spellFirst = sSpellMgr->GetFirstSpellInChain(spellId);
        uint32 const effectiveSpell = spellFirst ? spellFirst : spellId;
        uint32 const groupFirst = GroupVariantOf(spellId);
        for (FP::Condition const& cond : rule.conditions)
        {
            bool const missingAura = (cond.negate && (cond.key == "aura" || cond.key == "tdebuff" || cond.key == "taura")) ||
                (!cond.negate && (cond.key == "tdebuffleft" || cond.key == "auraleft") &&
                    (cond.op == FP::CompareOp::Less || cond.op == FP::CompareOp::LessEqual));
            if (!missingAura)
                continue;
            uint32 const param = ParamNumber(cond);
            if (!param)
                continue;
            uint32 const paramFirst = sSpellMgr->GetFirstSpellInChain(param);
            uint32 const effectiveParam = paramFirst ? paramFirst : param;
            if (effectiveParam == effectiveSpell || (groupFirst && effectiveParam == groupFirst) ||
                GroupVariantOf(param) == effectiveSpell)
                return true;
        }
        return false;
    }

    float HealCancelCeiling(FP::Rule const& rule)
    {
        float thpLimit = 0.0f;
        bool found = false;
        for (FP::Condition const& cond : rule.conditions)
        {
            if (!cond.negate && cond.key == "thp" &&
                (cond.op == FP::CompareOp::Less || cond.op == FP::CompareOp::LessEqual))
            {
                if (!found || cond.value > thpLimit)
                {
                    thpLimit = cond.value;
                    found = true;
                }
            }
        }
        return found ? std::clamp(thpLimit + 18.0f, 50.0f, 95.0f) : 95.0f;
    }

    // Server-side PositionalGuard (per-bot, per-first-rank-spell exponential backoff 2s -> 4s -> 6s -> 8s) for
    // behind-only abilities (Backstab, Shred, Ambush, Garrote, Ravage) so a target spinning mid-tick never traps a
    // melee bot in repeated SPELL_FAILED_NOT_BEHIND retries.
    struct PositionalState
    {
        uint32 fails = 0;
        uint32 blockUntilMs = 0;
    };

    std::mutex& PositionalLock()
    {
        static std::mutex lock;
        return lock;
    }

    std::unordered_map<uint64, std::unordered_map<uint32, PositionalState>>& PositionalStates()
    {
        static std::unordered_map<uint64, std::unordered_map<uint32, PositionalState>> map;
        return map;
    }

    bool PositionalSuppressed(ObjectGuid guid, uint32 firstRank, uint32 now)
    {
        std::lock_guard<std::mutex> guard(PositionalLock());
        auto botIt = PositionalStates().find(guid.GetRawValue());
        if (botIt == PositionalStates().end())
            return false;
        auto spIt = botIt->second.find(firstRank);
        if (spIt == botIt->second.end() || !spIt->second.blockUntilMs)
            return false;
        return int32(spIt->second.blockUntilMs - now) > 0;
    }

    void NotePositionalFail(ObjectGuid guid, uint32 firstRank, uint32 now)
    {
        std::lock_guard<std::mutex> guard(PositionalLock());
        PositionalState& st = PositionalStates()[guid.GetRawValue()][firstRank];
        ++st.fails;
        uint32 const backoffMs = std::min<uint32>(8000u, st.fails * 2000u);
        st.blockUntilMs = now + backoffMs;
    }

    void NotePositionalSuccess(ObjectGuid guid, uint32 firstRank)
    {
        std::lock_guard<std::mutex> guard(PositionalLock());
        auto botIt = PositionalStates().find(guid.GetRawValue());
        if (botIt == PositionalStates().end())
            return;
        botIt->second.erase(firstRank);
        if (botIt->second.empty())
            PositionalStates().erase(botIt);
    }

    void ClearPositionalGuard(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(PositionalLock());
        PositionalStates().erase(guid.GetRawValue());
    }

    // Active single-target casted heals started by FightProfiles, watched by StepCastCancel for overheal cancellation.
    struct ActiveHealTrack
    {
        uint32 spellId = 0;
        ObjectGuid targetGuid;
        float cancelAbovePct = 95.0f;
        uint32 startedAtMs = 0;
    };

    std::mutex& ActiveHealLock()
    {
        static std::mutex lock;
        return lock;
    }

    std::unordered_map<uint64, ActiveHealTrack>& ActiveHeals()
    {
        static std::unordered_map<uint64, ActiveHealTrack> map;
        return map;
    }

    void TrackActiveHeal(ObjectGuid casterGuid, uint32 spellId, ObjectGuid targetGuid, float cancelAbovePct, uint32 now)
    {
        std::lock_guard<std::mutex> guard(ActiveHealLock());
        ActiveHeals()[casterGuid.GetRawValue()] = ActiveHealTrack{ spellId, targetGuid, cancelAbovePct, now };
    }

    void ClearActiveHeal(ObjectGuid casterGuid)
    {
        std::lock_guard<std::mutex> guard(ActiveHealLock());
        ActiveHeals().erase(casterGuid.GetRawValue());
    }

    bool GetActiveHeal(ObjectGuid casterGuid, ActiveHealTrack& out)
    {
        std::lock_guard<std::mutex> guard(ActiveHealLock());
        auto it = ActiveHeals().find(casterGuid.GetRawValue());
        if (it == ActiveHeals().end())
            return false;
        out = it->second;
        return true;
    }

    // What a condition measures for the character (a number; 1 or 0 for a condition without a value). False when it
    // cannot be known (no target, no pet, no mana pool): such a condition does not hold, also when it is turned round.
    bool Measure(PlayerbotAI* ai, Player* bot, AiObjectContext* context, FP::Condition const& condition, Unit* target,
        float& out, uint32 ruleFirstSpell = 0)
    {
        std::string const& key = condition.key;
        auto flag = [&out](bool value) { out = value ? 1.0f : 0.0f; return true; };
        auto power = [&](Powers type, float divisor) -> bool
        {
            if (!bot->GetMaxPower(type))
                return false;
            out = float(bot->GetPower(type)) / divisor;
            return true;
        };
        if (key == "hp")
            return out = bot->GetHealthPct(), true;
        if (key == "mana")
            return bot->GetMaxPower(POWER_MANA) ? (out = bot->GetPowerPct(POWER_MANA), true) : false;
        if (key == "manapts")
            return power(POWER_MANA, 1.0f);
        if (key == "rage")
            return power(POWER_RAGE, 10.0f);
        if (key == "energy")
            return power(POWER_ENERGY, 1.0f);
        if (key == "runic")
            return power(POWER_RUNIC_POWER, 10.0f);
        if (key == "combo")
            return out = float(bot->GetComboPoints()), true;
        if (key == "combat")
            return flag(bot->IsInCombat());
        if (key == "aura")
            return flag(FindAuraBySpellId(bot, ParamNumber(condition)) != nullptr);
        if (key == "auraleft")
        {
            Aura* aura = FindAuraBySpellId(bot, ParamNumber(condition));
            if (!aura)
                return out = 0.0f, true;
            int32 const duration = aura->GetDuration();
            return out = duration < 0 ? 600.0f : float(duration) / 1000.0f, true;
        }
        if (key == "stacks")
        {
            Aura* aura = FindAuraBySpellId(bot, ParamNumber(condition));
            return out = aura ? float(aura->GetStackAmount()) : 0.0f, true;
        }
        if (key == "moving")
            return flag(bot->isMoving());
        if (key == "casting")
            return flag(bot->IsNonMeleeSpellCast(false));
        if (key == "stunned")
            return flag(bot->HasUnitState(UNIT_STATE_STUNNED));
        if (key == "rooted")
            return flag(bot->HasUnitState(UNIT_STATE_ROOT) || bot->HasRootAura());
        if (key == "debufftype")
        {
            uint32 const wanted = ParamNumber(condition);
            if (!wanted)
                return flag(false);
            // Ignore protected raid debuffs that must not be dispelled (Delusions of Jin'do 24306, Grobbulus Mutating
            // Injection 28169, Unstable Affliction, Vampiric Touch) so self-cure rules never strip boss mechanics.
            auto isProtectedDebuff = [](uint32 id) -> bool
            {
                switch (id)
                {
                    case 24306: // Delusions of Jin'do (ZG shade-vision curse)
                    case 28169: // Mutating Injection (Naxx Grobbulus)
                    case 30108: case 30404: case 30405: case 47841: case 47843: // Unstable Affliction
                    case 34914: case 34916: case 34917: case 48159: case 48160: // Vampiric Touch
                        return true;
                    default:
                        return false;
                }
            };
            bool matched = false;
            for (auto const& [auraId, app] : bot->GetAppliedAuras())
            {
                if (!app || app->IsPositive())
                    continue;
                Aura* aura = app->GetBase();
                if (!aura || aura->IsExpired() || aura->IsPassive())
                    continue;
                if (SpellInfo const* info = aura->GetSpellInfo(); info && info->Dispel == wanted)
                {
                    if (isProtectedDebuff(auraId))
                        return flag(false);
                    matched = true;
                }
            }
            return flag(matched);
        }
        if (key == "offhandweapon")
        {
            Item* oh = bot->GetWeaponForAttack(OFF_ATTACK, true);
            return flag(oh && oh->GetTemplate()->Class == ITEM_CLASS_WEAPON);
        }
        if (key == "hastalent")
        {
            uint32 const param = ParamNumber(condition);
            if (!param)
                return flag(false);
            uint8 const spec = bot->GetActiveSpec();
            if (bot->HasTalent(param, spec) || bot->HasSpell(param))
                return flag(true);
            // Multi-rank passive talents (e.g. The Art of War: rank 1 = 53486, rank 2 = 53488) are linked via
            // Talent.dbc's RankID[] array rather than spell_ranks, so GetFirstSpellInChain returns 0 for them.
            static std::unordered_map<uint32, TalentEntry const*> const talentBySpell = []()
            {
                std::unordered_map<uint32, TalentEntry const*> map;
                for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
                    if (TalentEntry const* talent = sTalentStore.LookupEntry(i))
                        for (uint8 r = 0; r < MAX_TALENT_RANK; ++r)
                            if (talent->RankID[r])
                                map[talent->RankID[r]] = talent;
                return map;
            }();
            if (auto it = talentBySpell.find(param); it != talentBySpell.end())
                for (uint8 r = 0; r < MAX_TALENT_RANK; ++r)
                    if (uint32 const rankSpell = it->second->RankID[r])
                        if (bot->HasTalent(rankSpell, spec) || bot->HasSpell(rankSpell))
                            return flag(true);
            for (uint32 id = sSpellMgr->GetFirstSpellInChain(param); id; id = sSpellMgr->GetNextSpellInChain(id))
                if (bot->HasTalent(id, spec) || bot->HasSpell(id))
                    return flag(true);
            return flag(false);
        }
        if (key == "canshiftheal")
        {
            uint32 const healRank = HighestKnown(bot, ParamNumber(condition));
            SpellInfo const* healInfo = healRank ? sSpellMgr->GetSpellInfo(healRank) : nullptr;
            if (!healInfo)
                return flag(false);
            int32 needed = healInfo->CalcPowerCost(bot, healInfo->GetSchoolMask());
            if (bot->getClass() == CLASS_DRUID)
            {
                ShapeshiftForm const form = bot->GetShapeshiftForm();
                uint32 formSpell = 0;
                if (form == FORM_CAT)
                    formSpell = 768;
                else if (form == FORM_BEAR || form == FORM_DIREBEAR)
                {
                    formSpell = HighestKnown(bot, 9634);
                    if (!formSpell)
                        formSpell = 5487;
                }
                else if (form == FORM_MOONKIN)
                    formSpell = 24858;
                if (formSpell)
                    if (SpellInfo const* formInfo = sSpellMgr->GetSpellInfo(formSpell))
                        needed += formInfo->CalcPowerCost(bot, formInfo->GetSchoolMask());
            }
            return flag(int32(bot->GetPower(POWER_MANA)) >= needed);
        }
        if (key == "nototem")
        {
            uint32 const slot = ParamNumber(condition);
            if (slot < SUMMON_SLOT_TOTEM_FIRE || slot > SUMMON_SLOT_TOTEM_AIR)
                return false;
            Creature* totem = bot->m_SummonSlot[slot] ? bot->GetMap()->GetCreature(bot->m_SummonSlot[slot]) : nullptr;
            bool const active = totem && totem->IsAlive() && bot->GetDistance(totem) <= 30.0f &&
                (ruleFirstSpell != 8143 ||
                    totem->GetUInt32Value(UNIT_CREATED_BY_SPELL) == 8143 || totem->GetEntry() == 5913);
            return flag(!active);
        }
        if (key == "totemdist")
        {
            uint32 const slot = ParamNumber(condition);
            if (slot < SUMMON_SLOT_TOTEM_FIRE || slot > SUMMON_SLOT_TOTEM_AIR)
                return false;
            Creature* totem = bot->m_SummonSlot[slot] ? bot->GetMap()->GetCreature(bot->m_SummonSlot[slot]) : nullptr;
            return out = (totem && totem->IsAlive()) ? bot->GetDistance(totem) : 999.0f, true;
        }
        if (key == "swimming")
            return flag(bot->GetMap()->IsInWater(bot->GetPhaseMask(), bot->GetPositionX(), bot->GetPositionY(),
                bot->GetPositionZ(), bot->GetCollisionHeight()));
        if (key == "level")
            return out = float(bot->GetLevel()), true;
        if (key == "attackers")
        {
            Value<uint8>* attackers = context->GetValue<uint8>("attacker count");
            return out = attackers ? float(attackers->Get()) : 0.0f, true;
        }
        if (key == "myattackers")
            return out = float(bot->getAttackers().size()), true;
        if (key == "enemies")
        {
            float const yards = float(ParamNumber(condition));
            uint32 count = 0;
            if (Value<GuidVector>* attackers = context->GetValue<GuidVector>("attackers"))
                for (ObjectGuid const& guid : attackers->Get())
                    if (Unit* unit = ObjectAccessor::GetUnit(*bot, guid); unit && unit->IsAlive() && bot->IsWithinDistInMap(unit, yards))
                        ++count;
            return out = float(count), true;
        }
        if (key == "enemiesmissingdebuff")
        {
            uint32 const spellId = ParamNumber(condition);
            uint32 count = 0;
            if (Value<GuidVector>* attackers = context->GetValue<GuidVector>("attackers"))
                for (ObjectGuid const& guid : attackers->Get())
                    if (Unit* unit = ObjectAccessor::GetUnit(*bot, guid); unit && unit->IsAlive() &&
                        bot->IsWithinDistInMap(unit, 30.0f) && !FindAuraBySpellId(unit, spellId, bot))
                        ++count;
            return out = float(count), true;
        }
        if (key == "pet")
            return flag(bot->GetPet() && bot->GetPet()->IsAlive());
        if (key == "pethp")
            return bot->GetPet() ? (out = bot->GetPet()->GetHealthPct(), true) : false;
        if (key == "petready")
        {
            Pet* pet = bot->GetPet();
            if (!pet || !pet->IsAlive())
                return flag(false);
            uint32 const param = ParamNumber(condition);
            uint32 known = 0;
            for (uint32 id = sSpellMgr->GetFirstSpellInChain(param); id; id = sSpellMgr->GetNextSpellInChain(id))
                if (pet->HasSpell(id))
                    known = id;
            if (!known && pet->HasSpell(param))
                known = param;
            return flag(known && !pet->HasSpellCooldown(known));
        }
        if (key == "ingroup")
            return flag(bot->GetGroup() != nullptr);
        if (key == "indungeon")
            return flag(bot->GetMap()->IsDungeon());
        if (key == "membersbelow")
        {
            float const below = float(ParamNumber(condition));
            uint32 count = 0;
            for (Player* member : MembersNear(bot))
                if (member->GetHealthPct() < below)
                    ++count;
            return out = float(count), true;
        }
        if (key == "tankhp")
        {
            Player* tank = TankOf(bot);
            return tank ? (out = tank->GetHealthPct(), true) : false;
        }
        if (key == "tankinlos")
        {
            Player* tank = TankOf(bot);
            return flag(tank && tank->IsAlive() && bot->IsWithinDistInMap(tank, GroupReach) && bot->IsWithinLOSInMap(tank));
        }
        if (key == "healermana")
        {
            float lowest = 101.0f;
            bool found = false;
            for (Player* member : MembersNear(bot))
                if (PlayerbotAI::IsHeal(member) && member->GetMaxPower(POWER_MANA) > 0)
                {
                    float const pct = member->GetPowerPct(POWER_MANA);
                    if (!found || pct < lowest)
                    {
                        lowest = pct;
                        found = true;
                    }
                }
            return found ? (out = lowest, true) : false;
        }
        if (key == "known")
            return flag(HighestKnown(bot, ParamNumber(condition)) != 0);
        if (key == "ready")
        {
            uint32 const rank = HighestKnown(bot, ParamNumber(condition));
            return flag(rank && !bot->HasSpellCooldown(rank));
        }
        if (key == "itemcount")
            return out = float(bot->GetItemCount(ParamNumber(condition))), true;
        if (key == "itemready")
        {
            uint32 const spell = OnUseSpell(bot->GetItemByEntry(ParamNumber(condition)));
            return flag(spell && !bot->HasSpellCooldown(spell));
        }
        if (key == "opt")
            return flag(condition.value != 0.0f);
        if (key == "trig")
        {
            Trigger* trigger = context->GetTrigger(condition.param);
            return flag(trigger && trigger->IsActive());
        }

        if (key == "tcastingfear")
        {
            auto castingFear = [](Unit const* unit) -> bool
            {
                if (!unit || !unit->IsAlive())
                    return false;
                Spell const* generic = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                Spell const* channel = unit->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
                return (generic && IsFearSpellInfo(generic->GetSpellInfo())) ||
                    (channel && IsFearSpellInfo(channel->GetSpellInfo()));
            };
            if (target && target->IsInWorld() && !target->IsFriendlyTo(bot))
                return flag(castingFear(target));
            // On a friendly or absent target (e.g. Fear Ward on Tank/Self, Tremor Totem, Berserker Rage), check
            // whether any live hostile in the fight is currently casting a fear spell.
            if (Value<GuidVector>* attackers = context->GetValue<GuidVector>("attackers"))
                for (ObjectGuid const& guid : attackers->Get())
                    if (Unit const* foe = ObjectAccessor::GetUnit(*bot, guid); foe && !foe->IsFriendlyTo(bot) && castingFear(foe))
                        return flag(true);
            if (Unit const* cur = CurrentTarget(context); cur && !cur->IsFriendlyTo(bot) && castingFear(cur))
                return flag(true);
            return flag(false);
        }

        // Conditions on the rule's target.
        if (!target || !target->IsInWorld())
            return false;
        Creature* creature = target->ToCreature();
        if (key == "thp")
            return out = target->GetHealthPct(), true;
        if (key == "tdebuff")
            return flag(FindAuraBySpellId(target, ParamNumber(condition), bot) != nullptr);
        if (key == "taura")
            return flag(FindAuraBySpellId(target, ParamNumber(condition)) != nullptr);
        if (key == "tcasting")
            return flag(target->IsNonMeleeSpellCast(false));
        if (key == "tinterrupt")
        {
            if (Creature const* foe = target->ToCreature(); foe && foe->HasMechanicTemplateImmunity(1ULL << MECHANIC_INTERRUPT))
                return flag(false);
            Spell const* generic = target->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            Spell const* channel = target->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
            return flag((generic && (generic->GetSpellInfo()->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT)) ||
                (channel && (channel->GetSpellInfo()->ChannelInterruptFlags & CHANNEL_INTERRUPT_FLAG_INTERRUPT)));
        }
        if (key == "telite")
            return flag(creature && creature->isElite());
        if (key == "tboss")
            return flag(creature && (creature->isWorldBoss() || creature->IsDungeonBoss() ||
                GuildAdventure::CombatData::IsClassicBossEntry(creature->GetEntry())));
        if (key == "tbleedimmune")
        {
            if (!creature)
                return flag(false);
            uint32 const ct = creature->GetCreatureType();
            if (ct == CREATURE_TYPE_ELEMENTAL || ct == CREATURE_TYPE_MECHANICAL)
                return flag(true);
            SpellInfo const* rend = sSpellMgr->GetSpellInfo(772);
            return flag(rend && creature->IsImmunedToSpellEffect(rend, 0, bot));
        }
        if (key == "tcaster")
            return flag(target->getPowerType() == POWER_MANA && target->GetMaxPower(POWER_MANA) > 0);
        if (key == "tdist")
            return out = bot->GetDistance(target), true;
        if (key == "ttargetsme")
            return flag(target->GetVictim() == bot);
        if (key == "ptargetsme")
        {
            Pet* pet = bot->GetPet();
            return flag(pet && pet->IsAlive() && target->GetVictim() == pet);
        }
        if (key == "tgroupattacker")
        {
            if (!target->IsInCombat())
                return flag(false);
            Unit* victim = target->GetVictim();
            if (!victim)
                return flag(false);
            if (victim == bot || (bot->GetPet() && victim == bot->GetPet()))
                return flag(true);
            if (Group* group = bot->GetGroup())
                for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                    if (Player* member = ref->GetSource())
                        if (victim == member || (member->GetPet() && victim == member->GetPet()))
                            return flag(true);
            return flag(false);
        }
        if (key == "tdotsfinish")
        {
            if (creature && (creature->isWorldBoss() || creature->IsDungeonBoss() || creature->isElite() ||
                GuildAdventure::CombatData::IsClassicBossEntry(creature->GetEntry())))
                return flag(false);
            if (target->GetHealthPct() > 20.0f)
                return flag(false);
            uint32 dots = 0;
            for (auto const& [auraId, app] : target->GetAppliedAuras())
            {
                Aura* aura = app ? app->GetBase() : nullptr;
                if (!aura || aura->IsExpired() || aura->GetCasterGUID() != bot->GetGUID() || aura->GetDuration() < 2000)
                    continue;
                SpellInfo const* info = aura->GetSpellInfo();
                if (!info)
                    continue;
                for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                    if (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
                        (info->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE ||
                            info->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_LEECH))
                    {
                        ++dots;
                        break;
                    }
            }
            return flag(dots >= 2);
        }
        if (key == "tenemies")
        {
            // The creatures of the fight within N yd of the target, the target included (mod-playerbots' "aoe" counts so).
            float const yards = float(ParamNumber(condition));
            uint32 count = 0;
            bool listed = false;
            if (Value<GuidVector>* attackers = context->GetValue<GuidVector>("attackers"))
                for (ObjectGuid const& guid : attackers->Get())
                {
                    listed = listed || guid == target->GetGUID();
                    if (Unit* unit = ObjectAccessor::GetUnit(*bot, guid); unit && unit->IsAlive() && target->IsWithinDistInMap(unit, yards))
                        ++count;
                }
            if (!listed && target->IsAlive() && !target->IsFriendlyTo(bot))
                ++count;
            return out = float(count), true;
        }
        if (key == "partymembernear")
        {
            float const yards = float(ParamNumber(condition));
            uint32 count = 0;
            for (Player* member : MembersNear(bot))
                if (member != bot && target->IsWithinDistInMap(member, yards))
                    ++count;
            return out = float(count), true;
        }
        if (key == "membershurtnear")
        {
            float const hpBelow = float(ParamNumber(condition));
            SpellInfo const* ruleInfo = ruleFirstSpell ? sSpellMgr->GetSpellInfo(ruleFirstSpell) : nullptr;
            float const radius = ruleInfo ? ClusterRadiusOf(bot, ruleInfo) : 15.0f;
            bool const partyOnly = IsPartyAreaSpellInfo(ruleInfo);
            Player const* targetPlayer = target->ToPlayer();
            uint32 count = 0;
            for (Player* member : MembersNear(bot))
            {
                if (partyOnly && targetPlayer && !targetPlayer->IsInSameGroupWith(member))
                    continue;
                if (target->IsWithinDistInMap(member, radius) && member->GetHealthPct() < hpBelow)
                    ++count;
            }
            return out = float(count), true;
        }
        if (key == "tdebuffleft")
        {
            // Seconds left of the bot's own aura on the target (0 when it has none; a lasting one counts as 10 minutes).
            Aura* aura = FindAuraBySpellId(target, ParamNumber(condition), bot);
            if (!aura)
                return out = 0.0f, true;
            int32 const duration = aura->GetDuration();
            return out = duration < 0 ? 600.0f : float(duration) / 1000.0f, true;
        }
        if (key == "ttype")
            return flag(target->GetCreatureType() == ParamNumber(condition));
        if (key == "behind")
            return flag(target->isInBack(bot));
        if (key == "facing")
            return flag(bot->isInFront(target));
        return false;
    }

    bool Holds(PlayerbotAI* ai, Player* bot, AiObjectContext* context, FP::Condition const& condition, Unit* target,
        uint32 ruleFirstSpell = 0)
    {
        float measured = 0.0f;
        if (!Measure(ai, bot, context, condition, target, measured, ruleFirstSpell))
            return false;
        bool const result = Compare(measured, condition.op, condition.value);
        return condition.negate ? !result : result;
    }

    bool AllHold(PlayerbotAI* ai, Player* bot, AiObjectContext* context, std::vector<FP::Condition> const& conditions,
        Unit* target, bool targetOnly = false, uint32 ruleFirstSpell = 0)
    {
        for (FP::Condition const& condition : conditions)
        {
            FP::ConditionType const* type = FP::FindCondition(condition.key);
            if (targetOnly && (!type || !type->onTarget))
                continue;
            if (!Holds(ai, bot, context, condition, target, ruleFirstSpell))
                return false;
        }
        return true;
    }

    // Tests only the missing/expiring aura conditions of a rule so post-cast bounce verification is not fooled by
    // unrelated conditions (like rage/mana dipping below threshold immediately after spending power on the cast).
    bool MissingAuraConditionsHold(PlayerbotAI* ai, Player* bot, AiObjectContext* context,
        std::vector<FP::Condition> const& conditions, Unit* target)
    {
        bool any = false;
        for (FP::Condition const& condition : conditions)
        {
            bool const isMissing = (condition.negate && (condition.key == "aura" || condition.key == "tdebuff" || condition.key == "taura")) ||
                (!condition.negate && (condition.key == "tdebuffleft" || condition.key == "auraleft") &&
                    (condition.op == FP::CompareOp::Less || condition.op == FP::CompareOp::LessEqual));
            if (!isMissing)
                continue;
            any = true;
            if (!Holds(ai, bot, context, condition, target))
                return false;
        }
        return any;
    }

    // The target of a rule of the module's own (nullptr: none, the rule does not fire).
    Unit* FindTarget(PlayerbotAI* ai, Player* bot, AiObjectContext* context, FP::Rule const& rule)
    {
        SpellInfo const* ruleSpellInfo = nullptr;
        if (rule.kind == FP::ActionKind::Spell && !FP::IsBasicAttackSpell(rule.ref))
            if (uint32 const sid = SpellToCast(bot, rule.ref))
                ruleSpellInfo = sSpellMgr->GetSpellInfo(sid);

        switch (rule.target)
        {
            case FP::TargetKind::Self:
                return bot;
            case FP::TargetKind::Pet:
                return bot->GetPet() && bot->GetPet()->IsAlive() ? bot->GetPet() : nullptr;
            case FP::TargetKind::Lowest:
            {
                std::vector<Player*> members = MembersNear(bot);
                if (members.empty())
                    return nullptr;
                std::vector<std::pair<float, Player*>> scored;
                scored.reserve(members.size());
                for (Player* member : members)
                    scored.emplace_back(EffectiveHealthPct(bot, member), member);
                std::sort(scored.begin(), scored.end(), [](auto const& a, auto const& b)
                {
                    if (std::fabs(a.first - b.first) > 0.5f)
                        return a.first < b.first;
                    bool const aTank = PlayerbotAI::IsTank(a.second);
                    bool const bTank = PlayerbotAI::IsTank(b.second);
                    if (aTank != bTank)
                        return aTank;
                    return a.second->GetHealthPct() < b.second->GetHealthPct();
                });
                for (auto const& [effPct, member] : scored)
                {
                    if (ruleSpellInfo && member != bot && !SpellRangeAndLosOk(bot, member, ruleSpellInfo))
                        continue;
                    if (!AllHold(ai, bot, context, rule.conditions, member, true))
                        continue;
                    return member;
                }
                return nullptr;
            }
            case FP::TargetKind::Tank:
            {
                // Systemically validate range and LoS for TargetKind::Tank across all split-tank raids (Twin Emperors,
                // Four Horsemen, Garr, Majordomo, Gluth): prefer in-range/LoS focus-heal targets (e.g. a side's
                // Warlock/Warrior tanks set via BotDriver::SetFocusHeal), then any in-range/LoS tank (preferring
                // actively-engaged / lower-HP / MainTank), and return nullptr when none are in range/LoS so rules
                // cleanly fall through to TargetKind::Lowest instead of chasing a tank 130 yd away.
                // Intentionally pick the single best tank BEFORE condition checks (Ready() evaluates conditions on it)
                // so unique 1-per-caster buffs like Beacon of Light (53563) and Earth Shield (974) never ping-pong
                // endlessly between two tanks on the same side.
                // Systemic anti-ping-pong for unique 1-per-caster long tank buffs (Beacon of Light 53563, Earth Shield 974,
                // Sacred Shield 53601 — long non-HoT buffs >= 30 s with a missing/expiring target aura condition): if ANY
                // eligible tank in `cands` already holds this bot's own aura with >= 6 s remaining (and > 1 charge for
                // charge-based buffs like Earth Shield), return THAT tank so tdebuffleft / !tdebuff stays FALSE instead
                // of ping-ponging the buff across 2-4 co-tanks every few seconds.
                bool const uniqueTankBuff = ruleSpellInfo && !IsDirectHealSpellInfo(ruleSpellInfo) &&
                    !ruleSpellInfo->HasAura(SPELL_AURA_PERIODIC_HEAL) &&
                    ruleSpellInfo->GetMaxDuration() >= 30000 &&
                    HasTargetMissingAuraCondition(rule);
                auto pickBestTank = [&](std::vector<Player*> const& cands) -> Player*
                {
                    if (uniqueTankBuff)
                    {
                        for (Player* cand : cands)
                        {
                            if (!cand || !cand->IsInWorld() || !cand->IsAlive() || cand->GetMapId() != bot->GetMapId())
                                continue;
                            if (Aura* existing = FindAuraBySpellId(cand, ruleSpellInfo->Id, bot))
                            {
                                bool const timeOk = existing->GetDuration() < 0 || existing->GetDuration() >= 6000;
                                bool const chargesOk = !existing->IsUsingCharges() || existing->GetCharges() > 1;
                                if (timeOk && chargesOk)
                                    return cand;
                            }
                        }
                    }
                    Player* best = nullptr;
                    bool bestEngaged = false;
                    bool bestMain = false;
                    float bestEff = 101.0f;
                    float bestDist = 1e9f;
                    for (Player* cand : cands)
                    {
                        if (!cand || !cand->IsInWorld() || !cand->IsAlive() || cand->GetMapId() != bot->GetMapId())
                            continue;
                        if (ruleSpellInfo && cand != bot && !SpellRangeAndLosOk(bot, cand, ruleSpellInfo))
                            continue;
                        bool const engaged = !cand->getAttackers().empty();
                        bool const isMain = PlayerbotAI::IsMainTank(cand);
                        float const eff = EffectiveHealthPct(bot, cand);
                        float const dist = bot->GetExactDist(cand);
                        bool better = !best;
                        if (!better && engaged != bestEngaged)
                            better = engaged;
                        else if (!better && engaged && std::fabs(eff - bestEff) > 5.0f)
                            better = eff < bestEff;
                        else if (!better && isMain != bestMain)
                            better = isMain;
                        else if (!better && std::fabs(eff - bestEff) > 2.0f)
                            better = eff < bestEff;
                        else if (!better && dist < bestDist)
                            better = true;
                        if (better)
                        {
                            best = cand;
                            bestEngaged = engaged;
                            bestMain = isMain;
                            bestEff = eff;
                            bestDist = dist;
                        }
                    }
                    return best;
                };
                if (Value<std::list<ObjectGuid>>* focusVal = context->GetValue<std::list<ObjectGuid>>("focus heal targets"))
                {
                    std::list<ObjectGuid> const& focusGuids = focusVal->Get();
                    if (!focusGuids.empty())
                    {
                        std::vector<Player*> focusCands;
                        focusCands.reserve(focusGuids.size());
                        for (ObjectGuid const& fguid : focusGuids)
                            if (Player* fp = ObjectAccessor::FindPlayer(fguid); fp && fp->IsInWorld() && fp->IsAlive() &&
                                fp->GetMapId() == bot->GetMapId() && (fp == bot || fp->IsWithinDistInMap(bot, GroupReach)))
                                focusCands.push_back(fp);
                        if (Player* pick = pickBestTank(focusCands))
                            return pick;
                    }
                }
                std::vector<Player*> tankCands;
                for (Player* member : MembersNear(bot))
                    if (PlayerbotAI::IsMainTank(member) || PlayerbotAI::IsTank(member) ||
                        sRoleService.GetRole(member->GetGUID()) == GuildAdventure::DungeonRole::Tank)
                        tankCands.push_back(member);
                return pickBestTank(tankCands);
            }
            case FP::TargetKind::Enemy:
            {
                Unit* best = nullptr;
                if (Value<GuidVector>* attackers = context->GetValue<GuidVector>("attackers"))
                    for (ObjectGuid const& guid : attackers->Get())
                    {
                        Unit* unit = ObjectAccessor::GetUnit(*bot, guid);
                        if (!unit || !unit->IsAlive())
                            continue;
                        if (ruleSpellInfo && !SpellRangeAndLosOk(bot, unit, ruleSpellInfo))
                            continue;
                        if (!AllHold(ai, bot, context, rule.conditions, unit, true))
                            continue;
                        if (!best || bot->GetDistance(unit) < bot->GetDistance(best))
                            best = unit;
                    }
                return best;
            }
            case FP::TargetKind::Cluster:
            {
                float const radius = ClusterRadiusOf(bot, ruleSpellInfo);
                uint32 const ruleFirstSpell = ruleSpellInfo ? sSpellMgr->GetFirstSpellInChain(ruleSpellInfo->Id) : 0u;
                bool const friendly = !ruleSpellInfo || ruleSpellInfo->IsPositive() || IsDirectHealSpellInfo(ruleSpellInfo);
                if (friendly)
                {
                    bool const partyOnly = IsPartyAreaSpellInfo(ruleSpellInfo);
                    bool const casterPartyOnly = IsCasterPartyAreaSpellInfo(ruleSpellInfo);
                    float hpCeiling = 90.0f;
                    for (FP::Condition const& cond : rule.conditions)
                    {
                        if (!cond.negate && cond.key == "thp" &&
                            (cond.op == FP::CompareOp::Less || cond.op == FP::CompareOp::LessEqual))
                            hpCeiling = std::clamp(cond.value, 10.0f, 99.0f);
                        else if (!cond.negate && cond.key == "membershurtnear")
                            if (uint32 const pct = ParamNumber(cond); pct >= 10u && pct <= 99u)
                                hpCeiling = float(pct);
                    }
                    std::vector<Player*> members = MembersNear(bot);
                    Player* best = nullptr;
                    uint32 bestCount = 0;
                    float bestEff = 101.0f;
                    for (Player* cand : members)
                    {
                        if (casterPartyOnly && !bot->IsInSameGroupWith(cand))
                            continue;
                        if (ruleSpellInfo && cand != bot && !SpellRangeAndLosOk(bot, cand, ruleSpellInfo))
                            continue;
                        if (ruleSpellInfo && ruleSpellInfo->CheckExplicitTarget(bot, cand, nullptr) != SPELL_CAST_OK)
                            continue;
                        if (!AllHold(ai, bot, context, rule.conditions, cand, true, ruleFirstSpell))
                            continue;
                        uint32 hurt = 0;
                        for (Player* other : members)
                        {
                            if (partyOnly && !cand->IsInSameGroupWith(other))
                                continue;
                            if (cand->IsWithinDistInMap(other, radius) && other->GetHealthPct() < hpCeiling)
                                ++hurt;
                        }
                        float const eff = EffectiveHealthPct(bot, cand);
                        if (!best || hurt > bestCount || (hurt == bestCount && eff < bestEff))
                        {
                            best = cand;
                            bestCount = hurt;
                            bestEff = eff;
                        }
                    }
                    return best;
                }
                std::vector<Unit*> foes;
                if (Value<GuidVector>* attackers = context->GetValue<GuidVector>("attackers"))
                    for (ObjectGuid const& guid : attackers->Get())
                        if (Unit* unit = ObjectAccessor::GetUnit(*bot, guid); unit && unit->IsAlive())
                            foes.push_back(unit);
                if (foes.empty())
                    if (Unit* cur = CurrentTarget(context); cur && cur->IsAlive() && !cur->IsFriendlyTo(bot))
                        foes.push_back(cur);
                Unit* curTarget = CurrentTarget(context);
                bool const inRaid = bot->GetMap() && bot->GetMap()->IsRaid();
                bool const channeledAoe = ruleSpellInfo && ruleSpellInfo->IsChanneled();
                // P8: In raids, never let channeled ground-AoE (Rain of Fire, Blizzard, Hurricane, Volley) override
                // single-target priority boss rotation when the bot is actively targeting a raid boss with < 5 foes
                // clustered around it (e.g. Sulfuron Harbinger + Flamewaker Priests, Garr, Twin Emperors).
                if (inRaid && channeledAoe && curTarget && curTarget->IsAlive())
                {
                    if (Creature const* curCr = curTarget->ToCreature(); curCr &&
                        (curCr->isWorldBoss() || curCr->IsDungeonBoss() ||
                            GuildAdventure::CombatData::IsClassicBossEntry(curCr->GetEntry())))
                    {
                        uint32 bossCluster = 0;
                        for (Unit* other : foes)
                            if (curTarget->IsWithinDistInMap(other, radius))
                                ++bossCluster;
                        if (bossCluster < 5)
                            return nullptr;
                    }
                }
                Unit* best = nullptr;
                uint32 bestCount = 0;
                float bestDist = 1000.0f;
                for (Unit* cand : foes)
                {
                    if (ruleSpellInfo && !SpellRangeAndLosOk(bot, cand, ruleSpellInfo))
                        continue;
                    if (!AllHold(ai, bot, context, rule.conditions, cand, true, ruleFirstSpell))
                        continue;
                    uint32 nearCount = 0;
                    for (Unit* other : foes)
                        if (cand->IsWithinDistInMap(other, radius))
                            ++nearCount;
                    if (inRaid && channeledAoe && nearCount < 4)
                        continue;
                    float const dist = bot->GetDistance(cand);
                    if (!best || nearCount > bestCount || (nearCount == bestCount && dist < bestDist))
                    {
                        best = cand;
                        bestCount = nearCount;
                        bestDist = dist;
                    }
                }
                return best;
            }
            default:
                return CurrentTarget(context);
        }
    }

    // What the character last cast (any thread: the casts come from its map's thread), the profile's fight line and the
    // fallback's clock. Only for characters that play a profile of the store, and for those being counted.
    struct Watch
    {
        std::string profile;      // empty: only counted (".ga admin fight ... stats")
        bool counting = false;
        uint32 lastCastMs = 0;
        uint32 lastSpell = 0;     // the first rank of the spell it cast last
        uint32 fightStart = 0;
        uint32 fightCasts = 0;
        std::map<std::string, uint32> fightSpells;
        // what ".ga admin fight ... stats" shows
        uint32 fights = 0;
        uint64 fightMs = 0;
        uint32 casts = 0;
        std::map<std::string, uint32> bySpell;
    };

    std::mutex& WatchLock()
    {
        static std::mutex lock;
        return lock;
    }

    std::unordered_map<uint64, Watch>& Watches()
    {
        static std::unordered_map<uint64, Watch> watches;
        return watches;
    }

    std::atomic<uint32>& WatchCount()
    {
        static std::atomic<uint32> count{ 0 };
        return count;
    }

    void SetWatched(Player* player, std::string const& profile)
    {
        std::lock_guard<std::mutex> guard(WatchLock());
        Watch& watch = Watches()[player->GetGUID().GetRawValue()];
        watch.profile = profile;
        WatchCount() = uint32(Watches().size());
    }

    void Unwatch(Player* player)
    {
        std::lock_guard<std::mutex> guard(WatchLock());
        auto it = Watches().find(player->GetGUID().GetRawValue());
        if (it == Watches().end())
            return;
        it->second.profile.clear();
        if (!it->second.counting)
            Watches().erase(it);
        WatchCount() = uint32(Watches().size());
    }

    uint32 LastSpell(Player* player)
    {
        std::lock_guard<std::mutex> guard(WatchLock());
        auto it = Watches().find(player->GetGUID().GetRawValue());
        return it == Watches().end() ? 0 : it->second.lastSpell;
    }

    uint32 LastCast(Player* player)
    {
        std::lock_guard<std::mutex> guard(WatchLock());
        auto it = Watches().find(player->GetGUID().GetRawValue());
        return it == Watches().end() ? 0 : it->second.lastCastMs;
    }

    // A rule of the module's own, shared by its trigger and its action (both live on the bot's map thread).
    struct RuleCore
    {
        FP::Rule rule;
        std::size_t index = 0;
        std::string spell;        // Spell: the name mod-playerbots casts it by (the highest rank the bot knows)
        ObjectGuid chosen;        // the target the last check found
        ObjectGuid lastTarget;    // "once per target"
        uint32 lastCastMs = 0;    // the interval
        // Defense-in-depth bounce guard for missing-aura rules: if a cast succeeded yet the missing-aura condition
        // stays unmet on the same check target after the apply-latency grace (e.g. unmodeled core bounce or boss
        // immunity on an area debuff), back off exponentially instead of trapping the bot in an infinite cast loop.
        ObjectGuid auraCheckTarget;
        uint32 auraBounceUntilMs = 0;
        uint8 auraBounceCount = 0;
        bool pendingAuraVerify = false;
        bool lastCastInCombat = false;
    };

    bool OwnCast(FP::Rule const& rule)
    {
        return rule.kind == FP::ActionKind::Spell || rule.kind == FP::ActionKind::Item || rule.kind == FP::ActionKind::Trinket;
    }

    // Whether a rule may fire now, and on what.
    bool Ready(PlayerbotAI* ai, Player* bot, AiObjectContext* context, RuleCore& core)
    {
        FP::Rule const& rule = core.rule;
        core.chosen.Clear();
        if (!rule.trigger.empty())
        {
            Trigger* base = context->GetTrigger(rule.trigger);
            if (!base || !base->IsActive())
                return false;
        }
        uint32 castSpell = 0;
        if (rule.kind == FP::ActionKind::Spell)
        {
            if (FP::IsBasicAttackSpell(rule.ref))
            {
                if (!FP::ClassCanUseBasicAttack(bot->getClass(), rule.ref) || !CanUseBasicAttackNow(bot, rule.ref))
                    return false;
                castSpell = rule.ref;
            }
            else
            {
                if (!HighestKnown(bot, rule.ref))
                    return false; // a spell it has not learned yet: skipped
                castSpell = sSpellMgr->GetFirstSpellInChain(rule.ref);
            }
        }
        else if (rule.kind == FP::ActionKind::Item || rule.kind == FP::ActionKind::Trinket)
        {
            castSpell = OnUseSpell(RuleItem(bot, rule));
            if (!castSpell)
                return false; // it neither wears nor carries the item
        }
        uint32 const now = getMSTime();
        if (rule.minInterval && core.lastCastMs && getMSTimeDiff(core.lastCastMs, now) < uint32(rule.minInterval) * IN_MILLISECONDS)
            return false;
        if ((rule.flags & FP::RuleNotTwiceInARow) && castSpell && LastSpell(bot) == sSpellMgr->GetFirstSpellInChain(castSpell))
            return false;
        Unit* target = OwnCast(rule) ? FindTarget(ai, bot, context, rule) : CurrentTarget(context);
        if (OwnCast(rule) && !target)
            return false;
        if ((rule.flags & FP::RuleOncePerTarget) && target && core.lastTarget == target->GetGUID())
            return false;
        // For self-cast rules (Stealth opener, Adrenaline Rush, Cold Blood, Rapid Fire, Berserk, ...), any target
        // condition (tdist, telite, tboss, thp, tdebuff, tenemies) refers to the bot's combat target, not itself.
        Unit* condTarget = target;
        if (OwnCast(rule) && rule.target == FP::TargetKind::Self)
        {
            condTarget = CurrentTarget(context);
            if (condTarget && (condTarget == bot || !condTarget->IsAlive()))
                condTarget = nullptr;
        }
        bool const missingAuraRule = rule.kind == FP::ActionKind::Spell && HasMissingAuraCondition(rule);
        bool const targetAuraCheck = missingAuraRule && HasTargetMissingAuraCondition(rule);
        ObjectGuid const auraCheckGuid = targetAuraCheck
            ? (condTarget ? condTarget->GetGUID() : ObjectGuid::Empty)
            : (target ? target->GetGUID() : bot->GetGUID());
        if (missingAuraRule && (core.auraBounceCount || core.pendingAuraVerify))
        {
            if (bot->IsInCombat() != core.lastCastInCombat || auraCheckGuid != core.auraCheckTarget)
            {
                core.auraBounceCount = 0;
                core.auraBounceUntilMs = 0;
                core.pendingAuraVerify = false;
                core.auraCheckTarget.Clear();
            }
            else if (core.auraBounceUntilMs && int32(core.auraBounceUntilMs - now) > 0)
            {
                return false;
            }
        }
        // Apply-latency grace: after casting a DoT/HoT/buff/debuff on a target, give cast time + flight time before
        // re-testing its missing/expiring aura on the same target so projectiles or pending casts do not double-fire.
        if (missingAuraRule && !rule.minInterval && core.lastCastMs && target && core.lastTarget == target->GetGUID())
        {
            SpellInfo const* sInfo = castSpell ? sSpellMgr->GetSpellInfo(castSpell) : nullptr;
            uint32 const castMs = sInfo ? uint32(std::max<int32>(0, sInfo->CalcCastTime(bot))) : 0u;
            uint32 const graceMs = std::max<uint32>(1500u, castMs + 800u);
            if (getMSTimeDiff(core.lastCastMs, now) < graceMs)
                return false;
        }
        if (missingAuraRule && core.pendingAuraVerify)
        {
            core.pendingAuraVerify = false;
            if (!MissingAuraConditionsHold(ai, bot, context, rule.conditions, condTarget))
            {
                core.auraBounceCount = 0;
                core.auraBounceUntilMs = 0;
                return false;
            }
            if (core.lastCastMs && auraCheckGuid == core.auraCheckTarget && getMSTimeDiff(core.lastCastMs, now) < 8000u)
            {
                if (core.auraBounceCount < 255)
                    ++core.auraBounceCount;
                SpellInfo const* sInfo = castSpell ? sSpellMgr->GetSpellInfo(castSpell) : nullptr;
                bool const instantSelfBuff = !targetAuraCheck && rule.target == FP::TargetKind::Self && sInfo &&
                    sInfo->IsPositive() && sInfo->CalcCastTime(bot) == 0;
                uint8 const threshold = instantSelfBuff ? 1u : 2u;
                if (core.auraBounceCount >= threshold)
                {
                    uint32 const step = uint32(core.auraBounceCount - threshold + 1u);
                    uint32 const backoffMs = std::min<uint32>(30000u, step * 10000u);
                    core.auraBounceUntilMs = now + backoffMs;
                    return false;
                }
            }
        }
        if (!AllHold(ai, bot, context, rule.conditions, condTarget, false, castSpell))
            return false;
        if (target)
            core.chosen = target->GetGUID();
        return true;
    }

    Unit* Chosen(Player* bot, RuleCore const& core)
    {
        if (core.chosen.IsEmpty())
            return nullptr;
        return core.chosen == bot->GetGUID() ? bot : ObjectAccessor::GetUnit(*bot, core.chosen);
    }

    void NoteFired(RuleCore& core)
    {
        core.lastCastMs = getMSTime();
        core.lastTarget = core.chosen;
    }

    // The trigger of a rule of the module's own: its trigger of mod-playerbots, if it names one, its flags, its target
    // and its conditions.
    class RuleTrigger : public Trigger
    {
    public:
        RuleTrigger(PlayerbotAI* ai, std::string const& name, std::shared_ptr<RuleCore> core)
            : Trigger(ai, name, 1), _core(std::move(core)) { }

        bool IsActive() override { return Ready(botAI, bot, context, *_core); }

    private:
        std::shared_ptr<RuleCore> _core;
    };

    // Whether a death knight has the runes a spell costs now, as Spell::CheckRuneCost counts them: each rune that is
    // ready pays one of its own type, death runes pay what is left.
    bool HasRunesFor(Player* bot, SpellInfo const* info)
    {
        if (!info->RuneCostID || !bot->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_ABILITY))
            return true;
        SpellRuneCostEntry const* src = sSpellRuneCostStore.LookupEntry(info->RuneCostID);
        if (!src || src->NoRuneCost())
            return true;
        int32 runeCost[NUM_RUNE_TYPES];
        for (uint32 i = 0; i < RUNE_DEATH; ++i)
        {
            runeCost[i] = src->RuneCost[i];
            if (Player* modOwner = bot->GetSpellModOwner())
                modOwner->ApplySpellMod(info->Id, SPELLMOD_COST, runeCost[i]);
        }
        runeCost[RUNE_DEATH] = MAX_RUNES;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
        {
            RuneType const rune = bot->GetCurrentRune(i);
            if (bot->GetRuneCooldown(i) == 0 && runeCost[rune] > 0)
                --runeCost[rune];
        }
        for (uint32 i = 0; i < RUNE_DEATH; ++i)
            if (runeCost[i] > 0)
                runeCost[RUNE_DEATH] += runeCost[i];
        return runeCost[RUNE_DEATH] <= MAX_RUNES;
    }

    // Whether the bot has what a spell costs now (rage, mana, energy, runic power, runes, health), as the core checks it
    // when the spell is cast (Spell::CheckPower). mod-playerbots' CanCastSpell leaves the cost out on purpose
    // (TRIGGERED_IGNORE_POWER_AND_REAGENT_COST), so a rule whose cost the bot lacked was cast anyway, refused by the core
    // ("Not enough rage", shown on a watched bot's client) and queued again on the next tick: a warrior without rage
    // tried its Battle Shout every two seconds between fights (2026-12-02).
    bool CanPayFor(Player* bot, uint32 spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info)
            return false;
        if (bot->GetCommandStatus(CHEAT_POWER))
            return true;
        int32 cost = info->CalcPowerCost(bot, info->GetSchoolMask());
        // Reserve power already committed to a queued next-swing ability (Heroic Strike, Cleave, Maul, Raptor Strike)
        // so another spender does not starve it when the auto-attack lands.
        if (Spell const* queued = bot->GetCurrentSpell(CURRENT_MELEE_SPELL))
            if (queued->m_spellInfo && queued->m_spellInfo->Id != spellId && queued->m_spellInfo->PowerType == info->PowerType)
                cost += queued->m_spellInfo->CalcPowerCost(bot, queued->m_spellInfo->GetSchoolMask());
        if (info->PowerType == POWER_HEALTH)
            return int32(bot->GetHealth()) > cost;
        if (info->PowerType >= MAX_POWERS)
            return true; // the core refuses an unknown power type itself
        if (info->PowerType == POWER_RUNE && !HasRunesFor(bot, info))
            return false;
        return int32(bot->GetPower(Powers(info->PowerType))) >= cost;
    }

    // Whether a projectile already in flight from this bot is expected to finish the target, so a casted nuke does not
    // waste 2+ seconds on a dying mob.
    bool InFlightKills(Player* bot, Unit* target)
    {
        if (!bot || !target || !target->IsAlive() || target == bot)
            return false;
        Spell const* inFlight = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!inFlight || inFlight->getState() != SPELL_STATE_DELAYED || !inFlight->m_spellInfo)
            return false;
        if (inFlight->m_targets.GetUnitTargetGUID() != target->GetGUID())
            return false;
        int32 estDamage = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (inFlight->m_spellInfo->Effects[i].Effect == SPELL_EFFECT_SCHOOL_DAMAGE)
                estDamage += std::max<int32>(0, inFlight->m_spellInfo->Effects[i].CalcValue(bot));
        }
        if (estDamage <= 0)
            return false;
        int32 const bonus = bot->SpellBaseDamageBonusDone(inFlight->m_spellInfo->GetSchoolMask());
        estDamage += int32(float(std::max<int32>(0, bonus)) * 0.7f);
        return estDamage >= int32(target->GetHealth());
    }

    // Whether a spell (or its periodic triggered spell, e.g. Blizzard/Rain of Fire/Hurricane/Volley) hits an area
    // or chains across hostile targets, so RuleSpellAction reports accurate ActionThreatType::Aoe to multipliers.
    bool IsAoeSpellInfo(SpellInfo const* info)
    {
        if (!info || info->IsPositive())
            return false;
        if (info->IsAffectingArea())
            return true;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (!info->Effects[i].IsEffect())
                continue;
            if (info->Effects[i].ChainTarget > 1)
                return true;
            if (uint32 const trigId = info->Effects[i].TriggerSpell)
                if (SpellInfo const* trig = sSpellMgr->GetSpellInfo(trigId); trig && !trig->IsPositive() && trig->IsAffectingArea())
                    return true;
        }
        return false;
    }

    // A spell of a rule: mod-playerbots' own cast (its range, its "spell cast useful", the highest rank it knows) on the
    // rule's target, possible only while the bot has what it costs; the rule is checked again when the queue gets to
    // it (a queued action waits up to five seconds).
    class RuleSpellAction : public CastSpellAction
    {
    public:
        RuleSpellAction(PlayerbotAI* ai, std::shared_ptr<RuleCore> core) : CastSpellAction(ai, core->spell), _core(std::move(core))
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(_core->rule.ref);
            _nextSwing = info && (info->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING_NO_DAMAGE) || info->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING));
        }

        uint32 RuleRef() const { return _core->rule.ref; }

        ActionThreatType getThreatType() override
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(_core->rule.ref);
            if (!info || info->IsPositive())
                return ActionThreatType::None;
            return IsAoeSpellInfo(info) ? ActionThreatType::Aoe : ActionThreatType::Single;
        }

        Unit* GetTarget() override { return Chosen(bot, *_core); }
        bool isUseful() override
        {
            if (!Ready(botAI, bot, context, *_core))
                return false;
            Unit* target = GetTarget();
            if (!target || !target->IsInWorld() || target->GetMapId() != bot->GetMapId())
                return false;
            uint32 const spellId = SpellToCast(bot, _core->rule.ref);
            if (!spellId)
                return false;
            uint32 const firstRank = sSpellMgr->GetFirstSpellInChain(spellId);
            // Match GuildConsecrationAction & GuildSealOfCommandAction guards so FightProfiles never bypass
            // Fight.ConsecrationMinFoes or enter a cast/strip loop with Escape::StepSealOfCommand.
            constexpr uint32 ConsecrationSpell = 26573;
            constexpr uint32 SealOfCommandSpell = 20375;
            if (firstRank == ConsecrationSpell)
            {
                uint32 const wanted = sBotSettings.For(bot).consecrationMinFoes;
                if (wanted > 1)
                {
                    constexpr float ConsecrationYards = 8.0f;
                    std::list<Unit*> units;
                    Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, ConsecrationYards);
                    Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
                    Cell::VisitObjects(bot, searcher, ConsecrationYards);
                    uint32 foes = 0;
                    for (Unit* unit : units)
                        if (unit->IsAlive() && unit->IsInCombat() && bot->IsValidAttackTarget(unit) && !unit->IsTotem() && ++foes >= wanted)
                            break;
                    if (foes < wanted)
                        return false;
                }
                if (GuildAdventure::Escape::BystanderInReach(bot, 9.0f))
                    return false;
            }
            else if (firstRank == SealOfCommandSpell && bot->IsInCombat() && GuildAdventure::Escape::BystanderInReach(bot, 5.0f))
            {
                return false;
            }
            if (_nextSwing)
            {
                if (Spell* cur = bot->GetCurrentSpell(CURRENT_MELEE_SPELL))
                    if (cur->m_spellInfo->Id == spellId && cur->IsNextMeleeSwingSpell() &&
                        bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING))
                        return false;
                // Queue next-swing abilities only in the last 500 ms before the auto-attack lands so rage/mana is not
                // tied up across an entire 2-3 s swing window.
                if (bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING) && bot->getAttackTimer(BASE_ATTACK) > 500)
                    return false;
            }
            else if (target != bot && bot->IsValidAttackTarget(target))
            {
                if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId); info && info->CalcCastTime(bot) > 0 &&
                    InFlightKills(bot, target))
                    return false;
            }
            return CastSpellAction::isUseful();
        }
        bool isPossible() override
        {
            Unit* target = GetTarget();
            uint32 const spellId = target ? SpellToCast(bot, _core->rule.ref) : 0;
            if (!spellId)
                return false;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                return false;
            if (!CanPayFor(bot, spellId) || !HasReagentsFor(bot, info) || !bot->HasItemFitToSpellRequirements(info))
                return false;
            if (info->HasAttribute(SPELL_ATTR0_ONLY_STEALTHED) && !bot->HasStealthAura())
                return false;
            if (AlreadyInSpellShapeshiftForm(bot, info))
                return false;
            // Nefarian Warrior Class Call (Berserk, 23397) makes Spell::CheckCast return SPELL_FAILED_NOT_SHAPESHIFT,
            // which PlayerbotAI::CanCastSpell accepts as castable, causing an infinite stance-cast retry loop.
            if (info->HasAura(SPELL_AURA_MOD_SHAPESHIFT) && bot->HasAura(23397))
                return false;
            Unit* auraCheckTarget = target;
            if (target == bot && !info->IsPositive())
            {
                Unit* foe = CurrentTarget(context);
                auraCheckTarget = (foe && foe != bot && foe->IsAlive() && !foe->IsFriendlyTo(bot)) ? foe : nullptr;
            }
            if (auraCheckTarget)
            {
                bool const requirePure = !RuleRequiresOwnAuraMissing(_core->rule, spellId);
                if (IsAuraEffectCoveredOrOutranked(bot, auraCheckTarget, info, requirePure))
                    return false;
                // Hostile caster-centered AoE debuffs (Demoralizing Shout, Demoralizing Roar) pass `target == bot` to
                // PlayerbotAI::CanCastSpell, bypassing its target->IsImmunedToSpell check against the actual enemy.
                if (target == bot && !info->IsPositive() && HasMissingAuraCondition(_core->rule) &&
                    auraCheckTarget->IsImmunedToSpell(info))
                    return false;
            }
            SpellCastResult const shapeErr = ProfileFormCheck(bot, info);
            if (shapeErr == SPELL_FAILED_ONLY_SHAPESHIFT)
                return false;
            if (shapeErr == SPELL_FAILED_NOT_SHAPESHIFT)
            {
                ShapeshiftForm const form = bot->GetShapeshiftForm();
                bool const travelForm = form == FORM_GHOSTWOLF || form == FORM_TRAVEL || form == FORM_AQUA ||
                    form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
                bool const shiftSwap = info->HasAura(SPELL_AURA_MOD_SHAPESHIFT);
                bool const allowDrop = HasConditionKey(_core->rule, "canshiftheal") || travelForm || shiftSwap ||
                    (bot->getClass() == CLASS_DRUID && bot->HasAura(69369));
                if (!allowDrop)
                    return false;
            }
            if (bot->isMoving() && (info->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT) && info->CalcCastTime(bot) > 0)
                return false;
            if (!SpellRangeAndLosOk(bot, target, info))
                return false;
            uint32 const firstRank = sSpellMgr->GetFirstSpellInChain(spellId);
            if (info->HasAttribute(SPELL_ATTR0_CU_REQ_CASTER_BEHIND_TARGET))
            {
                if (target->HasInArc(float(M_PI), bot) || PositionalSuppressed(bot->GetGUID(), firstRank, getMSTime()))
                    return false;
            }
            if ((_core->rule.flags & FP::RuleForceCast) && bot->IsNonMeleeSpellCast(false, false, true))
            {
                Spell const* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                if (!cur)
                    cur = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
                if (cur && cur->m_spellInfo && sSpellMgr->GetFirstSpellInChain(cur->m_spellInfo->Id) == firstRank)
                    return false;
                return !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && !bot->HasSpellCooldown(spellId);
            }
            return botAI->CanCastSpell(spellId, target);
        }

        bool Execute(Event /*event*/) override
        {
            Unit* target = GetTarget();
            uint32 const spellId = target ? SpellToCast(bot, _core->rule.ref) : 0;
            SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
            if (!info)
                return false;
            if ((_core->rule.flags & FP::RuleForceCast) && bot->IsNonMeleeSpellCast(false, false, true))
                bot->InterruptNonMeleeSpells(false);
            if (ProfileFormCheck(bot, info) == SPELL_FAILED_NOT_SHAPESHIFT)
            {
                ShapeshiftForm const form = bot->GetShapeshiftForm();
                bool const travelForm = form == FORM_GHOSTWOLF || form == FORM_TRAVEL || form == FORM_AQUA ||
                    form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
                if (HasConditionKey(_core->rule, "canshiftheal") || travelForm || info->HasAura(SPELL_AURA_MOD_SHAPESHIFT))
                    bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            }
            SwingAt(target);
            uint32 const firstRank = sSpellMgr->GetFirstSpellInChain(spellId);
            bool const ok = botAI->CastSpell(spellId, target);
            if (info->HasAttribute(SPELL_ATTR0_CU_REQ_CASTER_BEHIND_TARGET))
            {
                if (ok)
                    NotePositionalSuccess(bot->GetGUID(), firstRank);
                else
                    NotePositionalFail(bot->GetGUID(), firstRank, getMSTime());
            }
            if (!ok)
                return false;
            NoteFired(*_core);
            if (HasMissingAuraCondition(_core->rule))
            {
                bool const targetAuraCheck = HasTargetMissingAuraCondition(_core->rule);
                Unit* condTarget = target;
                if (_core->rule.target == FP::TargetKind::Self)
                {
                    condTarget = CurrentTarget(context);
                    if (condTarget && (condTarget == bot || !condTarget->IsAlive()))
                        condTarget = nullptr;
                }
                _core->auraCheckTarget = targetAuraCheck
                    ? (condTarget ? condTarget->GetGUID() : ObjectGuid::Empty)
                    : target->GetGUID();
                _core->lastCastInCombat = bot->IsInCombat();
                _core->pendingAuraVerify = true;
            }
            if (IsDirectHealSpellInfo(info) && !info->IsAffectingArea() && !info->IsChanneled() &&
                info->CalcCastTime(bot) >= 1200)
                TrackActiveHeal(bot->GetGUID(), spellId, target->GetGUID(), HealCancelCeiling(_core->rule), getMSTime());
            return true;
        }

    private:
        // A spell "on next swing" (Raptor Strike, Heroic Strike, Cleave, Maul) is cast with the next swing of the auto
        // attack and not before. mod-playerbots' own action of such a spell gets the auto attack from its action node (the
        // node of "raptor strike" has the prerequisite "melee"); a rule's action of the module's own has no node, so the
        // spell was queued again and again and never cast: a level-1 hunter on the Beast Mastery template stood beside a
        // Young Thistle Boar 3 yd away with "0 casts" until the fight was ended for it (2026-11-28; its strategies start
        // the auto attack through that prerequisite alone). The rule starts the swings on its own target when it is in
        // melee reach.
        void SwingAt(Unit* target)
        {
            ShapeshiftForm const form = bot->GetShapeshiftForm();
            bool const meleeClass = bot->getClass() == CLASS_WARRIOR || bot->getClass() == CLASS_PALADIN ||
                bot->getClass() == CLASS_ROGUE || bot->getClass() == CLASS_DEATH_KNIGHT ||
                (bot->getClass() == CLASS_DRUID && (form == FORM_CAT || form == FORM_BEAR || form == FORM_DIREBEAR)) ||
                (bot->getClass() == CLASS_SHAMAN && FP::TalentTree(bot) == 1);
            if ((!_nextSwing && !meleeClass) || !target || target == bot || !target->IsAlive() || !bot->IsWithinMeleeRange(target) ||
                !bot->IsValidAttackTarget(target))
                return;
            // A permitted interrupt must not restart auto attacks during a pack hold.
            BotDriver::DungeonCombatHold hold;
            if (bot->GetMap()->IsRaid() && BotDriver::GetDungeonCombatHold(bot, hold) &&
                hold.WaitForThreat(target->GetGUID()))
                return;
            if (!bot->HasInArc(float(M_PI) / 2.0f, target))
                bot->SetFacingToObject(target);
            if (bot->GetVictim() != target || !bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING))
                bot->Attack(target, true);
        }

        std::shared_ptr<RuleCore> _core;
        bool _nextSwing = false;
    };

    // Built-in basic attacks: Auto Attack (6603), Shoot Wand (5019), Auto Shot (75), Shoot Ranged (3018), Throw (2764).
    class RuleBasicAttackAction : public Action
    {
    public:
        RuleBasicAttackAction(PlayerbotAI* ai, std::shared_ptr<RuleCore> core)
            : Action(ai, Acore::StringFormat("ga atk {}", core->index)), _core(std::move(core)) { }

        uint32 RuleRef() const { return _core->rule.ref; }
        Unit* GetTarget() override { return Chosen(bot, *_core); }
        bool isUseful() override { return Ready(botAI, bot, context, *_core); }

        bool isPossible() override
        {
            Unit* target = GetTarget();
            if (!target || target == bot || !target->IsAlive() || !bot->IsValidAttackTarget(target))
                return false;
            uint32 const ref = _core->rule.ref;
            if (!CanUseBasicAttackNow(bot, ref))
                return false;
            if (ref == FP::SpellAutoAttack)
            {
                if (!bot->IsWithinMeleeRange(target))
                    return false;
                return bot->GetVictim() != target || !bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING);
            }
            if (bot->IsNonMeleeSpellCast(false) || bot->isMoving())
                return false;
            uint32 const spellId = ResolveBasicAttackSpell(bot, ref);
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                return false;
            if (ref == FP::SpellShootWand || ref == FP::SpellAutoShot)
            {
                if (Spell const* cur = bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
                    if (cur->GetSpellInfo()->Id == spellId && cur->m_targets.GetUnitTargetGUID() == target->GetGUID())
                        return false;
            }
            else if (bot->HasSpellCooldown(spellId))
            {
                return false;
            }
            float const minRange = info->GetMinRange(false);
            float const maxRange = info->GetMaxRange(false, bot);
            if (maxRange > 0.0f && !bot->IsWithinCombatRange(target, maxRange))
                return false;
            if (minRange > 0.0f && bot->IsWithinCombatRange(target, minRange))
                return false;
            return bot->IsWithinLOSInMap(target);
        }

        bool Execute(Event /*event*/) override
        {
            Unit* target = GetTarget();
            if (!target || target == bot || !target->IsAlive() || !bot->IsValidAttackTarget(target))
                return false;
            uint32 const ref = _core->rule.ref;
            if (!CanUseBasicAttackNow(bot, ref))
                return false;
            BotDriver::DungeonCombatHold hold;
            if (bot->GetMap()->IsRaid() && BotDriver::GetDungeonCombatHold(bot, hold) &&
                hold.WaitForThreat(target->GetGUID()))
                return false;
            if (!bot->HasInArc(float(M_PI) / 2.0f, target))
                bot->SetFacingToObject(target);
            if (ref == FP::SpellAutoAttack)
            {
                if (!bot->IsWithinMeleeRange(target))
                    return false;
                if (bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
                    bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
                if (!bot->Attack(target, true))
                    return false;
                NoteFired(*_core);
                return true;
            }
            uint32 const spellId = ResolveBasicAttackSpell(bot, ref);
            if (bot->CastSpell(target, spellId, false) != SPELL_CAST_OK)
                return false;
            NoteFired(*_core);
            return true;
        }

    private:
        std::shared_ptr<RuleCore> _core;
    };

    // A usable item or a trinket of a rule: used as the client does (CMSG_USE_ITEM, as mod-playerbots' "use trinket").
    class RuleItemAction : public Action
    {
    public:
        RuleItemAction(PlayerbotAI* ai, std::shared_ptr<RuleCore> core)
            : Action(ai, Acore::StringFormat("ga use {}", core->index)), _core(std::move(core)) { }

        FP::Rule const& RuleRef() const { return _core->rule; }
        Unit* GetTarget() override { return Chosen(bot, *_core); }
        bool isUseful() override { return Ready(botAI, bot, context, *_core); }

        bool isPossible() override
        {
            Item* item = RuleItem(bot, _core->rule);
            uint32 const spellId = OnUseSpell(item);
            Unit* target = GetTarget();
            return spellId && target && bot->CanUseItem(item) == EQUIP_ERR_OK && !bot->IsNonMeleeSpellCast(true) &&
                !bot->HasSpellCooldown(spellId) && botAI->CanCastSpell(spellId, target, false, nullptr, item);
        }

        bool Execute(Event /*event*/) override
        {
            Item* item = RuleItem(bot, _core->rule);
            uint32 const spellId = OnUseSpell(item);
            Unit* target = GetTarget();
            if (!spellId || !target)
                return false;
            WorldPacket packet(CMSG_USE_ITEM);
            packet << uint8(item->GetBagSlot()) << uint8(item->GetSlot()) << uint8(1) << spellId << item->GetGUID()
                   << uint32(0) << uint8(0);
            if (target == bot)
                packet << uint32(TARGET_FLAG_NONE) << bot->GetPackGUID();
            else
                packet << uint32(TARGET_FLAG_UNIT) << target->GetPackGUID();
            bot->GetSession()->HandleUseItemOpcode(packet);
            NoteFired(*_core);
            return true;
        }

    private:
        std::shared_ptr<RuleCore> _core;
    };

    std::string RuleTriggerName(uint8 engine, uint32 generation, std::size_t index)
    {
        return Acore::StringFormat("{}{}.{}", Info(engine).rulePrefix, generation, index);
    }

    std::string RuleActionName(uint8 engine, uint32 generation, std::size_t index)
    {
        return Acore::StringFormat("{}{}.{}", Info(engine).actionPrefix, generation, index);
    }

    // A rule the engine can take as it is: a row of mod-playerbots without conditions of the module's own.
    bool IsPlainRow(FP::Rule const& rule)
    {
        return rule.kind == FP::ActionKind::Row && !rule.trigger.empty() && rule.conditions.empty();
    }

    bool IsDefaultRow(FP::Rule const& rule)
    {
        return rule.kind == FP::ActionKind::Row && rule.trigger.empty() && rule.conditions.empty();
    }

    // The strategy "ga rotation" (or "ga buffs" between fights): the rules of what the bot plays in place of the
    // strategies it stands for. What else those strategies give the engine comes from them: their action nodes
    // (prerequisites, alternatives), their multipliers, their type (PlayerbotAI::IsRanged / IsTank ask the engine for it)
    // and their target exclusions.
    class FightRotationStrategy : public Strategy
    {
    public:
        FightRotationStrategy(PlayerbotAI* ai, uint8 engine, std::shared_ptr<FP::Played const> played, uint32 generation,
            std::vector<Strategy*> stands)
            : Strategy(ai), _engine(engine), _played(std::move(played)), _generation(generation), _stands(std::move(stands))
        {
            for (Strategy* strategy : _stands)
            {
                _type |= strategy->GetType();
                for (auto const& [name, creator] : strategy->actionNodeFactories.creators)
                    actionNodeFactories.creators[name] = creator;
            }
        }

        std::string const getName() override { return Info(_engine).strategy; }
        uint32 GetType() const override { return _type; }
        uint32 Generation() const { return _generation; }

        std::vector<NextAction> getDefaultActions() override
        {
            std::vector<NextAction> actions;
            for (FP::PlayedRule const& played : _played->rules)
                if (IsDefaultRow(played.rule))
                    actions.emplace_back(played.rule.action, played.rule.relevance);
            return actions;
        }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // The rows of one trigger node of the template go back into one node (a node's trigger can add handlers of
            // its own, TriggerNode::getHandlers: once per node).
            std::string nodeTrigger;
            uint32 nodeNumber = 0;
            bool nodeHidden = false;
            std::vector<NextAction> handlers;
            auto flush = [&]()
            {
                if (!handlers.empty())
                    triggers.push_back(new TriggerNode(nodeTrigger, handlers));
                handlers.clear();
            };
            for (std::size_t i = 0; i < _played->rules.size(); ++i)
            {
                FP::PlayedRule const& played = _played->rules[i];
                FP::Rule const& rule = played.rule;
                if (IsDefaultRow(rule))
                    continue;
                if (IsPlainRow(rule))
                {
                    if (handlers.empty() || !rule.node || rule.node != nodeNumber || rule.trigger != nodeTrigger ||
                        played.hidden != nodeHidden)
                    {
                        flush();
                        nodeTrigger = rule.trigger;
                        nodeNumber = rule.node;
                        nodeHidden = played.hidden;
                    }
                    handlers.emplace_back(rule.action, rule.relevance);
                    continue;
                }
                flush();
                std::string const action = OwnCast(rule) ? RuleActionName(_engine, _generation, i) : rule.action;
                triggers.push_back(new TriggerNode(RuleTriggerName(_engine, _generation, i), { NextAction(action, rule.relevance) }));
            }
            flush();
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            for (Strategy* strategy : _stands)
                strategy->InitMultipliers(multipliers);
        }

        bool HasTargetExclusions() const override
        {
            for (Strategy* strategy : _stands)
                if (strategy->HasTargetExclusions())
                    return true;
            return false;
        }

        void AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type) override
        {
            for (Strategy* strategy : _stands)
                strategy->AppendTargetExclusions(exclusions, type);
        }

    private:
        uint8 _engine = 0;
        std::shared_ptr<FP::Played const> _played;
        uint32 _generation = 0;
        std::vector<Strategy*> _stands;
        uint32 _type = STRATEGY_TYPE_GENERIC;
    };

    // Which character plays what (world thread: the planner and the commands).
    struct BotProfile
    {
        std::shared_ptr<FP::Played const> played;
        uint32 generation = 0;
        std::vector<std::string> stands;  // the strategies taken out of the engine
        uint32 version = 0;               // the store's version of the bot when it went in
        bool inGroup = false;             // whether the bot was in a group/dungeon when compiled
    };

    uint64 Key(ObjectGuid guid, uint8 engine)
    {
        return guid.GetRawValue() * 2 + (engine ? 1 : 0);
    }

    std::unordered_map<uint64, BotProfile>& Profiles()
    {
        static std::unordered_map<uint64, BotProfile> profiles;
        return profiles;
    }

    // What the bot does not play for now and why (FC9: a fallback holds until the profile is saved or assigned again).
    struct Suspension
    {
        uint32 profileId = 0;
        uint32 version = 0;
        uint32 revision = 0;
    };

    std::unordered_map<uint64, Suspension>& Suspended()
    {
        static std::unordered_map<uint64, Suspension> suspended;
        return suspended;
    }

    // The fallback's clock and what was said about a profile the bot cannot play (world thread).
    struct FightWatch
    {
        uint32 idleSince = 0;
        ObjectGuid targetGuid;
        float targetHpPct = 100.0f;
        std::string refusal;      // the last "plays its default because ..." line, said once
    };

    std::unordered_map<uint64, FightWatch>& FightWatches()
    {
        static std::unordered_map<uint64, FightWatch> watches;
        return watches;
    }

    uint32 NextGeneration()
    {
        static uint32 generation = 0;
        return ++generation;
    }

    // Takes the module's objects of an older generation out of the context and deletes them. Only after the engine has
    // been initialised again (ChangeStrategy): until then its trigger nodes and its queue may point at them.
    struct Leftovers
    {
        std::vector<std::unique_ptr<Strategy>> strategies;
        std::vector<std::unique_ptr<Trigger>> triggers;
        std::vector<std::unique_ptr<Action>> actions;
    };

    template <class T>
    void TakeOut(std::unordered_map<std::string, T*>& created, std::string const& prefix, std::vector<std::unique_ptr<T>>& into)
    {
        for (auto it = created.begin(); it != created.end();)
        {
            if (it->first.compare(0, prefix.size(), prefix) == 0)
            {
                if (it->second)
                    into.emplace_back(it->second);
                it = created.erase(it);
            }
            else
                ++it;
        }
    }

    void TakeOutAll(AiObjectContext* context, uint8 engine, Leftovers& leftovers)
    {
        EngineInfo const& info = Info(engine);
        auto& strategies = ContextAccess::Strategies(context).created;
        if (auto it = strategies.find(info.strategy); it != strategies.end())
        {
            if (it->second)
                leftovers.strategies.emplace_back(it->second);
            strategies.erase(it);
        }
        TakeOut(ContextAccess::Triggers(context).created, info.rulePrefix, leftovers.triggers);
        TakeOut(ContextAccess::Actions(context).created, info.actionPrefix, leftovers.actions);
    }

    std::vector<std::string> PresentStands(PlayerbotAI* ai, uint8 engine)
    {
        std::vector<std::string> present;
        for (std::string const& name : ai->GetStrategies(Info(engine).state))
            if (StandSet(engine).count(name))
                present.push_back(name);
        std::sort(present.begin(), present.end());
        return present;
    }

    bool OursInEngine(PlayerbotAI* ai, uint8 engine)
    {
        return ai->HasStrategy(Info(engine).strategy, Info(engine).state);
    }

    std::string Join(std::vector<std::string> const& names)
    {
        std::string text;
        for (std::string const& name : names)
            text += (text.empty() ? "" : ", ") + name;
        return text;
    }

    // The rows of the strategies an engine's list stands for (the template), each marked whether a profile owns it.
    bool ReadTemplate(PlayerbotAI* ai, uint8 engine, std::vector<std::string> const& stands, FP::Played& out)
    {
        AiObjectContext* context = ai->GetAiObjectContext();
        out = FP::Played();
        out.replaced = stands;
        uint16 node = 0;
        // Strategies in the non-combat BuffSet ("nc", "buff", "rshadow") each inherit NonCombatStrategy::InitTriggers,
        // emitting identical hidden base rows ("clean quest log", "check mount state") once per strategy. Deduplicate
        // identical (trigger, action) pairs among hidden rows so we neither duplicate engine TriggerNodes nor list them 3x.
        std::unordered_set<std::string> seenHidden;
        for (std::string const& name : stands)
        {
            Strategy* strategy = context->GetStrategy(name);
            if (!strategy)
                continue;
            std::vector<TriggerNode*> nodes;
            strategy->InitTriggers(nodes);
            for (TriggerNode* triggerNode : nodes)
            {
                ++node;
                for (NextAction handler : triggerNode->getHandlers())
                {
                    FP::PlayedRule row;
                    row.rule.list = FP::ListKind(engine);
                    row.rule.kind = FP::ActionKind::Row;
                    row.rule.source = name;
                    row.rule.node = node;
                    row.rule.trigger = triggerNode->getName();
                    row.rule.action = handler.getName();
                    row.rule.relevance = handler.getRelevance();
                    row.hidden = !OwnsRow(engine, context, row.rule.action);
                    if (row.hidden && !seenHidden.insert(row.rule.trigger + '\x1f' + row.rule.action).second)
                        continue;
                    out.rules.push_back(row);
                }
                delete triggerNode;
            }
            for (NextAction handler : strategy->getDefaultActions())
            {
                FP::PlayedRule row;
                row.rule.list = FP::ListKind(engine);
                row.rule.kind = FP::ActionKind::Row;
                row.rule.source = name;
                row.rule.action = handler.getName();
                row.rule.relevance = handler.getRelevance();
                row.hidden = !OwnsRow(engine, context, row.rule.action);
                if (row.hidden && !seenHidden.insert(std::string("\x1f") + row.rule.action).second)
                    continue;
                out.rules.push_back(row);
            }
        }
        return !stands.empty();
    }

    // A stored profile's list for one bot: its own rules (enabled, the options filled in with the bot's own value first)
    // and the template's rows the profile does not own.
    void Compile(Player* player, uint8 engine, FP::StoredProfile const& profile, FP::Slot slot, bool inGroup, FP::Played const& live, FP::Played& out)
    {
        out = FP::Played();
        out.replaced = live.replaced;
        out.profileId = profile.id;
        out.revision = profile.revision;
        out.name = profile.name;
        out.slot = slot;
        out.pullRange = profile.pullRange;
        bool hasOwnAutoAttack = false;
        bool hasOwnShoot = false;
        bool hasOwnAutoShot = false;
        bool hasOwnWand = false;
        bool hasOwnPaladinBlessing = false;
        bool const paladinInGroup = engine && player->getClass() == CLASS_PALADIN && inGroup;
        bool const hasCastBlessing = engine && player->getClass() == CLASS_PALADIN &&
            std::any_of(live.rules.begin(), live.rules.end(), [](FP::PlayedRule const& r)
            {
                return r.hidden && r.rule.action == "cast blessing";
            });
        auto optionValue = [&](std::string const& key) -> float
        {
            float value = 0.0f;
            if (sFightProfileStore.BotOption(player->GetGUID(), profile.id, key, value))
                return value;
            FP::Option const* option = profile.FindOption(key);
            return option ? option->value : 0.0f;
        };
        for (FP::Rule const& stored : profile.rules)
        {
            if (stored.list != FP::ListKind(engine) || !stored.enabled)
                continue;
            if (engine && player->getClass() == CLASS_PALADIN && stored.kind == FP::ActionKind::Spell &&
                IsPaladinBlessingSpell(stored.ref))
            {
                hasOwnPaladinBlessing = true;
                // In groups/dungeons, let mod-playerbots' coordinated PaladinBlessingPlanner ("cast blessing") own
                // all blessings (single & Greater, multi-paladin assignment) instead of self-blessing overwrites.
                if (paladinInGroup && hasCastBlessing && stored.target == FP::TargetKind::Self)
                    continue;
            }
            if (!engine && stored.kind == FP::ActionKind::Spell)
            {
                if (stored.ref == FP::SpellAutoAttack)
                    hasOwnAutoAttack = true;
                else if (stored.ref == FP::SpellShootWand)
                {
                    hasOwnWand = true;
                    hasOwnShoot = true;
                }
                else if (stored.ref == FP::SpellShootRanged || stored.ref == FP::SpellThrow)
                    hasOwnShoot = true;
                else if (stored.ref == FP::SpellAutoShot)
                    hasOwnAutoShot = true;
            }
            FP::PlayedRule played;
            played.rule = stored;
            for (FP::Condition& condition : played.rule.conditions)
            {
                if (!condition.option.empty())
                {
                    condition.value = optionValue(condition.option);
                    condition.option.clear();
                }
                if (!condition.param.empty() && condition.param[0] == '$')
                {
                    long const resolved = std::clamp(std::lround(optionValue(condition.param.substr(1))), 0l, 100l);
                    condition.param = std::to_string(uint32(resolved));
                }
                if (condition.key == "opt")
                    condition.value = optionValue(condition.param);
            }
            out.rules.push_back(std::move(played));
        }
        out.hasOwnWand = hasOwnWand;
        for (FP::PlayedRule const& row : live.rules)
        {
            if (!row.hidden)
                continue;
            if (!engine)
            {
                if (hasOwnAutoAttack && row.rule.action == "melee")
                    continue;
                if (hasOwnShoot && row.rule.action == "shoot")
                    continue;
                if (hasOwnAutoShot && row.rule.action == "auto shot")
                    continue;
            }
            else if (!inGroup && hasOwnPaladinBlessing && row.rule.action == "cast blessing")
                continue;
            out.rules.push_back(row);
        }
    }

    // Puts what the bot plays into its engine in place of the strategies it stands for.
    bool Apply(Player* player, uint8 engine, FP::Played const& played, std::vector<std::string> const& stands, uint32 version,
        bool inGroup, std::string& why)
    {
        PlayerbotAI* ai = BotDriver::GetAI(player);
        AiObjectContext* context = ai ? ai->GetAiObjectContext() : nullptr;
        if (!context)
        {
            why = "it has no AI";
            return false;
        }
        EngineInfo const& info = Info(engine);
        if (stands.empty())
        {
            why = engine ? "it has none of the strategies of the buff list in its non-combat engine" :
                "it has no rotation strategy in its combat engine";
            return false;
        }

        std::vector<Strategy*> standObjects;
        for (std::string const& name : stands)
            if (Strategy* strategy = context->GetStrategy(name))
                standObjects.push_back(strategy);

        auto shared = std::make_shared<FP::Played const>(played);
        uint32 const generation = NextGeneration();

        Leftovers leftovers;
        TakeOutAll(context, engine, leftovers);
        ContextAccess::Strategies(context).created[info.strategy] =
            new FightRotationStrategy(ai, engine, shared, generation, standObjects);
        auto& triggers = ContextAccess::Triggers(context).created;
        auto& actions = ContextAccess::Actions(context).created;
        for (std::size_t i = 0; i < shared->rules.size(); ++i)
        {
            FP::Rule const& rule = shared->rules[i].rule;
            if (IsPlainRow(rule) || IsDefaultRow(rule))
                continue;
            auto core = std::make_shared<RuleCore>();
            core->rule = rule;
            core->index = i;
            if (rule.kind == FP::ActionKind::Spell)
                core->spell = Lower(SpellName(sSpellMgr->GetFirstSpellInChain(rule.ref)));
            triggers[RuleTriggerName(engine, generation, i)] = new RuleTrigger(ai, RuleTriggerName(engine, generation, i), core);
            if (rule.kind == FP::ActionKind::Spell)
                actions[RuleActionName(engine, generation, i)] = FP::IsBasicAttackSpell(rule.ref)
                    ? static_cast<Action*>(new RuleBasicAttackAction(ai, core))
                    : static_cast<Action*>(new RuleSpellAction(ai, core));
            else if (rule.kind == FP::ActionKind::Item || rule.kind == FP::ActionKind::Trinket)
                actions[RuleActionName(engine, generation, i)] = new RuleItemAction(ai, core);
        }

        std::string change;
        for (std::string const& name : PresentStands(ai, engine))
            change += "-" + name + ",";
        change += std::string("+") + info.strategy;
        ai->ChangeStrategy(change, info.state);
        // (The engine has been initialised again: nothing of it points at the leftovers any more.)
        leftovers = Leftovers();

        uint64 const key = Key(player->GetGUID(), engine);
        if (!OursInEngine(ai, engine))
        {
            why = Acore::StringFormat("the {} engine did not take the strategy", engine ? "non-combat" : "combat");
            Profiles().erase(key);
            return false;
        }
        BotProfile& entry = Profiles()[key];
        entry.played = shared;
        entry.generation = generation;
        entry.stands = stands;
        entry.version = version;
        entry.inGroup = inGroup;
        if (!engine && played.profileId)
            SetWatched(player, played.name);
        return true;
    }

    // Takes what the bot plays in an engine out: the strategies it stood for come back (unless a reset put the class's
    // own strategies in already).
    bool Remove(Player* player, uint8 engine)
    {
        uint64 const key = Key(player->GetGUID(), engine);
        auto it = Profiles().find(key);
        if (it == Profiles().end())
            return false;
        std::vector<std::string> const stands = it->second.stands;
        Profiles().erase(it);
        if (!engine)
            Unwatch(player);
        PlayerbotAI* ai = BotDriver::GetAI(player);
        AiObjectContext* context = ai ? ai->GetAiObjectContext() : nullptr;
        if (!context)
            return true;
        if (OursInEngine(ai, engine))
        {
            std::string change = std::string("-") + Info(engine).strategy;
            for (std::string const& name : stands)
                change += ",+" + name;
            ai->ChangeStrategy(change, Info(engine).state);
        }
        Leftovers leftovers;
        TakeOutAll(context, engine, leftovers);
        return true;
    }

    // The strategies an engine's list stands for now: those in the engine, and, while the list is in it, those it took
    // out (a strategy mod-playerbots added since then joins them).
    std::vector<std::string> StandsNow(Player* player, PlayerbotAI* ai, uint8 engine)
    {
        std::vector<std::string> stands = PresentStands(ai, engine);
        auto it = Profiles().find(Key(player->GetGUID(), engine));
        if (it == Profiles().end())
            return stands;
        if (OursInEngine(ai, engine))
        {
            for (std::string const& name : it->second.stands)
                if (std::find(stands.begin(), stands.end(), name) == stands.end())
                    stands.push_back(name);
            std::sort(stands.begin(), stands.end());
            return stands;
        }
        return stands.empty() ? it->second.stands : stands;
    }

    // The owner's addon shows what the bot plays (BOT^fpn, fpw): a change of it is pushed.
    void PushPlaying(Player* player)
    {
        if (GuildAdventure::AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(player->GetGUID()))
            if (guild->FindMember(player->GetGUID()))
                GuildAdventure::PushBot(*guild, player->GetGUID(), false);
    }

    char const* SlotName(FP::Slot slot)
    {
        return slot == FP::Slot::Group ? "group" : "solo";
    }

    std::string TargetText(FP::Rule const& rule)
    {
        switch (rule.target)
        {
            case FP::TargetKind::Self: return " on itself";
            case FP::TargetKind::Pet: return " on its pet";
            case FP::TargetKind::Lowest: return " on the member with the least health";
            case FP::TargetKind::Tank: return " on the tank";
            case FP::TargetKind::Enemy: return " on an enemy that meets the conditions";
            case FP::TargetKind::Cluster: return " on the best cluster";
            default: return OwnCast(rule) ? " on its target" : "";
        }
    }
}

std::string FP::RuleText(Rule const& rule)
{
    std::string text;
    std::string const when = !rule.trigger.empty() ? rule.trigger : rule.conditions.empty() ? std::string("(default)") :
        std::string("(when)");
    switch (rule.kind)
    {
        case ActionKind::Row:
        case ActionKind::Action:
            text = when + " -> " + rule.action;
            break;
        case ActionKind::Spell:
            text = (rule.trigger.empty() ? std::string("(always)") : rule.trigger) + " -> cast " + SpellName(rule.ref) +
                Acore::StringFormat(" ({})", rule.ref);
            break;
        case ActionKind::Item:
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(rule.ref);
            text = (rule.trigger.empty() ? std::string("(always)") : rule.trigger) + " -> use " +
                (proto ? proto->Name1 : Acore::StringFormat("item {}", rule.ref));
            break;
        }
        case ActionKind::Trinket:
            text = (rule.trigger.empty() ? std::string("(always)") : rule.trigger) + Acore::StringFormat(" -> use trinket {}", rule.ref);
            break;
    }
    text += TargetText(rule);
    text += Acore::StringFormat(" ({:.1f})", rule.relevance);
    if (!rule.enabled)
        text += " [off]";
    if (rule.flags & RuleOncePerTarget)
        text += " [once per target]";
    if (rule.flags & RuleNotTwiceInARow)
        text += " [not twice in a row]";
    if (rule.flags & RuleForceCast)
        text += " [force cast]";
    if (rule.minInterval)
        text += Acore::StringFormat(" [every {} s at most]", rule.minInterval);
    for (Condition const& condition : rule.conditions)
        text += " [" + DescribeCondition(condition) + "]";
    return text;
}

std::vector<std::string> FP::StandStrategies(Player* player, uint8 engine)
{
    PlayerbotAI* ai = BotDriver::GetAI(player);
    return ai ? StandsNow(player, ai, engine) : std::vector<std::string>();
}

bool FP::Template(Player* player, uint8 engine, Played& out, std::string& why)
{
    PlayerbotAI* ai = BotDriver::GetAI(player);
    if (!ai || !ai->GetAiObjectContext())
    {
        why = "it has no AI";
        return false;
    }
    if (!ReadTemplate(ai, engine, StandsNow(player, ai, engine), out))
    {
        why = engine ? "it has none of the strategies of the buff list in its non-combat engine" :
            "it has no rotation strategy in its combat engine";
        return false;
    }
    return true;
}

bool FP::CopyTemplate(Player* player, StoredProfile& out, std::string& why)
{
    out = StoredProfile();
    out.classId = player->getClass();
    out.tab = TalentTree(player);
    std::string key;
    for (uint8 engine = 0; engine < 2; ++engine)
    {
        Played played;
        if (!Template(player, engine, played, why))
        {
            if (!engine)
                return false;
            continue; // a class without a buff list keeps an empty one
        }
        key += (engine ? "|" : "") + Join(played.replaced);
        for (PlayedRule const& row : played.rules)
            if (!row.hidden)
                out.rules.push_back(row.rule);
    }
    out.templateKey = key.size() > 128 ? key.substr(0, 128) : key;
    return true;
}

std::vector<std::string> FP::DumpEngine(Player* player, uint8 engine)
{
    std::vector<std::string> lines;
    PlayerbotAI* ai = BotDriver::GetAI(player);
    AiObjectContext* context = ai ? ai->GetAiObjectContext() : nullptr;
    if (!context)
        return { "it has no AI" };
    ::BotState const state = Info(engine).state;
    std::vector<std::string> names = ai->GetStrategies(state);
    std::sort(names.begin(), names.end());
    for (std::string const& name : names)
    {
        Strategy* strategy = ai->GetStrategy(name, state);
        if (!strategy)
            continue;
        std::vector<TriggerNode*> nodes;
        strategy->InitTriggers(nodes);
        std::vector<Multiplier*> multipliers;
        strategy->InitMultipliers(multipliers);
        lines.push_back(Acore::StringFormat("[{}] type {}, {} trigger nodes, {} multipliers, {} action nodes{}", name,
            strategy->GetType(), nodes.size(), multipliers.size(), strategy->actionNodeFactories.creators.size(),
            StandSet(engine).count(name) ? (engine ? ", buff list" : ", rotation") : ""));
        for (TriggerNode* triggerNode : nodes)
        {
            std::string text = "  " + triggerNode->getName() + " ->";
            for (NextAction handler : triggerNode->getHandlers())
            {
                Action* action = context->GetAction(handler.getName());
                char const* kind = !action ? "?" : dynamic_cast<CastBuffSpellAction*>(action) ? "buff" :
                    dynamic_cast<CastSpellAction*>(action) ? "spell" : "action";
                text += Acore::StringFormat(" {} ({:.1f}, {})", handler.getName(), handler.getRelevance(), kind);
            }
            lines.push_back(text);
            delete triggerNode;
        }
        for (Multiplier* multiplier : multipliers)
            delete multiplier;
        std::string defaults;
        for (NextAction handler : strategy->getDefaultActions())
            defaults += Acore::StringFormat(" {} ({:.1f})", handler.getName(), handler.getRelevance());
        if (!defaults.empty())
            lines.push_back("  default:" + defaults);
    }
    return lines;
}

std::vector<std::string> FP::DescribePlayed(Played const& played)
{
    std::vector<std::string> lines;
    std::size_t hidden = 0;
    for (PlayedRule const& row : played.rules)
        hidden += row.hidden ? 1 : 0;
    lines.push_back(Acore::StringFormat("{}: {} rules of its own and {} rows left to mod-playerbots and the module, in place of {}",
        played.profileId ? Acore::StringFormat("profile #{} \"{}\" ({}, revision {})", played.profileId, played.name,
            SlotName(played.slot), played.revision) : std::string("template"),
        played.rules.size() - hidden, hidden, Join(played.replaced)));
    std::size_t index = 0;
    for (PlayedRule const& row : played.rules)
        if (!row.hidden)
            lines.push_back(Acore::StringFormat("#{} [{}] {}", index++, row.rule.source.empty() ? std::string("own") : row.rule.source,
                RuleText(row.rule)));
    std::string left;
    std::unordered_set<std::string> seenLeft;
    for (PlayedRule const& row : played.rules)
        if (row.hidden && seenLeft.insert(row.rule.action).second)
            left += (left.empty() ? "" : ", ") + row.rule.action;
    if (!left.empty())
        lines.push_back("left as they are: " + left);
    return lines;
}

std::vector<std::string> FP::DescribeStored(StoredProfile const& profile)
{
    static char const* const classes[] = { "", "warrior", "paladin", "hunter", "rogue", "priest", "death knight", "shaman",
        "mage", "warlock", "", "druid" };
    std::vector<std::string> lines;
    lines.push_back(Acore::StringFormat("#{} \"{}\": {}, talent tree {}, revision {}, from the template of {}", profile.id,
        profile.name, profile.classId < 12 ? classes[profile.classId] : "?", uint32(profile.tab), profile.revision,
        profile.templateKey.empty() ? std::string("nothing") : profile.templateKey));
    if (profile.pullRange > 0)
        lines.push_back(Acore::StringFormat("pull range: {} yd (approach on pull only, no kiting)", uint32(profile.pullRange)));
    if (!profile.note.empty())
        lines.push_back("note: " + profile.note);
    for (Option const& option : profile.options)
        lines.push_back(Acore::StringFormat("option {} \"{}\": {} ({} to {}, {})", option.key, option.label,
            Acore::StringFormat("{:.1f}", option.value), Acore::StringFormat("{:.1f}", option.min), Acore::StringFormat("{:.1f}", option.max),
            option.kind == OptionKind::Switch ? "switch" : option.kind == OptionKind::Percent ? "percent" : "number"));
    for (uint8 list = 0; list < 2; ++list)
    {
        lines.push_back(Acore::StringFormat("{} ({} rules):", list ? "between fights" : "the fight", profile.CountRules(ListKind(list))));
        uint32 index = 0;
        for (Rule const& rule : profile.rules)
            if (rule.list == ListKind(list))
                lines.push_back(Acore::StringFormat("  {}{} {}", list ? "n" : "c", index++, RuleText(rule)));
    }
    std::string users;
    for (ObjectGuid const& bot : sFightProfileStore.UsedBy(profile.id))
    {
        std::string name;
        sCharacterCache->GetCharacterNameByGuid(bot, name);
        users += (users.empty() ? "" : ", ") + (name.empty() ? Acore::StringFormat("guid {}", bot.GetCounter()) : name);
    }
    lines.push_back("used by: " + (users.empty() ? std::string("nobody") : users));
    return lines;
}

std::vector<std::string> FP::DescribeBot(Player* player)
{
    std::vector<std::string> lines;
    ObjectGuid const guid = player->GetGUID();
    for (Slot slot : { Slot::Solo, Slot::Group })
    {
        uint32 const id = sFightProfileStore.Assigned(guid, slot);
        StoredProfile const* profile = id ? sFightProfileStore.Get(id) : nullptr;
        StoredProfile const* byDefault = id ? nullptr : sFightProfileStore.Get(DefaultFor(player, slot == Slot::Group));
        std::string const empty = slot == Slot::Group ? std::string("as the solo slot") : byDefault ?
            Acore::StringFormat("by default the template #{} \"{}\" of its class and talent tree", byDefault->id, byDefault->name) :
            std::string("the default of mod-playerbots");
        lines.push_back(Acore::StringFormat("{} slot: {}", SlotName(slot), profile ? Acore::StringFormat("#{} \"{}\" (talent tree {})",
            profile->id, profile->name, uint32(profile->tab)) : empty));
        if (profile)
            for (Option const& option : profile->options)
            {
                float value = 0.0f;
                bool const own = sFightProfileStore.BotOption(guid, profile->id, option.key, value);
                lines.push_back(Acore::StringFormat("  option {}: {} ({})", option.key, Acore::StringFormat("{:.1f}", own ? value : option.value),
                    own ? "its own value" : "the profile's"));
            }
    }
    lines.push_back(Acore::StringFormat("talent tree now: {}", uint32(TalentTree(player))));
    for (uint8 engine = 0; engine < 2; ++engine)
        if (Played const* active = Active(player, engine); active && active->byDefault)
        {
            uint32 const own = sFightProfileStore.Assigned(guid, active->slot);
            if (StoredProfile const* mine = own ? sFightProfileStore.Get(own) : nullptr)
                lines.push_back(Acore::StringFormat("its {} slot's profile #{} is made for talent tree {}: it plays the template of its "
                    "tree now by default", SlotName(active->slot), mine->id, uint32(mine->tab)));
            break;
        }
    if (auto it = Suspended().find(guid.GetRawValue()); it != Suspended().end())
        lines.push_back(Acore::StringFormat("profile #{} is suspended: it did nothing for 10 s in a fight under it (until it is saved "
            "or assigned again)", it->second.profileId));
    if (auto it = FightWatches().find(guid.GetRawValue()); it != FightWatches().end() && !it->second.refusal.empty())
        lines.push_back("not played: " + it->second.refusal);
    for (uint8 engine = 0; engine < 2; ++engine)
    {
        Played const* active = Active(player, engine);
        if (!active)
        {
            lines.push_back(Acore::StringFormat("{}: the default of mod-playerbots", Info(engine).list));
            continue;
        }
        lines.push_back(Acore::StringFormat("{}:", Info(engine).list));
        for (std::string const& line : DescribePlayed(*active))
            lines.push_back("  " + line);
    }
    return lines;
}

FP::Played const* FP::Active(Player* player, uint8 engine)
{
    auto it = Profiles().find(Key(player->GetGUID(), engine));
    return it == Profiles().end() ? nullptr : it->second.played.get();
}

uint32 FP::LastCastMs(Player* player)
{
    return player ? LastCast(player) : 0;
}

uint32 FP::ActionSpellId(Player* bot, Action const* action, bool* isBasicAttack, bool* isItem)
{
    if (isBasicAttack)
        *isBasicAttack = false;
    if (isItem)
        *isItem = false;
    if (!action)
        return 0;
    if (auto const* spellAct = dynamic_cast<RuleSpellAction const*>(action))
    {
        uint32 const ref = spellAct->RuleRef();
        uint32 const first = sSpellMgr->GetFirstSpellInChain(ref);
        return first ? first : ref;
    }
    if (auto const* atkAct = dynamic_cast<RuleBasicAttackAction const*>(action))
    {
        if (isBasicAttack)
            *isBasicAttack = true;
        return atkAct->RuleRef();
    }
    if (auto const* itemAct = dynamic_cast<RuleItemAction const*>(action))
    {
        if (isItem)
            *isItem = true;
        return bot ? OnUseSpell(RuleItem(bot, itemAct->RuleRef())) : 0;
    }
    return 0;
}

uint8 FP::PullRange(Player* player)
{
    if (!player)
        return 0;
    FP::Played const* active = Active(player, 0);
    return active ? active->pullRange : 0;
}

std::string FP::Refusal(ObjectGuid guid)
{
    auto it = FightWatches().find(guid.GetRawValue());
    return it == FightWatches().end() ? std::string() : it->second.refusal;
}

uint8 FP::TalentTree(Player* player)
{
    std::map<uint8, uint32> const tabs = AiFactory::GetPlayerSpecTabs(player);
    auto tabCount = [&](uint8 i) -> uint32
    {
        auto it = tabs.find(i);
        return it != tabs.end() ? it->second : 0u;
    };
    if (tabCount(0) + tabCount(1) + tabCount(2) > 0)
        return AiFactory::GetPlayerSpecTab(player);
    // Before talent points are spent (levels 1-9 or right after a reset), follow the bot's effective spec template
    // instead of mod-playerbots' hardcoded 0-point defaults (which treat every level 1-9 priest as Holy, shaman as
    // Elemental, druid as Balance, rogue as Assassination).
    if (GuildAdventure::SpecTemplate const* spec = sSpecService.GetEffective(player->GetGUID(), player->getClass()))
        return spec->tab;
    return AiFactory::GetPlayerSpecTab(player);
}

namespace
{
    // Whether a template has something against a foe the bot can cast at its level: a spell of its fight list on its
    // target or an enemy that the bot knows. Below the level of its first such spell a template is not played by
    // default (FC12) and the bot plays mod-playerbots' rotation, which falls back on what the bot has: a level-1 mage
    // (Frost by mod-playerbots' tree below level 10) has Fireball, and the Frost template's first spell against a foe is
    // Frostbolt of level 4; it stood beside its first creature and never cast (a player's report, confirmed by the owner,
    // 2026-11-28: "with the setting off it worked"). (A melee class swings under any template: "melee" is a row a
    // profile does not own.)
    bool HasSpellAgainstFoes(Player* player, FP::StoredProfile const& profile)
    {
        for (FP::Rule const& rule : profile.rules)
            if (rule.list == FP::ListKind::Combat && rule.enabled && rule.kind == FP::ActionKind::Spell &&
                (rule.target == FP::TargetKind::Current || rule.target == FP::TargetKind::Enemy ||
                    rule.target == FP::TargetKind::Cluster) && HighestKnown(player, rule.ref))
                return true;
        return false;
    }

    uint32 PlayableTemplate(Player* player, uint32 id)
    {
        FP::StoredProfile const* profile = id ? sFightProfileStore.Get(id) : nullptr;
        if (!profile || HasSpellAgainstFoes(player, *profile))
            return id;
        // (Said once per template and level.)
        static std::mutex lock;
        static std::unordered_map<uint64, uint64> noted;
        uint64 const said = (uint64(id) << 8) | player->GetLevel();
        std::lock_guard<std::mutex> guard(lock);
        if (noted[player->GetGUID().GetRawValue()] != said)
        {
            noted[player->GetGUID().GetRawValue()] = said;
            LOG_INFO(ActivityLog, "activity: {} plays the default of mod-playerbots, not the template #{} \"{}\" of its talent tree: "
                "it knows none of the template's spells against a foe yet (level {})", player->GetName(), profile->id, profile->name,
                uint32(player->GetLevel()));
        }
        return 0;
    }
}

uint32 FP::DefaultFor(Player* player, bool groupSlot)
{
    if (!sBotSettings.IsOn(player, GuildAdventure::Setting::FightTemplatesByDefault))
        return 0;
    uint8 const classId = player->getClass();
    uint8 const tab = TalentTree(player);
    // Role determination: respect the bot's explicit dungeon role first (RoleService), then its effective spec
    // template's role (SpecService) so hybrid DPS specs such as Blood Death Knight DPS or Feral Cat DPS never get
    // misclassified as Tanks by PlayerbotAI::IsTank(player, true) in dungeons/raids. Fall back to PlayerbotAI's
    // talent heuristic only when neither explicit role nor spec template is present (and never promote an unassigned
    // hybrid to Tank in a group/raid that already has another tank).
    ObjectGuid const guid = player->GetGUID();
    uint8 role = TemplateSolo;
    GuildAdventure::DungeonRole const explicitRole = sRoleService.GetRole(guid);
    if (groupSlot && explicitRole != GuildAdventure::DungeonRole::None)
        role = explicitRole == GuildAdventure::DungeonRole::Tank ? TemplateTank : TemplateHeal;
    else if (GuildAdventure::SpecTemplate const* spec = sSpecService.GetEffective(guid, classId))
        role = spec->role <= TemplateHeal ? spec->role : TemplateSolo;
    else
    {
        role = PlayerbotAI::IsTank(player, true) ? TemplateTank : PlayerbotAI::IsHeal(player, true) ? TemplateHeal : TemplateSolo;
        if (groupSlot && role == TemplateTank)
        {
            if (Group const* grp = player->GetGroup())
                for (auto const& slot : grp->GetMemberSlots())
                    if (slot.guid != guid &&
                        (sRoleService.GetRole(slot.guid) == GuildAdventure::DungeonRole::Tank ||
                            (slot.flags & (MEMBER_FLAG_MAINTANK | MEMBER_FLAG_ASSISTANT)) != 0))
                    {
                        role = TemplateSolo;
                        break;
                    }
        }
    }
    if (groupSlot)
    {
        if (role == TemplateSolo)
            if (uint32 const groupDps = PlayableTemplate(player, sFightProfileStore.TemplateFor(classId, tab, TemplateGroupDps)))
                return groupDps;
        return PlayableTemplate(player, sFightProfileStore.TemplateFor(classId, tab, role));
    }
    if (uint32 const solo = sFightProfileStore.TemplateFor(classId, tab, TemplateSolo))
        return PlayableTemplate(player, solo);
    return role != TemplateSolo ? PlayableTemplate(player, sFightProfileStore.TemplateFor(classId, tab, role)) : 0;
}

void FP::Keep(Player* player, bool groupSlot, bool inFight)
{
    ObjectGuid const guid = player->GetGUID();
    uint32 const solo = sFightProfileStore.Assigned(guid, Slot::Solo);
    uint32 const group = sFightProfileStore.Assigned(guid, Slot::Group);
    bool const playing = Profiles().count(Key(guid, 0)) || Profiles().count(Key(guid, 1));
    // With nothing in the slot it plays, the default template of its class and talent tree (FC12).
    // When a bot switched into a dedicated dungeon role (Tank or Healer via Dual Spec 2) and has no explicit Group
    // profile assigned, do not fall through to a Solo profile of the same tree (e.g. Feral Cat Solo running as Bear
    // Tank, or Blood DPS Solo running as Blood Tank) — play the role's default template instead.
    bool const roleModeActive = groupSlot && !group && sRoleService.IsDungeonSetOn(guid);
    Slot slot = (groupSlot && (group || roleModeActive)) ? Slot::Group : Slot::Solo;
    uint32 wanted = slot == Slot::Group ? group : solo;
    bool byDefault = !wanted && (wanted = DefaultFor(player, groupSlot)) != 0;
    uint8 const activeTab = TalentTree(player);
    // Its own profile is of another talent tree (e.g. copied from another spec or a dungeon role switch): fall back
    // to the default template of the active tree, AND surface a clear warning in BOT^fpw instead of failing silently.
    std::string mismatchWarning;
    if (!byDefault && wanted)
    {
        StoredProfile const* own = sFightProfileStore.Get(wanted);
        if (own && own->classId == player->getClass() && own->tab != activeTab)
            if (uint32 const fallback = DefaultFor(player, groupSlot))
            {
                mismatchWarning = Acore::StringFormat("assigned profile #{} \"{}\" is for talent tree {}, bot has tree {} (playing default template instead)",
                    own->id, own->name, uint32(own->tab), uint32(activeTab));
                wanted = fallback;
                byDefault = true;
            }
    }
    // The template a group slot takes is the group slot's (its role), whatever its solo slot holds.
    if (byDefault && groupSlot)
        slot = Slot::Group;
    if (!wanted && !playing)
        return;
    PlayerbotAI* ai = BotDriver::GetAI(player);
    if (!ai || !ai->GetAiObjectContext() || (player->IsInCombat() && !inFight))
        return;

    // Which profile, if any: the group slot on a dungeon or raid map and in a dungeon run, else (or when it is empty)
    // the solo slot, else the default template; not one of another class or talent tree, nor one suspended by the
    // fallback.
    StoredProfile const* profile = wanted ? sFightProfileStore.Get(wanted) : nullptr;
    uint32 const version = sFightProfileStore.BotVersion(guid);
    std::string refusal;
    if (profile && profile->classId != player->getClass())
        refusal = Acore::StringFormat("profile #{} \"{}\" is of another class", profile->id, profile->name);
    else if (profile && profile->tab != activeTab)
        refusal = Acore::StringFormat("profile #{} \"{}\" is made for talent tree {}, its talents are of tree {}", profile->id,
            profile->name, uint32(profile->tab), uint32(activeTab));
    else if (auto s = Suspended().find(guid.GetRawValue()); profile && s != Suspended().end())
    {
        if (s->second.profileId == profile->id && s->second.version == version && s->second.revision == profile->revision)
            refusal = Acore::StringFormat("profile #{} \"{}\" is suspended after 10 s without an action in a fight", profile->id, profile->name);
        else
            Suspended().erase(s);
    }
    FightWatch& watch = FightWatches()[guid.GetRawValue()];
    std::string const shownNotice = !refusal.empty() ? refusal : mismatchWarning;
    bool changed = watch.refusal != shownNotice;
    if (!refusal.empty())
    {
        if (watch.refusal != refusal)
            LOG_INFO(ActivityLog, "activity: {} plays the default of mod-playerbots: {}", player->GetName(), refusal);
        watch.refusal = refusal;
        profile = nullptr;
    }
    else if (!mismatchWarning.empty())
    {
        if (watch.refusal != mismatchWarning)
            LOG_INFO(ActivityLog, "activity: {}: {}", player->GetName(), mismatchWarning);
        watch.refusal = mismatchWarning;
    }
    else
        watch.refusal.clear();

    for (uint8 engine = 0; engine < 2; ++engine)
    {
        uint64 const key = Key(guid, engine);
        auto it = Profiles().find(key);
        if (!profile)
        {
            if (it != Profiles().end())
            {
                std::string const was = it->second.played ? it->second.played->name : std::string();
                Remove(player, engine);
                changed = true;
                if (!engine && refusal.empty())
                    LOG_INFO(ActivityLog, "activity: {} plays the default of mod-playerbots again (no fight profile in its {} slot{}; "
                        "it played \"{}\")", player->GetName(), SlotName(slot),
                        sBotSettings.IsOn(player, GuildAdventure::Setting::FightTemplatesByDefault) ? " and no template of its talent tree" : "", was);
            }
            continue;
        }
        bool const inGroup = groupSlot || player->GetGroup() != nullptr;
        bool const same = it != Profiles().end() && it->second.played && it->second.played->profileId == profile->id &&
            it->second.played->revision == profile->revision && it->second.played->slot == slot &&
            it->second.played->byDefault == byDefault && it->second.version == version &&
            it->second.inGroup == inGroup;
        if (same)
        {
            // Still in the engine as it went in: nothing to do. A strategy reset (a login, a level-up, the module's own
            // strategy fixes) or a strategy mod-playerbots added since: in again.
            auto* ours = dynamic_cast<FightRotationStrategy*>(ai->GetStrategy(Info(engine).strategy, Info(engine).state));
            if (ours && ours->Generation() == it->second.generation && PresentStands(ai, engine).empty())
                continue;
        }
        std::vector<std::string> const stands = StandsNow(player, ai, engine);
        Played live;
        std::string why;
        if (!ReadTemplate(ai, engine, stands, live))
        {
            if (it != Profiles().end())
                Remove(player, engine);
            if (!engine)
                LOG_INFO(ActivityLog, "activity: {} cannot play fight profile \"{}\": it has no rotation strategy in its combat engine",
                    player->GetName(), profile->name);
            continue;
        }
        Played played;
        Compile(player, engine, *profile, slot, inGroup, live, played);
        played.byDefault = byDefault;
        if (!Apply(player, engine, played, stands, version, inGroup, why))
        {
            LOG_INFO(ActivityLog, "activity: {} cannot play fight profile \"{}\" ({}): {}", player->GetName(), profile->name,
                Info(engine).list, why);
            continue;
        }
        if (!same)
        {
            changed = true;
            std::size_t own = 0;
            for (PlayedRule const& row : played.rules)
                own += row.hidden ? 0 : 1;
            LOG_INFO(ActivityLog, "activity: {} plays fight profile #{} \"{}\" ({} slot{}, {}): {} rules of its own and {} rows left to "
                "mod-playerbots and the module, in place of {}", player->GetName(), profile->id, profile->name, SlotName(slot),
                byDefault ? ", by default: nothing of its own in it" : "", Info(engine).list, own, played.rules.size() - own,
                Join(stands));
        }
    }
    if (changed)
        PushPlaying(player);
}

void FP::StepCastCancel(Player* player)
{
    if (!player || !player->IsInWorld() || !player->IsAlive())
        return;
    Spell* cur = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!cur || cur->getState() != SPELL_STATE_PREPARING || !cur->m_spellInfo)
        return;
    if (IsResurrectSpellInfo(cur->m_spellInfo))
    {
        ObjectGuid const targetGuid = cur->m_targets.GetUnitTargetGUID();
        Unit* target = targetGuid.IsEmpty() ? nullptr : ObjectAccessor::GetUnit(*player, targetGuid);
        if (!target || !target->IsInWorld() || target->IsAlive())
        {
            player->InterruptNonMeleeSpells(false);
            LOG_DEBUG(ActivityLog, "activity: {} cancelled {} (target already alive or gone)",
                player->GetName(), GuildAdventure::DbcText(cur->m_spellInfo->SpellName));
        }
        return;
    }
    ActiveHealTrack track;
    if (!GetActiveHeal(player->GetGUID(), track))
        return;
    // A later cast of the same rank may be a different healer decision.
    // Only cancel the original cast, never a new pre-heal or one on a different tank.
    if (track.spellId != cur->m_spellInfo->Id || track.targetGuid != cur->m_targets.GetUnitTargetGUID() ||
        getMSTimeDiff(track.startedAtMs, getMSTime()) > uint32(std::max(0, cur->GetCastTime())))
    {
        ClearActiveHeal(player->GetGUID());
        return;
    }
    if (cur->GetCastTimeRemaining() < 250)
        return;
    Unit* target = track.targetGuid == player->GetGUID() ? player : ObjectAccessor::GetUnit(*player, track.targetGuid);
    if (!target || !target->IsInWorld() || !target->IsAlive())
    {
        player->InterruptNonMeleeSpells(false);
        ClearActiveHeal(player->GetGUID());
        return;
    }
    float ceiling = track.cancelAbovePct;
    // Protect tank pre-heals when the tank is actively holding enemies: only cancel if practically topped.
    if (Player* tp = target->ToPlayer(); tp && PlayerbotAI::IsTank(tp) && !tp->getAttackers().empty())
        ceiling = std::max(ceiling, 98.0f);
    if (target->GetHealthPct() >= ceiling)
    {
        player->InterruptNonMeleeSpells(false);
        ClearActiveHeal(player->GetGUID());
        LOG_DEBUG(ActivityLog, "activity: {} cancelled overheal {} on {} ({:.0f}% >= {:.0f}%)",
            player->GetName(), GuildAdventure::DbcText(cur->m_spellInfo->SpellName), target->GetName(),
            target->GetHealthPct(), ceiling);
    }
}

void FP::WatchFight(Player* player)
{
    StepCastCancel(player);
    auto it = Profiles().find(Key(player->GetGUID(), 0));
    if (it == Profiles().end() || !it->second.played || !it->second.played->profileId)
        return;
    FightWatch& watch = FightWatches()[player->GetGUID().GetRawValue()];
    uint32 const now = getMSTime();
    PlayerbotAI* ai = BotDriver::GetAI(player);
    Unit* target = ai && ai->GetAiObjectContext() ? CurrentTarget(ai->GetAiObjectContext()) : nullptr;
    if (!target)
        target = player->GetVictim();
    // Doing something: a cast, a swing, a shot, a step, held by crowd control, a pet actively fighting, or target HP
    // actively dropping (FC9 counts only genuine combat stalls with zero progress).
    uint32 const lastCast = LastCast(player);
    Pet* pet = player->GetPet();
    bool const petBusy = pet && pet->IsAlive() && pet->IsInCombat() &&
        (pet->HasUnitState(UNIT_STATE_MELEE_ATTACKING) || pet->IsNonMeleeSpellCast(false));
    bool targetProgress = false;
    if (player->IsInCombat() && target && target->IsAlive())
    {
        float const hpPct = target->GetHealthPct();
        if (target->GetGUID() != watch.targetGuid)
        {
            watch.targetGuid = target->GetGUID();
            watch.targetHpPct = hpPct;
            targetProgress = true;
        }
        else if (hpPct + 1.0f < watch.targetHpPct)
        {
            watch.targetHpPct = hpPct;
            targetProgress = true;
        }
    }
    else
    {
        watch.targetGuid.Clear();
        watch.targetHpPct = 100.0f;
    }
    bool const isHealerProfile = sFightProfileStore.RoleOf(it->second.played->profileId) == TemplateHeal ||
        sRoleService.GetRole(player->GetGUID()) == GuildAdventure::DungeonRole::Healer || PlayerbotAI::IsHeal(player);
    bool const targetUnattackable = target && (
        !player->IsValidAttackTarget(target) ||
        target->HasUnitFlag(UnitFlags(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC | UNIT_FLAG_IMMUNE_TO_NPC)) ||
        target->HasAuraType(SPELL_AURA_SCHOOL_IMMUNITY) ||
        (BotDriver::FightsInMelee(player) && !player->IsWithinMeleeRange(target) &&
            (target->IsFlying() || target->GetPositionZ() - player->GetPositionZ() > 10.0f)));
    bool const playerPrevented = player->HasUnitState(UNIT_STATE_LOST_CONTROL | UNIT_STATE_POSSESSED) ||
        player->IsCharmed() || player->HasUnitFlag(UnitFlags(UNIT_FLAG_SILENCED | UNIT_FLAG_PACIFIED)) ||
        player->HasSilenceAura() || player->HasPacifyAura() || player->HasPacifySilenceAura() ||
        BotDriver::IsAIPaused(player) || BotDriver::IsMandokirWatched(player);
    bool combatHeld = false;
    {
        BotDriver::DungeonCombatHold hold;
        if (BotDriver::GetDungeonCombatHold(player, hold))
        {
            // A threat hold can forbid just the current target. The bot may
            // have no other safe target for longer than the fallback timer.
            combatHeld = isHealerProfile ? hold.holdHeals :
                (hold.holdDps || hold.holdBossAdds || (target && hold.WaitForThreat(target->GetGUID())));
        }
    }
    bool healerWaiting = false;
    if (isHealerProfile && player->IsInCombat())
    {
        if (Aura const* necrotic = player->GetAura(55593); necrotic && necrotic->GetDuration() > 2500)
            healerWaiting = true;
        else if (Group const* grp = player->GetGroup())
        {
            bool anyInjured = player->GetHealthPct() < 92.0f;
            for (GroupReference const* ref = grp->GetFirstMember(); ref && !anyInjured; ref = ref->next())
                if (Player const* m = ref->GetSource(); m && m->IsInWorld() && m->IsAlive() &&
                    m->IsWithinDistInMap(player, 45.0f) && m->GetHealthPct() < 92.0f)
                    anyInjured = true;
            healerWaiting = !anyInjured;
        }
    }
    bool const busy = !player->IsInCombat() || !player->IsAlive() || !target || !target->IsAlive() ||
        player->IsNonMeleeSpellCast(false) || player->HasUnitState(UNIT_STATE_MELEE_ATTACKING) ||
        player->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL) || player->isMoving() ||
        playerPrevented || targetUnattackable || combatHeld || healerWaiting ||
        petBusy || targetProgress || (lastCast && getMSTimeDiff(lastCast, now) < FallbackMs);
    if (busy)
    {
        watch.idleSince = 0;
        return;
    }
    if (!watch.idleSince)
    {
        watch.idleSince = now;
        return;
    }
    if (getMSTimeDiff(watch.idleSince, now) < FallbackMs)
        return;

    // FC9: back to the default, and the owner is told.
    watch.idleSince = 0;
    FP::Played const played = *it->second.played;
    StoredProfile const* profile = sFightProfileStore.Get(played.profileId);
    Suspension& suspension = Suspended()[player->GetGUID().GetRawValue()];
    suspension.profileId = played.profileId;
    suspension.version = sFightProfileStore.BotVersion(player->GetGUID());
    suspension.revision = profile ? profile->revision : played.revision;
    Remove(player, 0);
    Remove(player, 1);
    std::string const message = Acore::StringFormat("{} did nothing for 10 s in a fight against {} under its fight profile \"{}\": it "
        "plays the default of mod-playerbots until the profile is saved or assigned again.", player->GetName(), target->GetName(),
        played.name);
    LOG_INFO(ActivityLog, "activity: {}", message);
    if (GuildAdventure::AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(player->GetGUID()))
        GuildAdventure::RecordEvent(*guild, "FIGHT", player->GetGUID(), message, uint8(player->GetLevel()), player->GetZoneId());
    PushPlaying(player);
}

void FP::Forget(Player* player)
{
    if (player)
    {
        ClearPositionalGuard(player->GetGUID());
        ClearActiveHeal(player->GetGUID());
    }
    Remove(player, 0);
    Remove(player, 1);
}

void FP::StartCounting(Player* player)
{
    std::lock_guard<std::mutex> guard(WatchLock());
    Watch& watch = Watches()[player->GetGUID().GetRawValue()];
    watch.counting = true;
    watch.fights = 0;
    watch.fightMs = 0;
    watch.casts = 0;
    watch.bySpell.clear();
    WatchCount() = uint32(Watches().size());
}

void FP::NoteCast(Player* player, Spell const* spell)
{
    if (!WatchCount() || !player || !spell || spell->IsTriggered())
        return;
    std::lock_guard<std::mutex> guard(WatchLock());
    auto it = Watches().find(player->GetGUID().GetRawValue());
    if (it == Watches().end())
        return;
    Watch& watch = it->second;
    watch.lastCastMs = getMSTime();
    watch.lastSpell = sSpellMgr->GetFirstSpellInChain(spell->GetSpellInfo()->Id);
    if (!player->IsInCombat())
        return;
    std::string const name = GuildAdventure::DbcText(spell->GetSpellInfo()->SpellName);
    ++watch.fightCasts;
    ++watch.fightSpells[name];
    if (watch.counting)
    {
        ++watch.casts;
        ++watch.bySpell[name];
    }
}

void FP::NoteCombat(Player* player, bool entered)
{
    if (!player)
        return;
    if (!entered)
    {
        ClearPositionalGuard(player->GetGUID());
        ClearActiveHeal(player->GetGUID());
    }
    if (!WatchCount())
        return;
    std::string line;
    {
        std::lock_guard<std::mutex> guard(WatchLock());
        auto it = Watches().find(player->GetGUID().GetRawValue());
        if (it == Watches().end())
            return;
        Watch& watch = it->second;
        if (entered)
        {
            watch.fightStart = getMSTime();
            watch.fightCasts = 0;
            watch.fightSpells.clear();
            return;
        }
        if (!watch.fightStart)
            return;
        uint32 const ms = getMSTimeDiff(watch.fightStart, getMSTime());
        watch.fightStart = 0;
        if (watch.counting)
        {
            ++watch.fights;
            watch.fightMs += ms;
        }
        if (!watch.profile.empty())
        {
            std::vector<std::pair<std::string, uint32>> spells(watch.fightSpells.begin(), watch.fightSpells.end());
            std::sort(spells.begin(), spells.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
            std::string casts;
            for (auto const& [name, count] : spells)
                casts += Acore::StringFormat("{}{} {}", casts.empty() ? "" : ", ", name, count);
            line = Acore::StringFormat("activity: {} fought {:.0f} s by its fight profile \"{}\": {} casts{}", player->GetName(),
                ms / 1000.0, watch.profile, watch.fightCasts, casts.empty() ? std::string() : " (" + casts + ")");
        }
    }
    if (!line.empty())
        LOG_INFO(ActivityLog, "{}", line);
}

std::vector<std::string> FP::DescribeCounts(Player* player)
{
    std::lock_guard<std::mutex> guard(WatchLock());
    auto it = Watches().find(player->GetGUID().GetRawValue());
    if (it == Watches().end() || !it->second.counting)
        return { "not counted (\"stats reset\" starts it)" };
    Watch const& counts = it->second;
    std::vector<std::string> lines;
    lines.push_back(Acore::StringFormat("{} fights, {:.1f} s on average, {} casts ({:.1f} per fight)", counts.fights,
        counts.fights ? double(counts.fightMs) / counts.fights / 1000.0 : 0.0, counts.casts,
        counts.fights ? double(counts.casts) / counts.fights : 0.0));
    std::vector<std::pair<std::string, uint32>> spells(counts.bySpell.begin(), counts.bySpell.end());
    std::sort(spells.begin(), spells.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
    for (auto const& [name, count] : spells)
        lines.push_back(Acore::StringFormat("  {}: {} ({:.1f} %)", name, count, counts.casts ? 100.0 * count / counts.casts : 0.0));
    return lines;
}

namespace
{
    class GuildAdventureFightProfilePlayerScript : public PlayerScript
    {
    public:
        GuildAdventureFightProfilePlayerScript() : PlayerScript("GuildAdventureFightProfilePlayerScript", {
            PLAYERHOOK_ON_SPELL_CAST,
            PLAYERHOOK_ON_PLAYER_ENTER_COMBAT,
            PLAYERHOOK_ON_PLAYER_LEAVE_COMBAT
        }) { }

        void OnPlayerSpellCast(Player* player, Spell* spell, bool /*skipCheck*/) override { FP::NoteCast(player, spell); }
        void OnPlayerEnterCombat(Player* player, Unit* /*enemy*/) override { FP::NoteCombat(player, true); }
        void OnPlayerLeaveCombat(Player* player) override { FP::NoteCombat(player, false); }
    };
}

void AddGuildAdventureFightProfileCommandScripts();

void AddGuildAdventureFightProfileScripts()
{
    new GuildAdventureFightProfilePlayerScript();
    AddGuildAdventureFightProfileCommandScripts();
}
