#ifndef MOD_GUILD_ADVENTURE_THEKAL_TACTICS_H
#define MOD_GUILD_ADVENTURE_THEKAL_TACTICS_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace GuildAdventure
{
    struct ThekalTactics
    {
        struct Member
        {
            float healthPct;
            bool down;
            std::uint32_t health;
        };

        static constexpr std::size_t Count = 3;
        static constexpr std::size_t NoTarget = Count;
        static constexpr float TrimHealthPct = 35.0f;
        static constexpr float ReadyHealthPct = 15.0f;
        using Council = std::array<Member, Count>;

        bool Protect(Council const& council, std::size_t i) const
        {
            return !downMask && i != focus && council[i].healthPct <= ReadyHealthPct;
        }

        void Update(Council const& council)
        {
            unsigned down = 0;
            std::size_t highest = NoTarget;
            std::size_t longest = NoTarget;
            std::size_t quickest = NoTarget;
            for (std::size_t i = 0; i < council.size(); ++i)
            {
                if (council[i].down)
                {
                    down |= 1u << i;
                    continue;
                }
                if (highest == NoTarget || council[i].healthPct > council[highest].healthPct)
                    highest = i;
                if (longest == NoTarget || council[i].health > council[longest].health)
                    longest = i;
                if (quickest == NoTarget || council[i].health < council[quickest].health)
                    quickest = i;
            }

            unsigned const previousDown = downMask;
            downMask = down;
            if (down)
            {
                // Thekal stays alive at 1 HP. Only the two zealots actually die.
                finishing = true;
                if (down != previousDown || focus == NoTarget || council[focus].down)
                    focus = quickest;
                return;
            }

            // Until the first fall a Greater Heal can still undo readiness. Keep the largest pool
            // outside the ten-second window, without swapping targets back and forth after every hit.
            if (council[highest].healthPct <= ReadyHealthPct)
            {
                if (!finishing || previousDown || focus == NoTarget)
                    focus = longest;
                finishing = true;
                return;
            }

            // Two passes shorten the time a low-health target is exposed to residual damage.
            float const threshold = council[highest].healthPct > TrimHealthPct ? TrimHealthPct : ReadyHealthPct;
            if (finishing || focus == NoTarget || council[focus].healthPct <= threshold)
                focus = highest;
            finishing = false;
        }

        std::size_t focus = NoTarget;
        unsigned downMask = 0;
        bool finishing = false;
    };
}

#endif
