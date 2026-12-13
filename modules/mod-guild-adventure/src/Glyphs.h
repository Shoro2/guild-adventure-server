/*
 * GlyphService: authentic, zero-cheat bot glyph progression under Classic Cap 60 (SKILL_INSCRIPTION <= 300).
 *
 * Full authentic loop:
 *   1. Scribes automate Minor Inscription Research (61288) on its real 20h cooldown (1x Moonglow Ink + 2x Light
 *      Parchment, guarded by reqSkillValue <= pureSkill to avoid AC's HasDiscoveredAllSpells >300 trap) so Classic
 *      Minor Glyphs are genuinely discovered.
 *   2. Scribes craft missing/upgradeable Classic-60 spec glyphs (major & minor) for online guild members into the
 *      Guild Storage via CraftService (milling herbs -> crafting inks -> buying parchment -> real casts).
 *   3. Bots draw glyphs from Guild Storage (above reserve) when quiet out of combat and apply them via a real
 *      5-second SPELL_EFFECT_APPLY_GLYPH cast with m_CastItem + m_glyphIndex (consuming the item and persisting to
 *      character_glyphs for the bot's active spec, natively supporting Dual Spec / Dungeon Roles).
 *
 * Cap-60 slot unlocks (GlyphSlot.dbc):
 *   Slot 0: Major #1 (level 15)    Slot 1: Minor #1 (level 15)
 *   Slot 3: Major #2 (level 30)    Slot 2: Minor #2 (level 50)
 *   Slots 4 & 5 stay locked (levels 70 / 80).
 *
 * World thread only.
 */

#ifndef MOD_GUILD_ADVENTURE_GLYPHS_H
#define MOD_GUILD_ADVENTURE_GLYPHS_H

#include "Define.h"
#include "ObjectGuid.h"
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

class Player;

namespace GuildAdventure
{
    struct GlyphInfo
    {
        uint32 entry = 0;          // item_template.entry
        uint8 classId = 0;         // item_template.subclass (Classes)
        uint8 reqLevel = 0;        // item_template.RequiredLevel
        uint32 applySpell = 0;     // item_template.spellid_1 (SPELL_EFFECT_APPLY_GLYPH)
        uint32 glyphId = 0;        // GlyphProperties.dbc id
        uint32 auraSpellId = 0;    // GlyphProperties.dbc SpellId
        bool isMinor = false;      // GlyphProperties.dbc TypeFlags == 1
        uint32 craftSpell = 0;     // Inscription recipe spell id (0 if unknown/unlisted)
    };
}

class GlyphService
{
public:
    static GlyphService& Instance();

    // Startup (world thread): indexes ITEM_CLASS_GLYPH items, Inscription craft spells, and 61288 minor discoveries.
    void Load();

    // Lookup helpers
    GuildAdventure::GlyphInfo const* FindByEntry(uint32 itemEntry) const;
    GuildAdventure::GlyphInfo const* FindByGlyphId(uint32 glyphId) const;

    // Exact Cap-60 unlocked slots for a character's level (ordered Major1, Minor1, Major2, Minor2).
    static std::vector<uint8> UnlockedSlots(uint8 level);
    static bool IsMinorSlot(uint8 slot);
    static uint8 SlotMinLevel(uint8 slot);

    // Curated Classic-60 craftable glyph priority list (item entries, highest priority first).
    static std::vector<uint32> const& SpecPriority(uint8 classId, uint8 tab, uint8 variant, bool isMinor);

    // Scribe: runs Minor Inscription Research (61288) on its 20h CD when undiscovered <=skill minor glyphs remain.
    // Returns true if a craft (research or ink) was started (or is available when !start).
    bool MinorResearch(Player* scribe, std::string& text, uint32& needBuyItem, bool start);

    // Scribe: crafts the highest-priority missing/upgradeable glyph for online guild members into Guild Storage.
    // Auto-mills herbs / crafts missing ink first if available, or sets needBuyItem for missing parchment.
    bool CraftForGuild(Player* scribe, std::vector<Player*> const& members, std::string& text, uint32& needBuyItem, bool start);

    // Wearer: withdraws 1 upgrade glyph from Guild Storage and queues a real 5s SPELL_EFFECT_APPLY_GLYPH cast.
    bool UseStoredGlyph(Player* bot, std::string& text);

    // Multi-tick runner for active glyph-apply casts (parallel to Professions::StepEnchanting).
    bool StepApplying(Player* bot);
    bool IsApplying(ObjectGuid character) const { return _applying.count(character) != 0; }
    std::string DescribeApplying(ObjectGuid character) const;
    void Forget(ObjectGuid character);

private:
    GlyphService() = default;

    struct ApplyJob
    {
        uint32 entry = 0;
        uint32 applySpell = 0;
        uint32 glyphId = 0;
        ObjectGuid itemGuid;
        uint8 slot = 0;
        uint8 specIndex = 0;
        uint8 left = 1;
        uint8 movingTries = 0;
        uint32 nextAt = 0;
        std::string text;
    };

    struct MinorDiscovery
    {
        uint32 spellId = 0;
        uint32 reqSkill = 0;
    };

    int32 PriorityRank(uint8 classId, uint8 tab, uint8 variant, bool isMinor, uint32 glyphId) const;
    int32 PriorityRankByEntry(uint8 classId, uint8 tab, uint8 variant, bool isMinor, uint32 itemEntry) const;
    bool EnsureRecipeMaterials(Player* scribe, uint32 owner, uint32 recipeSpell, uint32& matSpellOut, uint32& needBuyItem) const;

    std::unordered_map<uint32, GuildAdventure::GlyphInfo> _byEntry;
    std::unordered_map<uint32, uint32> _entryByGlyphId; // glyphId -> item entry
    std::vector<MinorDiscovery> _minorDiscoveries;      // skill_discovery_template WHERE reqSpell = 61288
    std::unordered_map<ObjectGuid, ApplyJob> _applying;
    // Anti-duplicate craft claim: glyph item entry -> (scribe guid, expiresAtMs)
    std::unordered_map<uint32, std::pair<ObjectGuid, uint32>> _craftClaims;
};

#define sGlyphs GlyphService::Instance()

#endif
