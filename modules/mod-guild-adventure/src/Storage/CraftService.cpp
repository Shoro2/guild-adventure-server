/*
 * CraftService implementation. See CraftService.h and docs/storage.md "Crafting".
 */

#include "CraftService.h"
#include "BotDriver.h"
#include "GadvProtocol.h"
#include "GuildAdventureSettings.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "Log.h"
#include "LootService.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include <algorithm>

using namespace GuildAdventure;

namespace
{
    constexpr uint32 MaxCount = 100;

    std::string ProductName(SpellInfo const* spell)
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (spell->Effects[i].Effect == SPELL_EFFECT_CREATE_ITEM || spell->Effects[i].Effect == SPELL_EFFECT_CREATE_ITEM_2)
                if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(spell->Effects[i].ItemType))
                    return proto->Name1;
        return DbcText(spell->SpellName, "the recipe");
    }
}

CraftService& CraftService::Instance()
{
    static CraftService instance;
    return instance;
}

bool CraftService::IsCraftRecipe(SpellInfo const* spell)
{
    if (!spell || (spell->GetExplicitTargetMask() & TARGET_FLAG_ITEM_MASK))
        return false;
    return spell->HasEffect(SPELL_EFFECT_CREATE_ITEM) || spell->HasEffect(SPELL_EFFECT_CREATE_ITEM_2);
}

uint32 CraftService::CraftableCount(Player* player, SpellInfo const* spell)
{
    uint32 const owner = sStorageService.GetStorageOwnerOf(player);
    uint32 count = MaxCount;
    for (uint8 i = 0; i < MAX_SPELL_REAGENTS; ++i)
    {
        if (spell->Reagent[i] <= 0 || !spell->ReagentCount[i])
            continue;
        uint32 const entry = uint32(spell->Reagent[i]);
        uint32 have = player->GetItemCount(entry);
        if (owner && GetSettings().storageReagents)
            have += sStorageService.GetAmount(owner, entry, 0);
        count = std::min(count, have / spell->ReagentCount[i]);
    }
    return count;
}

bool CraftService::Start(Player* player, uint32 spellId, uint32 count, std::string& error, std::string& text)
{
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
    if (!spell)
    {
        error = "UNKNOWN_SPELL";
        text = "No such spell.";
        return false;
    }
    if (!IsCraftRecipe(spell))
    {
        error = "NOT_A_RECIPE";
        text = "Only recipes that create an item can be crafted from the storage.";
        return false;
    }
    if (!player->HasSpell(spellId))
    {
        error = "NOT_KNOWN";
        text = Acore::StringFormat("{} does not know that recipe.", player->GetName());
        return false;
    }
    if (player->HasSpellCooldown(spellId))
    {
        error = "COOLDOWN";
        text = Acore::StringFormat("{}'s recipe is on cooldown.", player->GetName());
        return false;
    }
    if (!player->IsAlive())
    {
        error = "DEAD";
        text = Acore::StringFormat("{} is dead.", player->GetName());
        return false;
    }
    if (player->IsInFlight() || !player->m_taxi.empty() ||
        player->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE)
    {
        error = "IN_FLIGHT";
        text = Acore::StringFormat("{} is in flight.", player->GetName());
        return false;
    }
    if (sGuildBotHolder.GetPlannedPlayer(player->GetGUID()) == player &&
        (player->GetTransport() || player->IsInCombat()))
    {
        error = "BUSY";
        text = Acore::StringFormat("{} cannot stop to craft right now.", player->GetName());
        return false;
    }
    if (_jobs.count(player->GetGUID()))
    {
        error = "BUSY";
        text = Acore::StringFormat("{} is crafting already.", player->GetName());
        return false;
    }
    uint32 const craftable = CraftableCount(player, spell);
    if (!craftable)
    {
        error = "REAGENTS";
        text = "Not enough materials in the bags and the guild storage.";
        return false;
    }
    // Check bag room for crafted items up front (same check Spell::CheckItems runs, which otherwise silently fails
    // with SPELL_FAILED_DONT_REPORT (27) and can spin catch-up smelting once per second).
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = spell->Effects[i];
        if ((effect.Effect != SPELL_EFFECT_CREATE_ITEM && effect.Effect != SPELL_EFFECT_CREATE_ITEM_2) || !effect.ItemType)
            continue;
        ItemPosCountVec dest;
        if (player->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, effect.ItemType, 1) == EQUIP_ERR_OK)
            continue;
        if (sGuildBotHolder.GetPlannedPlayer(player->GetGUID()) == player)
        {
            sLootService.SweepBags(player);
            dest.clear();
            if (player->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, effect.ItemType, 1) == EQUIP_ERR_OK)
                continue;
        }
        error = "BAGS_FULL";
        text = "Not enough free bag space.";
        return false;
    }

    Job job;
    job.spellId = spellId;
    uint32 const maxForSpell = (spell->RecoveryTime > 5 * IN_MILLISECONDS || spell->CategoryRecoveryTime > 5 * IN_MILLISECONDS)
        ? 1u : std::min(craftable, MaxCount);
    job.total = std::clamp<uint32>(count, 1, maxForSpell);
    job.owner = sStorageService.GetStorageOwnerOf(player);

    // A bot stands still while it crafts; the order planner leaves it alone until the queue ends (IsCrafting).
    if (sGuildBotHolder.GetPlannedPlayer(player->GetGUID()) == player)
    {
        BotDriver::ApplyProfile(player, StrategyProfile::Hold);
        player->StopMoving();
        player->GetMotionMaster()->MoveIdle();
        GuildBotHolder::ClearStaleMovingFlags(player);
    }

    _jobs[player->GetGUID()] = job;
    text = Acore::StringFormat("{} crafts {} x {}.", player->GetName(), job.total, ProductName(spell));
    return true;
}

void CraftService::Stop(ObjectGuid character, char const* why)
{
    auto itr = _jobs.find(character);
    if (itr == _jobs.end())
        return;
    Job const job = itr->second;
    _jobs.erase(itr);
    Finish(character, job, why ? why : "stopped");
}

bool CraftService::IsCrafting(ObjectGuid character) const
{
    return _jobs.count(character) != 0;
}

std::string CraftService::Describe(ObjectGuid character) const
{
    auto itr = _jobs.find(character);
    if (itr == _jobs.end())
        return {};
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(itr->second.spellId);
    return Acore::StringFormat("Crafting {}: {} of {}", spell ? ProductName(spell) : "a recipe", itr->second.done,
        itr->second.total);
}

void CraftService::OnSpellCast(Player* player, uint32 spellId)
{
    std::lock_guard<std::mutex> lock(_castLock);
    _casts.push_back({ player->GetGUID(), spellId });
}

void CraftService::Finish(ObjectGuid character, Job const& job, std::string const& why)
{
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(job.spellId);
    std::string name;
    if (Player* player = ObjectAccessor::FindPlayer(character))
        name = player->GetName();
    std::string const message = Acore::StringFormat("{} crafted {} of {} x {}{}.", name.empty() ? "A guild character" : name,
        job.done, job.total, spell ? ProductName(spell) : "a recipe", why.empty() ? std::string() : " (" + why + ")");
    if (job.owner)
        sGadvProtocol.PushNotice(job.owner, message, job.done < job.total);
    LOG_INFO("module", "mod-guild-adventure: {}", message);
}

void CraftService::Update(uint32 /*diff*/)
{
    std::vector<std::pair<ObjectGuid, uint32>> casts;
    {
        std::lock_guard<std::mutex> lock(_castLock);
        casts.swap(_casts);
    }
    for (auto const& [guid, spellId] : casts)
    {
        auto itr = _jobs.find(guid);
        if (itr != _jobs.end() && itr->second.casting && itr->second.spellId == spellId)
        {
            ++itr->second.done;
            itr->second.casting = false;
        }
    }

    for (auto itr = _jobs.begin(); itr != _jobs.end();)
    {
        ObjectGuid const guid = itr->first;
        Job& job = itr->second;
        Player* player = ObjectAccessor::FindPlayer(guid);
        std::string why;
        bool finished = false;

        if (!player || !player->IsInWorld() || player->IsDuringRemoveFromWorld())
        {
            why = "left the world";
            finished = true;
        }
        else if (player->IsNonMeleeSpellCast(false))
        {
            ++itr;
            continue; // our cast (or another one) is running
        }
        else if (job.casting)
        {
            why = "interrupted";      // the cast ended without being cast: moved, attacked, cancelled
            finished = true;
        }
        else if (job.done >= job.total)
            finished = true;
        else if (!player->IsAlive())
        {
            why = "died";
            finished = true;
        }
        else if (player->IsInFlight() || !player->m_taxi.empty() ||
            player->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE)
        {
            why = "in flight";
            finished = true;
        }
        else
        {
            // A bot rides between its tasks (riding from level 20): crafting is refused on a mount (NOT_MOUNTED) and
            // while it still moves (MOVING): it gets off and stops first, for up to a few seconds.
            if (player->IsMounted())
            {
                player->Dismount();
                player->RemoveAurasByType(SPELL_AURA_MOUNTED);
                if (sGuildBotHolder.IsWatched(player->GetGUID()))
                {
                    // Dismounting sends SMSG_FORCE_RUN_SPEED_CHANGE to the watched client; let its
                    // CMSG_FORCE_RUN_SPEED_CHANGE_ACK arrive before casting so its in-flight MovementInfo does not
                    // overwrite m_movementInfo.flags mid-cast and cancel the craft.
                    job.dismountedAt = std::max<uint32>(getMSTime(), 1);
                    ++itr;
                    continue;
                }
            }
            if (job.dismountedAt && getMSTimeDiff(job.dismountedAt, getMSTime()) < 400)
            {
                ++itr;
                continue;
            }
            job.dismountedAt = 0;
            // AI bots may re-enter Druid form or Ghost Wolf between casts of a batch (SPELL_FAILED_NOT_SHAPESHIFT).
            if (sGuildBotHolder.IsAIPlayed(player->GetGUID()) && player->GetShapeshiftForm() != FORM_NONE &&
                (player->getClass() == CLASS_DRUID || player->GetShapeshiftForm() == FORM_GHOSTWOLF))
                player->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            if (player->isMoving() && sGuildBotHolder.IsAIPlayed(player->GetGUID()))
            {
                player->StopMoving();
                player->GetMotionMaster()->MoveIdle();
                GuildBotHolder::ClearStaleMovingFlags(player);
            }
            if (player->isMoving() && (!job.stillSince || getMSTimeDiff(job.stillSince, getMSTime()) < 5 * IN_MILLISECONDS))
            {
                if (!job.stillSince)
                    job.stillSince = getMSTime();
                player->StopMoving();
                player->GetMotionMaster()->MoveIdle();
                ++itr;
                continue;
            }
            if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(job.spellId))
            {
                if (player->HasSpellCooldown(job.spellId))
                {
                    why = job.done ? "" : "on cooldown";
                    finished = true;
                }
                else if (player->GetGlobalCooldownMgr().HasGlobalCooldown(spellInfo))
                {
                    ++itr;
                    continue;
                }
            }
            if (!finished)
            {
                SpellCastResult const result = player->CastSpell(player, job.spellId, false);
                if (result == SPELL_CAST_OK)
                    job.casting = true;
                else
                {
                    why = result == SPELL_FAILED_REAGENTS ? "out of materials" : Acore::StringFormat("cast failed ({})", uint32(result));
                    finished = true;
                }
            }
        }

        if (finished)
        {
            Job const done = job;
            itr = _jobs.erase(itr);
            Finish(guid, done, why);
        }
        else
            ++itr;
    }
}
