#pragma once

#include <cstdint>

namespace GuildAdventure::TankTrinkets
{
    constexpr std::uint32_t Gem = 19341;
    constexpr std::uint32_t Badge = 19948;
    constexpr std::uint32_t UthersStrength = 11302;

    constexpr bool DefensiveUse(std::uint32_t entry)
    {
        return entry == Gem || entry == Badge;
    }

    // Conservative estimates for effects missing from the item stat collector.
    // Use the tank's own weights. A 20 s effect is averaged over its full cooldown.
    constexpr float Estimate(std::uint32_t entry, float stamina, float armor, float defense)
    {
        switch (entry)
        {
            case Gem:   return 150.0f * stamina * (20.0f / 300.0f); // 1,500 hp, 10 hp per stamina
            case Badge: return 5.0f * (200.0f * armor + 5.0f * defense) * (20.0f / 120.0f); // half the initial stacks
            case UthersStrength: return 0.02f * 200.0f / 10.0f * stamina; // expected absorb on one eligible hit
            default: return 0.0f;
        }
    }

    constexpr bool ShouldUse(std::uint32_t entry, float healthPct, std::uint32_t missingHealth,
        unsigned attackers, bool boss, bool protectedByCooldown)
    {
        if (!attackers || !missingHealth || healthPct <= 0.0f || protectedByCooldown)
            return false;
        if (entry == Gem)
            return healthPct <= 55.0f && missingHealth >= 1200;
        return entry == Badge && healthPct <= 85.0f && (boss || attackers >= 2);
    }
}
