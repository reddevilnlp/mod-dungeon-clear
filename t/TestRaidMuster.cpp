/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include "Ai/Dungeon/DungeonClear/Util/DcRaidBuffCoverage.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRaidMusterDecision.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

// The raid pre-boss muster phase machine (raid-support plan, Plan C):
// Idle -> Resting -> Rebuffing -> Ready, every phase timeout-bounded.

using DcRaidMusterDecision::Decide;
using DcRaidMusterDecision::Inputs;
using DcRaidMusterDecision::Phase;

namespace
{
    // The authored defaults (DcSettingsRegistry): 35s rest, 25s rebuff, 60s for
    // the whole muster. armedSinceMs defaults to the phase stamp — the tests
    // that care about the whole-muster ceiling set it apart explicitly.
    Inputs In(bool staged, bool topped, bool rebuffDone, std::uint32_t now,
              std::uint32_t since, std::uint32_t restMs = 35000, std::uint32_t rebuffMs = 25000,
              std::uint32_t totalMs = 60000, std::uint32_t armed = 0)
    {
        Inputs in;
        in.staged = staged;
        in.topped = topped;
        in.rebuffDone = rebuffDone;
        in.nowMs = now;
        in.phaseSinceMs = since;
        in.armedSinceMs = armed ? armed : since;
        in.restTimeoutMs = restMs;
        in.rebuffTimeoutMs = rebuffMs;
        in.totalTimeoutMs = totalMs;
        return in;
    }
}

TEST(DcRaidMusterTest, IdleArmsIntoRestingAndHolds)
{
    auto const v = Decide(Phase::Idle, In(false, false, false, 1000, 0));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.hold);
    EXPECT_FALSE(v.beginRebuff);
}

TEST(DcRaidMusterTest, RestingHoldsUntilStagedAndTopped)
{
    // Staged but not topped: hold.
    auto v = Decide(Phase::Resting, In(true, false, false, 5000, 1000));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.hold);
    // Topped but a straggler outside: hold — the boss gate is strict.
    v = Decide(Phase::Resting, In(false, true, false, 5000, 1000));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.hold);
    // Both: advance to the rebuff round, still holding this tick.
    v = Decide(Phase::Resting, In(true, true, false, 5000, 1000));
    EXPECT_EQ(v.phase, Phase::Rebuffing);
    EXPECT_TRUE(v.hold);
    EXPECT_TRUE(v.beginRebuff);
    EXPECT_FALSE(v.timedOut);
}

TEST(DcRaidMusterTest, RestingTimesOutIntoRebuff)
{
    // 35s of resting spent, but the 60s whole-muster budget still has room:
    // hand the rebuff round its share rather than skipping the buffs.
    auto const v = Decide(Phase::Resting, In(false, false, false,
                                             /*now*/ 36001, /*since*/ 1000));
    EXPECT_EQ(v.phase, Phase::Rebuffing);
    EXPECT_TRUE(v.beginRebuff);
    EXPECT_TRUE(v.timedOut);
    EXPECT_TRUE(v.hold);
    EXPECT_FALSE(v.cancelRebuff);
}

TEST(DcRaidMusterTest, RebuffHoldsUntilDoneThenReleases)
{
    auto v = Decide(Phase::Rebuffing, In(true, true, false, 10000, 6000));
    EXPECT_EQ(v.phase, Phase::Rebuffing);
    EXPECT_TRUE(v.hold);
    v = Decide(Phase::Rebuffing, In(true, true, true, 12000, 6000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
    EXPECT_FALSE(v.timedOut);
}

TEST(DcRaidMusterTest, RebuffTimesOutIntoReady)
{
    // Rebuff phase entered at 6000 with 25s to spend; the muster armed at 5000
    // so the 60s ceiling is nowhere near — the phase bound is what fires, and
    // the still-open buff windows are cancelled with it.
    auto const v = Decide(Phase::Rebuffing, In(true, true, false,
                                               /*now*/ 31001, /*since*/ 6000,
                                               35000, 25000, 60000, /*armed*/ 5000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
    EXPECT_TRUE(v.timedOut);
    EXPECT_TRUE(v.cancelRebuff);
}

TEST(DcRaidMusterTest, TotalBudgetReleasesFromResting)
{
    // A raid that can never top off: the rest bound would only hand it to the
    // buff round, but the whole-muster ceiling is spent — pull now.
    auto const v = Decide(Phase::Resting, In(false, false, false,
                                             /*now*/ 61001, /*since*/ 1000,
                                             /*rest*/ 0, 25000, 60000, /*armed*/ 1000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
    EXPECT_TRUE(v.timedOut);
    EXPECT_TRUE(v.cancelRebuff);
    EXPECT_FALSE(v.beginRebuff);
}

TEST(DcRaidMusterTest, TotalBudgetReleasesFromRebuffing)
{
    // Buffs that will not land: 60s after the muster armed the pull goes out
    // and the open windows are cancelled, even though this phase's own 25s
    // bound has not expired.
    auto const v = Decide(Phase::Rebuffing, In(true, true, false,
                                               /*now*/ 61001, /*since*/ 50000,
                                               35000, 25000, 60000, /*armed*/ 1000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
    EXPECT_TRUE(v.timedOut);
    EXPECT_TRUE(v.cancelRebuff);
}

TEST(DcRaidMusterTest, TotalBudgetNeverPreemptsAFinishedMuster)
{
    // The ceiling only fires from a pre-Ready phase, and a muster that finished
    // on its own merits never reports a cancel.
    // A finished round still asks for every window to be closed: "done" may be
    // the outcome measure (raid buffs up) with a bot's window still open, and
    // buffing must not bleed into the pull. It is not a timeout.
    auto v = Decide(Phase::Rebuffing, In(true, true, /*rebuffDone*/ true,
                                         /*now*/ 20000, /*since*/ 10000,
                                         35000, 25000, 60000, /*armed*/ 1000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.timedOut);
    EXPECT_TRUE(v.cancelRebuff);

    v = Decide(Phase::Ready, In(false, false, false, /*now*/ 999999, /*since*/ 1000,
                                35000, 25000, 60000, /*armed*/ 1000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
    EXPECT_FALSE(v.cancelRebuff);
}

TEST(DcRaidMusterTest, ZeroTotalBudgetNeverExpires)
{
    auto const v = Decide(Phase::Rebuffing, In(true, true, false,
                                               /*now*/ 999999, /*since*/ 999000,
                                               35000, /*rebuff*/ 0, /*total*/ 0,
                                               /*armed*/ 1));
    EXPECT_EQ(v.phase, Phase::Rebuffing);
    EXPECT_TRUE(v.hold);
    EXPECT_FALSE(v.cancelRebuff);
}

TEST(DcRaidMusterTest, IdleArmingIgnoresAStaleTotalClock)
{
    // Re-arming for a new boss clears the armed stamp; a 0 stamp must never
    // read as "budget spent" and skip the muster outright.
    auto const v = Decide(Phase::Idle, In(false, false, false, /*now*/ 999999,
                                          /*since*/ 0, 35000, 25000, 60000,
                                          /*armed*/ 0));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.hold);
}

TEST(DcRaidMusterTest, ReadyStaysReleased)
{
    auto const v = Decide(Phase::Ready, In(false, false, false, 99000, 50000));
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
}

TEST(DcRaidMusterTest, ZeroTimeoutNeverExpires)
{
    auto const v = Decide(Phase::Resting,
                          In(false, false, false, 999999, 1, /*rest*/ 0,
                             /*rebuff*/ 25000, /*total*/ 0));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.hold);
}

// --- THE BUDGET ONLY EXISTS WHERE THE KERNEL IS ASKED -----------------------
//
// Every bound here is `now - since >= budget`, evaluated on the tick the glue
// calls Decide. That makes the CALL SITE part of the contract, and it is the
// half that was wrong live: the muster was hosted only in
// DungeonClearEngageBossAction, behind DungeonClearAtBossTrigger, whose last
// gate was DcPartyState::IsBetweenPullsReady — a gate the muster itself made
// unsatisfiable by pushing RestHealthPct/RestManaPct to 100 (IsPartyReady is
// strict on every healer, and the priest single-target buffing the raid is a
// healer who is never at full mana). Vaelastrasz, 2026-08-28: the kernel was
// asked three times in 126s against a 60s ceiling, and four sibling raids stood
// there 77s, 89s, 116s and 218s.
//
// These two tests pin both halves: sparse sampling releases late no matter how
// correct the kernel is, and per-tick sampling releases on the budget. The fix
// is the call site (DungeonClearAtBossTrigger ticks DcRaidMuster::Holds every
// tick and gates on its verdict); this is the statement of why it has to.
namespace
{
    // Drive the machine from Idle over a list of evaluation offsets (ms from
    // the arming tick), with a raid that never comes staged/topped and buffs
    // that never finish. Returns how long after arming the tick that first read
    // Ready happened. Offsets are taken from a non-zero epoch because
    // Expired() treats a zero stamp as "unset".
    std::uint32_t ReleaseDelayOverSamples(std::vector<std::uint32_t> const& offsetsMs)
    {
        constexpr std::uint32_t kEpoch = 1000;
        Phase phase = Phase::Idle;
        std::uint32_t phaseSince = 0;
        std::uint32_t armed = 0;
        for (std::uint32_t off : offsetsMs)
        {
            std::uint32_t const now = kEpoch + off;
            Inputs in = In(false, false, false, now, phaseSince, 35000, 25000, 60000,
                           /*armed*/ 1);
            in.armedSinceMs = armed;
            auto const v = Decide(phase, in);
            if (v.phase != phase)
            {
                phase = v.phase;
                phaseSince = now;
                if (phase == Phase::Resting)
                    armed = now;   // the glue stamps the ceiling on the arming tick
            }
            if (phase == Phase::Ready)
                return now - armed;
        }
        return 0;
    }
}

TEST(DcRaidMusterTest, SparseSamplingReleasesLongPastTheCeiling)
{
    // The live Vaelastrasz sample times (13:28:40 / 13:29:32 / 13:30:46, in ms
    // from the arming tick). The kernel does the right thing at every one of
    // them and the raid still stands there 126s on a 60s budget.
    EXPECT_EQ(ReleaseDelayOverSamples({0, 52000, 126000}), 126000u);
}

TEST(DcRaidMusterTest, PerTickSamplingReleasesOnTheCeiling)
{
    std::vector<std::uint32_t> ticks;
    for (std::uint32_t t = 0; t <= 200000; t += 100)
        ticks.push_back(t);
    // 35s rest bound hands to the buff round, then the 60s ceiling fires from
    // Rebuffing — released within one tick of the budget, not two minutes past.
    EXPECT_EQ(ReleaseDelayOverSamples(ticks), 60000u);
}

// --- THE BUDGET IS ONLY SPENT WHILE THE MUSTER IS HOLDING --------------------
//
// Naxxramas 40, Loatheb (2026-11-29): the muster armed at 21:17:31, then a trash
// pack, its loot and a stranded bot held the raid for 85s without the muster
// being asked once. Asked again at 21:19:00 it read the 60s ceiling as spent and
// released the pull with no rest and no buffs. A gap re-arms it instead.
namespace
{
    Inputs Rearming(Inputs in, std::uint32_t lastEval, std::uint32_t rearms = 0)
    {
        in.lastEvalMs = lastEval;
        in.rearmGapMs = 8000;
        in.rearms = rearms;
        in.maxRearms = 3;
        return in;
    }
}

TEST(DcRaidMusterTest, GapRearmsARebuffingMuster)
{
    // Rebuffing since 6000, last asked at 7000, asked again at 92000.
    auto const v = Decide(Phase::Rebuffing,
                          Rearming(In(true, true, false, /*now*/ 92000, /*since*/ 6000,
                                      35000, 25000, 60000, /*armed*/ 5000),
                                   /*lastEval*/ 7000));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.rearmed);
    EXPECT_TRUE(v.hold);
    EXPECT_TRUE(v.cancelRebuff);   // the half-run round is closed; a new one follows
    EXPECT_FALSE(v.beginRebuff);
    EXPECT_FALSE(v.timedOut);
}

TEST(DcRaidMusterTest, GapRearmsARestingMuster)
{
    auto const v = Decide(Phase::Resting,
                          Rearming(In(false, false, false, /*now*/ 50000, /*since*/ 1000),
                                   /*lastEval*/ 2000));
    EXPECT_EQ(v.phase, Phase::Resting);
    EXPECT_TRUE(v.rearmed);
    EXPECT_TRUE(v.hold);
    EXPECT_FALSE(v.cancelRebuff);  // nothing was open
}

TEST(DcRaidMusterTest, ShortGapIsAnOrdinaryTick)
{
    auto const v = Decide(Phase::Resting,
                          Rearming(In(true, true, false, /*now*/ 9000, /*since*/ 1000),
                                   /*lastEval*/ 8900));
    EXPECT_FALSE(v.rearmed);
    EXPECT_EQ(v.phase, Phase::Rebuffing);
    EXPECT_TRUE(v.beginRebuff);
}

TEST(DcRaidMusterTest, FirstAskNeverRearms)
{
    auto const v = Decide(Phase::Resting,
                          Rearming(In(false, false, false, /*now*/ 90000, /*since*/ 1000),
                                   /*lastEval*/ 0));
    EXPECT_FALSE(v.rearmed);
}

TEST(DcRaidMusterTest, ReadyAndIdleNeverRearm)
{
    auto v = Decide(Phase::Ready, Rearming(In(false, false, false, 90000, 1000), 1000));
    EXPECT_FALSE(v.rearmed);
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_FALSE(v.hold);
    v = Decide(Phase::Idle, Rearming(In(false, false, false, 90000, 0), 1000));
    EXPECT_FALSE(v.rearmed);
    EXPECT_EQ(v.phase, Phase::Resting);
}

TEST(DcRaidMusterTest, RearmCapRestoresTheCeiling)
{
    // Three re-arms spent: a gap is just a gap again and the spent ceiling
    // releases the pull, as it always did.
    auto const v = Decide(Phase::Rebuffing,
                          Rearming(In(true, true, false, /*now*/ 92000, /*since*/ 6000,
                                      35000, 25000, 60000, /*armed*/ 5000),
                                   /*lastEval*/ 7000, /*rearms*/ 3));
    EXPECT_FALSE(v.rearmed);
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_TRUE(v.timedOut);
}

namespace
{
    // The glue's bookkeeping over a list of evaluation times (absolute ms),
    // with re-arm on: a raid that never comes staged/topped and buffs that
    // never finish. Returns the time of the first tick that read Ready (0 =
    // never), and how many re-arms were spent.
    std::uint32_t ReleaseTimeWithRearm(std::vector<std::uint32_t> const& times,
                                       std::uint32_t* rearmsOut = nullptr)
    {
        Phase phase = Phase::Idle;
        std::uint32_t phaseSince = 0, armed = 0, lastEval = 0, rearms = 0;
        for (std::uint32_t now : times)
        {
            Inputs in = Rearming(In(false, false, false, now, phaseSince, 35000, 25000, 60000, 1),
                                 lastEval, rearms);
            in.armedSinceMs = armed;
            auto const v = Decide(phase, in);
            lastEval = now;
            if (v.rearmed)
            {
                ++rearms;
                phase = v.phase;
                phaseSince = armed = now;
            }
            else if (v.phase != phase)
            {
                phase = v.phase;
                phaseSince = now;
                if (phase == Phase::Resting)
                    armed = now;
            }
            if (phase == Phase::Ready)
            {
                if (rearmsOut)
                    *rearmsOut = rearms;
                return now;
            }
        }
        if (rearmsOut)
            *rearmsOut = rearms;
        return 0;
    }
}

TEST(DcRaidMusterTest, LoathebReplayGetsAFullMusterAfterTheInterruption)
{
    // Armed at 1000 and asked for a second; then 85s of trash/loot/straggler;
    // then asked every 100ms. The old machine released on the very first tick
    // back. Now the muster starts over and spends a full budget from there.
    std::vector<std::uint32_t> t{1000, 1100, 1200, 1300};
    for (std::uint32_t now = 86300; now <= 300000; now += 100)
        t.push_back(now);
    std::uint32_t rearms = 0;
    std::uint32_t const released = ReleaseTimeWithRearm(t, &rearms);
    EXPECT_EQ(rearms, 1u);
    EXPECT_EQ(released, 86300u + 60000u);
}

TEST(DcRaidMusterTest, AFlickeringGateNeverDeadlocksTheMuster)
{
    // Asked only every 10s, forever: every ask is past the re-arm gap. Three
    // re-arms, then the ceiling stands and the pull goes out.
    std::vector<std::uint32_t> t;
    for (std::uint32_t now = 1000; now <= 1000000; now += 10000)
        t.push_back(now);
    std::uint32_t rearms = 0;
    std::uint32_t const released = ReleaseTimeWithRearm(t, &rearms);
    EXPECT_EQ(rearms, 3u);
    EXPECT_NE(released, 0u);
    EXPECT_LE(released, 1000u + 3u * 10000u + 60000u + 10000u);
}

// --- A DEAD HEALER STRETCHES THE CEILING, BOUNDED ------------------------------

TEST(DcRaidMusterTest, DeadHealerHoldsPastTheCeiling)
{
    Inputs in = In(true, true, false, /*now*/ 61001, /*since*/ 50000, 35000, 25000, 60000,
                   /*armed*/ 1000);
    in.deadHealer = true;
    in.deadHealerGraceMs = 45000;
    auto v = Decide(Phase::Rebuffing, in);
    EXPECT_EQ(v.phase, Phase::Rebuffing);
    EXPECT_TRUE(v.hold);

    // ...but only by the grace: 105s after arming the pull goes out regardless.
    in.nowMs = 106001;
    in.rebuffTimeoutMs = 0;   // isolate the ceiling
    v = Decide(Phase::Rebuffing, in);
    EXPECT_EQ(v.phase, Phase::Ready);
    EXPECT_TRUE(v.timedOut);
    EXPECT_TRUE(v.cancelRebuff);
}

TEST(DcRaidMusterTest, NoDeadHealerNoStretch)
{
    Inputs in = In(true, true, false, /*now*/ 61001, /*since*/ 50000, 35000, 25000, 60000,
                   /*armed*/ 1000);
    in.deadHealerGraceMs = 45000;
    EXPECT_EQ(Decide(Phase::Rebuffing, in).phase, Phase::Ready);
}

// --- WHEN THE REBUFF ROUND IS DONE ---------------------------------------------

namespace
{
    using DcRaidMusterDecision::RebuffInputs;
    using DcRaidMusterDecision::RebuffSettle;
    using DcRaidMusterDecision::RebuffSettled;

    RebuffInputs Round(std::uint32_t now, std::uint32_t missing, std::uint32_t improved,
                       bool windowsClosed = false)
    {
        RebuffInputs r;
        r.issued = true;
        r.windowsClosed = windowsClosed;
        r.missing = missing;
        r.nowMs = now;
        r.issuedMs = 10000;
        r.lastImprovedMs = improved;
        r.settleMs = 3000;
        r.stallMs = 8000;
        return r;
    }
}

TEST(DcRaidBuffSettleTest, NotIssuedIsPending)
{
    RebuffInputs r = Round(50000, 0, 0, true);
    r.issued = false;
    EXPECT_EQ(RebuffSettled(r), RebuffSettle::Pending);
}

TEST(DcRaidBuffSettleTest, ClosedWindowsStillFinishTheRound)
{
    EXPECT_EQ(RebuffSettled(Round(11000, 5, 10000, /*closed*/ true)),
              RebuffSettle::WindowsClosed);
}

TEST(DcRaidBuffSettleTest, CoveredOnlyAfterTheSettle)
{
    // Every buff that matters is already up — the usual case, buffs last half
    // an hour — but give instant auras a moment to land first.
    EXPECT_EQ(RebuffSettled(Round(11000, 0, 10000)), RebuffSettle::Pending);
    EXPECT_EQ(RebuffSettled(Round(13000, 0, 10000)), RebuffSettle::Covered);
}

TEST(DcRaidBuffSettleTest, StalledWhenNothingLandsForTheStallWindow)
{
    // Run 3 at Loatheb: the open windows belonged to a priest failing Vampiric
    // Embrace and a mage failing Conjure Mana Gem every tick — not a buff anyone
    // needed. Whatever is missing and not landing is skipped after the window.
    EXPECT_EQ(RebuffSettled(Round(17999, 4, 10000)), RebuffSettle::Pending);
    EXPECT_EQ(RebuffSettled(Round(18000, 4, 10000)), RebuffSettle::Stalled);
}

TEST(DcRaidBuffSettleTest, ProgressKeepsTheRoundAlive)
{
    // A lone priest single-target buffing lands one every GCD: each landing
    // restarts the stall window.
    EXPECT_EQ(RebuffSettled(Round(30000, 12, 25000)), RebuffSettle::Pending);
    // An unstamped improvement falls back to the issue time.
    EXPECT_EQ(RebuffSettled(Round(18000, 12, 0)), RebuffSettle::Stalled);
}

TEST(DcRaidBuffSettleTest, ZeroStallNeverStalls)
{
    RebuffInputs r = Round(999999, 3, 10000);
    r.stallMs = 0;
    EXPECT_EQ(RebuffSettled(r), RebuffSettle::Pending);
}

// --- WHICH BUFFS MATTER ---------------------------------------------------------

namespace
{
    namespace Cov = DcRaidBuffCoverage;

    Cov::Member Carrying(bool usesMana, std::initializer_list<std::uint8_t> cats)
    {
        Cov::Member m;
        m.usesMana = usesMana;
        for (std::uint8_t c : cats)
            m.has[c] = true;
        return m;
    }
}

TEST(DcRaidBuffCoverageTest, ClassifiesSingleAndGroupVariantsCaseBlind)
{
    EXPECT_EQ(Cov::Classify("Power Word: Fortitude"), Cov::Fortitude);
    EXPECT_EQ(Cov::Classify("Prayer of Fortitude"), Cov::Fortitude);
    EXPECT_EQ(Cov::Classify("Gift of the Wild"), Cov::Mark);
    EXPECT_EQ(Cov::Classify("mark of the wild"), Cov::Mark);
    EXPECT_EQ(Cov::Classify("Arcane Brilliance"), Cov::Intellect);
    EXPECT_EQ(Cov::Classify("Dalaran Intellect"), Cov::Intellect);
    EXPECT_EQ(Cov::Classify("Greater Blessing of Kings"), Cov::Blessing);
    EXPECT_EQ(Cov::Classify("Blessing of Wisdom"), Cov::Blessing);
}

TEST(DcRaidBuffCoverageTest, OtherAurasMatterToNobody)
{
    EXPECT_EQ(Cov::Classify("Vampiric Embrace"), Cov::Count);
    EXPECT_EQ(Cov::Classify("Divine Spirit"), Cov::Count);
    EXPECT_EQ(Cov::Classify("Shadow Protection"), Cov::Count);
    EXPECT_EQ(Cov::Classify("Blessing of Protection"), Cov::Count);
    EXPECT_EQ(Cov::Classify("Blessing of Freedom"), Cov::Count);
    EXPECT_EQ(Cov::Classify(""), Cov::Count);
}

TEST(DcRaidBuffCoverageTest, ABuffNobodyCanCastIsSkipped)
{
    // No druid in the raid: nobody is waited on for Mark of the Wild.
    std::array<bool, Cov::Count> casters{};
    casters[Cov::Fortitude] = true;
    std::vector<Cov::Member> raid{Carrying(false, {Cov::Fortitude}),
                                  Carrying(true, {})};
    Cov::Result const r = Cov::Measure(raid, casters);
    EXPECT_EQ(r.missing, 1u);
    EXPECT_EQ(r.missingBy[Cov::Fortitude], 1u);
    EXPECT_EQ(r.missingBy[Cov::Mark], 0u);
}

TEST(DcRaidBuffCoverageTest, IntellectOnlyForManaUsers)
{
    std::array<bool, Cov::Count> casters{};
    casters[Cov::Intellect] = true;
    std::vector<Cov::Member> raid{Carrying(false, {}), Carrying(true, {}),
                                  Carrying(true, {Cov::Intellect})};
    Cov::Result const r = Cov::Measure(raid, casters);
    EXPECT_EQ(r.missing, 1u);
    EXPECT_EQ(Cov::Describe(r), "intellect 1");
}

TEST(DcRaidBuffCoverageTest, FullyBuffedRaidMissesNothing)
{
    std::array<bool, Cov::Count> casters{};
    casters.fill(true);
    std::vector<Cov::Member> raid{
        Carrying(true, {Cov::Fortitude, Cov::Mark, Cov::Intellect, Cov::Blessing}),
        Carrying(false, {Cov::Fortitude, Cov::Mark, Cov::Blessing})};
    Cov::Result const r = Cov::Measure(raid, casters);
    EXPECT_EQ(r.missing, 0u);
    EXPECT_EQ(Cov::Describe(r), "");
}

// ---------------------------------------------------------------------------
// Outside Naxxramas 40 the muster must decide exactly as at e792514.
// DcRaidMuster::Holds sends every other raid to HoldsE792514, which leaves the
// re-arm and dead-healer inputs at their defaults and turns cancelRebuffOnDone
// off. This is the e792514 Decide, copied verbatim, and the test sweeps every
// phase against a grid of inputs and clocks.
namespace E792514
{
    using DcRaidMusterDecision::Verdict;

    inline bool Expired(std::uint32_t nowMs, std::uint32_t sinceMs, std::uint32_t budgetMs)
    {
        return budgetMs != 0 && sinceMs != 0 && nowMs - sinceMs >= budgetMs;
    }

    inline bool TimedOut(Inputs const& in, std::uint32_t budgetMs)
    {
        return E792514::Expired(in.nowMs, in.phaseSinceMs, budgetMs);
    }

    inline Verdict Decide(Phase current, Inputs const& in)
    {
        Verdict v;

        if (current != Phase::Idle && current != Phase::Ready &&
            E792514::Expired(in.nowMs, in.armedSinceMs, in.totalTimeoutMs))
        {
            v.phase = Phase::Ready;
            v.hold = false;
            v.cancelRebuff = true;
            v.timedOut = true;
            return v;
        }

        switch (current)
        {
            case Phase::Idle:
                v.phase = Phase::Resting;
                v.hold = true;
                return v;

            case Phase::Resting:
                if (in.staged && in.topped)
                {
                    v.phase = Phase::Rebuffing;
                    v.beginRebuff = true;
                }
                else if (E792514::TimedOut(in, in.restTimeoutMs))
                {
                    v.phase = Phase::Rebuffing;
                    v.beginRebuff = true;
                    v.timedOut = true;
                }
                else
                    v.phase = Phase::Resting;
                v.hold = true;
                return v;

            case Phase::Rebuffing:
                if (in.rebuffDone)
                    v.phase = Phase::Ready;
                else if (E792514::TimedOut(in, in.rebuffTimeoutMs))
                {
                    v.phase = Phase::Ready;
                    v.cancelRebuff = true;
                    v.timedOut = true;
                }
                else
                {
                    v.phase = Phase::Rebuffing;
                    v.hold = true;
                    return v;
                }
                v.hold = false;
                return v;

            case Phase::Ready:
            default:
                v.phase = Phase::Ready;
                v.hold = false;
                return v;
        }
    }
}

TEST(DcRaidMusterTest, LegacyInputsMatchE792514Decide)
{
    int compared = 0;
    for (Phase p : { Phase::Idle, Phase::Resting, Phase::Rebuffing, Phase::Ready })
        for (int bits = 0; bits < 8; ++bits)
            for (std::uint32_t since : { 0u, 1000u, 50000u })
                for (std::uint32_t armed : { 0u, 1000u, 30000u })
                    for (std::uint32_t now : { 1000u, 20000u, 40000u, 61000u, 100000u })
                        for (std::uint32_t budget : { 0u, 1u })
                        {
                            Inputs in;
                            in.staged = bits & 1;
                            in.topped = bits & 2;
                            in.rebuffDone = bits & 4;
                            in.nowMs = now;
                            in.phaseSinceMs = since;
                            in.armedSinceMs = armed;
                            in.restTimeoutMs = budget ? 35000 : 0;
                            in.rebuffTimeoutMs = budget ? 25000 : 0;
                            in.totalTimeoutMs = budget ? 60000 : 0;
                            // What HoldsE792514 sets: the new inputs stay at
                            // their defaults, cancel-on-done is off.
                            in.cancelRebuffOnDone = false;

                            auto const a = Decide(p, in);
                            auto const b = E792514::Decide(p, in);
                            EXPECT_EQ(static_cast<int>(a.phase), static_cast<int>(b.phase));
                            EXPECT_EQ(a.hold, b.hold);
                            EXPECT_EQ(a.beginRebuff, b.beginRebuff);
                            EXPECT_EQ(a.cancelRebuff, b.cancelRebuff);
                            EXPECT_EQ(a.timedOut, b.timedOut);
                            EXPECT_FALSE(a.rearmed);
                            ++compared;
                        }
    EXPECT_EQ(compared, 4 * 8 * 3 * 3 * 5 * 2);
}

// The Naxxramas 40 muster keeps its 94a3316 behaviour: a successful round
// still closes every window (the default input).
TEST(DcRaidMusterTest, Naxx40StillCancelsWindowsOnSuccessfulRound)
{
    Inputs in;
    in.rebuffDone = true;
    in.nowMs = 5000;
    in.phaseSinceMs = 1000;
    auto const v = Decide(Phase::Rebuffing, in);
    EXPECT_EQ(static_cast<int>(v.phase), static_cast<int>(Phase::Ready));
    EXPECT_TRUE(v.cancelRebuff);

    in.cancelRebuffOnDone = false;
    EXPECT_FALSE(Decide(Phase::Rebuffing, in).cancelRebuff);
}
