#pragma once

#include <cstdint>

namespace GuildAdventure::RazorgoreGate
{
    constexpr std::uint32_t Entry = 175946;
    constexpr std::uint32_t Encounter = 0;

    // Spawn 7230 faces into the egg room. Use the outward normal of the
    // door, not a world X cutoff. The suppression room is directly above.
    constexpr float Depth(float x, float y)
    {
        return (x + 7552.26f) * 0.8199f + (y + 1022.92f) * 0.5725f;
    }

    constexpr bool Outside(float x, float y, float z)
    {
        return z >= 400.0f && z <= 420.0f && Depth(x, y) > -2.0f;
    }
}
