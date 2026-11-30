/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCRAIDMUSTERDECISION_H
#define _PLAYERBOT_DCRAIDMUSTERDECISION_H

#include <cstdint>

// Pure decision kernel for the RAID pre-boss muster — the full-stop between
// "approach finished" and "engage" that Plan C of the raid-support program
// specifies: stage the raid at the standoff, top everyone off to full, run a
// ForceRebuff round (group buffs + the worldbuff simulated consumables), and
// only then release the pull. Trash flow runs on quorum; THIS gate is strict —
// every boss opens with everyone staged and topped, or with a logged timeout.
//
// The kernel is the phase machine only; the glue (DungeonClearEngageBossAction)
// owns the snapshots (staged/topped/rebuff-pending walks), the clocks in
// DcRunState (musterPhase / musterPhaseSinceMs / musterBossEntry /
// musterArmedMs / musterRebuffIssuedMs), the rebuff drive (ForceRebuffState::
// Begin on every member) and the announcements. Wait-at-Boss, when enabled,
// sits AFTER this gate — the human gets a raid that is already staged and
// buffed.
//
// Every phase is timeout-bounded AND the muster as a whole is bounded: a muster
// must never deadlock a run on a bot that cannot eat or a buff that cannot
// land, and it must never spend more wall-clock standing around than the raid
// would spend fighting. The per-phase bounds (restTimeoutMs, rebuffTimeoutMs)
// hand the phase forward; the WHOLE-muster bound (totalTimeoutMs, measured from
// the tick the muster armed for this boss) is the hard ceiling that fires from
// any phase and goes straight to Ready. On expiry the muster advances with what
// it has, cancels any rebuff window still open (verdict.cancelRebuff — buffing
// must not bleed into the pull), and the verdict says so (announce, never hang).
//
// THE BUDGET IS ONLY SPENT WHILE THE MUSTER IS THE THING HOLDING. The glue is
// asked only on ticks the at-boss trigger reaches it; a trash pack that walks
// in, a rez the trigger yields to, a straggler the advance gate waits on — all
// of those stop it being asked, while the clocks keep running. Naxxramas 40,
// Loatheb (2026-11-29 21:17:31): armed, then 37s of trash, 16s of loot and 30s
// waiting on a stranded bot; the muster was next asked at 21:19:00, read its
// 60s ceiling as spent and released the pull with no rest and no buffs at all.
// So a pre-Ready muster that has not been asked for rearmGapMs RE-ARMS: the
// raid has fought, died or walked since it was staged, and the gate starts over
// from Resting with fresh clocks. Bounded by maxRearms per boss, so a gate that
// flickers forever in front of the muster can never turn that into a deadlock —
// past the cap a gap is just a gap again and the ceiling stands.
//
// A DEAD HEALER BUYS TIME. When the ceiling would release the pull while a
// healer lies dead in the instance, the ceiling stretches by deadHealerGraceMs —
// bounded — because a pull without healers is a wipe, and the rez ladder (which
// the trigger yields to whenever it is working) is the thing that fixes it.
// Never a deadlock: past the stretched ceiling the pull goes out regardless.
namespace DcRaidMusterDecision
{
    enum class Phase : std::uint8_t
    {
        Idle = 0,   // no muster armed (not a raid boss engage)
        Resting,    // staging + topping off (members walk in while they eat)
        Rebuffing,  // ForceRebuff round running
        Ready,      // gate passed — release the pull
    };

    struct Inputs
    {
        bool          staged = false;      // every living member inside the muster spread
        bool          topped = false;      // bots at the full bars, humans at their margin
        bool          rebuffDone = false;  // rebuff round issued and no member still pending
        std::uint32_t nowMs = 0;
        std::uint32_t phaseSinceMs = 0;    // DcRunState::musterPhaseSinceMs (0 = fresh)
        std::uint32_t armedSinceMs = 0;    // DcRunState::musterArmedMs (0 = fresh)
        std::uint32_t restTimeoutMs = 0;   // bound on Resting (0 = none)
        std::uint32_t rebuffTimeoutMs = 0; // bound on Rebuffing (0 = none)
        std::uint32_t totalTimeoutMs = 0;  // bound on the whole muster (0 = none)
        // Re-arm after a gap (see the header comment).
        std::uint32_t lastEvalMs = 0;      // DcRunState::musterLastEvalMs (0 = first ask)
        std::uint32_t rearmGapMs = 0;      // a gap this long re-arms (0 = never)
        std::uint32_t rearms = 0;          // re-arms already spent on this boss
        std::uint32_t maxRearms = 0;       // cap on them
        // Dead-healer stretch of the ceiling.
        bool          deadHealer = false;      // a healer is dead in the instance
        std::uint32_t deadHealerGraceMs = 0;   // extra ceiling while one is (0 = none)
        // Close every rebuff window on a SUCCESSFUL round too (see Rebuffing).
        // The glue sets it false outside Naxxramas 40: with it false, rearmGapMs
        // 0 and deadHealer false, Decide is the e792514 decision exactly.
        bool          cancelRebuffOnDone = true;
    };

    struct Verdict
    {
        Phase phase = Phase::Idle;   // the (possibly advanced) phase to store
        bool  hold = false;          // engage must not fire this tick
        bool  beginRebuff = false;   // glue should issue the rebuff round NOW
        bool  cancelRebuff = false;  // glue should CLOSE every open rebuff window NOW
        bool  timedOut = false;      // this advance was a timeout, not success
        bool  rearmed = false;       // the muster started over (glue re-stamps every clock)
    };

    inline bool Expired(std::uint32_t nowMs, std::uint32_t sinceMs, std::uint32_t budgetMs)
    {
        return budgetMs != 0 && sinceMs != 0 && nowMs - sinceMs >= budgetMs;
    }

    inline bool TimedOut(Inputs const& in, std::uint32_t budgetMs)
    {
        return Expired(in.nowMs, in.phaseSinceMs, budgetMs);
    }

    // The whole-muster ceiling in force this tick: the configured one, stretched
    // while a healer lies dead (0 stays "no ceiling").
    inline std::uint32_t EffectiveTotalMs(Inputs const& in)
    {
        if (in.totalTimeoutMs == 0)
            return 0;
        return in.totalTimeoutMs + (in.deadHealer ? in.deadHealerGraceMs : 0);
    }

    // Would this evaluation re-arm a pre-Ready muster? See the header comment.
    inline bool ShouldRearm(Phase current, Inputs const& in)
    {
        if (current != Phase::Resting && current != Phase::Rebuffing)
            return false;
        if (in.rearmGapMs == 0 || in.lastEvalMs == 0 || in.rearms >= in.maxRearms)
            return false;
        return in.nowMs - in.lastEvalMs >= in.rearmGapMs;
    }

    // One evaluation. The glue calls this only while a raid BOSS engage is
    // imminent (raid map, next anchor is a boss, boss resolved); Idle therefore
    // arms straight into Resting.
    inline Verdict Decide(Phase current, Inputs const& in)
    {
        Verdict v;

        // Re-arm first: a muster that was not asked across a gap has stale
        // clocks AND a stale raid. Start over from Resting; any buff window
        // still open is closed (the new round reissues once the raid is topped).
        if (ShouldRearm(current, in))
        {
            v.phase = Phase::Resting;
            v.hold = true;
            v.rearmed = true;
            v.cancelRebuff = current == Phase::Rebuffing;
            return v;
        }

        // Whole-muster ceiling: from any pre-Ready phase this releases the pull
        // outright — no "one more phase" — and cancels the buff round with it.
        if (current != Phase::Idle && current != Phase::Ready &&
            Expired(in.nowMs, in.armedSinceMs, EffectiveTotalMs(in)))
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
                else if (TimedOut(in, in.restTimeoutMs))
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
                {
                    v.phase = Phase::Ready;
                    // Done can mean "the buffs that matter are up" while some
                    // bot's window is still open (see RebuffSettled); close
                    // them all so buffing never bleeds into the pull.
                    v.cancelRebuff = in.cancelRebuffOnDone;
                }
                else if (TimedOut(in, in.rebuffTimeoutMs))
                {
                    v.phase = Phase::Ready;
                    v.cancelRebuff = true;  // a window still open: close it, pull
                    v.timedOut = true;
                }
                else
                {
                    v.phase = Phase::Rebuffing;
                    v.hold = true;
                    return v;
                }
                // Fresh Ready releases this same tick — the gate below reads it.
                v.hold = false;
                return v;

            case Phase::Ready:
            default:
                v.phase = Phase::Ready;
                v.hold = false;
                return v;
        }
    }

    // --- When is the rebuff round DONE? -------------------------------------
    //
    // It used to be "every bot's ForceRebuff window has closed", and that almost
    // never happened inside the 25s bound: Naxxramas 40, run 4 — Anub'Rekhan,
    // Faerlina, Maexxna, Noth all "rebuff timed out". A window only closes when
    // the bot's "ready reply" action runs (relevance 6) on a tick with no buff
    // work, so two things keep it open for its full two minutes:
    //   * a buff action that FAILS every tick still counts as buff work — a
    //     shadow priest re-trying Vampiric Embrace, a mage re-trying Conjure Mana
    //     Gem (run 3, Loatheb: 287 and 243 failed attempts, and every one of
    //     their ready replies read USELESS);
    //   * anything that executes above relevance 6 starves the reply — the DC
    //     follow-tank (25) every tick a bot is still settling.
    // Neither says anything about whether the raid is buffed. So the glue also
    // measures the OUTCOME: across the staged raid, how many (member, buff)
    // pairs are still missing among the buffs that matter and that someone
    // staged can cast (see DcRaidBuffCoverage). The round is done when
    //   * every window closed (the old test, still the fastest when it holds), or
    //   * nothing that matters is missing (after a short settle, so a round
    //     issued over a fully buffed raid still lets instant auras land), or
    //   * the missing count has not improved for stallMs — whatever is left,
    //     nobody is going to cast (a reagent, a range, a caster who cannot).
    enum class RebuffSettle : std::uint8_t
    {
        Pending = 0,
        WindowsClosed,
        Covered,
        Stalled,
    };

    struct RebuffInputs
    {
        bool          issued = false;          // the round was issued for this muster
        bool          windowsClosed = false;   // no bot's ForceRebuff window is pending
        std::uint32_t missing = 0;             // (member, buff) pairs still missing
        std::uint32_t nowMs = 0;
        std::uint32_t issuedMs = 0;            // when the round was issued
        std::uint32_t lastImprovedMs = 0;      // when `missing` last fell (0 = never)
        std::uint32_t settleMs = 0;            // minimum time before Covered counts
        std::uint32_t stallMs = 0;             // no improvement this long = Stalled (0 = off)
    };

    inline RebuffSettle RebuffSettled(RebuffInputs const& r)
    {
        if (!r.issued)
            return RebuffSettle::Pending;
        if (r.windowsClosed)
            return RebuffSettle::WindowsClosed;
        if (r.missing == 0)
            return r.nowMs - r.issuedMs >= r.settleMs ? RebuffSettle::Covered
                                                      : RebuffSettle::Pending;
        std::uint32_t const since = r.lastImprovedMs ? r.lastImprovedMs : r.issuedMs;
        if (r.stallMs != 0 && r.nowMs - since >= r.stallMs)
            return RebuffSettle::Stalled;
        return RebuffSettle::Pending;
    }
}

#endif  // _PLAYERBOT_DCRAIDMUSTERDECISION_H
