#include <AstrOsServoUtils.hpp>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <vector>

TEST(ServoUtils, GetMicroSecondsAsStep)
{
    auto freq = 50.0;                // 50 Hz
    auto freq_us = 1000000.0 / freq; // frequency in microseconds

    auto step1 = GetMicroSecondsAsStep(500, freq_us);
    auto step2 = GetMicroSecondsAsStep(1200, freq_us);
    auto step3 = GetMicroSecondsAsStep(2500, freq_us);

    EXPECT_EQ(102, step1);
    EXPECT_EQ(246, step2);
    EXPECT_EQ(512, step3);
}

TEST(ServoUtils, GetMicroSecondsAsMapPosition)
{
    auto freq = 50;                 // 50 Hz
    auto freq_us = 1000000l / freq; // frequency in microseconds

    auto positionA = MicroSecondsToMapPosition(500, freq_us, 102, 512, 360);
    auto positionB = MicroSecondsToMapPosition(1200, freq_us, 102, 512, 360);
    auto positionC = MicroSecondsToMapPosition(2500, freq_us, 102, 512, 360);

    EXPECT_EQ(0, positionA);
    EXPECT_EQ(126, positionB);
    EXPECT_EQ(359, positionC);
}

TEST(ServoUtils, CalculateStepMap)
{
    auto map = new uint16_t[360];

    auto step = CalculateStepMap(50, map, 360);

    EXPECT_EQ(1.1389, std::round(step * 10000) / 10000.0);

    EXPECT_EQ(102, (int)map[0]);

    EXPECT_EQ(203, (int)map[89]);

    EXPECT_EQ(511, (int)map[359]);

    delete[] map;
}

TEST(ServoUtils, GetRelativeRequestedPosition)
{
    auto positionA = GetRelativeRequestedPosition(0, 359, 0);
    auto positionB = GetRelativeRequestedPosition(0, 359, 50);
    auto positionC = GetRelativeRequestedPosition(0, 359, 100);

    auto positionD = GetRelativeRequestedPosition(33, 326, 0);
    auto positionE = GetRelativeRequestedPosition(33, 326, 50);
    auto positionF = GetRelativeRequestedPosition(33, 326, 100);

    auto positionG = GetRelativeRequestedPosition(179, 326, 0);
    auto positionH = GetRelativeRequestedPosition(179, 326, 50);
    auto positionI = GetRelativeRequestedPosition(179, 326, 100);

    EXPECT_EQ(0, positionA);
    EXPECT_EQ(179, positionB);
    EXPECT_EQ(359, positionC);

    EXPECT_EQ(33, positionD);
    EXPECT_EQ(179, positionE);
    EXPECT_EQ(326, positionF);

    EXPECT_EQ(179, positionG);
    EXPECT_EQ(252, positionH);
    EXPECT_EQ(326, positionI);
}

// T-001: worst-case travel deadline for the Maestro release check.
// Physical model over the 0-3000 us guard range, true Maestro units:
//   speed unit = 0.25 us / 10 ms  -> cruise = 120000 / speed ms
//   accel unit = 0.25 us / 10 ms / 80 ms -> speed grows `accel` units per 80 ms
// Trapezoid (cap reached, speed^2 <= 1500*accel): cruise + 80*speed/accel.
// Triangle (cap never reached):                   sqrt(38400000 / accel).
// No multiplier: the guard range (3000 us vs a real sweep of <= 2000 us) is
// the margin. All ceilings.
TEST(ServoUtils, WorstCaseTravelMsSpeedOnlyUnlimitedTreatedAs255)
{
    EXPECT_EQ(471, WorstCaseTravelMs(0, 0));
    EXPECT_EQ(471, WorstCaseTravelMs(255, 0));
}

TEST(ServoUtils, WorstCaseTravelMsSpeedOnlySlowestIsFinite)
{
    // speed 1 formerly never released (fractional increment truncated to 0)
    EXPECT_EQ(120000, WorstCaseTravelMs(1, 0));
}

TEST(ServoUtils, WorstCaseTravelMsSpeedOnlyMidRange)
{
    EXPECT_EQ(12000, WorstCaseTravelMs(10, 0));
    EXPECT_EQ(6000, WorstCaseTravelMs(20, 0));
}

TEST(ServoUtils, WorstCaseTravelMsTrapezoidAddsRampToCruise)
{
    // accel only adds a ramp; it is not a speed cap
    EXPECT_EQ(6800, WorstCaseTravelMs(20, 2));  // 6000 + 800
    EXPECT_EQ(7600, WorstCaseTravelMs(20, 1));  // 6000 + 1600
    EXPECT_EQ(12400, WorstCaseTravelMs(10, 2)); // 12000 + 400
    EXPECT_EQ(24400, WorstCaseTravelMs(5, 1));  // 24000 + 400
}

TEST(ServoUtils, WorstCaseTravelMsTrapezoidRampCeilsAndIsSmallForHighAccel)
{
    EXPECT_EQ(12016, WorstCaseTravelMs(10, 50)); // 12000 + ceil(800/50)=16
    EXPECT_EQ(120080, WorstCaseTravelMs(1, 1));  // 120000 + 80
}

TEST(ServoUtils, WorstCaseTravelMsTriangleWhenCapNeverReached)
{
    // unlimited speed with low accel: servo never reaches speed 255
    EXPECT_EQ(6197, WorstCaseTravelMs(0, 1)); // ceil(sqrt(38400000))
    EXPECT_EQ(4382, WorstCaseTravelMs(0, 2)); // ceil(sqrt(19200000))
    EXPECT_EQ(2772, WorstCaseTravelMs(0, 5)); // ceil(sqrt(7680000))
    // accel 1 with a fast speed formerly never released
    EXPECT_EQ(6197, WorstCaseTravelMs(200, 1));
}

TEST(ServoUtils, WorstCaseTravelMsRegimeBoundaryIsContinuous)
{
    // 255^2 = 65025: accel 43 (1500*43 = 64500) is triangle, accel 44 (66000) is trapezoid
    EXPECT_EQ(945, WorstCaseTravelMs(255, 43));
    EXPECT_EQ(935, WorstCaseTravelMs(255, 44));
}

TEST(ServoUtils, WorstCaseTravelMsClampsOutOfRangeInputs)
{
    // negative or >255 values from a bad parse behave like the nearest bound
    EXPECT_EQ(471, WorstCaseTravelMs(-5, -1));
    EXPECT_EQ(551, WorstCaseTravelMs(999, 300)); // (255,255): 471 + 80
}

// Policy layer: the deadline CheckServos actually uses: the greater of the
// channel's release floor (T-010; MAESTRO_RELEASE_DEFAULT_MS = 5 s, T-005's
// floor) and the physical model plus 10 % (ceiling).
TEST(ServoUtils, ServoReleaseDeadlineMsAppliesFloorWhenModelIsFaster)
{
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 0, MAESTRO_RELEASE_DEFAULT_MS));    // model 471  -> 519
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(255, 44, MAESTRO_RELEASE_DEFAULT_MS)); // model 935  -> 1029
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 5, MAESTRO_RELEASE_DEFAULT_MS));    // model 2772 -> 3050
}

TEST(ServoUtils, ServoReleaseDeadlineMsAddsTenPercentWhenModelIsSlower)
{
    EXPECT_EQ(6600, ServoReleaseDeadlineMs(20, 0, MAESTRO_RELEASE_DEFAULT_MS));  // 6000 + 600
    EXPECT_EQ(7480, ServoReleaseDeadlineMs(20, 2, MAESTRO_RELEASE_DEFAULT_MS));  // 6800 + 680 (the reported bug case)
    EXPECT_EQ(13640, ServoReleaseDeadlineMs(10, 2, MAESTRO_RELEASE_DEFAULT_MS)); // 12400 + 1240
    EXPECT_EQ(26400, ServoReleaseDeadlineMs(5, 0, MAESTRO_RELEASE_DEFAULT_MS));  // 24000 + 2400
    EXPECT_EQ(26840, ServoReleaseDeadlineMs(5, 1, MAESTRO_RELEASE_DEFAULT_MS));  // 24400 + 2440
    EXPECT_EQ(132000, ServoReleaseDeadlineMs(1, 0, MAESTRO_RELEASE_DEFAULT_MS)); // 120000 + 12000
}

TEST(ServoUtils, ServoReleaseDeadlineMsMarginCeilsAndCrossesFloorNearFourAndAHalfSeconds)
{
    // 10 % of 4382 is 438.2 -> 439; 4821 < 5000 so the floor wins
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 2, MAESTRO_RELEASE_DEFAULT_MS)); // model 4382
    // speed 26 -> cruise ceil(120000/26) = 4616; +462 = 5078 > 5000 so the model wins
    EXPECT_EQ(5078, ServoReleaseDeadlineMs(26, 0, MAESTRO_RELEASE_DEFAULT_MS));
}

// T-010: the floor is the channel's own release time. It is a floor, never a
// cap: a slow move still gets its modeled travel plus 10 %.
TEST(ServoUtils, ServoReleaseDeadlineMsUsesTheChannelFloorWhenItExceedsTheModel)
{
    EXPECT_EQ(15000, ServoReleaseDeadlineMs(0, 0, 15000)); // model 519: an actuator's 15 s wins
    EXPECT_EQ(30000, ServoReleaseDeadlineMs(5, 0, 30000)); // model 26400 < 30000
    EXPECT_EQ(1000, ServoReleaseDeadlineMs(0, 0, 1000));   // a floor below 5 s releases sooner
}

TEST(ServoUtils, ServoReleaseDeadlineMsKeepsTheModelWhenItExceedsTheChannelFloor)
{
    EXPECT_EQ(26400, ServoReleaseDeadlineMs(5, 0, 10000)); // 24000 + 2400 > 10000
    EXPECT_EQ(6600, ServoReleaseDeadlineMs(20, 0, 6000));  // 6000 + 600 > 6000
    EXPECT_EQ(5078, ServoReleaseDeadlineMs(26, 0, 1000));  // 4616 + 462 > 1000
}

// Maestro Set Target payload (T-006): the target is in quarter-microseconds,
// split low 7 bits / high 7 bits. Both the pre-position and the target frame
// in MaestroModule::setServoPosition go through this, so a µs value encodes
// identically wherever it is used; 0 (servo off) stays 0.
TEST(ServoUtils, EncodeMaestroTargetZeroIsOff)
{
    uint8_t lo = 0xFF, hi = 0xFF;
    EncodeMaestroTarget(0, lo, hi);
    EXPECT_EQ(0x00, lo);
    EXPECT_EQ(0x00, hi);
}

TEST(ServoUtils, EncodeMaestroTargetScalesToQuarterMicroseconds)
{
    uint8_t lo = 0, hi = 0;

    EncodeMaestroTarget(500, lo, hi); // 2000
    EXPECT_EQ(0x50, lo);
    EXPECT_EQ(0x0F, hi);

    EncodeMaestroTarget(1500, lo, hi); // 6000 -- a raw 1500 would be 0x5C 0x0B (375 us)
    EXPECT_EQ(0x70, lo);
    EXPECT_EQ(0x2E, hi);

    EncodeMaestroTarget(2500, lo, hi); // 10000
    EXPECT_EQ(0x10, lo);
    EXPECT_EQ(0x4E, hi);
}

// T-010: MaestroModule holds `servo_channel channels[24] = {};`. A
// `{}`-initialized channel must release on the 5 s default, never on a 0 ms floor.
TEST(ServoUtils, ABraceInitializedChannelArrayReadsTheDefaultReleaseTime)
{
    servo_channel channels[3] = {};
    for (const auto &ch : channels)
    {
        EXPECT_EQ(MAESTRO_RELEASE_DEFAULT_MS, ch.releaseMs);
        EXPECT_EQ(5000, ch.releaseMs);
    }
}

// T-010 amendment (Jeff): an out-of-range floor (a memset struct, a future
// writer) falls back to the default instead of releasing at the model alone.
TEST(ServoUtils, ServoReleaseDeadlineMsClampsAnOutOfRangeFloorToTheDefault)
{
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 0, 0));      // model 519: would release at ~0.5 s
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 0, 999));    // just below MIN
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 0, 120001)); // just above MAX
    EXPECT_EQ(5000, ServoReleaseDeadlineMs(0, 0, -1));
    EXPECT_EQ(120000, ServoReleaseDeadlineMs(0, 0, 120000)); // MAX itself is in range
}

namespace
{
    servo_channel channel(bool enabled, bool isServo, bool on)
    {
        servo_channel ch = {};
        ch.enabled = enabled;
        ch.isServo = isServo;
        ch.on = on;
        return ch;
    }
} // namespace

// T-010 amendment (Jeff): after a reload, a servo left energized but no longer
// tracked (disabled by the new config, or not re-armed because homing failed)
// must be sent an off, or it stays powered until power-cycle.
TEST(ServoUtils, ChannelsToReleaseAfterReloadPicksEnergizedChannelsHomingDidNotRearm)
{
    servo_channel channels[6] = {
        channel(false, true, false), // 0: was energized, now disabled -> release
        channel(true, true, true),   // 1: was energized, homing re-armed it -> keep
        channel(true, true, false),  // 2: was energized, homing failed to re-arm -> release
        channel(true, false, false), // 3: was energized, now an enabled digital output -> keep (homing set its level)
        channel(false, true, false), // 4: not energized before -> nothing to do
        channel(false, false, false) // 5: was energized, now disabled digital -> release
    };
    uint32_t pending = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5);
    EXPECT_EQ((1u << 0) | (1u << 2) | (1u << 5), ChannelsToReleaseAfterReload(pending, channels, 6));
    EXPECT_EQ(0u, ChannelsToReleaseAfterReload(0, channels, 6));
}

// T-010 (PR #66 review): `on` means a release is coming only for a servo.
// CheckServos never releases a digital channel, so a slider move (since T-015
// the only command a disabled channel takes) that reaches a channel the reload
// made disabled digital must not discard its pending off.
TEST(ServoUtils, ChannelsToReleaseAfterReloadIgnoresOnForADisabledDigitalChannel)
{
    servo_channel channels[3] = {
        channel(false, false, true), // 0: disabled digital, then slider-moved -> release (nothing else would)
        channel(false, true, true),  // 1: disabled servo, then slider-moved -> keep (its normal release takes over)
        channel(true, false, true)   // 2: enabled digital, then commanded -> keep (homing set its level)
    };
    EXPECT_EQ(1u << 0, ChannelsToReleaseAfterReload(0b111u, channels, 3));
}

// T-010: one INFO line per module shows the release times a board applied, so
// a log-only padawan can prove what it parsed (QA case 21).
TEST(ServoUtils, FormatReleaseTimesListsEnabledServosOffTheDefault)
{
    servo_channel channels[4] = {};
    channels[0] = channel(true, true, false);
    channels[1] = channel(true, true, false);
    channels[1].releaseMs = 15000;
    channels[2] = channel(true, false, false); // digital: never released, not listed
    channels[2].releaseMs = 30000;
    channels[3] = channel(false, true, false); // disabled: not listed
    channels[3].releaseMs = 30000;
    EXPECT_EQ("ch1 15000 ms; others 5000 ms", FormatReleaseTimes(channels, 4));

    servo_channel defaults[2] = {channel(true, true, false), channel(true, true, false)};
    EXPECT_EQ("all 5000 ms (default)", FormatReleaseTimes(defaults, 2));
}

// T-010 (PR #66 review): CheckServos' per-tick handling of servos a reload left
// energized. A bit clears only once its off is queued, so a failed enqueue
// retries next tick instead of leaving the servo powered.
TEST(ServoUtils, StepReloadReleaseClearsABitOnlyOnceItsOffIsQueued)
{
    servo_channel channels[4] = {channel(false, true, false), channel(false, true, false), channel(true, true, true),
                                 channel(false, true, false)};
    std::vector<int> tried;
    auto outcome = StepReloadRelease(0b1111u, channels, 4, false,
                                     [&](int i)
                                     {
                                         tried.push_back(i);
                                         if (i == 1)
                                         {
                                             return ReloadOffResult::QueueFull;
                                         }
                                         if (i == 3)
                                         {
                                             return ReloadOffResult::SendBusy;
                                         }
                                         return ReloadOffResult::Queued;
                                     });
    EXPECT_EQ((std::vector<int>{0, 1, 3}), tried); // ch2 was re-armed: no off
    EXPECT_EQ(0b1010u, outcome.pending);           // ch1 and ch3 retry next tick
    EXPECT_EQ(0b0001u, outcome.released);
    EXPECT_EQ(0b0010u, outcome.queueFull);
    EXPECT_EQ(0b1000u, outcome.sendBusy);
    EXPECT_EQ(0u, outcome.noMemory);
}

TEST(ServoUtils, StepReloadReleaseRetriesANoMemoryFailure)
{
    servo_channel channels[1] = {channel(false, true, false)};
    auto outcome = StepReloadRelease(0b1u, channels, 1, false, [](int) { return ReloadOffResult::NoMemory; });
    EXPECT_EQ(0b1u, outcome.pending);
    EXPECT_EQ(0b1u, outcome.noMemory);
    EXPECT_EQ(0u, outcome.released);
}

TEST(ServoUtils, StepReloadReleaseWaitsWhileLoading)
{
    // Homing hasn't re-armed its channels yet: no off may go out.
    servo_channel channels[1] = {channel(true, true, false)};
    bool called = false;
    auto outcome = StepReloadRelease(0b1u, channels, 1, true,
                                     [&](int)
                                     {
                                         called = true;
                                         return ReloadOffResult::Queued;
                                     });
    EXPECT_FALSE(called);
    EXPECT_EQ(0b1u, outcome.pending);
    EXPECT_EQ(0u, outcome.released);
}

// T-015: a reload that disables a digital output drives it to its off level
// once, the level HomeServos homes an enabled digital channel at.
TEST(ServoUtils, DigitalOffLevelUsIs500Or2500WhenInverted)
{
    EXPECT_EQ(500, DigitalOffLevelUs(false));
    EXPECT_EQ(2500, DigitalOffLevelUs(true));
}

// T-015: the outputs a command or the slider drove (`on`, digital) under the
// config a reload is about to replace.
TEST(ServoUtils, ChannelsDrivenAsDigitalPicksOutputsThatAreOn)
{
    servo_channel channels[5] = {
        channel(true, false, true),  // 0: enabled output, driven -> yes
        channel(false, false, true), // 1: disabled output the slider drove -> yes
        channel(true, true, true),   // 2: servo, on -> no (T-010's pending release)
        channel(true, false, false), // 3: output, not driven since the last reload -> no
        channel(false, false, true)  // 4: beyond count -> no
    };
    EXPECT_EQ((1u << 0) | (1u << 1), ChannelsDrivenAsDigital(channels, 4));
    EXPECT_EQ(0u, ChannelsDrivenAsDigital(channels, 0));
}

// T-015: `drivenDigital` is the channels that were on and digital before the
// reload (old config); `channels` is the new config. Only a driven output the
// new config keeps as a disabled output is driven to its off level.
namespace
{
    servo_channel reloadedChannels[6] = {
        channel(false, false, false), // 0: driven, now a disabled output -> drive off
        channel(true, false, false),  // 1: driven, still enabled -> neither (homing sets its level)
        channel(false, false, false), // 2: not driven, disabled -> neither (nothing to undo)
        channel(false, true, false),  // 3: driven as an output, now a disabled servo -> T-010's off
        channel(true, true, false),   // 4: driven as an output, now an enabled servo -> neither (homing homes it)
        channel(false, true, false)   // 5: not driven, a disabled servo -> neither
    };
    const uint32_t reloadedDriven = (1u << 0) | (1u << 1) | (1u << 3) | (1u << 4);
} // namespace

TEST(ServoUtils, ChannelsToDriveOffAfterReloadPicksDrivenOutputsTheNewConfigDisables)
{
    EXPECT_EQ(1u << 0, ChannelsToDriveOffAfterReload(reloadedDriven, reloadedChannels, 6));
    EXPECT_EQ(0u, ChannelsToDriveOffAfterReload(0, reloadedChannels, 6));
}

// T-015 amendment (Jeff, 2026-12-11): a driven output the same save turned into
// a disabled servo gets T-010's off (target 0) instead of a 500/2500 level that
// nothing would ever release.
TEST(ServoUtils, ChannelsToReleaseOutputsAfterReloadPicksDrivenOutputsNowDisabledServos)
{
    EXPECT_EQ(1u << 3, ChannelsToReleaseOutputsAfterReload(reloadedDriven, reloadedChannels, 6));
    EXPECT_EQ(0u, ChannelsToReleaseOutputsAfterReload(0, reloadedChannels, 6));
}

TEST(ServoUtils, ChannelsToReleaseOutputsAfterReloadTakesEachChannelsOwnBit)
{
    servo_channel channels[3] = {channel(false, true, false), channel(false, true, false), channel(false, true, false)};
    EXPECT_EQ(1u << 1, ChannelsToReleaseOutputsAfterReload(1u << 1, channels, 3));
}

TEST(ServoUtils, ChannelsToReleaseOutputsAfterReloadLooksOnlyAtTheFirstCountChannels)
{
    servo_channel channels[4] = {channel(false, true, false), channel(false, true, false), channel(false, true, false),
                                 channel(false, true, false)};
    EXPECT_EQ(0b11u, ChannelsToReleaseOutputsAfterReload(0b1111u, channels, 2));
}

TEST(ServoUtils, ChannelsToDriveOffAfterReloadLooksOnlyAtTheFirstCountChannels)
{
    servo_channel channels[4] = {channel(false, false, false), channel(false, false, false),
                                 channel(false, false, false), channel(false, false, false)};
    EXPECT_EQ(0b11u, ChannelsToDriveOffAfterReload(0b1111u, channels, 2));
    EXPECT_EQ(0u, ChannelsToDriveOffAfterReload(0b1111u, channels, 0));
}

// T-015: homing's per-channel decision. An output homes with no pre-position
// frame (-1): a target-0 frame is low, the active level of a Default High output
// (T-015 amendment, Jeff, 2026-12-11).
namespace
{
    servo_channel homingChannel(bool enabled, bool isServo, bool on, bool inverted)
    {
        servo_channel ch = channel(enabled, isServo, on);
        ch.inverted = inverted;
        ch.home = 1700;
        ch.speed = 20;
        ch.acceleration = 5;
        ch.lastPos = 900;
        ch.requestedPos = 1100;
        ch.currentPos = 250;
        return ch;
    }

    void expectUntouched(const servo_channel &ch, bool on)
    {
        EXPECT_EQ(on, ch.on);
        EXPECT_EQ(20, ch.speed);
        EXPECT_EQ(5, ch.acceleration);
        EXPECT_EQ(900, ch.lastPos);
        EXPECT_EQ(1100, ch.requestedPos);
        EXPECT_EQ(250, ch.currentPos);
    }
} // namespace

TEST(ServoUtils, PlanHomeMoveHomesAnEnabledServoWithATargetZeroFrameFirst)
{
    servo_channel ch = homingChannel(true, true, false, false);
    HomeMove m = PlanHomeMove(ch, false);
    EXPECT_EQ(HomeKind::Servo, m.kind);
    EXPECT_EQ(1700, m.targetUs);
    EXPECT_EQ(0, m.prePositionUs);
    EXPECT_EQ(20, m.oldSpeed);
    EXPECT_EQ(5, m.oldAccel);
    EXPECT_TRUE(ch.on);
    EXPECT_EQ(1700, ch.requestedPos);
    EXPECT_EQ(1700, ch.lastPos);
    EXPECT_EQ(0, ch.currentPos);
    EXPECT_EQ(0, ch.speed);
    EXPECT_EQ(0, ch.acceleration);
}

TEST(ServoUtils, PlanHomeMoveHomesAnEnabledOutputAtItsOffLevelWithNoPrePosition)
{
    servo_channel normal = homingChannel(true, false, true, false);
    HomeMove m = PlanHomeMove(normal, false);
    EXPECT_EQ(HomeKind::Output, m.kind);
    EXPECT_EQ(500, m.targetUs);
    EXPECT_EQ(-1, m.prePositionUs);
    EXPECT_EQ(20, m.oldSpeed);
    EXPECT_EQ(5, m.oldAccel);
    expectUntouched(normal, true);

    servo_channel defaultHigh = homingChannel(true, false, false, true);
    m = PlanHomeMove(defaultHigh, false);
    EXPECT_EQ(HomeKind::Output, m.kind);
    EXPECT_EQ(2500, m.targetUs);
    EXPECT_EQ(-1, m.prePositionUs);
}

TEST(ServoUtils, PlanHomeMoveDrivesOffADisabledOutputWithNoPrePositionAndClearsOn)
{
    servo_channel normal = homingChannel(false, false, true, false);
    HomeMove m = PlanHomeMove(normal, true);
    EXPECT_EQ(HomeKind::DriveOff, m.kind);
    EXPECT_EQ(500, m.targetUs);
    EXPECT_EQ(-1, m.prePositionUs);
    EXPECT_EQ(20, m.oldSpeed);
    EXPECT_EQ(5, m.oldAccel);
    expectUntouched(normal, false);

    servo_channel defaultHigh = homingChannel(false, false, true, true);
    m = PlanHomeMove(defaultHigh, true);
    EXPECT_EQ(HomeKind::DriveOff, m.kind);
    EXPECT_EQ(2500, m.targetUs);
    EXPECT_EQ(-1, m.prePositionUs);
    EXPECT_FALSE(defaultHigh.on);
}

TEST(ServoUtils, PlanHomeMoveLeavesADisabledChannelAloneWithoutTheDriveOffBit)
{
    servo_channel output = homingChannel(false, false, true, false);
    EXPECT_EQ(HomeKind::None, PlanHomeMove(output, false).kind);
    expectUntouched(output, true);

    // A drive-off bit on a disabled servo is never acted on: 500/2500 would be a
    // full-travel move that nothing releases.
    servo_channel servo = homingChannel(false, true, true, false);
    EXPECT_EQ(HomeKind::None, PlanHomeMove(servo, true).kind);
    expectUntouched(servo, true);
}

// T-015: LoadConfig's masks, in the order that makes them right: what was
// driven is read before the load replaces the config (and resets `on`), and
// what to do about it after.
TEST(ServoUtils, PlanReloadReadsTheOldConfigThenClassifiesAgainstTheNew)
{
    servo_channel channels[5] = {
        channel(true, true, true),  // 0: energized servo -> T-010's release
        channel(true, false, true), // 1: driven output -> becomes a disabled output: drive off
        channel(true, false, true), // 2: driven output -> becomes a disabled servo: release
        channel(true, false, true), // 3: driven output -> stays an enabled output: neither
        channel(true, true, false)  // 4: idle servo -> becomes disabled: neither
    };
    int loads = 0;
    ReloadPlan plan = PlanReload(channels, 5,
                                 [&](servo_channel *chs, int count)
                                 {
                                     loads++;
                                     EXPECT_EQ(5, count);
                                     chs[0] = channel(false, true, false);
                                     chs[1] = channel(false, false, false);
                                     chs[2] = channel(false, true, false);
                                     chs[3] = channel(true, false, false);
                                     chs[4] = channel(false, true, false);
                                 });
    EXPECT_EQ(1, loads);
    EXPECT_EQ((1u << 0) | (1u << 2), plan.release);
    EXPECT_EQ(1u << 1, plan.driveOff);
}

// The copy resets `on`. A channel to drive off stays marked driven until homing
// has queued its drive-off, so a homing that never reaches it (a mutex timeout)
// leaves it for the next reload to try again (T-015 amendment, Jeff: retried).
TEST(ServoUtils, PlanReloadKeepsTheChannelsToDriveOffMarkedDriven)
{
    servo_channel channels[3] = {
        channel(true, false, true), // 0: driven output -> a disabled output: drive off
        channel(true, false, true), // 1: driven output -> a disabled servo: release
        channel(true, false, true)  // 2: driven output -> stays enabled: homing sets it
    };
    ReloadPlan plan = PlanReload(channels, 3,
                                 [](servo_channel *chs, int)
                                 {
                                     chs[0] = channel(false, false, false);
                                     chs[1] = channel(false, true, false);
                                     chs[2] = channel(true, false, false);
                                 });
    EXPECT_EQ(1u << 0, plan.driveOff);
    EXPECT_TRUE(channels[0].on);
    EXPECT_FALSE(channels[1].on);
    EXPECT_FALSE(channels[2].on);
    EXPECT_EQ(1u << 0, ChannelsDrivenAsDigital(channels, 3));
}

// T-015 amendment (Jeff, 2026-12-11): one warning per channel per config load.
TEST(ServoUtils, MarkDisabledWarnedIsTrueOnlyTheFirstTimeForAChannel)
{
    uint32_t warned = 0;
    EXPECT_TRUE(MarkDisabledWarned(warned, 3));
    EXPECT_FALSE(MarkDisabledWarned(warned, 3));
    EXPECT_TRUE(MarkDisabledWarned(warned, 4));
    EXPECT_FALSE(MarkDisabledWarned(warned, 3));
    warned = 0; // a config load
    EXPECT_TRUE(MarkDisabledWarned(warned, 3));
}

TEST(ServoUtils, MarkDisabledWarnedAlwaysWarnsOutsideItsBitsAndRecordsNothing)
{
    uint32_t warned = 0;
    EXPECT_TRUE(MarkDisabledWarned(warned, -1));
    EXPECT_TRUE(MarkDisabledWarned(warned, 32));
    EXPECT_TRUE(MarkDisabledWarned(warned, 32));
    EXPECT_EQ(0u, warned);
}
