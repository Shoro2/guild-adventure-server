/*
 * GlyphService implementation + chat commands:
 *   .ga glyphs [character]
 *   .ga admin glyph apply <character>
 *   .ga admin glyph craft <scribe>
 */

#include "Glyphs.h"
#include "BotDriver.h"
#include "BotSettings.h"
#include "Chat.h"
#include "CommandScript.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "DungeonRoles.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureMgr.h"
#include "GuildAdventureUtil.h"
#include "GuildBotHolder.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Professions.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StatWeights.h"
#include "Storage/CraftService.h"
#include "Storage/StorageService.h"
#include "StringFormat.h"
#include "Timer.h"
#include <algorithm>
#include <array>

using namespace Acore::ChatCommands;
using namespace GuildAdventure;

namespace
{
    constexpr char const* ActivityLogName = "module.ga.activity";
    constexpr uint32 SpellMinorInscriptionResearch = 61288;
    constexpr uint32 CraftClaimMs = 3 * MINUTE * IN_MILLISECONDS;

    // Classic vendor parchments (Light, Common, Heavy, Resilient) used by Inscription <= 300.
    bool IsVendorParchment(uint32 itemEntry)
    {
        return itemEntry == 39354 || itemEntry == 10648 || itemEntry == 39501 || itemEntry == 39502;
    }

    // Slot metadata matching AzerothCore GlyphSlot.dbc & Player::InitGlyphsForLevel:
    //   Slot 0 = Major #1 (L15), Slot 1 = Minor #1 (L15), Slot 3 = Major #2 (L30), Slot 2 = Minor #2 (L50).
    //   Slots 4 (L70) and 5 (L80) remain locked under Classic Cap 60.
    constexpr std::array<uint8, 4> Cap60SlotOrder = { 0, 1, 3, 2 };

    uint32 SpecGlyphKey(uint8 classId, uint8 tab, uint8 variant, bool isMinor)
    {
        return (uint32(classId) << 16) | (uint32(tab) << 8) | (uint32(variant) << 1) | (isMinor ? 1u : 0u);
    }

    // Curated Classic-60 craftable glyph priority lists (100% verified against GA_world + Spell.dbc + GlyphProperties.dbc
    // + trainer_spell 119 <= 300 + skill_discovery_template 61288 <= 300 + Classic herbs/inks only).
    // Earlier entries have higher priority; lower-level entries act as automatic stepping stones for L15/L30 slots.
    std::unordered_map<uint32, std::vector<uint32>> BuildSpecPriorities()
    {
        std::unordered_map<uint32, std::vector<uint32>> m;
        auto put = [&](uint8 cls, uint8 tab, uint8 var, std::vector<uint32> major, std::vector<uint32> minor)
        {
            m[SpecGlyphKey(cls, tab, var, false)] = std::move(major);
            m[SpecGlyphKey(cls, tab, var, true)] = std::move(minor);
        };

        // Warrior (1): 0 Arms, 1 Fury, 2 Protection
        put(CLASS_WARRIOR, 0, 0, { 43423, 43416, 43422, 43418, 43413 }, { 43395, 43396, 43397, 43399 });
        put(CLASS_WARRIOR, 1, 0, { 43418, 43414, 43416, 43423, 43413 }, { 43395, 43396, 43397, 43399 });
        put(CLASS_WARRIOR, 2, 0, { 43424, 43427, 43414, 43418, 43413 }, { 43399, 43396, 43395, 43397 });

        // Paladin (2): 0 Holy, 1 Protection, 2 Retribution
        put(CLASS_PALADIN, 0, 0, { 41106, 41108, 41104, 41092, 41096 }, { 43366, 43367, 43365, 43369 });
        put(CLASS_PALADIN, 1, 0, { 41100, 41099, 41092, 41096, 41108 }, { 43365, 43367, 43369, 43340 });
        put(CLASS_PALADIN, 2, 0, { 41092, 41098, 41103, 41099, 41095 }, { 43340, 43365, 43368, 43367 });

        // Hunter (3): 0 Beast Mastery, 1 Marksmanship, 2 Survival
        put(CLASS_HUNTER, 0, 0, { 42912, 42900, 42898, 42907, 42910 }, { 43350, 43338, 43351, 43355 });
        put(CLASS_HUNTER, 1, 0, { 42912, 42897, 42898, 42910, 42907 }, { 43351, 43350, 43338, 43355 });
        put(CLASS_HUNTER, 2, 0, { 42912, 42910, 42898, 42907, 42904 }, { 43351, 43350, 43338, 43355 });

        // Rogue (4): 0 Assassination, 1 Combat, 2 Subtlety
        put(CLASS_ROGUE, 0, 0, { 45768, 42973, 42961, 42964, 42972 }, { 43380, 43379, 43378, 43376 });
        put(CLASS_ROGUE, 1, 0, { 42972, 42973, 42961, 42960, 42974 }, { 43380, 43379, 43378, 43376 });
        put(CLASS_ROGUE, 2, 0, { 42956, 42973, 42961, 42972, 42964 }, { 43380, 43379, 43378, 43376 });

        // Priest (5): 0 Discipline, 1 Holy, 2 Shadow
        put(CLASS_PRIEST, 0, 0, { 42408, 42400, 45760, 42397, 42402 }, { 43371, 43342, 43372, 43370 });
        put(CLASS_PRIEST, 1, 0, { 42411, 42400, 42397, 42408, 42399 }, { 43371, 43342, 43372, 43370 });
        put(CLASS_PRIEST, 2, 0, { 42415, 42402, 42408, 42398, 42416 }, { 43371, 43342, 43372, 43370 });

        // Death Knight (6): 0 Blood DPS, 0/1 Blood Tank, 1 Frost, 2 Unholy
        // (DK has 6 Classic-ink Majors; all 4 <=300 DK Minors require TBC Ethereal Ink 43124, so Minors stay empty at Classic Cap 60.)
        put(CLASS_DEATH_KNIGHT, 0, 0, { 45804, 45805, 43546, 43541 }, {});
        put(CLASS_DEATH_KNIGHT, 0, 1, { 45805, 43546, 45804, 43541 }, {});
        put(CLASS_DEATH_KNIGHT, 1, 0, { 43543, 43546, 45805, 45804 }, {});
        put(CLASS_DEATH_KNIGHT, 2, 0, { 45804, 45805, 43536, 43546 }, {});

        // Shaman (7): 0 Elemental, 1 Enhancement, 2 Restoration
        put(CLASS_SHAMAN, 0, 0, { 41536, 41531, 45776, 41532, 41530 }, { 43386, 43385, 43725, 43381 });
        put(CLASS_SHAMAN, 1, 0, { 41537, 41540, 41531, 41532, 41530 }, { 43725, 43386, 43385, 43381 });
        put(CLASS_SHAMAN, 2, 0, { 41535, 45775, 41541, 41533 },        { 43386, 43385, 43725, 43381 });

        // Mage (8): 0 Arcane, 1 Fire, 2 Frost
        put(CLASS_MAGE, 0, 0, { 42735, 42750, 42738, 42734, 42743 }, { 43339, 43359, 43357, 43360 });
        put(CLASS_MAGE, 1, 0, { 42747, 42750, 42738, 42744, 42737 }, { 43339, 43357, 43360, 43359 });
        put(CLASS_MAGE, 2, 0, { 42746, 42743, 42738, 42744, 42750, 42741 }, { 43339, 43359, 43360, 43357 });

        // Warlock (9): 0 Affliction, 1 Demonology, 2 Destruction
        put(CLASS_WARLOCK, 0, 0, { 42455, 42467, 42462, 42473, 42461 }, { 43390, 43389, 43391, 43393 });
        put(CLASS_WARLOCK, 1, 0, { 42467, 42455, 42473, 42461, 42465 }, { 43390, 43389, 43391, 43393 });
        put(CLASS_WARLOCK, 2, 0, { 42465, 42467, 42468, 42455, 42462 }, { 43390, 43389, 43391, 43393 });

        // Druid (11): 0 Balance, 1/0 Feral DPS, 1/1 Feral Tank, 2 Restoration
        put(CLASS_DRUID, 0, 0, { 40922, 40916, 40919, 40923, 40909 }, { 43335, 43332, 43331, 43674 });
        put(CLASS_DRUID, 1, 0, { 40901, 40902, 48720, 40897, 40909 }, { 43674, 43335, 43332, 43331 });
        put(CLASS_DRUID, 1, 1, { 40897, 40909, 40902, 48720 },        { 43334, 43332, 43335, 43674 });
        put(CLASS_DRUID, 2, 0, { 40913, 40914, 40909, 40923 },        { 43335, 43331, 43332, 43674 });

        return m;
    }

    // Role -> (tab, variant) for Spec 1 dungeon role when inspecting from Spec 0.
    bool DungeonRoleSpec(uint8 cls, DungeonRole role, uint8& tab, uint8& variant)
    {
        variant = 0;
        if (role == DungeonRole::Tank)
        {
            switch (cls)
            {
                case CLASS_WARRIOR: tab = 2; return true;
                case CLASS_PALADIN: tab = 1; return true;
                case CLASS_DEATH_KNIGHT: tab = 0; variant = 1; return true;
                case CLASS_DRUID: tab = 1; variant = 1; return true;
                default: return false;
            }
        }
        if (role == DungeonRole::Healer)
        {
            switch (cls)
            {
                case CLASS_PALADIN: tab = 0; return true;
                case CLASS_PRIEST: tab = 1; return true;
                case CLASS_SHAMAN: tab = 2; return true;
                case CLASS_DRUID: tab = 2; return true;
                default: return false;
            }
        }
        return false;
    }

    bool HasGlyphEquipped(Player const* bot, uint32 glyphId)
    {
        if (!bot || !glyphId)
            return false;
        for (uint8 s = 0; s < MAX_GLYPH_SLOT_INDEX; ++s)
            if (bot->GetGlyph(s) == glyphId)
                return true;
        return false;
    }

    char const* SlotLabel(uint8 slot)
    {
        switch (slot)
        {
            case 0: return "Major #1";
            case 1: return "Minor #1";
            case 2: return "Minor #2";
            case 3: return "Major #2";
            case 4: return "Minor #3";
            case 5: return "Major #3";
            default: return "?";
        }
    }
}

GlyphService& GlyphService::Instance()
{
    static GlyphService instance;
    return instance;
}

void GlyphService::Load()
{
    _byEntry.clear();
    _entryByGlyphId.clear();
    _minorDiscoveries.clear();

    // 1. Index all valid ITEM_CLASS_GLYPH items from ItemTemplate + SpellInfo + GlyphProperties.dbc.
    for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
    {
        if (proto.Class != ITEM_CLASS_GLYPH || !proto.SubClass || proto.SubClass >= MAX_CLASSES)
            continue;
        uint32 const applySpell = proto.Spells[0].SpellId;
        SpellInfo const* sp = applySpell ? sSpellMgr->GetSpellInfo(applySpell) : nullptr;
        if (!sp)
            continue;
        uint32 glyphId = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (sp->Effects[i].Effect == SPELL_EFFECT_APPLY_GLYPH && sp->Effects[i].MiscValue > 0)
            {
                glyphId = uint32(sp->Effects[i].MiscValue);
                break;
            }
        GlyphPropertiesEntry const* gp = glyphId ? sGlyphPropertiesStore.LookupEntry(glyphId) : nullptr;
        if (!gp || !gp->SpellId)
            continue;
        GlyphInfo info;
        info.entry = entry;
        info.classId = uint8(proto.SubClass);
        info.reqLevel = uint8(proto.RequiredLevel);
        info.applySpell = applySpell;
        info.glyphId = glyphId;
        info.auraSpellId = gp->SpellId;
        info.isMinor = (gp->TypeFlags & 1u) != 0; // GlyphProperties.dbc TypeFlags: 0 = Major, 1 = Minor
        _byEntry[entry] = info;
        _entryByGlyphId[glyphId] = entry;
    }

    // 2. Link Inscription crafting spells (SKILL_INSCRIPTION -> SPELL_EFFECT_CREATE_ITEM -> glyph entry).
    uint32 linkedRecipes = 0;
    for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
    {
        SkillLineAbilityEntry const* sla = sSkillLineAbilityStore.LookupEntry(i);
        if (!sla || sla->SkillLine != SKILL_INSCRIPTION)
            continue;
        SpellInfo const* sp = sSpellMgr->GetSpellInfo(sla->Spell);
        if (!sp)
            continue;
        for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
        {
            if (sp->Effects[e].Effect == SPELL_EFFECT_CREATE_ITEM && sp->Effects[e].ItemType)
            {
                auto it = _byEntry.find(sp->Effects[e].ItemType);
                if (it != _byEntry.end() && !it->second.craftSpell)
                {
                    it->second.craftSpell = sp->Id;
                    ++linkedRecipes;
                }
            }
        }
    }

    // 3. Index Minor Inscription Research (61288) discovery table so we strictly filter by reqSkillValue <= pureSkill.
    if (QueryResult res = WorldDatabase.Query(
        "SELECT spellId, reqSkillValue FROM skill_discovery_template WHERE reqSpell = 61288"))
    {
        do
        {
            Field* f = res->Fetch();
            _minorDiscoveries.push_back({ f[0].Get<uint32>(), f[1].Get<uint32>() });
        } while (res->NextRow());
    }

    LOG_INFO("module", "mod-guild-adventure: glyphs: indexed {} glyphs ({} craft recipes), {} Minor Inscription Research discoveries",
        _byEntry.size(), linkedRecipes, _minorDiscoveries.size());
}

GlyphInfo const* GlyphService::FindByEntry(uint32 itemEntry) const
{
    auto it = _byEntry.find(itemEntry);
    return it == _byEntry.end() ? nullptr : &it->second;
}

GlyphInfo const* GlyphService::FindByGlyphId(uint32 glyphId) const
{
    auto it = _entryByGlyphId.find(glyphId);
    return it == _entryByGlyphId.end() ? nullptr : FindByEntry(it->second);
}

bool GlyphService::IsMinorSlot(uint8 slot)
{
    return slot == 1 || slot == 2 || slot == 4;
}

uint8 GlyphService::SlotMinLevel(uint8 slot)
{
    switch (slot)
    {
        case 0: return 15; // Major #1
        case 1: return 15; // Minor #1
        case 3: return 30; // Major #2
        case 2: return 50; // Minor #2
        case 4: return 70; // Minor #3 (locked at Cap 60)
        case 5: return 80; // Major #3 (locked at Cap 60)
        default: return 255;
    }
}

std::vector<uint8> GlyphService::UnlockedSlots(uint8 level)
{
    std::vector<uint8> slots;
    for (uint8 slot : Cap60SlotOrder)
        if (level >= SlotMinLevel(slot))
            slots.push_back(slot);
    return slots;
}

std::vector<uint32> const& GlyphService::SpecPriority(uint8 classId, uint8 tab, uint8 variant, bool isMinor)
{
    static std::unordered_map<uint32, std::vector<uint32>> const table = BuildSpecPriorities();
    static std::vector<uint32> const empty;
    auto it = table.find(SpecGlyphKey(classId, tab, variant, isMinor));
    if (it != table.end())
        return it->second;
    if (variant)
    {
        it = table.find(SpecGlyphKey(classId, tab, 0, isMinor));
        if (it != table.end())
            return it->second;
    }
    return empty;
}

int32 GlyphService::PriorityRankByEntry(uint8 classId, uint8 tab, uint8 variant, bool isMinor, uint32 itemEntry) const
{
    if (!itemEntry)
        return 10000; // empty slot
    std::vector<uint32> const& list = SpecPriority(classId, tab, variant, isMinor);
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i] == itemEntry)
            return int32(i);
    // Valid class glyph not on the curated list: better than empty (10000), worse than any curated glyph.
    GlyphInfo const* info = FindByEntry(itemEntry);
    if (info && info->classId == classId && info->isMinor == isMinor)
        return 5000;
    return 9000;
}

int32 GlyphService::PriorityRank(uint8 classId, uint8 tab, uint8 variant, bool isMinor, uint32 glyphId) const
{
    if (!glyphId)
        return 10000;
    auto it = _entryByGlyphId.find(glyphId);
    if (it == _entryByGlyphId.end())
        return 5000;
    return PriorityRankByEntry(classId, tab, variant, isMinor, it->second);
}

// Checks whether a scribe can craft `recipeSpell` now, or produce its missing ink (milling herbs if needed),
// or needs to buy a vendor parchment. Zero cheats: every reagent is authentically milled/crafted/bought.
bool GlyphService::EnsureRecipeMaterials(Player* scribe, uint32 owner, uint32 recipeSpell, uint32& matSpellOut,
    uint32& needBuyItem) const
{
    matSpellOut = 0;
    needBuyItem = 0;
    SpellInfo const* recipe = sSpellMgr->GetSpellInfo(recipeSpell);
    if (!scribe || !recipe)
        return false;
    if (CraftService::CraftableCount(scribe, recipe) >= 1)
        return true;

    // Inspect missing reagents: parchment -> vendor buy; ink -> craft from pigments (mill herbs first if needed).
    for (uint8 i = 0; i < MAX_SPELL_REAGENTS; ++i)
    {
        if (recipe->Reagent[i] <= 0 || !recipe->ReagentCount[i])
            continue;
        uint32 const reagent = uint32(recipe->Reagent[i]);
        uint32 const need = recipe->ReagentCount[i];
        uint32 have = scribe->GetItemCount(reagent);
        if (owner && GuildAdventure::GetSettings().storageReagents)
            have += sStorageService.GetAmount(owner, reagent, 0);
        if (have >= need)
            continue;

        if (IsVendorParchment(reagent))
        {
            if (!needBuyItem)
                needBuyItem = reagent;
            return false;
        }

        // Try crafting this reagent (e.g., an Inscription Ink) if the scribe knows its recipe.
        for (uint32 inkRecipeId : sProfessions.RecipesFor(reagent))
        {
            if (!scribe->HasSpell(inkRecipeId))
                continue;
            SpellInfo const* inkRecipe = sSpellMgr->GetSpellInfo(inkRecipeId);
            if (!inkRecipe)
                continue;
            if (CraftService::CraftableCount(scribe, inkRecipe) >= 1)
            {
                matSpellOut = inkRecipeId;
                return false;
            }
            // If the ink lacks pigment, mill Classic herbs from Guild Storage authentically!
            for (uint8 r = 0; r < MAX_SPELL_REAGENTS; ++r)
            {
                if (inkRecipe->Reagent[r] <= 0 || !inkRecipe->ReagentCount[r])
                    continue;
                uint32 const pig = uint32(inkRecipe->Reagent[r]);
                if (sProfessions.IsPigment(pig))
                {
                    uint32 const pigHave = scribe->GetItemCount(pig) + sStorageService.GetAmount(owner, pig, 0);
                    if (pigHave < inkRecipe->ReagentCount[r])
                    {
                        uint32 const milled = sProfessions.MillStored(owner, scribe, pig, inkRecipe->ReagentCount[r] - pigHave, 3);
                        if (milled && CraftService::CraftableCount(scribe, inkRecipe) >= 1)
                        {
                            matSpellOut = inkRecipeId;
                            return false;
                        }
                    }
                }
            }
        }
        return false;
    }
    return CraftService::CraftableCount(scribe, recipe) >= 1;
}

bool GlyphService::MinorResearch(Player* scribe, std::string& text, uint32& needBuyItem, bool start)
{
    needBuyItem = 0;
    if (!scribe || !scribe->IsAlive() || scribe->IsInCombat() || !scribe->HasSkill(SKILL_INSCRIPTION))
        return false;
    if (!sBotSettings.IsOn(scribe, Setting::ProfessionsGlyphs))
        return false;
    if (!scribe->HasSpell(SpellMinorInscriptionResearch) || scribe->HasSpellCooldown(SpellMinorInscriptionResearch))
        return false;
    if (sCraftService.IsCrafting(scribe->GetGUID()) || _applying.count(scribe->GetGUID()))
        return false;

    // Crucial Classic-60 guard: AC's HasDiscoveredAllSpells ignores reqSkillValue <= skill, so check explicitly!
    uint32 const pureSkill = scribe->GetPureSkillValue(SKILL_INSCRIPTION);
    bool hasUndiscovered = false;
    for (MinorDiscovery const& d : _minorDiscoveries)
    {
        if (d.reqSkill <= pureSkill && !scribe->HasSpell(d.spellId))
        {
            hasUndiscovered = true;
            break;
        }
    }
    if (!hasUndiscovered)
        return false;

    uint32 const owner = sStorageService.GetStorageOwnerOf(scribe);
    uint32 matSpell = 0;
    bool const ready = EnsureRecipeMaterials(scribe, owner, SpellMinorInscriptionResearch, matSpell, needBuyItem);
    if (!ready && !matSpell)
        return false;

    uint32 const spellToCast = ready ? SpellMinorInscriptionResearch : matSpell;
    if (!start)
    {
        text = ready ? "Minor Inscription Research" : "Moonglow Ink for Minor Inscription Research";
        return true;
    }

    std::string err, made;
    if (!sCraftService.Start(scribe, spellToCast, 1, err, made))
        return false;
    text = ready ? "Minor Inscription Research (discovering a minor glyph)" : (made + " (for Minor Inscription Research)");
    return true;
}

bool GlyphService::CraftForGuild(Player* scribe, std::vector<Player*> const& members, std::string& text, uint32& needBuyItem,
    bool start)
{
    needBuyItem = 0;
    if (!scribe || !scribe->IsAlive() || scribe->IsInCombat() || !scribe->HasSkill(SKILL_INSCRIPTION))
        return false;
    if (!sBotSettings.IsOn(scribe, Setting::ProfessionsGlyphs))
        return false;
    if (sCraftService.IsCrafting(scribe->GetGUID()) || _applying.count(scribe->GetGUID()))
        return false;

    uint32 const owner = sStorageService.GetStorageOwnerOf(scribe);
    if (!owner)
        return false;

    uint32 const now = std::max<uint32>(getMSTime(), 1);
    std::erase_if(_craftClaims, [now](auto const& c) { return static_cast<int32>(c.second.second - now) <= 0; });

    struct Demand
    {
        uint32 entry = 0;
        uint32 craftSpell = 0;
        std::string forWhom;
        int32 urgency = 0; // higher = more needed (empty slot > upgrade; higher priority rank > lower)
    };
    std::vector<Demand> demands;

    auto collectForSpec = [&](Player const* member, uint8 tab, uint8 variant, bool isCurrentSpec)
    {
        uint8 const cls = member->getClass();
        uint8 const lvl = member->GetLevel();
        for (uint8 slot : UnlockedSlots(lvl))
        {
            bool const minor = IsMinorSlot(slot);
            uint32 const currentGlyphId = isCurrentSpec ? member->GetGlyph(slot) : 0;
            int32 const currentRank = PriorityRank(cls, tab, variant, minor, currentGlyphId);

            // Find highest-priority craftable glyph for this spec that upgrades this slot and is NOT in Guild Storage yet.
            std::vector<uint32> const& prios = SpecPriority(cls, tab, variant, minor);
            for (std::size_t idx = 0; idx < prios.size(); ++idx)
            {
                if (int32(idx) >= currentRank)
                    break;
                uint32 const entry = prios[idx];
                GlyphInfo const* g = FindByEntry(entry);
                if (!g || !g->craftSpell || lvl < g->reqLevel)
                    continue;
                if (isCurrentSpec && HasGlyphEquipped(member, g->glyphId))
                    continue;
                if (!scribe->HasSpell(g->craftSpell))
                    continue;
                if (sStorageService.GetAmount(owner, entry, 0) > 0)
                    continue; // already in guild storage waiting to be socketed
                auto claim = _craftClaims.find(entry);
                if (claim != _craftClaims.end() && claim->second.first != scribe->GetGUID())
                    continue;

                int32 const urgency = (currentGlyphId == 0 ? 1000 : 500) + (minor ? 0 : 100) - int32(idx) * 10
                    - (isCurrentSpec ? 0 : 50);
                demands.push_back({ entry, g->craftSpell, member->GetName(), urgency });
                break; // only ask for the top missing glyph per slot
            }
        }
    };

    for (Player* member : members)
    {
        if (!member || !member->IsInWorld() || member->GetLevel() < 15)
            continue;
        if (!sBotSettings.IsOn(member, Setting::ProfessionsGlyphs) || !sStorageService.HasAccess(member))
            continue;
        uint8 const tab = BotDriver::SpecTab(member);
        uint8 const var = sStatWeights.VariantForBot(member);
        collectForSpec(member, tab, var, true);

        // Also stock Spec 1 dungeon role glyphs if the bot has a Tank/Healer dungeon role assigned.
        DungeonRole const role = sRoleService.GetRole(member->GetGUID());
        if (role != DungeonRole::None)
        {
            uint8 rTab = 0, rVar = 0;
            if (DungeonRoleSpec(member->getClass(), role, rTab, rVar) && (rTab != tab || rVar != var))
                collectForSpec(member, rTab, rVar, false);
        }
    }

    if (demands.empty())
        return false;

    std::sort(demands.begin(), demands.end(), [](Demand const& a, Demand const& b) { return a.urgency > b.urgency; });

    for (Demand const& d : demands)
    {
        uint32 matSpell = 0;
        uint32 buyItem = 0;
        bool const ready = EnsureRecipeMaterials(scribe, owner, d.craftSpell, matSpell, buyItem);
        if (buyItem && !needBuyItem)
            needBuyItem = buyItem;
        if (!ready && !matSpell)
            continue;

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(d.entry);
        std::string const glyphName = proto ? proto->Name1 : Acore::StringFormat("glyph #{}", d.entry);
        uint32 const spellToCast = ready ? d.craftSpell : matSpell;

        if (!start)
        {
            text = ready ? Acore::StringFormat("{} for {}", glyphName, d.forWhom)
                         : Acore::StringFormat("ink for {} ({})", glyphName, d.forWhom);
            return true;
        }

        std::string err, made;
        if (!sCraftService.Start(scribe, spellToCast, 1, err, made))
            continue;
        _craftClaims[d.entry] = { scribe->GetGUID(), now + CraftClaimMs };
        text = ready ? Acore::StringFormat("{} for {} (into guild storage)", glyphName, d.forWhom)
                     : Acore::StringFormat("{} (for {} for {})", made, glyphName, d.forWhom);
        return true;
    }
    return false;
}

bool GlyphService::UseStoredGlyph(Player* bot, std::string& text)
{
    uint32 const owner = sStorageService.GetStorageOwnerOf(bot);
    if (!owner || !bot || !bot->IsAlive() || bot->IsInCombat() || bot->GetLevel() < 15 ||
        bot->IsInFlight() || !bot->m_taxi.empty() || bot->GetTransport() ||
        bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE)
        return false;
    if (!sBotSettings.IsOn(bot, Setting::ProfessionsGlyphs))
        return false;
    if (_applying.count(bot->GetGUID()) || sCraftService.IsCrafting(bot->GetGUID()) || sProfessions.IsEnchanting(bot->GetGUID()))
        return false;

    std::vector<uint8> const slots = UnlockedSlots(bot->GetLevel());
    if (slots.empty())
        return false;

    uint8 const cls = bot->getClass();
    uint8 const tab = BotDriver::SpecTab(bot);
    uint8 const var = sStatWeights.VariantForBot(bot);

    // Collect available glyphs for this bot's class from Guild Storage (strictly above reserve via List()).
    std::vector<GlyphInfo const*> available;
    for (StorageItem const& si : sStorageService.List(owner))
    {
        if (si.itemClass != ITEM_CLASS_GLYPH || !si.amount)
            continue;
        GlyphInfo const* g = FindByEntry(si.entry);
        if (!g || g->classId != cls || bot->GetLevel() < g->reqLevel)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(g->entry);
        if (!proto || bot->CanUseItem(proto) != EQUIP_ERR_OK)
            continue;
        if (HasGlyphEquipped(bot, g->glyphId) || bot->HasAura(g->auraSpellId))
            continue;
        available.push_back(g);
    }
    if (available.empty())
        return false;

    // Pick the single highest-value upgrade across all unlocked Cap-60 slots (prefer filling empty slots first, then
    // upgrading lower-priority glyphs to higher-priority curated ones).
    GlyphInfo const* bestGlyph = nullptr;
    uint8 bestSlot = 255;
    int32 bestGain = 0;

    for (uint8 slot : slots)
    {
        bool const minor = IsMinorSlot(slot);
        uint32 const curGlyphId = bot->GetGlyph(slot);
        int32 const curRank = PriorityRank(cls, tab, var, minor, curGlyphId);
        for (GlyphInfo const* g : available)
        {
            if (g->isMinor != minor)
                continue;
            int32 const newRank = PriorityRankByEntry(cls, tab, var, minor, g->entry);
            if (newRank >= curRank)
                continue;
            int32 const gain = curRank - newRank + (minor ? 0 : 50);
            if (gain > bestGain)
            {
                bestGain = gain;
                bestGlyph = g;
                bestSlot = slot;
            }
        }
    }
    if (!bestGlyph || bestSlot >= MAX_GLYPH_SLOT_INDEX)
        return false;

    if (!bot->HasItemCount(bestGlyph->entry, 1))
    {
        std::string err;
        if (!sStorageService.Withdraw(bot, bestGlyph->entry, 0, 1, err))
            return false;
    }
    Item* glyphItem = bot->GetItemByEntry(bestGlyph->entry);
    if (!glyphItem)
        return false;

    ApplyJob job;
    job.entry = bestGlyph->entry;
    job.applySpell = bestGlyph->applySpell;
    job.glyphId = bestGlyph->glyphId;
    job.itemGuid = glyphItem->GetGUID();
    job.slot = bestSlot;
    job.specIndex = bot->GetActiveSpec();
    job.left = 1;
    job.text = Acore::StringFormat("{} ({}, spec {})", glyphItem->GetTemplate()->Name1, SlotLabel(bestSlot), uint32(job.specIndex) + 1);
    text = job.text;
    _applying[bot->GetGUID()] = job;
    return true;
}

std::string GlyphService::DescribeApplying(ObjectGuid character) const
{
    auto it = _applying.find(character);
    return it == _applying.end() ? std::string() : ("Applying glyph from guild storage: " + it->second.text);
}

void GlyphService::Forget(ObjectGuid character)
{
    _applying.erase(character);
    std::erase_if(_craftClaims, [character](auto const& c) { return c.second.first == character; });
}

bool GlyphService::StepApplying(Player* bot)
{
    auto it = _applying.find(bot->GetGUID());
    if (it == _applying.end())
        return false;
    ApplyJob& job = it->second;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (bot->IsNonMeleeSpellCast(false) || (job.nextAt && now < job.nextAt))
        return true;

    SpellInfo const* info = sSpellMgr->GetSpellInfo(job.applySpell);
    Item* glyphItem = bot->GetItemByGuid(job.itemGuid);
    char const* why = nullptr;
    if (!bot->IsAlive() || bot->IsInCombat())
        why = "a fight";
    else if (bot->IsInFlight() || !bot->m_taxi.empty() || bot->GetTransport() ||
        bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE)
        why = "in flight";
    else if (bot->GetActiveSpec() != job.specIndex)
        why = "talent spec changed";
    else if (!job.left)
        why = "done";
    else if (!info || !glyphItem)
        why = "the glyph left its bags before it was applied";
    else if (bot->CanUseItem(glyphItem->GetTemplate()) != EQUIP_ERR_OK)
        why = "cannot use glyph";

    if (!why)
    {
        if (bot->isMoving())
        {
            bot->StopMoving();
            if (sGuildBotHolder.IsAIPlayed(bot->GetGUID()))
                GuildBotHolder::ClearStaleMovingFlags(bot);
        }
        if (bot->IsMounted())
        {
            bot->Dismount();
            bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
            if (sGuildBotHolder.IsWatched(bot->GetGUID()))
            {
                job.nextAt = now + 400;
                return true;
            }
        }
        if (bot->GetShapeshiftForm() != FORM_NONE && (bot->getClass() == CLASS_DRUID || bot->GetShapeshiftForm() == FORM_GHOSTWOLF))
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);

        Spell* spell = new Spell(bot, info, TRIGGERED_NONE);
        spell->m_CastItem = glyphItem;
        spell->m_cast_count = 1;
        spell->m_glyphIndex = job.slot;
        SpellCastTargets targets;
        SpellCastResult const result = spell->prepare(&targets);
        if (result == SPELL_CAST_OK)
        {
            --job.left;
            job.nextAt = now + uint32(std::max<int32>(info->CalcCastTime(bot), 0)) + 1500;
            return true;
        }
        constexpr uint8 MaxMovingTries = 3;
        if (result == SPELL_FAILED_MOVING && job.movingTries < MaxMovingTries)
        {
            ++job.movingTries;
            bot->StopMoving();
            if (sGuildBotHolder.IsAIPlayed(bot->GetGUID()))
                GuildBotHolder::ClearStaleMovingFlags(bot);
            BotDriver::PauseAI(bot, 3 * IN_MILLISECONDS);
            job.nextAt = now + 500;
            return true;
        }
        why = "the cast failed";
        LOG_INFO(ActivityLogName, "activity: {} cannot apply {} (result {})", bot->GetName(), job.text, uint32(result));
    }

    if (bot->GetGlyph(job.slot) == job.glyphId)
    {
        LOG_INFO(ActivityLogName, "activity: {} socketed {} from guild storage", bot->GetName(), job.text);
    }
    else
    {
        std::string err;
        uint32 back = 0;
        if (Item* unused = bot->GetItemByGuid(job.itemGuid))
            back = sStorageService.DepositItem(bot, unused, err);
        LOG_INFO(ActivityLogName, "activity: {} did not apply {} ({}){}", bot->GetName(), job.text, why,
            back ? ": glyph returned to guild storage" : "");
    }
    _applying.erase(it);
    return false;
}

namespace
{
    bool GlyphsEnabled(ChatHandler* handler)
    {
        if (IsModuleEnabled())
            return true;
        handler->SendErrorMessage("Guild Adventure is disabled (GuildAdventure.Enable = 0).", false);
        return false;
    }

    AdventureGuild* GlyphGuildOf(ChatHandler* handler, PlayerIdentifier const& target)
    {
        AdventureGuild* guild = sGuildAdventureMgr.FindGuildOfMember(target.GetGUID());
        if (!guild)
            handler->SendErrorMessage(Acore::StringFormat("{} is neither a guild leader nor a guild bot.", target.GetName()), false);
        return guild;
    }
}

class GuildAdventureGlyphCommandScript : public CommandScript
{
public:
    GuildAdventureGlyphCommandScript() : CommandScript("GuildAdventureGlyphCommandScript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable glyphAdminTable =
        {
            { "apply", HandleAdminApply, SEC_ADMINISTRATOR, Console::Yes },
            { "craft", HandleAdminCraft, SEC_ADMINISTRATOR, Console::Yes },
        };
        static ChatCommandTable adminTable =
        {
            { "glyph", glyphAdminTable },
        };
        static ChatCommandTable gaTable =
        {
            { "glyphs", HandleShow, SEC_GAMEMASTER, Console::Yes },
            { "admin",  adminTable },
        };
        static ChatCommandTable commandTable =
        {
            { "ga", gaTable }
        };
        return commandTable;
    }

    static bool HandleShow(ChatHandler* handler, Optional<PlayerIdentifier> target)
    {
        if (!GlyphsEnabled(handler))
            return false;
        if (!target)
            target = PlayerIdentifier::FromTargetOrSelf(handler);
        if (!target)
        {
            handler->SendErrorMessage("Usage: .ga glyphs <character>", false);
            return false;
        }
        Player* bot = ObjectAccessor::FindConnectedPlayer(target->GetGUID());
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage(Acore::StringFormat("{} is not in the world.", target->GetName()), false);
            return false;
        }
        uint8 const cls = bot->getClass();
        uint8 const tab = BotDriver::SpecTab(bot);
        uint8 const var = sStatWeights.VariantForBot(bot);
        handler->PSendSysMessage("Glyphs for {} (level {}, spec #{}, tab {}, var {}, setting {}):",
            bot->GetName(), uint32(bot->GetLevel()), uint32(bot->GetActiveSpec()) + 1, uint32(tab), uint32(var),
            sBotSettings.IsOn(bot, Setting::ProfessionsGlyphs) ? "on" : "off");
        for (uint8 slot : Cap60SlotOrder)
        {
            bool const unlocked = bot->GetLevel() >= GlyphService::SlotMinLevel(slot);
            uint32 const gid = bot->GetGlyph(slot);
            std::string name = "(empty)";
            if (!unlocked)
                name = Acore::StringFormat("(locked until level {})", uint32(GlyphService::SlotMinLevel(slot)));
            else if (gid)
            {
                if (GlyphInfo const* info = sGlyphs.FindByGlyphId(gid))
                {
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(info->entry);
                    name = proto ? Acore::StringFormat("{} (#{})", proto->Name1, info->entry) : Acore::StringFormat("glyph #{}", gid);
                }
                else
                    name = Acore::StringFormat("glyphId {}", gid);
            }
            handler->PSendSysMessage("  slot {} ({}): {}", uint32(slot), SlotLabel(slot), name);
        }
        auto fmtList = [&](char const* title, bool minor)
        {
            std::string line;
            for (uint32 entry : GlyphService::SpecPriority(cls, tab, var, minor))
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
                line += (line.empty() ? "" : ", ") + (proto ? proto->Name1 : std::to_string(entry));
            }
            handler->PSendSysMessage("  {} targets: {}", title, line.empty() ? "(none Classic-craftable)" : line);
        };
        fmtList("Major", false);
        fmtList("Minor", true);
        return true;
    }

    static bool HandleAdminApply(ChatHandler* handler, PlayerIdentifier target)
    {
        if (!GlyphsEnabled(handler))
            return false;
        Player* bot = ObjectAccessor::FindConnectedPlayer(target.GetGUID());
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage(Acore::StringFormat("{} is not in the world.", target.GetName()), false);
            return false;
        }
        std::string text;
        if (sGlyphs.UseStoredGlyph(bot, text))
        {
            handler->PSendSysMessage("{} queued authentic glyph cast from guild storage: {}", bot->GetName(), text);
            return true;
        }
        handler->PSendSysMessage("{} has no upgrade glyph available in guild storage for its unlocked slots.", bot->GetName());
        return true;
    }

    static bool HandleAdminCraft(ChatHandler* handler, PlayerIdentifier target)
    {
        if (!GlyphsEnabled(handler))
            return false;
        AdventureGuild* guild = GlyphGuildOf(handler, target);
        if (!guild)
            return false;
        Player* scribe = ObjectAccessor::FindConnectedPlayer(target.GetGUID());
        if (!scribe || !scribe->IsInWorld())
        {
            handler->SendErrorMessage(Acore::StringFormat("{} is not in the world.", target.GetName()), false);
            return false;
        }
        std::string text;
        uint32 needBuy = 0;
        if (sGlyphs.MinorResearch(scribe, text, needBuy, true))
        {
            handler->PSendSysMessage("{} started {}", scribe->GetName(), text);
            return true;
        }
        std::vector<Player*> members;
        if (Player* ldr = ObjectAccessor::FindConnectedPlayer(guild->leader); ldr && ldr->IsInWorld())
            members.push_back(ldr);
        for (auto const& [guid, _] : guild->bots)
            if (Player* p = ObjectAccessor::FindConnectedPlayer(guid); p && p->IsInWorld())
                members.push_back(p);
        if (sGlyphs.CraftForGuild(scribe, members, text, needBuy, true))
        {
            handler->PSendSysMessage("{} started glyph craft: {}", scribe->GetName(), text);
            return true;
        }
        if (needBuy)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(needBuy);
            handler->PSendSysMessage("{} lacks vendor material: {} (#{})", scribe->GetName(),
                proto ? proto->Name1 : "?", needBuy);
            return true;
        }
        handler->PSendSysMessage("{} has no missing guild glyph to craft right now.", scribe->GetName());
        return true;
    }
};

void AddGuildAdventureGlyphScripts()
{
    new GuildAdventureGlyphCommandScript();
}
