/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCPARTYWIDECHAIN_H
#define _PLAYERBOT_DCPARTYWIDECHAIN_H

#include <algorithm>
#include <cstdint>
#include <vector>

#include "Common.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonEventRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcProgressWatchdog.h"

class Player;
class PlayerbotAI;
class AiObjectContext;

// A PARTY-WIDE event (DungeonEvent::partyWide) is a chain of movement steps
// every bot runs itself — the Blackfathom jump puzzle, the authored swims.
// Each bot keeps its own progress record here ("dungeon clear chain state"):
// the leader's step pointer stays the event progress (DungeonEventProgress,
// driven by DcObjectiveArriveAction), and this record carries the per-step
// cursor, watchdog and fall count beside it; a follower's record is the whole
// of its chain (step pointer included), driven from the follow-tank rung.
//
// Why a copy of the event pointer: the leader's objective latches the moment
// its own chain completes, and NextDungeonBoss moves on to the boss. A follower
// mid-chain must keep driving to the far landing regardless, or follow-tank
// would MoveFollow it off a stone top toward a tank it cannot path to. Registry
// rows are static-lifetime, so the pointer is safe for the life of the process.
struct DcChainState
{
    uint32 eventId{0};
    uint32 mapId{0};
    uint32 instanceId{0};
    DungeonEvent const* ev{nullptr};

    // Follower step pointer (the leader's is DungeonEventProgress::stepIndex).
    uint32 stepIndex{0};
    uint32 startedMs{0};      // 0 => released but not yet started / not released
    uint32 stepStartMs{0};
    bool   done{false};

    // Active-step scratch: the RawPath cursor + watchdog, the Jump launch stamp.
    uint32 cursor{0};
    DcProgressWatchdog watch;
    uint32 wedges{0};
    uint32 jumpIssuedMs{0};

    // Fall handling + the leader's straggler clock.
    uint32 falls{0};
    uint32 arrivedMs{0};      // leader: when it reached the last movement step's end

    // The gathers (DungeonEvent::chainGatherSteps): how many this bot has been
    // let through, and when it reached the one it is waiting at. The leader's
    // gathersPassed is the signal the followers wait for. Kept across BeginStep.
    uint32 gathersPassed{0};
    uint32 gatherArrivedMs{0};

    // Follower: the leader's chain start (its startedMs) this record was
    // released against. A leader that starts the same chain over (an
    // EndsWhenBossState event after a wipe) carries a new stamp, and a finished
    // follower adopts the new run instead of sitting on its old "done".
    uint32 leaderStartedMs{0};

    void BeginStep(uint32 now)
    {
        stepStartMs = now;
        cursor = 0;
        watch.Reset();
        wedges = 0;
        jumpIssuedMs = 0;
    }

    void Reset()
    {
        *this = DcChainState{};
    }
};

// PURE release rule for the followers of a PartyWide chain: the leader goes
// first; follower k starts when the bot AHEAD of it (the leader for k = 0,
// follower k-1 otherwise) has moved past `releaseAfterStep` — the first
// off-mesh hop, so two bots never share a stone top — or has finished, or has
// been in the chain for `spacingMs` (the time-spacing fallback, so a bot
// wedged ahead cannot hold everyone behind it forever; the straggler net
// covers the wedged one).
namespace DcChainRelease
{
    struct Ahead
    {
        bool   known = false;      // the bot ahead has adopted this chain at all
        bool   done = false;
        uint32 stepIndex = 0;
        uint32 startedMs = 0;      // 0 => not started
    };

    // The step index the bot ahead must be PAST before the next one starts: the
    // first Jump of the event (a follower starts the rim once the bot ahead has
    // landed stone A and is working on B), else the first RawPath, else 0.
    inline uint32 ReleaseAfterStep(DungeonEvent const& ev)
    {
        for (size_t i = 0; i < ev.steps.size(); ++i)
            if (ev.steps[i].kind == EventStepKind::Jump)
                return static_cast<uint32>(i);
        for (size_t i = 0; i < ev.steps.size(); ++i)
            if (ev.steps[i].kind == EventStepKind::RawPath)
                return static_cast<uint32>(i);
        return 0;
    }

    inline bool MayStart(Ahead const& ahead, uint32 releaseAfterStep, uint32 nowMs, uint32 spacingMs)
    {
        if (!ahead.known || ahead.startedMs == 0)
            return false;
        if (ahead.done)
            return true;
        if (ahead.stepIndex > releaseAfterStep)
            return true;
        return nowMs - ahead.startedMs >= spacingMs;
    }
}

// PURE gather rule (DungeonEvent::chainGatherSteps): every bot of the chain
// waits in front of each gather step, the leader included. The LEADER opens a
// gather once every alive follower is waiting there too (or is past it, or done
// with its chain), or once the straggler window has passed since the leader got
// there. A follower goes through when the leader has opened it; if the leader
// never does (it died, the run stopped), the follower stops waiting after the
// window plus FOLLOWER_SLACK_MS of its own.
namespace DcChainGather
{
    constexpr uint32 FOLLOWER_SLACK_MS = 10000;
    constexpr int32 NONE = -1;

    // Which gather (index into chainGatherSteps) sits in front of `stepIndex`,
    // or NONE.
    inline int32 GatherAt(DungeonEvent const& ev, uint32 stepIndex)
    {
        for (size_t i = 0; i < ev.chainGatherSteps.size(); ++i)
            if (ev.chainGatherSteps[i] == stepIndex)
                return static_cast<int32>(i);
        return NONE;
    }

    inline bool HoldsBefore(DungeonEvent const& ev, uint32 stepIndex)
    {
        return GatherAt(ev, stepIndex) != NONE;
    }

    // A follower at `stepIndex` (or done) counts as waiting at gather `g`.
    inline bool IsWaiting(DungeonEvent const& ev, int32 g, uint32 stepIndex, bool done)
    {
        return done || (g >= 0 && static_cast<size_t>(g) < ev.chainGatherSteps.size() &&
                        stepIndex >= ev.chainGatherSteps[g]);
    }

    inline bool LeaderMayOpen(uint32 waiting, uint32 alive, uint32 waitedMs, uint32 windowMs)
    {
        return waiting >= alive || waitedMs >= windowMs;
    }

    inline bool FollowerMayGo(bool leaderOpened, uint32 waitedMs, uint32 windowMs)
    {
        return leaderOpened || waitedMs >= windowMs + FOLLOWER_SLACK_MS;
    }
}

// PURE resume rule (DungeonEvent::chainResumeAlongWalk): the step a follower
// starts from when it is released. Without the flag, and for a chain that does
// not open on an on-mesh walk, that is step 0. With it, the candidates are the
// leading MoveTo steps (no side points), up to the first off-mesh step and up
// to the first gather the leader has not opened. The follower starts on the
// end of the walk leg it stands nearest to, so it only ever walks forward. A
// leg is the segment from one candidate point to the next. A bot standing
// before the first point (its nearest spot on the first leg is the point
// itself) starts at step 0. Height counts Z_WEIGHT times as much as ground
// distance: the Toxic Tunnel walkway runs over Grobbulus's floor, and a bot on
// the floor below a leg is not on it.
namespace DcChainResume
{
    constexpr float Z_WEIGHT = 3.0f;

    struct Start
    {
        uint32 stepIndex{0};
        uint32 gathersPassed{0};  // the gathers in front of steps before stepIndex
    };

    // Squared weighted distance from `p` to the segment a-b; `t` is where on it
    // (0 at a, 1 at b) the nearest spot lies.
    inline float LegDistSq(G3D::Vector3 const& a, G3D::Vector3 const& b, G3D::Vector3 const& p, float& t)
    {
        G3D::Vector3 const wa(a.x, a.y, a.z * Z_WEIGHT);
        G3D::Vector3 const wb(b.x, b.y, b.z * Z_WEIGHT);
        G3D::Vector3 const wp(p.x, p.y, p.z * Z_WEIGHT);
        G3D::Vector3 const ab = wb - wa;
        float const len2 = ab.dot(ab);
        t = len2 > 0.0f ? std::clamp((wp - wa).dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
        G3D::Vector3 const d = wp - (wa + ab * t);
        return d.dot(d);
    }

    // `gathersOpened`: how many of ev.chainGatherSteps the leader has opened.
    inline Start StartStep(DungeonEvent const& ev, G3D::Vector3 const& pos, uint32 gathersOpened)
    {
        Start out;
        if (!ev.chainResumeAlongWalk)
            return out;

        // Leader-only steps in front of the walk (a muster, a wait) are not walked.
        size_t first = 0;
        while (first < ev.steps.size() && !IsMovementStepKind(ev.steps[first].kind))
            ++first;

        // The last candidate step.
        size_t last = first;
        for (size_t i = first; i < ev.steps.size(); ++i)
        {
            EventStep const& s = ev.steps[i];
            if (s.kind != EventStepKind::MoveTo || !s.sidePoints.empty())
                break;
            int32 const g = DcChainGather::GatherAt(ev, static_cast<uint32>(i));
            if (i > first && g != DcChainGather::NONE && static_cast<uint32>(g) >= gathersOpened)
                break;
            last = i;
        }
        if (last == first || ev.steps[first].kind != EventStepKind::MoveTo)
            return out;

        float best = -1.0f;
        for (size_t i = first + 1; i <= last; ++i)
        {
            EventStep const& a = ev.steps[i - 1];
            EventStep const& b = ev.steps[i];
            float t = 0.0f;
            float const d = LegDistSq(G3D::Vector3(a.x, a.y, a.z), G3D::Vector3(b.x, b.y, b.z), pos, t);
            if (best < 0.0f || d < best)
            {
                best = d;
                // Before the leg's start: that point is the next one to reach.
                out.stepIndex = static_cast<uint32>(t > 0.0f ? i : i - 1);
            }
        }
        for (uint32 gs : ev.chainGatherSteps)
            if (gs < out.stepIndex)
                ++out.gathersPassed;
        return out;
    }
}

// PURE side rule for a chain split into sides (EventStep::sidePoints). Members
// arrive in group order. Side k's tank is the k-th tank by rank (the main tank,
// then the assist tanks in index order, then any other tank in group order).
// Every other member alternates over the sides within its role, in group order,
// so each side gets its share of healers, ranged and melee. Dead members keep
// their place, so a death does not reshuffle the living.
namespace DcChainSides
{
    enum class Role : uint8
    {
        Tank,
        Healer,
        Ranged,
        Melee,
    };

    constexpr uint32 NO_TANK_RANK = 0xFFFFFFFFu;

    struct Member
    {
        Role role{Role::Melee};
        uint32 tankRank{NO_TANK_RANK};  // 0 main tank, i+1 assist tank i
    };

    struct Assignment
    {
        uint8 side{0};
        bool sideTank{false};
    };

    inline std::vector<Assignment> Assign(std::vector<Member> const& members, uint8 sides)
    {
        std::vector<Assignment> out(members.size());
        if (sides == 0)
            return out;

        // The side tanks: the `sides` best-ranked tanks, best first.
        std::vector<size_t> tanks;
        for (size_t i = 0; i < members.size(); ++i)
            if (members[i].role == Role::Tank)
                tanks.push_back(i);
        std::stable_sort(tanks.begin(), tanks.end(),
                         [&](size_t a, size_t b) { return members[a].tankRank < members[b].tankRank; });
        std::vector<bool> isSideTank(members.size(), false);
        for (size_t k = 0; k < tanks.size() && k < sides; ++k)
        {
            out[tanks[k]] = {static_cast<uint8>(k), true};
            isSideTank[tanks[k]] = true;
        }

        // Everyone else alternates within its role, in group order.
        uint32 ordinal[4] = {0, 0, 0, 0};
        for (size_t i = 0; i < members.size(); ++i)
        {
            if (isSideTank[i])
                continue;
            uint32& n = ordinal[static_cast<uint8>(members[i].role)];
            out[i] = {static_cast<uint8>(n % sides), false};
            ++n;
        }
        return out;
    }

    // PURE: `step` as the bot on `side` takes it — its own side's point.
    inline EventStep ForSide(EventStep const& step, uint8 side)
    {
        EventStep s = step;
        if (!step.sidePoints.empty())
        {
            G3D::Vector3 const& p = step.sidePoints[side < step.sidePoints.size() ? side : 0];
            s.x = p.x;
            s.y = p.y;
            s.z = p.z;
        }
        return s;
    }
}

namespace DcPartyWideChain
{
    // PURE: does boss state `state` end `ev` (DungeonEvent::endBossStateIndex)?
    inline bool EndedBy(DungeonEvent const& ev, uint32 state)
    {
        return ev.endBossStateIndex >= 0 && state < 32 && (ev.endBossStateMask & (1u << state));
    }

    // How long after the LEADER reaches the last movement step's end the
    // followers still short of it are pulled across (the straggler net).
    constexpr uint32 DC_CHAIN_STRAGGLER_MS = 20000;
    // The time-spacing fallback of the release rule.
    constexpr uint32 DC_CHAIN_SPACING_MS = 8000;

    // PURE: the event's own release spacing / straggler window, else the
    // defaults above (DungeonEvent::chainSpacingMs / chainStragglerMs). A
    // chain released together has no spacing.
    inline uint32 SpacingMs(DungeonEvent const& ev)
    {
        if (ev.chainReleaseTogether)
            return 0;
        return ev.chainSpacingMs ? ev.chainSpacingMs : DC_CHAIN_SPACING_MS;
    }

    inline uint32 StragglerMs(DungeonEvent const& ev)
    {
        return ev.chainStragglerMs ? ev.chainStragglerMs : DC_CHAIN_STRAGGLER_MS;
    }

    // PURE: is the event's fall volume ARMED on `stepIndex`? Only from the
    // chain's first off-mesh hop (a Jump, or a land RawPath) onward. The steps
    // before it are the approach, and an approach may legitimately run through
    // the very water the volume covers — Blackfathom's jump puzzle starts with
    // a swim across the first pool to the take-off, exactly as players do it.
    // A forced fall (a wedge escalation) ignores this.
    inline bool FallArmed(DungeonEvent const& ev, uint32 stepIndex)
    {
        for (size_t i = 0; i < ev.steps.size() && i <= stepIndex; ++i)
        {
            EventStep const& s = ev.steps[i];
            if (s.kind == EventStepKind::Jump || (s.kind == EventStepKind::RawPath && !s.swim))
                return true;
        }
        return false;
    }

    enum class StepOutcome : uint8
    {
        Running,   // owned the tick, keep driving
        Done,      // this step is complete — advance
        Fell,      // the bot is in the event's fall volume (already handled:
                   // teleported + rewound, or finalised) — keep driving
        Stalled,   // wedged twice / off-leg — the caller decides (leader stalls
                   // the run, a follower hands itself to the straggler net)
    };

    // IMPURE: drive ONE movement step (MoveTo / RawPath / Jump) of `ev` for
    // `bot` from its own position, using `st` for the cursor/watchdog scratch.
    // The fall volume is checked first on every tick. Any other step kind
    // reports Done immediately (followers skip the leader-only steps).
    StepOutcome DriveStep(Player* bot, PlayerbotAI* botAI, AiObjectContext* context,
                          DungeonEvent const& ev, EventStep const& step, DcChainState& st);

    // IMPURE, FOLLOWER rung: adopt the leader's PartyWide chain, wait for the
    // release, run the movement steps, mark done. Returns true while it owns
    // the follower's tick (holding for the release or driving a step); false
    // when there is nothing to do and follow-tank should carry on.
    bool DriveFollower(Player* bot, PlayerbotAI* botAI, AiObjectContext* context);

    // IMPURE: the leader's straggler gate for its LAST movement step. True once
    // every alive bot follower on the map has finished its chain, or
    // DC_CHAIN_STRAGGLER_MS has passed since the leader arrived (stamps
    // `st.arrivedMs` on first call) — the caller then pulls the stragglers.
    bool StragglersResolved(Player* leader, DungeonEvent const& ev, DcChainState& st, uint32 nowMs);

    // IMPURE: the leader's side of gather `g` (DcChainGather). True once it is
    // open (stamps `st.gatherArrivedMs` on first call and advances
    // `st.gathersPassed` past `g` when it opens); false while the leader must
    // hold.
    bool LeaderGatherOpen(Player* leader, DungeonEvent const& ev, int32 g, DcChainState& st, uint32 nowMs);

    // Mark every alive bot follower's chain for `ev` done (after a straggler
    // teleport, so a pulled bot does not keep driving a chain it was lifted off).
    void FinishFollowerChains(Player* leader, DungeonEvent const& ev);

    // True while `bot` is driving a SUBMERGED RawPath step of its own chain (a
    // follower), or — for the leader — its active event step is one. The breath
    // watchdog's "driving a swim leg" and the druid aquatic-form veto read this.
    bool IsOnSwimLeg(Player* bot);

    // IsOnSwimLeg, widened to the LEG: true while this bot's leader is inside an
    // event that contains a submerged step or a water-breathing gate (a dive
    // with breath provisioning and a fight at the bottom), or the bot itself
    // is on a swim step. The druid aquatic-form veto reads it.
    bool IsWaterLegActive(Player* bot);

    // The chain record of `bot` (any bot with a DC context). nullptr for a human.
    DcChainState* StateOf(Player* bot);

    // IMPURE: `bot`'s side for a step split into `sides` sides (DcChainSides),
    // from its group's roles. Side 0, not a side tank, when it has no group.
    DcChainSides::Assignment SideOf(Player* bot, uint8 sides);

    // IMPURE: what `step` asks of `bot`. A side step resolves to the bot's own
    // side's point; `holds` is set when the bot sits a SideTanksOnly step out.
    EventStep ResolveFor(Player* bot, EventStep const& step, bool& holds);

    // IMPURE: has the instance ended `ev` (DungeonEvent::endBossStateIndex)?
    bool Ended(Player* bot, DungeonEvent const& ev);

    // True while `bot` is a FOLLOWER part-way through a PartyWide chain in its
    // current instance: released, not yet done. Such a bot is on a one-way
    // crossing it can only finish by driving it. The chain rung keeps it going
    // through someone else's fight, and stranded-recovery leaves it to the
    // chain's own straggler net instead of teleporting it.
    bool IsMidChain(Player* bot);

    // Treat a double wedge on a chain WITH a fall volume as a fall: the bot is
    // stuck on (or beside) a stone it cannot leave, and the fall handler's
    // retry / finalise ladder is the right escalation — a stall would park the
    // whole run on a rock. No-op (false) when the event has no fall volume.
    bool HandleAsFall(Player* bot, DungeonEvent const& ev, DcChainState& st, uint32 stepIndex);
}

#endif  // _PLAYERBOT_DCPARTYWIDECHAIN_H
