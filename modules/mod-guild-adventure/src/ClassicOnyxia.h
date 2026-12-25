/*
 * ClassicOnyxia: native Level-60 40-player Onyxia's Lair (map 249) for Classic-60 Guild Adventure servers.
 *
 * Active only when GuildAdventure.ClassicOnyxia.Enable = 1 AND MaxPlayerLevel <= 60 so TBC/WotLK servers stay
 * 100% stock Level-80. Applies 40-player cap via sMapDifficultyMap, level-50+ entry via OnPlayerNotAvoidSatisfy,
 * authentic Vanilla Level-60 stats/spells (no WotLK Onyxian Lair Guards), and Classic loot (Entry 910184:
 * 2x T2 Helms, 1-2x Classic Epics, Onyxia Hide Backpack, Scale of Onyxia for real BWL Onyxia Scale Cloaks,
 * and Level-60 Head of Onyxia).
 */

#ifndef MOD_GUILD_ADVENTURE_CLASSIC_ONYXIA_H
#define MOD_GUILD_ADVENTURE_CLASSIC_ONYXIA_H

#include "Define.h"

namespace GuildAdventure
{
    constexpr uint32 ClassicOnyxiaMapId = 249;
    constexpr uint32 ClassicOnyxiaLfgId = 46;
    constexpr uint32 ClassicOnyxiaEntry = 10184;
    constexpr uint32 ClassicOnyxiaLootId = 910184;
    constexpr uint32 ClassicOnyxiaWarderLootId = 912129;
    constexpr uint32 ClassicOnyxiaWarderEntry = 12129;
    constexpr uint32 ClassicOnyxiaWhelpEntry = 11262;
    constexpr uint32 ClassicOnyxiaLairGuardEntry = 36561;

    // True when Guild Adventure is enabled, GuildAdventure.ClassicOnyxia.Enable is on, and MaxPlayerLevel <= 60.
    [[nodiscard]] bool IsClassicOnyxiaActive();
}

void AddGuildAdventureClassicOnyxiaScripts();

#endif // MOD_GUILD_ADVENTURE_CLASSIC_ONYXIA_H
