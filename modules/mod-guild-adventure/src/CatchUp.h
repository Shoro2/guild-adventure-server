#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace GuildAdventure
{
    // Keep a follower from riding back for trash once the raid has
    // passed the corpse. Allow a pickup on the way back to the tank.
    constexpr bool RaidLootDetour(float followerGap, float corpseGap)
    {
        return corpseGap > 25.0f && corpseGap > followerGap + 2.0f;
    }

    // A visible side position can be on a detached strip. The path back
    // to the tank's trail should be about as short as the row offset.
    constexpr bool RaidSlotHasReturn(bool complete, float length, float straight, float endError)
    {
        return complete && endError <= 1.0f && length <= straight + 2.0f;
    }

    // A squad can span maps or still be forming its party. Include the order's
    // members as well as the live party, its pets and a hand-played guest.
    // Of the party only who is on the leader's map: a latecomer that fights in
    // the open world does not hold the raid inside. `skip`: party members left out.
    template <class Character, class Skip = bool (*)(Character*)>
    bool CatchUpInCombat(Character* leader, std::vector<Character*> const& members, Character* extra = nullptr,
        Skip skip = [](Character*) { return false; })
    {
        auto fighting = [](Character* player)
        {
            if (!player || !player->IsInWorld())
                return false;
            if (player->IsInCombat())
                return true;
            auto* pet = player->GetGuardianPet();
            return pet && pet->IsInCombat();
        };
        if (fighting(leader) || fighting(extra) || std::any_of(members.begin(), members.end(), fighting))
            return true;
        if (auto* party = leader->GetGroup())
            for (auto* ref = party->GetFirstMember(); ref; ref = ref->next())
                if (auto* member = ref->GetSource(); member && member->GetMapId() == leader->GetMapId() && !skip(member) &&
                    fighting(member))
                    return true;
        return false;
    }

    // Only uninterrupted time eligible for a fallback counts towards the wait.
    constexpr bool CatchUpReady(std::uint32_t& since, std::uint32_t now, std::uint32_t delay, bool eligible)
    {
        if (!eligible)
            since = 0;
        else if (!since)
            since = now;
        else if (now - since >= delay)
        {
            since = 0;
            return true;
        }
        return false;
    }
}
