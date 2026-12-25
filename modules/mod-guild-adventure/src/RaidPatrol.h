#pragma once

#include <algorithm>

namespace GuildAdventure
{
    // A patrol can reach a stationary healer long after a safe-looking dodge.
    // Reserve its route between turns while its group is still idle.
    struct RaidPatrol
    {
        struct Point
        {
            float x, y;
            constexpr Point operator-(Point p) const { return {x - p.x, y - p.y}; }
            constexpr float Dot(Point p) const { return x * p.x + y * p.y; }
        };

        Point start, end;

        constexpr Point NearestOffset(Point p) const
        {
            Point dir = end - start, v = p - start;
            float t = std::clamp(dir.Dot(v) / std::max(0.0001f, dir.Dot(dir)), 0.0f, 1.0f);
            return {v.x - dir.x * t, v.y - dir.y * t};
        }

        constexpr bool Blocks(Point a, Point b, float radius) const
        {
            Point first = NearestOffset(a);
            if (first.Dot(b - a) >= 0.0f)
                return false; // Moving away, including an escape from inside the buffer.
            if (first.Dot(first) <= radius * radius)
                return true;
            Point last = NearestOffset(b);
            if (last.Dot(last) <= radius * radius)
                return true;
            // Disjoint segments are closest at an endpoint of at least one.
            RaidPatrol path{a, b};
            Point u = path.NearestOffset(start), v = path.NearestOffset(end);
            if (u.Dot(u) <= radius * radius || v.Dot(v) <= radius * radius)
                return true;
            auto side = [](Point line, Point p) { return line.x * p.y - line.y * p.x; };
            return side(end - start, a - start) * side(end - start, b - start) < 0.0f &&
                side(b - a, start - a) * side(b - a, end - a) < 0.0f;
        }
    };

    constexpr RaidPatrol LabEastPatrol{{-7413.0f, -931.0f}, {-7432.0f, -902.0f}};
    constexpr RaidPatrol LabNorthPatrol{{-7475.0f, -895.0f}, {-7453.0f, -878.0f}};

    constexpr bool NearLabNorthPatrol(float x, float y, float z)
    {
        auto const offset = LabNorthPatrol.NearestOffset({x, y});
        return z >= 457.0f && z < 470.0f && offset.Dot(offset) <= 21.0f * 21.0f;
    }

    // The last two waypoints on Ebonroc's descent to the laboratory.
    constexpr RaidPatrol LabRampPatrol{{-7418.1f, -976.6f}, {-7414.4f, -963.3f}};
}
