// Standalone C++20 test. No server, database or client required.
#include "../src/ThekalTactics.h"
#include <cassert>
#include <cstdio>

using Tactics = GuildAdventure::ThekalTactics;
using Member = Tactics::Member;

int main()
{
    Tactics raid;
    constexpr Member feigned { 0.001f, true, 1 };
    constexpr Member dead { 0, true, 0 };
    Tactics::Council council = {{{100, false, 120000}, {100, false, 40000}, {100, false, 40000}}};
    raid.Update(council);
    assert(!raid.finishing && raid.focus == 0);
    council[0] = { 44, false, 52800 };
    raid.Update(council);
    assert(raid.focus == 0);
    council[0] = { 35, false, 42000 };
    raid.Update(council);
    assert(raid.focus == 1);
    council[1] = { 30, false, 12000 };
    raid.Update(council);
    assert(raid.focus == 2);
    council[2] = { 35, false, 14000 };
    raid.Update(council);
    assert(raid.focus == 2 && !raid.finishing);
    council[2] = { 15, false, 6000 };
    raid.Update(council);
    assert(raid.focus == 0 && raid.Protect(council, 2));
    council[0] = { 15, false, 18000 };
    raid.Update(council);
    assert(raid.focus == 1 && raid.Protect(council, 0) && raid.Protect(council, 2));
    council[1] = { 11, false, 4400 };
    raid.Update(council);
    assert(raid.finishing && raid.focus == 0 && !raid.Protect(council, 0));
    assert(raid.Protect(council, 1) && raid.Protect(council, 2));

    // A hit changes the largest pool. Keep the chosen burn target until a heal undoes readiness.
    council[0] = { 4, false, 4800 };
    raid.Update(council);
    assert(raid.focus == 0);
    council[2] = { 55, false, 22000 };
    raid.Update(council);
    assert(!raid.finishing && raid.focus == 2 && raid.Protect(council, 0));
    council[2] = { 15, false, 6000 };
    raid.Update(council);
    assert(raid.finishing && raid.focus == 2);

    // Once a target drops, healing must not send the raid back to preparation.
    council = {{feigned, {9, false, 3600}, {15, false, 6000}}};
    raid.Update(council);
    assert(raid.finishing && raid.focus == 1 && !raid.Protect(council, 2));
    council[2] = { 50, false, 20000 };
    raid.Update(council);
    assert(raid.finishing && raid.focus == 1);
    council[1] = dead;
    raid.Update(council);
    assert(raid.focus == 2);
    council[2] = dead;
    raid.Update(council);
    raid.Update(council);
    assert(raid.focus == Tactics::NoTarget);

    // On a staggered revival take another look at the survivors. Reset after a full resurrection.
    council = {{feigned, {100, false, 40000}, {9, false, 3600}}};
    raid.Update(council);
    assert(raid.finishing && raid.focus == 2);
    council[0] = { 100, false, 120000 };
    raid.Update(council);
    assert(!raid.finishing && raid.downMask == 0 && raid.focus == 0);

    // All possible first falls and simultaneous deaths, including an unexpected early fall.
    for (unsigned mask = 0; mask < (1u << Tactics::Count); ++mask)
    {
        Tactics early;
        council = {{{50, false, 60000}, {80, false, 32000}, {65, false, 26000}}};
        early.Update(council);
        assert(!early.finishing && early.focus == 1);
        for (std::size_t i = 0; i < council.size(); ++i)
            if (mask & (1u << i))
                council[i] = i == 0 ? feigned : dead;
        early.Update(council);
        assert(early.downMask == mask && early.finishing == (mask != 0));
        if (mask == 7)
            assert(early.focus == Tactics::NoTarget);
        else
        {
            assert(early.focus < Tactics::Count && !council[early.focus].down);
            for (Member const& other : council)
                assert(!mask || other.down || other.health >= council[early.focus].health);
        }
    }
    std::puts("Thekal tactics passed");
}
