// Standalone C++20: the start of a raid before everybody is ready, and the wait of its bosses for the latecomers.
#include "../src/RaidStart.h"
#include <cassert>
#include <cstdint>

int main()
{
    using namespace GuildAdventure;
    using State = RaidLatecomer::State;

    // 40 characters at the default of 80 percent: up to eight may come later.
    static_assert(RaidMayStart(40, 32, true, 80));
    static_assert(!RaidMayStart(40, 31, true, 80));
    // Never without the leader, a tank or a healer.
    static_assert(!RaidMayStart(40, 39, false, 80));
    // Everybody ready is the usual start, and 100 percent waits for everybody.
    static_assert(!RaidMayStart(40, 40, true, 80));
    static_assert(!RaidMayStart(40, 39, true, 100));
    // 20 characters: up to four.
    static_assert(RaidMayStart(20, 16, true, 80));
    static_assert(!RaidMayStart(20, 15, true, 80));

    constexpr std::uint32_t Minute = 60 * 1000;

    // A flight, then a rest, then in.
    RaidLatecomer flight;
    flight.since = 1000;
    assert(!flight.Update(1000 + 5 * Minute, State::Flying) && !flight.overdue);
    assert(!flight.Update(1000 + 6 * Minute, State::Recovering) && !flight.overdue);
    assert(flight.Update(1000 + 7 * Minute, State::Ready) && !flight.overdue);

    // One that does not get full goes in after three minutes.
    RaidLatecomer thirsty;
    thirsty.since = 1000;
    assert(!thirsty.Update(2000, State::Recovering));
    assert(!thirsty.Update(2000 + 3 * Minute - 1, State::Recovering));
    assert(thirsty.Update(2000 + 3 * Minute, State::Recovering));

    // The bosses wait six minutes for one in a fight; a new fight starts a new wait.
    RaidLatecomer busy;
    busy.since = 1000;
    assert(!busy.Update(2000, State::Busy));
    assert(!busy.Update(2000 + 5 * Minute, State::Flying));
    assert(!busy.Update(2000 + 6 * Minute, State::Busy) && !busy.overdue);
    assert(!busy.Update(2000 + 12 * Minute, State::Busy) && busy.overdue);
    // Overdue stays, and it still goes in.
    assert(busy.Update(2000 + 13 * Minute, State::Ready) && busy.overdue);

    // Fifteen minutes in all, whatever it does.
    RaidLatecomer late;
    late.since = 1000;
    assert(!late.Update(1000 + 15 * Minute - 1, State::Flying) && !late.overdue);
    assert(!late.Update(1000 + 15 * Minute, State::Flying) && late.overdue);
    // The clock of the server runs over.
    RaidLatecomer wrap;
    wrap.since = 0xFFFFFFF0u;
    assert(!wrap.Update(0x10u, State::Flying) && !wrap.overdue);
}
