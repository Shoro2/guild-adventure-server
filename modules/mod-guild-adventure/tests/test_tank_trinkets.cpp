// Compile with cl /std:c++20 /EHsc /W4 /WX /c tests\test_tank_trinkets.cpp
#include "../src/TankTrinkets.h"

using namespace GuildAdventure::TankTrinkets;

constexpr float WarriorScore(std::uint32_t item) { return Estimate(item, 2.3f, 0.0f, 2.6f); }
static_assert(WarriorScore(Gem) > WarriorScore(Badge));
static_assert(WarriorScore(Badge) > WarriorScore(UthersStrength));
static_assert(WarriorScore(UthersStrength) > WarriorScore(19141));
static_assert(WarriorScore(19141) == 0.0f && WarriorScore(21647) == 0.0f);
static_assert(Estimate(Gem, 0, 0, 0) == 0.0f);
static_assert(Estimate(Badge, 0, 0.1f, 0) > 0.0f);
static_assert(DefensiveUse(Gem) && DefensiveUse(Badge) && !DefensiveUse(UthersStrength));
static_assert(ShouldUse(Gem, 55, 2000, 1, false, false));
static_assert(!ShouldUse(Gem, 56, 2000, 1, true, false));
static_assert(!ShouldUse(Gem, 30, 1100, 1, true, false));
static_assert(!ShouldUse(Gem, 30, 2000, 0, false, false));
static_assert(!ShouldUse(Gem, 30, 2000, 2, true, true));
static_assert(ShouldUse(Badge, 80, 800, 1, true, false));
static_assert(ShouldUse(Badge, 80, 800, 2, false, false));
static_assert(!ShouldUse(Badge, 80, 800, 1, false, false));
static_assert(!ShouldUse(Badge, 86, 800, 2, true, false));
static_assert(!ShouldUse(Badge, 60, 2000, 3, true, true));
static_assert(!ShouldUse(19141, 30, 2000, 2, true, false));
