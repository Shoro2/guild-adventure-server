#include "../src/RaidPatrol.h"

using namespace GuildAdventure;

// 262: Lyraen reached the turn while the last Overseer was still up.
static_assert(LabRampPatrol.Blocks({-7440, -953}, {-7421, -963}, 26));
static_assert(LabRampPatrol.Blocks({-7435, -940}, {-7423, -951}, 26));
static_assert(!LabRampPatrol.Blocks({-7421, -963}, {-7445, -939}, 26));
static_assert(!LabRampPatrol.Blocks({-7465, -920}, {-7444, -937}, 26));

// BWL 245. Aldric's destination looked clear at 3177 s. The patrol reached him at 3186 s.
static_assert(LabEastPatrol.Blocks({-7437, -926}, {-7429, -923}, 18));
static_assert(!LabEastPatrol.Blocks({-7429, -923}, {-7449, -949}, 18));
static_assert(!LabEastPatrol.Blocks({-7464, -920}, {-7454, -929}, 18));
static_assert(LabNorthPatrol.Blocks({-7464, -920}, {-7470, -900}, 18));
// 292. The follow route from the bend at 459.6 yd turned north
// before the mage joined combat. His elemental drew the patrol.
static_assert(LabNorthPatrol.Blocks({-7485.8f, -917.1f}, {-7482.2f, -905.2f}, 19));
static_assert(!LabNorthPatrol.Blocks({-7482.2f, -905.2f}, {-7485.8f, -917.1f}, 19));
static_assert(!LabNorthPatrol.Blocks({-7483, -921}, {-7460, -925}, 19));
static_assert(NearLabNorthPatrol(-7482.2f, -905.2f, 464.7f));
static_assert(!NearLabNorthPatrol(-7482.2f, -905.2f, 449.2f));
static_assert(!NearLabNorthPatrol(-7460, -925, 465));
// BWL 247. Pipwick tried the same blocked eastern exit before Cleave.
static_assert(LabEastPatrol.Blocks({-7449, -920}, {-7434, -921}, 18));
static_assert(!LabEastPatrol.Blocks({-7449, -920}, {-7458, -938}, 18));
static_assert(!LabNorthPatrol.Blocks({-7449, -920}, {-7458, -938}, 18));
constexpr RaidPatrol lane{{-10, 0}, {10, 0}};
static_assert(lane.Blocks({0, -10}, {0, 10}, 2));
static_assert(lane.Blocks({11, -10}, {11, 10}, 2));
static_assert(lane.Blocks({15, 0}, {-15, 0}, 2));
static_assert(!lane.Blocks({13, -10}, {13, 10}, 2));
static_assert(!lane.Blocks({0, 1}, {0, 5}, 2));
static_assert(lane.Blocks({0, 1}, {0, -5}, 2));
static_assert(!lane.Blocks({0, 1}, {2, 1}, 2));
static_assert(!lane.Blocks({-4, 3}, {4, 3}, 2));
