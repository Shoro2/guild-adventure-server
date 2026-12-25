// Compile with cl /std:c++20 /EHsc /W4 /WX /c tests\test_raid_pack_threat.cpp
#include "../src/RaidPackThreat.h"
#include "../src/RazorgoreGate.h"

using GuildAdventure::RaidPackApproach;
using GuildAdventure::RaidPackThreat;

static_assert(GuildAdventure::RazorgoreGate::Outside(-7484.0f, -1015.9f, 408.6f));
static_assert(GuildAdventure::RazorgoreGate::Outside(-7552.26f, -1022.92f, 408.5f));
static_assert(!GuildAdventure::RazorgoreGate::Outside(-7549.48f, -1069.96f, 408.2f));
static_assert(!GuildAdventure::RazorgoreGate::Outside(-7614.83f, -1026.62f, 413.4f));
static_assert(!GuildAdventure::RazorgoreGate::Outside(-7512.0f, -1010.0f, 449.1f));

static_assert(GuildAdventure::SuppressionHealerStep(34, 0, 100, false));
static_assert(!GuildAdventure::SuppressionHealerStep(34, 0, 100, true));
static_assert(!GuildAdventure::SuppressionHealerStep(23, 0, 100, false));
static_assert(!GuildAdventure::SuppressionHealerStep(46, 0, 100, false));
static_assert(!GuildAdventure::SuppressionHealerStep(34, 5, 100, false));
static_assert(!GuildAdventure::SuppressionHealerStep(34, 0, 30, false));

static_assert(GuildAdventure::MeetLabGuard(21.0f, 6.3f, 4));
static_assert(!GuildAdventure::MeetLabGuard(26.0f, 6.3f, 4));
static_assert(!GuildAdventure::MeetLabGuard(9.0f, 6.3f, 4));
static_assert(!GuildAdventure::MeetLabGuard(21.0f, 13.0f, 4));
static_assert(!GuildAdventure::MeetLabGuard(21.0f, 6.3f, 2));

static_assert(GuildAdventure::LabDoorBackline(-7581.0f, -1029.0f));
static_assert(GuildAdventure::LabDoorBackline(-7595.0f, -1039.0f));
static_assert(!GuildAdventure::LabDoorBackline(-7567.0f, -1030.0f));
static_assert(GuildAdventure::SkipAddDrag(14022, false));
static_assert(GuildAdventure::SkipAddDrag(14025, false));
static_assert(GuildAdventure::SkipAddDrag(13996, true));
static_assert(!GuildAdventure::SkipAddDrag(13996, false));
static_assert(!GuildAdventure::SkipAddDrag(11983, true));
static_assert(GuildAdventure::LabDoorDrift(-7564.3f, -7552.4f));
static_assert(GuildAdventure::LabDoorDrift(-7531.7f, -7515.0f));
static_assert(!GuildAdventure::LabDoorDrift(-7581.0f, -7564.0f));
static_assert(!GuildAdventure::LabDoorDrift(-7552.4f, -7552.4f));
static_assert(!GuildAdventure::LabDoorDrift(-7531.7f, -7553.6f));
static_assert(!GuildAdventure::LabDoorBackline(-7607.0f, -1026.0f));
static_assert(!GuildAdventure::LabDoorBackline(-7585.0f, -1015.0f));
static_assert(GuildAdventure::LabEscapeDevice(-7572.59f, -1062.57f, 449.16f));
static_assert(GuildAdventure::LabEscapeDevice(-7593.77f, -1063.45f, 449.16f));
static_assert(GuildAdventure::LabEscapeDevice(-7595.27f, -1030.42f, 449.16f));
static_assert(GuildAdventure::LabEscapeDevice(-7605.95f, -1045.06f, 449.16f));
static_assert(!GuildAdventure::LabEscapeDevice(-7595.77f, -1080.0f, 449.16f));
static_assert(!GuildAdventure::LabEscapeDevice(-7609.89f, -1061.46f, 449.16f));
static_assert(!GuildAdventure::LabEscapeDevice(-7572.59f, -1062.57f, 440.0f));
static_assert(GuildAdventure::LabReformArea(true, false));
static_assert(GuildAdventure::LabReformArea(false, true));
static_assert(!GuildAdventure::LabReformArea(false, false));

static_assert(GuildAdventure::TalonVolleyRisk(874, 22.6f));
static_assert(GuildAdventure::TalonVolleyRisk(2100, 55.0f));
static_assert(!GuildAdventure::TalonVolleyRisk(2101, 45.0f));
static_assert(!GuildAdventure::TalonVolleyRisk(1940, 62.0f));
static_assert(GuildAdventure::TalonVolleyBlock(902, false, false));
static_assert(GuildAdventure::TalonVolleyBlock(1890, false, false));
static_assert(!GuildAdventure::TalonVolleyBlock(1890, false, true));
static_assert(!GuildAdventure::TalonVolleyBlock(902, true, false));
static_assert(GuildAdventure::TalonVolleyBlock(1150, false, true));

static_assert(GuildAdventure::EbonrocAtLanding(0.5f, true, true));
static_assert(GuildAdventure::EbonrocAtLanding(4.0f, true, true));
static_assert(!GuildAdventure::EbonrocAtLanding(4.1f, true, true));
static_assert(!GuildAdventure::EbonrocAtLanding(0.5f, false, true));
static_assert(!GuildAdventure::EbonrocAtLanding(0.5f, true, false));

static_assert(GuildAdventure::RazorSplashRisk(2928, 72.5f, 3.1f));
static_assert(!GuildAdventure::RazorSplashRisk(3401, 76.0f, 3.1f));
static_assert(!GuildAdventure::RazorSplashRisk(2928, 80.0f, 3.1f));
static_assert(!GuildAdventure::RazorSplashRisk(2928, 72.5f, 8.1f));
static_assert(GuildAdventure::LabStairLanding(-7464, -921, 465));
static_assert(GuildAdventure::LabStairLanding(-7472, -922, 465.3f));
static_assert(!GuildAdventure::LabStairLanding(-7464, -921, 449));
static_assert(!GuildAdventure::LabStairLanding(-7506, -944, 457.6f));
static_assert(!GuildAdventure::LabStairLanding(-7420, -913, 465));
static_assert(GuildAdventure::LabSpreadDelay(true) < 2000);
static_assert(GuildAdventure::LabSpreadDelay(false) == 3250);
static_assert(!GuildAdventure::LabClapReady(4, 1, 0));
static_assert(!GuildAdventure::LabClapReady(5, 2, 0));
static_assert(!GuildAdventure::LabClapReady(8, 0, 0));
static_assert(GuildAdventure::LabClapReady(6, 2, 0));
static_assert(GuildAdventure::LabClapReady(12, 4, 0));
static_assert(GuildAdventure::LabClapReady(3, 0, 2));
static_assert(GuildAdventure::HoldFodderRescue(100, true, false, 10));
static_assert(GuildAdventure::HoldFodderRescue(70, true, false, 3));
static_assert(GuildAdventure::HoldFodderRescue(92, false, false, 0));
static_assert(!GuildAdventure::HoldFodderRescue(69, true, false, 10));
static_assert(!GuildAdventure::HoldFodderRescue(98, true, true, 10));
static_assert(!GuildAdventure::HoldFodderRescue(94, true, false, 2));
// Four attackers behind the leader and two to the sides at 1039 s.
static_assert([] {
    GuildAdventure::PackArc arc;
    for (float angle : { -2.41f, -2.36f, -2.12f, -1.42f, 0.5f, 1.71f })
        arc.Add(angle - 1.22f);
    return arc.Turn() != 0.0f && *std::max_element(arc.front, arc.front + arc.Steps) == 5;
}());
static_assert([] {
    GuildAdventure::PackArc arc;
    for (int i = 0; i < 4; ++i)
        arc.Add(i * arc.Pi / 2);
    return arc.Turn() == 0.0f;
}());
static_assert(GuildAdventure::TurnToPack(11, 11, 10.1f));
static_assert(!GuildAdventure::TurnToPack(10, 5, 6.0f));
static_assert(!GuildAdventure::TurnToPack(5, 3, 0.1f));
static_assert(!GuildAdventure::TurnToPack(1, 1, 1.0f));
static_assert(GuildAdventure::StepBackFromPack(6.0f, -0.75f, true));
static_assert(!GuildAdventure::StepBackFromPack(8.0f, -0.75f, true));
static_assert(GuildAdventure::StepBackFromPack(8.0f, -0.75f, false));
static_assert(GuildAdventure::StepBackFromPack(14.0f, -0.95f, false));
static_assert(!GuildAdventure::StepBackFromPack(14.0f, -0.95f, true));
static_assert(!GuildAdventure::StepBackFromPack(22.0f, -0.95f, false));
static_assert(!GuildAdventure::StepBackFromPack(8.0f, 0.25f, false));
static_assert(GuildAdventure::StepBackFromPack(19.0f, -0.99f, true, 8));
static_assert(GuildAdventure::StepBackFromPack(12.0f, -0.5f, true, 3));
static_assert(!GuildAdventure::StepBackFromPack(12.0f, -0.49f, true, 3));
static_assert(!GuildAdventure::StepBackFromPack(19.0f, -0.99f, true, 2));
static_assert(!GuildAdventure::StepBackFromPack(20.0f, -0.99f, false, 8));
static_assert(!GuildAdventure::LabHealerSide(-7451.3f, -929.6f));
static_assert(!GuildAdventure::LabHealerSide(-7450.1f, -936.5f));
static_assert(GuildAdventure::LabHealerSide(-7464.3f, -919.5f));
static_assert(!GuildAdventure::LabReformDue(6499, 4900));
static_assert(!GuildAdventure::LabReformDue(12000, 3249));
static_assert(GuildAdventure::LabReformDue(6500, 3250));
static_assert(GuildAdventure::LabReformDue(18000, 3300));
static_assert(GuildAdventure::SuppressionPatrolRisk(12468, 8.1f, 0.3f));
static_assert(GuildAdventure::SuppressionPatrolRisk(12458, 11.0f, 0.4f));
static_assert(!GuildAdventure::SuppressionPatrolRisk(12458, 11.0f, 9.0f));
static_assert(!GuildAdventure::SuppressionPatrolRisk(14023, 8.0f, 0.0f));
static_assert(!GuildAdventure::SuppressionPatrolRisk(12468, 21.0f, 0.0f));
static_assert(GuildAdventure::SuppressionDodgeCost(6.5f) == 0.0f);
static_assert(GuildAdventure::SuppressionDodgeCost(15.0f) > GuildAdventure::SuppressionDodgeCost(10.0f) + 15.0f);
static_assert(!GuildAdventure::SuppressionBlock(0, 27.0f, 38.0f));
static_assert(!GuildAdventure::SuppressionBlock(1, 8.0f, 72.0f));
static_assert(GuildAdventure::SuppressionBlock(1, 27.0f, 100.0f));
static_assert(GuildAdventure::SuppressionBlock(1, 8.0f, 60.0f));
static_assert(GuildAdventure::SuppressionBlock(2, 8.0f, 100.0f));
static_assert(!GuildAdventure::HatcherFireRisk(0, 1000));
static_assert(!GuildAdventure::HatcherFireRisk(1, 2333));
static_assert(GuildAdventure::HatcherFireRisk(1, 1700));
static_assert(GuildAdventure::HatcherFireRisk(2, 2333));
static_assert(!GuildAdventure::HatcherFireRisk(2, 2901));
static_assert(GuildAdventure::HatcherFireRisk(3, 3800));
static_assert(GuildAdventure::SuppressionSwarm(6, 62.4f));
static_assert(!GuildAdventure::SuppressionSwarm(2, 62.4f));
static_assert(!GuildAdventure::SuppressionSwarm(3, 80.0f));
static_assert(GuildAdventure::HoldSuppressionPack(14024, 13, false));
static_assert(!GuildAdventure::HoldSuppressionPack(14024, 2, false));
static_assert(!GuildAdventure::HoldSuppressionPack(14024, 13, true));
static_assert(!GuildAdventure::HoldSuppressionPack(12458, 13, false));
static_assert(GuildAdventure::HoldFiremawFollow(-7562.8f, -1018.0f, 449.2f, 2.7f));
static_assert(!GuildAdventure::HoldFiremawFollow(-7562.8f, -1018.0f, 449.2f, 17.0f));
static_assert(!GuildAdventure::HoldFiremawFollow(-7562.8f, -1018.0f, 408.0f, 2.7f));
static_assert(!GuildAdventure::HoldFiremawFollow(-7572.0f, -1034.0f, 449.2f, 2.7f));
static_assert(GuildAdventure::AtFiremawDoor(-7562.0f));
static_assert(GuildAdventure::HoldFiremawTankAction("tank assist", false, false));
static_assert(GuildAdventure::HoldFiremawTankAction("reach spell", false, false));
static_assert(GuildAdventure::HoldFiremawTankAction("reach melee", true, false));
static_assert(GuildAdventure::HoldFiremawTankAction("charge", true, true));
static_assert(!GuildAdventure::HoldFiremawTankAction("reach melee", true, true));
static_assert(!GuildAdventure::HoldFiremawTankAction("shield slam", false, true));
static_assert(!GuildAdventure::HoldFiremawTankAction("shield wall", false, false));
static_assert(!GuildAdventure::BlockFlameBuffet(6, 40));
static_assert(GuildAdventure::BlockFlameBuffet(7, 54));
static_assert(!GuildAdventure::BlockFlameBuffet(11, 55));
static_assert(GuildAdventure::BlockFlameBuffet(12, 100));
static_assert(!GuildAdventure::AtFiremawDoor(-7530.0f));
static_assert(!GuildAdventure::FiremawDoorSpot(-7544.6f));
static_assert(!GuildAdventure::FiremawDoorSpot(-7539.4f));
static_assert(!GuildAdventure::FiremawDoorSpot(-7596.0f));
static_assert(GuildAdventure::FiremawDoorSpot(-7558.0f));
static_assert(GuildAdventure::FiremawDoorSpot(-7575.2f));
static_assert(GuildAdventure::VaelWaitForLead(4000, 721, false));
static_assert(GuildAdventure::VaelWaitForLead(4000, 721, true));
static_assert(!GuildAdventure::VaelWaitForLead(3100, 3600, false));
static_assert(GuildAdventure::VaelWaitForLead(3100, 3600, true));
static_assert(!GuildAdventure::VaelWaitForLead(5400, 5800, true));
static_assert(!GuildAdventure::VaelWaitForLead(8500, 721, true));
static_assert(GuildAdventure::VaelBurstTarget(true, false, 0, 0));
static_assert(!GuildAdventure::VaelBurstTarget(false, true, 8499, 9000));
static_assert(!GuildAdventure::VaelBurstTarget(false, false, 20000, 20000));
static_assert(!GuildAdventure::VaelBurstTarget(false, true, 20000, 5799));
static_assert(GuildAdventure::VaelBurstTarget(false, true, 20000, 5800));
static_assert(GuildAdventure::VaelFrostBurst(false, false, 0) == 12472);
static_assert(GuildAdventure::VaelFrostBurst(true, true, 20000) == 0);
static_assert(GuildAdventure::VaelFrostBurst(false, true, 19999) == 0);
static_assert(GuildAdventure::VaelFrostBurst(false, true, 20500) == 11958);
static_assert(GuildAdventure::VaelFrostBurst(false, false, 21000) == 12472);
static_assert(GuildAdventure::VaelFrostBurst(false, false, 45000) == 0);

// 258: after the kill a breath tick killed the tank 3.027 s before
// expiry. The closest priest was 42 yd away by then.
static_assert(GuildAdventure::VaelShieldWindow(true, false, true, true, false) >= 3027);
static_assert(GuildAdventure::VaelShieldWindow(true, false, true, false, true) >= 3027);
static_assert(GuildAdventure::VaelShieldWindow(true, true, true, true, false) == 2100);
static_assert(GuildAdventure::VaelShieldWindow(true, false, false, false, false) == 2100);
static_assert(GuildAdventure::VaelShieldWindow(false, true, false, false, false) == 5250);
// 260: 709 of 1264 absorb spent 3038 ms before expiration. Leave the
// full shield for the last tick when both damage reductions are up.
static_assert(GuildAdventure::VaelShieldWindow(true, false, true, true, true) == 2100);
static_assert(!GuildAdventure::VaelShieldReach(42.0f, true));
static_assert(GuildAdventure::VaelShieldReach(36.0f, true));
static_assert(!GuildAdventure::VaelShieldReach(31.0f, false));

// 259: Garrik and the off-tank chose the same point at the skull.
static_assert(GuildAdventure::CaptainCleaveRisk(2577, 64.2f, 0.4f));
static_assert(!GuildAdventure::CaptainCleaveRisk(2577, 64.2f, 12.0f));
static_assert(!GuildAdventure::CaptainCleaveRisk(3610, 60.0f, 0.4f));
static_assert(!GuildAdventure::CaptainCleaveRisk(3093, 100.0f, 0.4f));
static_assert(!GuildAdventure::CaptainRear(-0.15f, 9.0f));
static_assert(!GuildAdventure::CaptainRear(-0.97f, 4.0f));
static_assert(GuildAdventure::CaptainRear(-0.95f, 9.0f));

// 276: Follow cancelled the mage's retreat. Frostbolt kept the mage
// in front of the Captain, 5.3 yd from the current tank.
static_assert(GuildAdventure::HoldWhelpChase(14022, false, false));
static_assert(GuildAdventure::HoldWhelpChase(14025, true, true));
static_assert(!GuildAdventure::HoldWhelpChase(14023, true, false));
static_assert(!GuildAdventure::HoldWhelpChase(12468, false, true));
static_assert(!GuildAdventure::HoldWhelpChase(12017, true, true));
static_assert(!GuildAdventure::HoldWhelpChase(14026, false, false));
static_assert(GuildAdventure::HoldWhelpChase(14025, true, false, 21, true));
static_assert(!GuildAdventure::HoldWhelpChase(14025, true, false, 2, true));
static_assert(!GuildAdventure::HoldWhelpChase(14025, true, false, 21, false));
static_assert(!GuildAdventure::HoldWhelpChase(12468, true, false, 21, true));
static_assert(GuildAdventure::CanAdvancePastWhelps(12, 1, 2));
static_assert(!GuildAdventure::CanAdvancePastWhelps(1, 0, 4));
static_assert(!GuildAdventure::CanAdvancePastWhelps(5, 2, 1));
static_assert(!GuildAdventure::CanAdvancePastWhelps(13, 1, 4));
static_assert(!GuildAdventure::CanAdvancePastWhelps(13, 2, 3));
static_assert(GuildAdventure::CanAdvancePastWhelps(16, 2, 4));
static_assert(!GuildAdventure::CanAdvancePastWhelps(17, 3, 5));
static_assert(GuildAdventure::SuppressionFocusSafe(800, 200));
static_assert(!GuildAdventure::SuppressionFocusSafe(799, 0));
static_assert(!GuildAdventure::SuppressionFocusSafe(1000, 401));
static_assert(!GuildAdventure::SuppressionFocusSafe(4000, 3200));
static_assert(GuildAdventure::HoldCaptainFollow(427.9f, 11.5f, true));
static_assert(GuildAdventure::HoldCaptainFollow(427.9f, 10.0f, true));
static_assert(!GuildAdventure::HoldCaptainFollow(427.9f, 30.0f, true));
static_assert(!GuildAdventure::HoldCaptainFollow(444.0f, 11.5f, true));
static_assert(!GuildAdventure::HoldCaptainFollow(427.9f, 11.5f, false));
static_assert(GuildAdventure::BreakCastForCleave(false, true, 5.3f, 0.68f));
static_assert(!GuildAdventure::BreakCastForCleave(true, true, 5.3f, 0.68f));
static_assert(!GuildAdventure::BreakCastForCleave(false, false, 5.3f, 0.68f));
static_assert(!GuildAdventure::BreakCastForCleave(false, true, 5.3f, -0.8f));
static_assert(!GuildAdventure::BreakCastForCleave(false, true, 12.1f, 0.68f));

// 260: Flamescale (-7531,-945), Rowan (-7536,-945), second Seether
// (-7581,-945). The actual landing was near (-7586,-954).
static_assert(GuildAdventure::ChargeTowardPack(-5, 0, -50, 0));
static_assert(GuildAdventure::ChargeTowardPack(-5, -1, -50, 0));
static_assert(!GuildAdventure::ChargeTowardPack(5, 0, -50, 0));
static_assert(!GuildAdventure::ChargeTowardPack(0, -5, -50, 0));
static_assert(!GuildAdventure::ChargeTowardPack(-5, 0, -80, 0));
static_assert(!GuildAdventure::ChargeTowardPack(0, 0, -50, 0));

// BWL 239, 0.7 seconds before the second Knock Away.
constexpr auto BeforeKnock = [] {
    GuildAdventure::RaidTankThreat t;
    for (float v : { 13542.0f, 14501.81f, 22332.8f, 8200.0f })
        t.AddTank(v);
    return t;
}();
static_assert(BeforeKnock.Hold(16609.98f));
static_assert(BeforeKnock.Hold(13000.0f));
static_assert(!BeforeKnock.Hold(11000.0f));
static_assert(!GuildAdventure::RaidTankThreat{}.Hold(0.0f));
static_assert(GuildAdventure::RaidTankThreat{22000.0f, 8000.0f}.Hold(9400.0f));
static_assert(!GuildAdventure::RaidTankThreat{22000.0f, 20500.0f}.Hold(16609.98f));

// BWL 247. Deep Freeze hit for 6917 just before the threat drop.
constexpr GuildAdventure::RaidTankThreat Gate{44000.0f, 17500.0f};
// 249. Rowan led the reserve at the first Time Lapse.
constexpr GuildAdventure::RaidTankThreat Lapse{9300.0f, 6800.0f};
static_assert(Lapse.HoldForLapse(7900.0f, true));
static_assert(Lapse.HoldForLapse(4500.0f, true));
static_assert(!Lapse.HoldForLapse(3900.0f, true));
static_assert(Lapse.HoldForLapse(0.0f, true, 8000.0f));
static_assert(GuildAdventure::RaidTankThreat{5000.0f, 0.0f}.HoldForLapse(0.0f, true));
static_assert(!GuildAdventure::RaidTankThreat{5000.0f, 0.0f}.HoldForLapse(0.0f, false));
static_assert(GuildAdventure::RaidTankThreat{}.HoldForLapse(0.0f, false));
static_assert(GuildAdventure::NeedsFlameCover(16.0f, 0.58f, true));
static_assert(GuildAdventure::NeedsFlameCover(13.0f, 0.60f, false));
static_assert(!GuildAdventure::NeedsFlameCover(16.0f, -0.95f, true));
static_assert(!GuildAdventure::NeedsFlameCover(34.0f, 0.98f, true));
static_assert(GuildAdventure::HoldBoneVolley(11, 30));
static_assert(GuildAdventure::HoldBoneVolley(2, 4));
static_assert(!GuildAdventure::HoldBoneVolley(1, 4));
static_assert(!GuildAdventure::HoldBoneVolley(0, 0));
static_assert(GuildAdventure::NeedsLabCover(37.3f, 2800, false));
static_assert(!GuildAdventure::NeedsLabCover(50.0f, 3000, false));
static_assert(GuildAdventure::NeedsLabCover(60.0f, 3400, true));
static_assert(!GuildAdventure::NeedsLabCover(70.0f, 4100, true));
static_assert(GuildAdventure::NeedsLabCover(58.0f, 2600, false));
static_assert(!GuildAdventure::NeedsLabCover(58.0f, 3400, false));
static_assert(GuildAdventure::LabIceBlock(64.3f, 2396, true));
static_assert(!GuildAdventure::LabIceBlock(64.3f, 2396, false));
static_assert(GuildAdventure::LabIceBlock(49.0f, 2601, false));
static_assert(!GuildAdventure::LabIceBlock(80.0f, 3500, true));
static_assert(GuildAdventure::LabScoutTime(4000, 30000) == 5000);
static_assert(GuildAdventure::LabScoutTime(4000, 250) == 4250);
static_assert(GuildAdventure::LabInstantHeal(45.73f, 1986));
static_assert(GuildAdventure::LabInstantHeal(49.0f, 2601));
static_assert(GuildAdventure::LabInstantHeal(58.0f, 2300));
static_assert(!GuildAdventure::LabInstantHeal(58.0f, 2600));
static_assert(!GuildAdventure::LabInstantHeal(100.0f, 2200));
static_assert(GuildAdventure::IsDrakeFlank("flamegor rear flank"));
static_assert(GuildAdventure::IsDrakeFlank("firemaw rear flank"));
static_assert(GuildAdventure::IsDrakeFlank("ebonroc rear flank"));
static_assert(GuildAdventure::IsDrakeFlank("nefarian rear flank"));
static_assert(!GuildAdventure::IsDrakeFlank("rear flank"));
static_assert(!GuildAdventure::IsDrakeFlank("avoid aoe"));
static_assert(!GuildAdventure::TakeBuffet(28899, 1.0f));
static_assert(GuildAdventure::TakeBuffet(28900, 0.98f));
static_assert(!GuildAdventure::TakeBuffet(29250, -0.5f));
static_assert(GuildAdventure::TakeBuffet(29750, 1.0f));
static_assert(!GuildAdventure::TakeBuffet(30000, 1.0f));
static_assert(GuildAdventure::RazorNeedsSpace(5.2f, 0.5f, false));
// 264: Pipwick was 28 yards out directly in front. A straight walk
// to the rear flank took him through the Cleave arc.
static_assert(GuildAdventure::RazorRangedOffset(0.0f, 2.1353f) == 1.0f);
static_assert(GuildAdventure::RazorRangedOffset(0.25f, 2.1353f) == 1.25f);
static_assert(GuildAdventure::RazorRangedOffset(1.3f, 2.1353f) == 2.1353f);
static_assert(GuildAdventure::RazorRangedOffset(3.14f, 2.1353f) == 2.1353f);
static_assert(GuildAdventure::RazorNeedsSpace(6.0f, 0.12f, false));
static_assert(!GuildAdventure::RazorNeedsSpace(5.8f, -0.95f, false));
static_assert(GuildAdventure::RazorNeedsSpace(16.0f, -0.9f, true));
static_assert(!GuildAdventure::RazorNeedsSpace(22.0f, -0.6f, true));
static_assert(!GuildAdventure::RazorNeedsSpace(42.0f, 1.0f, true));
static_assert(!GuildAdventure::RazorReserveInPlace(5.2f, -0.95f, 6.0f));
static_assert(!GuildAdventure::RazorReserveInPlace(5.2f, 0.99f, 6.0f));
static_assert(GuildAdventure::RazorReserveInPlace(5.2f, 0.30f, 6.0f));
static_assert(!GuildAdventure::RazorReserveInPlace(2.5f, 0.30f, 6.0f));
static_assert(!GuildAdventure::RazorReserveInPlace(6.7f, 0.30f, 6.0f));
static_assert(!GuildAdventure::PursuesDrakonids(-1261.0f, -1210.0f));
static_assert(GuildAdventure::PursuesDrakonids(-1221.0f, -1172.0f));
static_assert(GuildAdventure::PursuesDrakonids(-1171.0f, -1145.0f));
static_assert(!GuildAdventure::PursuesDrakonids(-1145.0f, -1172.0f));
static_assert(Gate.Hold(18800.0f, 8000.0f));
static_assert(!Gate.Hold(18800.0f));
static_assert(!Gate.Hold(13000.0f, 8000.0f));
static_assert(!GuildAdventure::PastBroodlordGate(-7594.0f, -7570.0f));
static_assert(GuildAdventure::PastBroodlordGate(-7570.0f, -7554.0f));
static_assert(!GuildAdventure::PastBroodlordGate(-7563.0f, -7565.0f));
static_assert(!GuildAdventure::PastBroodlordGate(-7570.0f, -7568.9f));
static_assert(GuildAdventure::LashlayerStrikeWindow(-8500, 6635));
static_assert(GuildAdventure::LashlayerStrikeWindow(1500, 7399));
static_assert(!GuildAdventure::LashlayerStrikeWindow(1501, 7399));
static_assert(!GuildAdventure::LashlayerStrikeWindow(0, 8000));
static_assert(GuildAdventure::BroodlordCleaveRisk(2205, 1.7f, true));
static_assert(!GuildAdventure::BroodlordCleaveRisk(2205, 12.0f, true));
static_assert(!GuildAdventure::BroodlordCleaveRisk(3205, 1.7f, true));
static_assert(!GuildAdventure::BroodlordCleaveRisk(2205, 1.7f, false));
static_assert(GuildAdventure::WyrmguardSlot(false, -961.01f) == 1);
static_assert(GuildAdventure::WyrmguardSlot(false, -956.29f) == 0);
static_assert(GuildAdventure::WyrmguardSlot(false, -951.74f) == 2);
static_assert(GuildAdventure::WyrmguardSlot(true, -1053.58f) == 1);
static_assert(GuildAdventure::WyrmguardSlot(true, -1045.13f) == 0);
static_assert(GuildAdventure::WyrmguardSlot(true, -1035.77f) == 2);

// MC 209. All four warriors spent Thunder Clap by +661 ms. The two
// trailing adds passed through the tanks at +2.3 s and hit Seraphina.
using GuildAdventure::FireswornClapReady;
static_assert(FireswornClapReady(0, 8, 3, 414));
static_assert(!FireswornClapReady(1, 8, 2, 414));
static_assert(FireswornClapReady(1, 8, 4, 1302));
static_assert(!FireswornClapReady(2, 8, 4, 1302));
static_assert(FireswornClapReady(2, 8, 7, 1793));
static_assert(!FireswornClapReady(3, 8, 7, 1793));
static_assert(FireswornClapReady(3, 8, 8, 2290));
static_assert(FireswornClapReady(3, 5, 5, 2000));
static_assert(FireswornClapReady(3, 8, 2, 2500));
static_assert(!FireswornClapReady(3, 8, 1, 3000));

// MC 200. A single target was safe while Baelor built threat on the second Giant.
constexpr RaidPackThreat FirstGiant(2680.0f, 129480.0f, 4626, 4000);
constexpr RaidPackThreat SecondGiant(1098.0f, 129480.0f, 4626, 4000);
static_assert(!FirstGiant.HoldArea(0, true, true));
static_assert(!SecondGiant.WaitForPack() && SecondGiant.checkSingle && SecondGiant.HoldArea(0, true, true));

// A new enemy starts its own opening interval however long the pull has lasted.
constexpr RaidPackThreat FreshAdd(8.61f, 10000.0f, 0, 4000);
static_assert(FreshAdd.WaitForPack() && FreshAdd.DelayTopOff());
static_assert(!RaidPackThreat(125, 10000, 25, 4000).DelayTopOff());
static_assert(!RaidPackThreat(1690, 10000, 25, 4000).WaitForPack());

// MC 202. A 15,260 HP Lava Spawn entered at 257716 ms, ahead of
// Sweeping Strikes at 257982 ms and the full pack check at 258355 ms.
static_assert(RaidPackThreat::Reserve(15260) == 1500);
static_assert(RaidPackThreat(0, 15260, 257747 - 257716, 4000).WaitForPack());
static_assert(!RaidPackThreat(1500, 15260, 258355 - 257716, 4000).WaitForPack());

// The tank leads recorded at Blizzard and Multi-Shot were already too low
// even if the caster had no threat.
constexpr RaidPackThreat Imp(334.0f, 9432.0f, 8289, 4000);
constexpr RaidPackThreat Destroyer(332.0f, 149895.0f, 8041, 4000);
static_assert(!Imp.checkSingle && Imp.HoldArea(0, false, true));
static_assert(!Destroyer.checkSingle && Destroyer.HoldArea(0, false, true));
static_assert(!Destroyer.HoldArea(0, false, false));

// MC 206. Challenging Shout pinned Sulfuron to the tank at 1841 threat
// while Blizzard had 2450 and Volley 2658. The priests were still alive.
constexpr RaidPackThreat Sulfuron(1841.0f, 439800.0f, 10500, 4000);
static_assert(!Sulfuron.checkSingle && Sulfuron.HoldArea(2450, false, true));
static_assert(Sulfuron.HoldArea(2658, false, true));
static_assert(!RaidPackThreat(4500, 439800, 11500, 4000).HoldArea(2658, false, true));

// The second Rajaxx wave in AQ20 201 was still running after the
// four-second lead. The same enemy later moving away must not get a reset.
constexpr bool WaveReachesTank()
{
    RaidPackApproach wave(860095);
    if (wave.Age(860095, 4000, true) || wave.Age(864238, 4000, true) || wave.Age(866235, 4000, false))
        return false;
    return wave.Age(870235, 4000, true) == 4000 && wave.Age(874235, 4000, false) == 8000;
}
static_assert(WaveReachesTank());
static_assert(RaidPackApproach(100).Age(9100, 4000, true) == 1000);
static_assert(RaidPackApproach(100).Age(3100, 1000, true) == 1000);
static_assert(RaidPackApproach(100).Age(3100, 0, true) == 3000);
static_assert(RaidPackApproach(0xFFFFFF00u).Age(0x2000, 4000, true) == 448);

// In the lab two Hounds had less than 850 tank threat eleven seconds
// after contact. Safe targets were still in range for the raid.
constexpr RaidPackThreat Hound(753, 47160, 11250, 4000);
static_assert(Hound.HoldArea(0, false, true));
static_assert(Hound.HoldSingle(true) && !Hound.HoldSingle(false));
static_assert(SecondGiant.HoldSingle(false));
static_assert(!FirstGiant.HoldArea(0, false, true));

// A lead that suffices at range can be too small in melee.
constexpr RaidPackThreat Stable(2000.0f, 50000.0f, 9500, 4000);
static_assert(Stable.HoldArea(700, true, true) && !Stable.HoldArea(700, false, true));
static_assert(!Stable.HoldArea(0, true, true));
static_assert(RaidPackThreat(0, 2000, 1999, 1000).checkSingle);
static_assert(!RaidPackThreat(0, 2000, 2000, 1000).checkSingle);
static_assert(!RaidPackThreat(0, 2000, 10000, 6000).checkSingle);
