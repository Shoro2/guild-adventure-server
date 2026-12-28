// Which piece of gear a crafter makes first (Professions::RankGear). Pure, so that a test can hold it to its order.
#pragma once
#include <cstdint>
#include <limits>

namespace GuildAdventure::GearRanking
{
    // The gain of a piece for a place that is bare, or holds nothing of any worth to the wearer.
    constexpr float BarePlace = std::numeric_limits<float>::max();

    // How much better a piece is than what its wearer has there, as a share of what it has there (0.5: half again as
    // good). A share and not a difference: a weapon's score is many times a bracer's, and would always come first.
    constexpr float Gain(float piece, float worn)
    {
        if (piece <= 0.0f || piece <= worn)
            return 0.0f;
        return worn > 0.0f ? (piece - worn) / worn : BarePlace;
    }

    struct Rank
    {
        bool planned = false;         // a fixed slot of the wearer's gear plan asks for it
        float gain = 0.0f;            // Gain
        float score = 0.0f;           // the piece's own score for the wearer
        std::uint32_t itemLevel = 0;
        std::uint32_t item = 0;       // the last two only settle a draw, so that the order never depends on a hash map
        std::uint32_t wearer = 0;
    };

    // The planned pieces first, then the greatest gain. Several pieces for the same bare place all gain "everything":
    // there the score decides, and the item level only when that is the same as well.
    constexpr bool Before(Rank const& a, Rank const& b)
    {
        if (a.planned != b.planned)
            return a.planned;
        if (a.gain != b.gain)
            return a.gain > b.gain;
        if (a.score != b.score)
            return a.score > b.score;
        if (a.itemLevel != b.itemLevel)
            return a.itemLevel > b.itemLevel;
        if (a.item != b.item)
            return a.item < b.item;
        return a.wearer < b.wearer;
    }
}
