#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace GuildAdventure
{
    constexpr bool SuppressionElite(std::uint32_t entry)
    {
        return entry == 12468 || entry == 12458;
    }

    // Let whelps come to the group. The front tank keeps walking to
    // the stairs while the rear tanks can still close on foot.
    constexpr bool HoldWhelpChase(std::uint32_t entry, bool walking, bool leadsColumn,
        unsigned held = 0, bool protectedElsewhere = false)
    {
        return entry >= 14022 && entry <= 14025 && (!walking || leadsColumn || (held >= 3 && protectedElsewhere));
    }

    constexpr bool CanAdvancePastWhelps(std::uint32_t count, std::uint32_t guards, std::uint32_t healers)
    {
        return count && guards && healers >= 2 && (count <= 12 || (count <= 16 && guards >= 2 && healers >= 4));
    }

    constexpr bool SuppressionFocusSafe(float tankThreat, float ownThreat)
    {
        return tankThreat >= 800.0f && ownThreat + 600.0f <= tankThreat && ownThreat < 0.8f * tankThreat;
    }

    constexpr bool SuppressionHealerStep(float gap, float floorGap, float mana, bool castingOrMoving)
    {
        return gap >= 24.0f && gap <= 45.0f && floorGap < 3.0f && mana >= 35.0f && !castingOrMoving;
    }

    // The Hatcher can detect a stealthed rogue during Disarm Trap.
    // Leave room for the patrol to move during the one-second cast.
    constexpr bool SuppressionPatrolRisk(std::uint32_t entry, float gap, float dz)
    {
        return SuppressionElite(entry) && gap <= 17.0f && dz <= 6.0f;
    }

    // At one fifth speed, the patrol can close the gap while the raid
    // is still walking out of Flamestrike. Prefer the exit by the tank.
    constexpr float SuppressionDodgeCost(float tankGap)
    {
        return std::max(0.0f, tankGap - 7.0f) * 4.0f;
    }

    constexpr bool SuppressionBlock(unsigned attackers, float tankGap, float healthPct)
    {
        return attackers >= 2 || (attackers && (tankGap >= 18.0f || healthPct < 70.0f));
    }

    // Two Hatchers can finish Flamestrike in the same server update.
    // Give the healers room for one more tick while the raid is slowed.
    constexpr bool HatcherFireRisk(unsigned casts, std::uint32_t health)
    {
        return casts && health <= (casts == 1 ? 1700u : (casts == 2 ? 2900u : 4100u));
    }

    constexpr bool SuppressionSwarm(unsigned whelps, float healthPct)
    {
        return whelps >= 3 && healthPct < 80.0f;
    }

    constexpr bool HoldSuppressionPack(std::uint32_t entry, unsigned held, bool inMelee)
    {
        return entry >= 14022 && entry <= 14025 && held >= 3 && !inMelee;
    }

    // At the north door jamb, following an idle tank by another
    // two yards can strand a raider on a disconnected mesh island.
    constexpr bool HoldFiremawFollow(float tankX, float tankY, float tankZ, float gap)
    {
        return tankX >= -7572.0f && tankX <= -7556.0f && tankY >= -1024.0f && tankY <= -1012.0f &&
            tankZ >= 446.0f && tankZ <= 452.0f && gap <= 12.0f;
    }

    constexpr bool AtFiremawDoor(float bossX)
    {
        return bossX >= -7605.0f && bossX <= -7545.0f;
    }

    // The tank holding Firemaw may walk back after Wing Buffet. Chasing
    // a whelp even for one swing can sweep Shadow Flame through the raid.
    constexpr bool HoldFiremawTankAction(std::string_view action, bool closesGap, bool targetsDragon)
    {
        return action == "tank assist" || action == "dps assist" || action == "dps aoe" ||
            action == "attack least hp target" || action == "aggressive target" || action == "follow" ||
            action == "combat formation move" || action == "firemaw rear flank" ||
            ((closesGap || action == "reach spell") && !(action == "reach melee" && targetsDragon));
    }

    constexpr bool BlockFlameBuffet(unsigned stacks, float healthPct)
    {
        return stacks >= 12 || (stacks >= 7 && healthPct < 55.0f);
    }

    // Leave room for Wing Buffet. Standing east of the door can be
    // outside aggro range yet land the healer in the next lab pack.
    constexpr bool FiremawDoorSpot(float x)
    {
        return x >= -7595.0f && x <= -7558.0f;
    }

    // The Wyrmguard catches up before its four Overseers. Stop the
    // return once the tank has support but before Stomp reaches camp.
    constexpr bool MeetLabGuard(float campDistance, float guardDistance, unsigned readyHealers)
    {
        return campDistance >= 12.0f && campDistance <= 24.0f && guardDistance <= 12.0f && readyHealers >= 3;
    }

    // Two Wyrmkin can hit together before a normal heal lands.
    constexpr bool TalonVolleyRisk(std::uint32_t health, float healthPct)
    {
        return health <= 2100 && healthPct <= 55.0f;
    }

    constexpr bool TalonVolleyBlock(std::uint32_t health, bool shielded, bool healerInSight)
    {
        return !shielded && health <= (healerInSight ? 1150u : 2100u);
    }

    // The Wyrmguards have been cleared before this patrol pull. At
    // contact release the healers even if they are still approaching.
    constexpr bool EbonrocAtLanding(float fromIntercept, bool melee, bool tank)
    {
        return fromIntercept <= 4.0f && melee && tank;
    }

    // A volley and War Stomp can overlap the last splash ticks when
    // Conflagration makes the dragon turn towards the melee group.
    constexpr bool RazorSplashRisk(std::uint32_t health, float healthPct, float distance)
    {
        return health <= 3400 && healthPct < 80.0f && distance <= 8.0f;
    }

    // A missed opening Shield Slam can leave the pull tank below the
    // threat of a single hit from a reserve tank on the opposite flank.
    constexpr bool VaelWaitForLead(std::uint32_t elapsed, float threat, bool reserve)
    {
        return elapsed < 8500 && threat < (reserve ? 5800.0f : 3600.0f);
    }

    // Keep the opening tied to the pull tank. A later handoff to
    // another raid tank must not cost mages their second Icy Veins.
    constexpr bool VaelBurstTarget(bool pullTank, bool otherTank, std::uint32_t elapsed, float threat)
    {
        return pullTank || (otherTank && elapsed >= 8500 && threat >= 5800.0f);
    }

    constexpr std::uint32_t VaelFrostBurst(bool veinsActive, bool onCooldown, std::uint32_t elapsed)
    {
        if (veinsActive || elapsed >= 45000)
            return 0;
        if (!onCooldown)
            return 12472; // Icy Veins
        return elapsed >= 20000 ? 11958 : 0; // Cold Snap
    }

    // A marked tank can have a stacked Flame Breath ticking after the
    // kill. In that case the next tick can be lethal well before expiry.
    constexpr std::int32_t VaelShieldWindow(bool tank, bool inCombat, bool breath, bool wall, bool sacrifice)
    {
        // With both reductions the previous tick is survivable, but
        // letting it consume the shield can leave the last tick lethal.
        return tank && (inCombat || !breath || (wall && sacrifice)) ? 2100 : 5250;
    }

    constexpr bool VaelShieldReach(float distance, bool visible)
    {
        return visible && distance <= 36.0f;
    }

    // Blast Wave can leave a rogue one Cleave away from death. A tank
    // moving to the skull can turn an apparently safe flank into the front.
    constexpr bool CaptainCleaveRisk(std::uint32_t health, float healthPct, float tankDistance)
    {
        return health <= 3400 && healthPct < 85.0f && tankDistance <= 9.0f;
    }

    constexpr bool CaptainRear(float facingCosine, float tankDistance)
    {
        return facingCosine < -0.6f && tankDistance >= 7.0f;
    }

    // The Captain moves up to the returning tank. Let ranged members
    // finish their retreat even during the first combat AI update.
    constexpr bool HoldCaptainFollow(float height, float captainDistance, bool hasSight)
    {
        return height >= 425.0f && height <= 431.0f && captainDistance <= 27.0f && hasSight;
    }

    constexpr bool BreakCastForCleave(bool healer, bool harmful, float victimDistance, float facingCosine)
    {
        return !healer && harmful && victimDistance <= 12.0f && facingCosine >= -0.08f;
    }

    // Both vectors start at the Flamescale. A charge through the
    // proposed position can throw a player another 55 yd. Reject a
    // corridor 22 yd either side of the projected line, allowing for
    // the mob moving towards the player during the charge.
    constexpr bool ChargeTowardPack(float dx, float dy, float packX, float packY)
    {
        float const length2 = dx * dx + dy * dy;
        float const dot = dx * packX + dy * packY;
        float const cross = dx * packY - dy * packX;
        return length2 >= 0.25f && dot > 0.0f &&
            (dot <= length2 || (dot - length2) * (dot - length2) <= 55.0f * 55.0f * length2) &&
            cross * cross <= 22.0f * 22.0f * length2;
    }

    // Broodlord's Knock Away halves one tank's threat. Keep each damage
    // dealer below the better of the remaining tank and half the leader,
    // leaving room for a spell already in flight. Two tanks need time to
    // build this margin, so use a fraction while threat is still low.
    struct RaidTankThreat
    {
        float first = 0.0f;
        float second = 0.0f;

        constexpr void AddTank(float threat)
        {
            second = std::max(second, std::min(first, threat));
            first = std::max(first, threat);
        }

        constexpr bool Hold(float own, float burst = 0.0f) const
        {
            float const safe = std::max(first * 0.5f, second);
            return first > 0.0f && own + std::max(burst, std::min(2800.0f, safe * 0.25f)) >= safe;
        }

        // Time Lapse can remove the entire lead of the current tank.
        // Give the reserve time to land a special before releasing damage.
        constexpr bool HoldForLapse(float own, bool backup, float burst = 0.0f) const
        {
            float const safe = backup ? second : first;
            return safe < 1800.0f || own + std::max(burst, std::min(3200.0f, safe * 0.35f)) >= safe;
        }
    };

    // Cover a player forced through the front during Shadow Flame.
    // Allow room for the last step after fear or a rogue call ends.
    constexpr bool NeedsFlameCover(float distance, float facingCosine, bool forced)
    {
        return distance < 30.0f && facingCosine > (forced ? -0.15f : 0.30f);
    }

    constexpr bool HoldBoneVolley(unsigned loose, unsigned total)
    {
        return loose >= 3 || (total >= 3 && loose * 2 >= total);
    }

    // During a volley, protect a wounded player before the next pair of
    // bombs or fire ticks. Reserve the strongest response for overlap.
    constexpr bool NeedsLabCover(float healthPct, std::uint32_t health, bool inRain)
    {
        return healthPct < (inRain ? 70.0f : 50.0f) || health <= 2600;
    }

    // At 20% speed a mage can still be in the rain after six ticks.
    constexpr bool LabIceBlock(float healthPct, std::uint32_t health, bool suppressed)
    {
        return healthPct < 50.0f || (suppressed && (healthPct < 75.0f || health <= 2600));
    }

    // A scouting pass runs once a second. Time spent killing whelps
    // or recovering out of combat leaves the disarm budget intact.
    constexpr std::uint32_t LabScoutTime(std::uint32_t elapsed, std::uint32_t gap)
    {
        return elapsed + (gap > 1100 ? 1000 : gap);
    }

    // Six bombs can land in under a second and consume a fresh shield.
    // Check the remaining hit points even on a lightly geared player.
    constexpr bool LabInstantHeal(float healthPct, std::uint32_t health)
    {
        return healthPct < 50.0f || (health <= 2300 && healthPct < 90.0f);
    }

    // At the lab entrance the pack comes through the door. Keep
    // casters on the cleared side and off the whelp ramp to the west.
    // At the last turn of the ramp the puller briefly disappears
    // behind the lip. Following him there stacks the raid in Cleave.
    constexpr bool LabStairLanding(float x, float y, float z)
    {
        return x >= -7483.0f && x <= -7450.0f && y >= -935.0f && y <= -907.0f &&
            z >= 460.0f && z <= 470.0f;
    }

    constexpr std::uint32_t LabSpreadDelay(bool landing)
    {
        return landing ? 1600u : 3250u;
    }

    // Let the casters and Overseer close behind the leading technicians.
    // A group already turning on a healer needs immediate pickup.
    constexpr bool LabClapReady(unsigned nearby, unsigned heavy, unsigned loose)
    {
        return (nearby >= 6 && heavy >= 2) || loose >= 2;
    }

    // Let a healthy player bring a loose whelp back into melee. Even a
    // seven-yard chase can drag the rest of the pack across the raid.
    constexpr bool HoldFodderRescue(float healthPct, bool nearby, bool melee, unsigned held)
    {
        return healthPct >= 70.0f && (!nearby || (!melee && held >= 3));
    }

    // Avoid turning back and forth when attackers surround the tank.
    constexpr bool TurnToPack(unsigned nearby, unsigned behind, float directionLength)
    {
        return nearby >= 2 && behind * 2 > nearby && directionLength >= 0.5f * nearby;
    }

    // When attackers on opposite sides cancel in the direction sum,
    // count how many could be kept in front. Try turns in increasing
    // order, leaving a small margin at the edge of the defensive arc.
    struct PackArc
    {
        static constexpr float Pi = 3.14159265f;
        static constexpr int Steps = 48;
        static constexpr float Angle(int i) { return float(((i + 1) / 2) * (i % 2 ? 1 : -1)) * (2 * Pi / Steps); }
        unsigned front[Steps]{};
        unsigned count = 0;

        constexpr void Add(float relative)
        {
            ++count;
            for (int i = 0; i < Steps; ++i)
            {
                float d = relative - Angle(i);
                if (d > Pi) d -= 2 * Pi;
                if (d < -Pi) d += 2 * Pi;
                if (d > -1.52f && d < 1.52f)
                    ++front[i];
            }
        }

        constexpr float Turn() const
        {
            int best = 0;
            for (int i = 1; i < Steps; ++i)
                if (front[i] > front[best])
                    best = i;
            return front[best] * 2 > count ? Angle(best) : 0.0f;
        }
    };

    constexpr bool StepBackFromPack(float yards, float facingCosine, bool insideHazard, unsigned suppressedWhelps = 0)
    {
        // A 19 yd dodge at one fifth speed exposes the tank to several
        // swings from each whelp. Keep the usual short limit for other hazards.
        float const limit = suppressedWhelps >= 3 ? 19.5f : (insideHazard ? 6.0f : 18.0f);
        return yards > 0.5f && yards <= limit && facingCosine <= -0.5f;
    }

    // The Overseer and spellbinders enter the landing from the southeast.
    constexpr bool LabHealerSide(float x, float y)
    {
        return x <= -7462.0f && y >= -932.0f;
    }

    // Several bots can choose the same exit from the first Rain of Fire.
    // Reopen their spacing before another round of five-yard bombs.
    constexpr bool LabReformDue(std::uint32_t elapsed, std::uint32_t sinceCheck)
    {
        return elapsed >= 6500 && sinceCheck >= 3250;
    }

    // Let whelps follow the tank out. At the lab door, avoid moving
    // the whole pack for a ranged enemy that can keep casting in place.
    constexpr bool SkipAddDrag(std::uint32_t entry, bool atDoor)
    {
        return (entry >= 14022 && entry <= 14025) ||
            (atDoor && (entry == 13996 || entry == 12459 || entry == 12457 || entry == 14101));
    }

    // At the first laboratory pull repeated Rain of Fire dodges can
    // reach Firemaw without a single chase. Allow a return from beyond
    // the door and small lateral corrections along the same edge.
    constexpr bool LabDoorDrift(float startX, float x)
    {
        return x > -7564.0f && x > startX + 0.1f;
    }

    constexpr bool LabDoorBackline(float x, float y)
    {
        return x <= -7576.0f && x >= -7599.0f && y >= -1050.0f && y <= -1020.0f;
    }

    // Include the row south of the door. Its pulses reach the exits
    // from Rain of Fire during the later pulls back into this room.
    constexpr bool LabEscapeDevice(float x, float y, float z)
    {
        return z >= 446.0f && z <= 452.0f && x >= -7607.0f && x <= -7570.0f &&
            y >= -1065.0f && y <= -1020.0f;
    }

    constexpr bool LabReformArea(bool door, bool landing)
    {
        return door || landing;
    }

    // The BWL strategy registers these as "avoid breath", but the
    // movement multiplier sees the boss-specific action name.
    constexpr bool IsDrakeFlank(std::string_view action)
    {
        return action == "flamegor rear flank" || action == "firemaw rear flank" ||
            action == "ebonroc rear flank" || action == "nefarian rear flank";
    }

    // Wing Buffet starts every 30 s on Firemaw and Flamegor. A
    // three-second Taunt must still be active at the end of the cast.
    constexpr bool TakeBuffet(std::uint32_t elapsedMs, float facingCosine)
    {
        return elapsedMs >= 28900 && elapsedMs < 30000 && facingCosine >= 0.96f;
    }

    // Melee chains use a full frontal semicircle. Keep a margin after
    // a tank swap. Ranged players also need room outside War Stomp.
    constexpr bool RazorNeedsSpace(float distance, float facingCosine, bool ranged)
    {
        return (ranged && distance < 19.0f) || (distance <= 39.0f && facingCosine > -0.15f);
    }

    // At 24 yd, a one-radian step has a closest approach of 21 yd.
    // Take the near shoulder first if a turn put us right in front.
    constexpr float RazorRangedOffset(float bearing, float target)
    {
        return std::min(bearing + 1.0f, target);
    }

    // Reserve tanks stand at the shoulders. A target change to a tank
    // sharing the rear melee stack would turn Conflagration into it.
    constexpr bool RazorReserveInPlace(float distance, float facingCosine, float meleeRange)
    {
        return distance >= 3.0f && distance <= meleeRange && facingCosine >= 0.05f && facingCosine <= 0.58f;
    }

    // The tunnel mouths lie at Y -1192 and -1135. Both waves run into
    // the throne room. Meet them in range of the same healer line.
    constexpr bool PursuesDrakonids(float startY, float pathY)
    {
        return pathY > std::max(-1208.0f, startY + 0.2f);
    }

    // The portcullis does not block a path through the laboratory. A
    // fixated caster can run back to the tanks, but must stop at the gate.
    constexpr bool PastBroodlordGate(float startX, float pathX)
    {
        return pathX > std::max(-7567.0f, startX + 0.2f);
    }

    // Cover a swing and Mortal Strike together. The next strike can be
    // up to ten seconds late. A miss gives us no debuff to time it by.
    constexpr bool LashlayerStrikeWindow(std::int32_t untilStrike, std::uint32_t health)
    {
        return untilStrike <= 1500 && health < 8000;
    }

    // Blast Wave sends the tanks towards the portcullis and the
    // melee away from it only if the tank is clear of the boss centre.
    constexpr bool BroodlordCleaveRisk(std::uint32_t health, float tankDistance, bool blasted)
    {
        return blasted && health <= 3000 && tankDistance <= 8.0f;
    }

    // Keep lanes stable when a flank dies before the centre.
    constexpr unsigned WyrmguardSlot(bool lever, float homeY)
    {
        return lever ? (homeY < -1049 ? 1 : homeY > -1040 ? 2 : 0)
                     : (homeY < -959 ? 1 : homeY > -954 ? 2 : 0);
    }

    // At Garr the trailing Firesworn may arrive two seconds after the
    // first pair. Save the last Thunder Clap for them, with a time limit
    // in case an add is banished or follows a different path.
    constexpr bool FireswornClapReady(unsigned slot, unsigned active, unsigned nearCount, std::uint32_t elapsedMs)
    {
        unsigned const wanted = std::min(active, 2u + 2u * std::min(slot, 3u));
        return nearCount >= 2 && (nearCount >= wanted || elapsedMs >= 2500);
    }

    // A wave can enter combat at the far end of the room. Keep one
    // opening per enemy. Knockbacks after contact never restart the clock.
    struct RaidPackApproach
    {
        std::uint32_t firstSeen;
        std::uint32_t travel = 0;
        bool arrived = false;

        constexpr explicit RaidPackApproach(std::uint32_t now) : firstSeen(now) {}

        constexpr std::uint32_t Age(std::uint32_t now, std::uint32_t leadMs, bool approaching)
        {
            std::uint32_t const elapsed = now - firstSeen;
            if (!arrived)
            {
                // A stuck runner must not stall the group indefinitely.
                std::uint32_t const limit = std::min(leadMs, 4000u) * 2;
                travel = std::min(elapsed, limit);
                arrived = !approaching || elapsed >= limit;
            }
            return elapsed - travel;
        }
    };

    // Sample one eligible enemy. A body pull or a taunt alone may give
    // the tank a target without enough threat to absorb the next attack.
    struct RaidPackThreat
    {
        float tank;
        float reserve;
        bool opening;
        bool checkSingle;

        static constexpr float Reserve(float maxHealth) { return std::min(1500.0f, 0.12f * maxHealth); }

        constexpr RaidPackThreat(float tankThreat, float maxHealth, std::uint32_t ageMs, std::uint32_t leadMs)
            : tank(tankThreat), reserve(Reserve(maxHealth)),
              opening(ageMs < leadMs), checkSingle(ageMs < leadMs + std::min(leadMs, 4000u)) {}

        constexpr bool WaitForPack() const { return opening && tank < reserve; }
        constexpr bool DelayTopOff() const { return opening && tank < std::min(reserve, 125.0f); }

        // For an enemy that failed the margin check, prefer a safe alternative
        // in reach even after the timeout. No alternative must not stall a pull.
        constexpr bool HoldSingle(bool safeAlternative) const { return checkSingle || safeAlternative; }

        // While multiple enemies remain, area damage still needs a margin on each.
        constexpr bool HoldArea(float ownThreat, bool melee, bool multiple) const
        {
            return (checkSingle || multiple) &&
                (tank < reserve || ownThreat + reserve >= tank * (melee ? 1.05f : 1.15f));
        }
    };
}
