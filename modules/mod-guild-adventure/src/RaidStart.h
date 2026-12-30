/*
 * mod-guild-adventure - when a raid goes in before everybody is ready (Dungeons.RaidStartReady).
 *
 * Free of core headers: tests/test_raid_start.cpp checks it offline.
 */
#ifndef MOD_GUILD_ADVENTURE_RAID_START_H
#define MOD_GUILD_ADVENTURE_RAID_START_H

#include <cstdint>

namespace GuildAdventure
{
    // A raid whose leader, tanks and healers are ready does not wait for its last few: from this share of ready members
    // on (percent) it goes in, and the others come after it. 100: everybody is waited for.
    constexpr bool RaidMayStart(std::uint32_t total, std::uint32_t ready, bool coreReady, std::uint32_t percent)
    {
        return percent < 100 && coreReady && ready < total && ready * 100 >= total * percent;
    }

    // One that comes after its raid, and how long the raid's bosses wait for it: as long as a start waits for a member,
    // 15 minutes for a flight across a continent and 6 minutes for one that is dead or in a fight. After that the raid
    // goes on, and the member still goes in when it is free.
    struct RaidLatecomer
    {
        static constexpr std::uint32_t MaxWaitMs = 15 * 60 * 1000;
        static constexpr std::uint32_t MaxBusyMs = 6 * 60 * 1000;
        static constexpr std::uint32_t MaxRecoverMs = 3 * 60 * 1000;

        std::uint32_t since = 0;        // its raid went in
        std::uint32_t busySince = 0;    // dead or in a fight
        std::uint32_t recoverSince = 0; // free, but short of health or mana
        bool overdue = false;           // no boss waits for it any more

        enum class State : std::uint8_t { Flying, Busy, Recovering, Ready };

        // True: it goes in now.
        constexpr bool Update(std::uint32_t now, State state)
        {
            busySince = state != State::Busy ? 0 : busySince ? busySince : now;
            recoverSince = state != State::Recovering ? 0 : recoverSince ? recoverSince : now;
            overdue = overdue || now - since >= MaxWaitMs || (busySince && now - busySince >= MaxBusyMs);
            return state == State::Ready || (recoverSince && now - recoverSince >= MaxRecoverMs);
        }
    };
}

#endif
