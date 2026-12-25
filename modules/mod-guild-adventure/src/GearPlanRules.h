// Pure gear constraints. One slot may contribute to only one set.
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace GuildAdventure::GearPlan
{
    using Id = std::uint32_t;
    constexpr unsigned Slots = 19; // core equipment indices, excluding shirt (3) and tabard (18)
    constexpr Id Wearable = ((1u << 18) - 1) & ~(1u << 3);
    constexpr unsigned MaxSets = 4;
    struct Goal
    {
        Id set, count, exact, required;
    };
    struct Plan
    {
        std::array<Id, Slots> pins{};
        std::vector<Goal> goals;
        bool Empty() const { return goals.empty() && pins == std::array<Id, Slots>{}; }
        Id Copies(Id entry) const
        {
            return std::max<Id>(1, static_cast<Id>(std::count(pins.begin(), pins.end(), entry)));
        }
    };

    inline bool Number(std::string_view s, Id& n)
    {
        if (s.empty())
            return false;
        auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
        return ec == std::errc{} && end == s.data() + s.size();
    }

    template<unsigned N, class F>
    bool Rows(std::string_view text, F accept)
    {
        if (text.empty())
            return true;
        if (text.size() > 512 || text.back() == ',')
            return false;
        while (!text.empty())
        {
            std::array<Id, N> values{};
            for (unsigned i = 0; i < N; ++i)
            {
                auto split = text.find(i + 1 == N ? ',' : ':');
                if (!Number(text.substr(0, split), values[i]))
                    return false;
                text.remove_prefix(split == text.npos ? text.size() : split + 1);
            }
            if (!accept(values))
                return false;
        }
        return true;
    }

    inline std::optional<Plan> Parse(std::string_view pins, std::string_view goals)
    {
        Plan p;
        if (!Rows<2>(pins, [&](auto row)
        {
            auto [slot, entry] = row;
            if (slot >= Slots || !(Wearable & (1u << slot)) || p.pins[slot] || !entry)
                return false;
            p.pins[slot] = entry;
            return true;
        }) || !Rows<4>(goals, [&](auto row)
        {
            auto [set, count, exact, required] = row;
            if (!set || !count || count > 17 || exact > 1 || (required & ~Wearable) || p.goals.size() >= MaxSets)
                return false;
            for (Goal const& other : p.goals)
                if (other.set == set || (other.required & required))
                    return false;
            p.goals.push_back({set, count, exact, required});
            return true;
        }))
            return std::nullopt;
        return p;
    }

    struct Choice
    {
        Id entry = 0, set = 0;
        bool available = false;
        float score = 0;
        // A ring, trinket or one-handed weapon may be listed in two slots.
        Id instance = 0;
        bool twoHanded = false;
    };
    using Options = std::array<std::vector<Choice>, Slots>;
    struct Selection
    {
        std::array<Id, Slots> items{};
        Id missing = 0;
        float score = 0;
        bool Better(Selection const& other) const
        {
            int const gaps = std::popcount(missing), otherGaps = std::popcount(other.missing);
            return gaps != otherGaps ? gaps < otherGaps : score > other.score;
        }
    };

    // Counts are capped at each goal. For equal counts a ready solution always wins
    // over a wish list, then the best total score wins. Keep paired slots adjacent.
    inline std::optional<Selection> Solve(Plan const& plan, Options const& choices)
    {
        struct Key
        {
            std::array<unsigned char, MaxSets> counts{};
            Id pair = 0;
            auto operator<=>(Key const&) const = default;
        };
        std::map<Key, Selection> states;
        states[{}] = {};
        for (unsigned slot = 0; slot < Slots; ++slot)
        {
            Id bit = 1u << slot;
            if (!(bit & Wearable))
                continue;
            Id required = 0;
            for (auto const& goal : plan.goals)
                if (goal.required & bit)
                    required = goal.set;
            std::map<Key, Selection> next;
            for (auto const& [key, prev] : states)
                for (auto const& c : choices[slot])
                {
                    if ((plan.pins[slot] && c.entry != plan.pins[slot]) || (required && c.set != required) ||
                        (key.pair && c.instance == key.pair) || (key.pair == UINT32_MAX && c.entry))
                        continue;
                    Key k = key;
                    k.pair = slot == 15 && c.twoHanded ? UINT32_MAX :
                        (slot == 10 || slot == 12 || slot == 15 ? c.instance : 0);
                    bool allowed = true;
                    for (unsigned g = 0; g < plan.goals.size(); ++g)
                    {
                        Goal const& goal = plan.goals[g];
                        if (c.set != goal.set)
                            continue;
                        if (k.counts[g] < goal.count)
                            ++k.counts[g];
                        else if (goal.exact)
                            allowed = false;
                    }
                    if (!allowed)
                        continue;
                    Selection pick = prev;
                    pick.items[slot] = c.entry;
                    if (!c.available && c.entry)
                        pick.missing |= bit;
                    pick.score += c.score;
                    auto [it, added] = next.try_emplace(k, pick);
                    if (!added && pick.Better(it->second))
                        it->second = pick;
                }
            states.swap(next);
        }
        std::optional<Selection> best;
        for (auto const& [key, pick] : states)
        {
            bool complete = true;
            for (unsigned g = 0; g < plan.goals.size(); ++g)
                complete &= key.counts[g] == plan.goals[g].count;
            if (complete && (!best || pick.Better(*best)))
                best = pick;
        }
        return best;
    }
}
