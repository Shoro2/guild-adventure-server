/*
 * World-level hooks: config load, startup, the per-tick driver of the guild bot holder and the control swap
 * service, and shutdown.
 *
 * WorldScript::OnUpdate runs on the world thread after the sessions and the maps were updated
 * (World::Update), which is the only place the module rebinds players between sessions (invariant I5,
 * docs/take-control.md §4.3).
 */

#include "ControlSwapService.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureSettings.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "Unit.h"
#include <algorithm>
#include <cmath>

class GuildAdventureWorldScript : public WorldScript
{
public:
    GuildAdventureWorldScript() : WorldScript("GuildAdventureWorldScript", {
        WORLDHOOK_ON_AFTER_CONFIG_LOAD,
        WORLDHOOK_ON_STARTUP,
        WORLDHOOK_ON_UPDATE,
        WORLDHOOK_ON_SHUTDOWN
    }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        GuildAdventure::LoadModuleConfig();
    }

    void OnStartup() override
    {
        if (GuildAdventure::IsModuleEnabled())
        {
            LOG_INFO("module", "mod-guild-adventure: loaded (guild bot holder, take control via Path R).");
            GuildAdventure::CheckPlayerbotsSettings();
        }
        else
            LOG_INFO("module", "mod-guild-adventure: disabled (GuildAdventure.Enable = 0).");
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        // Bots that are already in the world keep being driven even if the module was disabled by a config
        // reload; only new requests are refused (commands and hooks check IsModuleEnabled).
        sGuildBotHolder.Update();
        sControlSwapService.Update();
    }

    void OnShutdown() override
    {
        // Runs after the world loop stopped and before the client sessions are kicked (worldserver Main.cpp):
        // the AI-driven bots log out through their home sessions; controlled characters log out with their
        // client sessions afterwards, as normal players.
        sControlSwapService.OnShutdown();
        sGuildBotHolder.LogoutAll();
    }
};

// Optional Vanilla balance smoothstep S-curve (P1.5, off by default when DamageMultiplier == 1.0 and HealMultiplier == 1.0).
// Scales outgoing PvE player/pet damage and healing smoothly from 1.0 at <= CurveStartLevel to the configured
// multiplier by CurveEndLevel for characters up to level 60; live-reloadable via ".reload config".
class GuildAdventureVanillaBalanceScript : public UnitScript
{
public:
    GuildAdventureVanillaBalanceScript() : UnitScript("GuildAdventureVanillaBalanceScript", true, {
        UNITHOOK_MODIFY_MELEE_DAMAGE,
        UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN,
        UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK,
        UNITHOOK_MODIFY_HEAL_RECEIVED
    }) { }

    static double LevelScaledMult(uint8 level, float endMult, uint8 startLvl, uint8 endLvl)
    {
        if (std::fabs(endMult - 1.0f) < 0.001f || level <= startLvl || level > 60)
            return 1.0;
        if (level >= endLvl || endLvl <= startLvl)
            return double(endMult);
        double const t = double(level - startLvl) / double(endLvl - startLvl);
        double const s = t * t * (3.0 - 2.0 * t); // smoothstep S-curve
        return 1.0 + (double(endMult) - 1.0) * s;
    }

    void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
    {
        GuildAdventure::Settings const& cfg = GuildAdventure::GetSettings();
        if (std::fabs(cfg.balanceDamageMult - 1.0f) < 0.001f || !target || !attacker || damage == 0 || target->IsPlayer())
            return;
        if (Player* owner = attacker->GetCharmerOrOwnerPlayerOrPlayerItself(); owner && owner->GetLevel() <= 60)
        {
            double const mult = LevelScaledMult(owner->GetLevel(), cfg.balanceDamageMult, cfg.balanceCurveStartLevel, cfg.balanceCurveEndLevel);
            damage = std::max<uint32>(1, uint32(std::llround(double(damage) * mult)));
        }
    }

    void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* /*spellInfo*/) override
    {
        GuildAdventure::Settings const& cfg = GuildAdventure::GetSettings();
        if (std::fabs(cfg.balanceDamageMult - 1.0f) < 0.001f || !target || !attacker || damage <= 0 || target->IsPlayer())
            return;
        if (Player* owner = attacker->GetCharmerOrOwnerPlayerOrPlayerItself(); owner && owner->GetLevel() <= 60)
        {
            double const mult = LevelScaledMult(owner->GetLevel(), cfg.balanceDamageMult, cfg.balanceCurveStartLevel, cfg.balanceCurveEndLevel);
            damage = std::max<int32>(1, int32(std::llround(double(damage) * mult)));
        }
    }

    void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* /*spellInfo*/) override
    {
        GuildAdventure::Settings const& cfg = GuildAdventure::GetSettings();
        if (std::fabs(cfg.balanceDamageMult - 1.0f) < 0.001f || !target || !attacker || damage == 0 || target->IsPlayer())
            return;
        if (Player* owner = attacker->GetCharmerOrOwnerPlayerOrPlayerItself(); owner && owner->GetLevel() <= 60)
        {
            double const mult = LevelScaledMult(owner->GetLevel(), cfg.balanceDamageMult, cfg.balanceCurveStartLevel, cfg.balanceCurveEndLevel);
            damage = std::max<uint32>(1, uint32(std::llround(double(damage) * mult)));
        }
    }

    void ModifyHealReceived(Unit* target, Unit* healer, uint32& heal, SpellInfo const* /*spellInfo*/) override
    {
        GuildAdventure::Settings const& cfg = GuildAdventure::GetSettings();
        if (std::fabs(cfg.balanceHealMult - 1.0f) < 0.001f || !target || !healer || heal == 0)
            return;
        if (Player* owner = healer->GetCharmerOrOwnerPlayerOrPlayerItself(); owner && owner->GetLevel() <= 60)
        {
            double const mult = LevelScaledMult(owner->GetLevel(), cfg.balanceHealMult, cfg.balanceCurveStartLevel, cfg.balanceCurveEndLevel);
            heal = std::max<uint32>(1, uint32(std::llround(double(heal) * mult)));
        }
    }
};

void AddGuildAdventureWorldScripts()
{
    new GuildAdventureWorldScript();
    new GuildAdventureVanillaBalanceScript();
}
