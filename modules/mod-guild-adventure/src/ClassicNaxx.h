/*
 * ClassicNaxx: native Level-60 40-player Naxxramas (map 533) for Classic-60 Guild Adventure servers.
 *
 * Active only when GuildAdventure.ClassicNaxx40.Enable = 1 AND MaxPlayerLevel <= 60 so TBC/WotLK servers stay
 * 100% stock Level-80 (Dragonblight entrances/exits, WotLK stats, Tier 7 loot).
 * When active:
 *   * Restores 40-player raid cap and 7-day reset via sMapDifficultyMap
 *   * Restores Eastern Plaguelands Plaguewood entrance portal (GO 915900) and redirects Naxxramas exits from
 *     Northrend Dragonblight (map 571) back to Eastern Plaguelands (map 0)
 *   * Allows Level-55+ characters to enter map 533 via OnPlayerNotAvoidSatisfy
 *   * Scales all 15 bosses, sub-bosses, summoned adds, and trash to authentic Vanilla Level-60 40-man stats and
 *     Spell.dbc-verified spell damage while keeping AzerothCore's 15 boss scripts and mod-playerbots' RaidNaxxStrategy
 *     fully intact
 *   * Replaces Naxxramas boss, Four Horsemen Chest (GO 181366), and trash loot cleanly inside Loot::FillLoot via
 *     MiscScript::OnAfterLootTemplateProcess using non-destructive Classic loot Entries 915900..916063 (Tier 3
 *     Desecrated tokens, Wartorn scraps, Frozen Runes, Splinter of Atiesh, Corrupted Ashbringer, Sapphiron shoulder
 *     enchants, Phylactery of Kel'Thuzad, and Classic Naxx40 weapons/armor/trinkets/rings)
 */

#ifndef MOD_GUILD_ADVENTURE_CLASSIC_NAXX_H
#define MOD_GUILD_ADVENTURE_CLASSIC_NAXX_H

#include "Define.h"

namespace GuildAdventure
{
    constexpr uint32 ClassicNaxxMapId               = 533;
    constexpr uint32 ClassicNaxxLfgId               = 159;
    constexpr uint32 ClassicNaxxEntranceMap         = 0;
    constexpr float  ClassicNaxxEntranceX           = 3111.5f;
    constexpr float  ClassicNaxxEntranceY           = -3686.0f;
    constexpr float  ClassicNaxxEntranceZ           = 135.5f;
    constexpr float  ClassicNaxxEntranceO           = 3.8f;

    constexpr float  ClassicNaxxInsideX             = 3005.68f;
    constexpr float  ClassicNaxxInsideY             = -3447.77f;
    constexpr float  ClassicNaxxInsideZ             = 293.93f;
    constexpr float  ClassicNaxxInsideO             = 4.65f;

    constexpr uint32 ClassicNaxxPortalGoEntry       = 915900;
    constexpr uint32 ClassicNaxxHorsemenChestEntry  = 181366;
    constexpr uint32 ClassicNaxxHorsemenChestLootId = 916063;
    constexpr uint32 ClassicNaxxTrashLootId         = 915900;

    // True when Guild Adventure is enabled, GuildAdventure.ClassicNaxx40.Enable is on, and MaxPlayerLevel <= 60.
    [[nodiscard]] bool IsClassicNaxxActive();

    // Maps a Naxxramas creature entry (or WotLK trash loot id) to its Classic 40-man creature_loot_template entry
    // when Classic Naxxramas is active; returns defaultLootId otherwise.
    [[nodiscard]] uint32 ClassicNaxxCreatureLootId(uint32 creatureEntry, uint32 defaultLootId);

    // Maps Four Horsemen Chest (181366) to its Classic 40-man gameobject_loot_template entry (916063) when active.
    [[nodiscard]] uint32 ClassicNaxxGameObjectLootId(uint32 goEntry, uint32 defaultLootId);
}

void AddGuildAdventureClassicNaxxScripts();

#endif // MOD_GUILD_ADVENTURE_CLASSIC_NAXX_H
