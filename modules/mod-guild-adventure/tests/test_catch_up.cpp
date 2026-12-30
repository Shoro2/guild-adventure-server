// Standalone C++20. Exercise the same party traversal and timeout as the planner.
#include "../src/CatchUp.h"
#include <cassert>

namespace
{
    struct Member;
    struct Link
    {
        Member* member;
        Link* following;
        Member* GetSource() const { return member; }
        Link* next() const { return following; }
    };

    struct Party
    {
        Link* first;
        Link* GetFirstMember() const { return first; }
    };

    struct Member
    {
        bool online = true;
        bool fighting = false;
        std::uint32_t map = 0;
        Member* pet = nullptr;
        Party* party = nullptr;
        bool IsInWorld() const { return online; }
        bool IsInCombat() const { return fighting; }
        std::uint32_t GetMapId() const { return map; }
        Member* GetGuardianPet() const { return pet; }
        Party* GetGroup() const { return party; }
    };
}

int main()
{
    using namespace GuildAdventure;
    // Voryn turned back three times in AQ20 235 while the raid waited.
    static_assert(RaidLootDetour(32.0f, 43.0f));
    static_assert(RaidLootDetour(9.0f, 28.0f));
    static_assert(!RaidLootDetour(9.0f, 25.0f));
    static_assert(!RaidLootDetour(32.0f, 34.0f));
    static_assert(!RaidLootDetour(43.0f, 32.0f));

    // AQ20 234, Veylan. The disconnected strip has a solid floor
    // and a short incoming path. Even an exact endpoint is insufficient.
    static_assert(!RaidSlotHasReturn(false, 10.0f, 1.6f, 0.1f));
    static_assert(!RaidSlotHasReturn(false, 1.6f, 1.6f, 0.0f));
    static_assert(!RaidSlotHasReturn(true, 10.0f, 1.6f, 0.1f));
    static_assert(!RaidSlotHasReturn(true, 3.2f, 3.2f, 1.1f));
    static_assert(RaidSlotHasReturn(true, 1.6f, 1.6f, 0.1f));
    static_assert(RaidSlotHasReturn(true, 5.2f, 3.2f, 1.0f));

    Member leader, follower, guest, partyOnly, pet;
    std::vector<Member*> squad = { nullptr, &follower };
    auto blocked = [&] { return CatchUpInCombat(&leader, squad, &guest); };
    assert(!blocked());
    leader.fighting = true;
    assert(CatchUpInCombat(&leader, {}));
    leader.fighting = false;
    follower.fighting = true;
    assert(blocked());
    follower.fighting = false;
    guest.fighting = true;
    assert(blocked());
    guest.fighting = false;
    Link last{ &partyOnly, nullptr }, first{ &leader, &last };
    Party party{ &first };
    leader.party = &party;
    partyOnly.fighting = true;
    assert(blocked());
    partyOnly.online = false;
    assert(!blocked());
    partyOnly.online = true;
    // One that comes after its raid fights in the open world, or is left out by name before the raid goes in.
    partyOnly.map = 1;
    assert(!blocked());
    partyOnly.map = 0;
    assert(!CatchUpInCombat(&leader, squad, &guest, [&](Member* member) { return member == &partyOnly; }));
    assert(blocked());
    partyOnly.fighting = false;
    pet.fighting = true;
    for (Member* owner : { &leader, &follower, &guest, &partyOnly })
    {
        owner->pet = &pet;
        assert(blocked());
        owner->pet = nullptr;
    }

    // A long fight beginning just before the deadline must not consume
    // any of the next walking window, even if the follower fights alone.
    std::uint32_t since = 0;
    auto ready = [&](std::uint32_t now) { return CatchUpReady(since, now, 15000, !blocked()); };
    assert(!ready(1));
    follower.fighting = true;
    assert(!ready(15000));
    assert(!ready(115000));
    assert(since == 0);
    follower.fighting = false;
    assert(!ready(115001));
    assert(!ready(130000));
    assert(ready(130001));
    assert(since == 0);
    assert(!ready(0xfffffff0u));
    assert(!ready(14983));
    assert(ready(14984));
}
