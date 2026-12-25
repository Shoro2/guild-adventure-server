#include "../src/GearPlanRules.h"
#include <iostream>

using namespace GuildAdventure::GearPlan;

int main()
{
    int checks = 0, failed = 0;
    auto check = [&](bool ok, char const* title)
    {
        ++checks;
        if (!ok)
        {
            ++failed;
            std::cerr << "FAIL " << title << '\n';
        }
    };
    check(Parse("", "")->Empty(), "empty restores automatic upgrades");
    for (auto bad : {"0:4,0:4","3:10","18:1","19:5","0:0","0:-1","1:2,","2:1,3","31:1","0:4294967296","0:1'","0:1:0"})
        check(!Parse(bad, ""), bad);
    for (auto bad : {"0:1:0:0","1:0:0:0","1:1:0:8","1:1:2:0","1:1:0:0,1:1:0:0","1:1:0:1,2:2:0:1",
                     "1:1:0:0,2:1:0:0,3:1:0:0,4:1:0:0,5:1:0:0","1:1:0","1:1:0:0,","1:2:0:99999999"})
        check(!Parse("", bad), bad);
    Options options;
    for (auto& slot : options)
        slot.push_back({0, 0, true, 0});
    options[0].push_back({10, 1, true, 100});
    options[0].push_back({20, 2, true, 5});
    options[2].push_back({11, 1, true, 2});
    options[4].push_back({21, 2, true, 9});
    options[5].push_back({30, 3, true, 3});
    options[9].push_back({40, 4, true, 5});
    auto pick = [&](char const* pins, char const* goals) { return Solve(Parse(pins, goals).value(), options); };
    auto best = pick("", "1:1:0:0,2:2:0:0,3:1:0:0,4:1:0:0");
    check(best && best->items[0] == 20 && best->items[2] == 11 && best->items[5] == 30 &&
          best->items[9] == 40 && !best->missing, "four sets compete globally for slots");
    check(!pick("0:10","1:1:0:0,2:2:0:0"), "pinned head blocks second set");
    check(!pick("", "1:2:0:0,2:2:0:0"), "overlapping flexible sets impossible");
    check(!pick("0:10", "2:1:0:1"), "required slot conflicts");
    check(!pick("", "1:1:1:5"), "too many required slots for exact count");
    check(pick("2:11", "1:1:1:0")->items[0] == 20, "pin counts once and excludes extra piece");
    check(pick("", "1:1:0:0")->items[2] == 11, "minimum permits extra piece");
    options[0].back().available = false;
    check(pick("", "2:1:1:0")->items[4] == 21, "ready before wish list");
    check(pick("", "2:1:1:1")->missing == 1, "required missing piece");
    check(pick("0:20", "")->missing == 1, "future item still valid");
    options[4].back().available = false;
    check(pick("", "2:1:1:0")->items[4] == 21, "equal missing count uses total score");
    for (unsigned first : {10, 12, 15})
    {
        options[first].push_back({51, 5, true, 5, 500});
        options[first+1].push_back({51, 5, true, 5, 500});
        auto p = Parse("", "5:2:0:0").value();
        check(!Solve(p, options), "one copy cannot fill both paired slots");
        options[first+1].push_back({52, 5, true, 6, 501});
        check(Solve(p, options).has_value(), "two separate copies");
        options[first].resize(1);
        options[first+1].resize(1);
    }
    auto rings = Parse("10:51,11:51", "").value();
    check(rings.Copies(51) == 2, "pinned pair needs two copies");
    options[10].push_back({51, 0, true, 4, 1});
    options[11].push_back({51, 0, false, 4, 2});
    check(Solve(rings, options)->missing == (1u << 11), "second pinned copy missing");
    options[11].back().available = true;
    check(Solve(rings, options)->missing == 0, "two real copies of one item");
    options[15].push_back({70, 6, true, 12, 70, true});
    options[16].push_back({71, 7, true, 4, 71});
    check(!pick("15:70", "7:1:0:0"), "two-handed pin blocks off-hand set goal");
    check(pick("", "7:1:0:0")->items[15] != 70, "off-hand goal excludes two-handed weapon");
    std::cout << checks << " gear plan checks, " << failed << " failed\n";
    return failed ? 1 : 0;
}
