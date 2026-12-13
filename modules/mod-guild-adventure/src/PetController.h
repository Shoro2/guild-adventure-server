/*
 * PetController: centralized C++ pet management for Hunter, Warlock, Unholy Death Knight, and Frost Mage pets
 * (docs/fight-profiles.md FP-4).
 *
 * Responsibilities:
 *  - Auto-taunt sync: Growl / Torment / Anguish ON solo, strictly OFF in party/dungeon/raid (and Suffering manual);
 *    also keeps core pet DPS/buff autocasts synced and disables wasteful/CC-breaking autocasts.
 *  - Solo target peeling: lowest-HP attacker on owner -> lowest-HP attacker on pet -> owner's target, paired with
 *    proactive solo Growl / Torment / Suffering (>= 2 foes) / Anguish.
 *  - Reactive pet specials: Hunter Dash/Dive/Howl/Rabid/Call of the Wild/defensives; Warlock Voidwalker OOC
 *    Consume Shadows + solo emergency Sacrifice, Felhunter Spell Lock (30 yd interrupt) & priority Devour Magic;
 *    Unholy DK Ghoul Gnaw (interrupt/peel), safe Leap, and Huddle.
 *  - OOC pet upkeep: Hunter diet-aware Feed Pet (HaveInDiet + GetCurrentFoodBenefitLevel), dead-pet-corpse-gone
 *    Revive Pet detection via PetStable, untamed backoff, Warlock shard-safe Imp fallback with asymmetric swap-back,
 *    and Unholy DK Corpse-Dust-checked Raise Dead.
 *
 * World thread only. Gated by BotSettings Setting::FightPetControl (default on).
 */

#ifndef MOD_GUILD_ADVENTURE_PET_CONTROLLER_H
#define MOD_GUILD_ADVENTURE_PET_CONTROLLER_H

#include "ObjectGuid.h"

class Pet;
class Player;

namespace GuildAdventure::PetController
{
    // Syncs a controlled pet's autocast flags (Growl/Torment/Anguish OFF in group, ON solo; core DPS/buffs ON;
    // reactive/wasteful spells OFF). Safe to call from both Step() and BotDriver's TogglePetSpellAction wrapper.
    // Returns true if any autocast flag changed.
    bool SyncAutocast(Player* owner, Pet* pet, bool inGroup, bool force = false);

    // Main per-bot tick (combat + OOC). Called from OrderService::UpdateBot on the world thread.
    void Step(Player* owner);

    // Clears per-bot pet state on logout or dismiss.
    void Forget(ObjectGuid ownerGuid);
}

#endif // MOD_GUILD_ADVENTURE_PET_CONTROLLER_H
