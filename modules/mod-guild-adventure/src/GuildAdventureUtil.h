/*
 * Small helpers shared by the module's services.
 */

#ifndef MOD_GUILD_ADVENTURE_UTIL_H
#define MOD_GUILD_ADVENTURE_UTIL_H

#include "Define.h"
#include <array>
#include <cstddef>
#include <string>

class Player;

namespace GuildAdventure
{
    inline constexpr char const* ModuleVersion = "0.2.3";

    // The profession skill lines the protocol knows (docs/protocol.md section 8.7).
    inline constexpr uint16 PrimaryProfessionSkills[] = { 164, 165, 171, 182, 186, 197, 202, 333, 393, 755, 773 };
    inline constexpr uint16 SecondaryProfessionSkills[] = { 129, 185, 356 };

    // Unix seconds (server clock), the time base of the protocol and the module tables.
    uint32 Now();
    // Best non-empty string from a DBC localized string array: prefers the server's default DBC locale, then
    // LOCALE_enUS, then any populated slot (so non-enUS DBC extracts like frFR/deDE/esES/ruRU never return empty).
    char const* DbcText(char const* const* field, std::size_t count = 16, char const* fallback = "");
    template <std::size_t N>
    inline char const* DbcText(std::array<char const*, N> const& field, char const* fallback = "")
    {
        return DbcText(field.data(), N, fallback);
    }
    template <std::size_t N>
    inline char const* DbcText(char const* const (&field)[N], char const* fallback = "")
    {
        return DbcText(field, N, fallback);
    }
    // AreaTable name of a zone or area id in the server's active DBC locale, empty if unknown.
    std::string GetAreaName(uint32 areaId);
    // The professions a character has, "skillId:value:max,..." (primary ones first; the BOT record's sk).
    std::string ProfessionSkillSummary(Player const* player);
}

#endif
