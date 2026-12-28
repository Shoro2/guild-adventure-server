// Compile with cl /std:c++20 /EHsc /W4 /WX /c tests\test_gear_ranking.cpp
#include "../src/GearRanking.h"

using namespace GuildAdventure::GearRanking;

constexpr Rank Piece(float score, float worn, std::uint32_t itemLevel, bool planned = false, std::uint32_t item = 1)
{
    return { planned, Gain(score, worn), score, itemLevel, item, 1 };
}

// Better stats go before a higher item level.
static_assert(Before(Piece(86, 58, 45), Piece(71, 58, 61)) && !Before(Piece(71, 58, 61), Piece(86, 58, 45)));
// The share counts, not the difference: a bracer that is twice as good before a weapon that is a tenth better.
static_assert(Before(Piece(40, 20, 50), Piece(530, 485, 60)));
// A bare place gains most; of two pieces for it the better one comes first, whatever their item levels.
static_assert(Before(Piece(5, 0, 20), Piece(900, 300, 60)));
static_assert(Before(Piece(50, 0, 40), Piece(30, 0, 60)));
// A planned piece before everything, also one whose stats say little (a trinket with a proc).
static_assert(Before(Piece(0, 40, 55, true), Piece(900, 0, 60)));
// Of two planned pieces the greater gain.
static_assert(Before(Piece(90, 45, 60, true), Piece(50, 45, 60, true)));
// No gain for what is worse or worth nothing, no gain out of a negative score.
static_assert(Gain(10, 20) == 0.0f && Gain(0, 0) == 0.0f && Gain(-3, 0) == 0.0f && Gain(5, 0) == BarePlace);
// The item level, then the item, settle a draw: one of the two always comes first.
static_assert(Before(Piece(0, 0, 50), Piece(0, 0, 40)));
static_assert(Before(Piece(0, 0, 40, false, 1), Piece(0, 0, 40, false, 2)) && !Before(Piece(0, 0, 40, false, 2), Piece(0, 0, 40, false, 1)));
static_assert(!Before(Piece(1, 0, 1), Piece(1, 0, 1)));
