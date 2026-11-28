/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "Ai/Dungeon/DungeonClear/Data/DcLaneCrossingRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLaneCrossingForecast.h"

// Pure tests for the lane-crossing table and its forecast. No map data or live
// game state: the Living Poison lanes are simulated from the script's own data.

namespace
{
    using namespace DcLaneForecast;

    DcLaneCrossingRow const& Naxx()
    {
        for (DcLaneCrossingRow const& row : DcLaneCrossingRegistry::All())
            if (row.mapId == 533)
                return row;
        static DcLaneCrossingRow const none;
        return none;
    }

    // instance_naxxramas.cpp: one summon per lane every 5s, these lifetimes.
    constexpr float kPeriod = 5.0f;
    constexpr float kLifetime[3] = { 15.2f, 14.8f, 14.8f };
    constexpr float kSlack = 0.06f;

    Vec Start(DcLaneCrossingLane const& lane) { return {lane.startX, lane.startY, lane.startZ}; }
    Vec End(DcLaneCrossingLane const& lane) { return {lane.endX, lane.endY, lane.endZ}; }

    struct Poison
    {
        Vec pos;
        Vec dest;
        float remaining;
    };

    // Every poison alive at `time`, the first summon at time 0.
    std::vector<Poison> PoisonsAt(DcLaneCrossingRow const& row, float time)
    {
        std::vector<Poison> out;
        for (std::size_t lane = 0; lane < row.lanes.size(); ++lane)
        {
            Vec const a = Start(row.lanes[lane]);
            Vec const b = End(row.lanes[lane]);
            float const length = std::hypot(b.x - a.x, b.y - a.y);
            for (int k = 0; k * kPeriod <= time; ++k)
            {
                float const age = time - k * kPeriod;
                if (age >= kLifetime[lane])
                    continue;
                float const walked = std::min(age * row.walkerSpeed, length);
                float const f = walked / length;
                out.push_back({{a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z}, b, kLifetime[lane] - age});
            }
        }
        return out;
    }

    std::vector<Walker> WalkersAt(DcLaneCrossingRow const& row, float time)
    {
        std::vector<Walker> out;
        for (Poison const& p : PoisonsAt(row, time))
            out.push_back({p.pos, p.dest, row.walkerSpeed, p.remaining});
        return out;
    }

    std::vector<Spawner> Spawners(DcLaneCrossingRow const& row)
    {
        std::vector<Spawner> out;
        for (DcLaneCrossingLane const& lane : row.lanes)
            out.push_back({Start(lane), row.walkerSpeed});
        return out;
    }

    // Ground truth: the closest any poison (alive at launch or summoned later)
    // comes to a runner launched at `launch` along `path`.
    float TrueClosest(DcLaneCrossingRow const& row, Path const& path, float speed, float launch)
    {
        float best = 1e9f;
        float t = launch;
        for (std::size_t i = 1; i < path.size(); ++i)
        {
            Vec const& a = path[i - 1];
            Vec const& b = path[i];
            float const length = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) +
                                           (b.z - a.z) * (b.z - a.z));
            float const duration = length / speed;
            for (float u = 0.0f; u <= duration; u += 0.005f)
            {
                float const f = u / duration;
                Vec const p{a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, 0.0f};
                for (Poison const& poison : PoisonsAt(row, t + u))
                    best = std::min(best, std::hypot(p.x - poison.pos.x, p.y - poison.pos.y));
            }
            t += duration;
        }
        return best;
    }

    bool LegIsTimed(DcLaneCrossingRow const& row, int from, int to)
    {
        return PathTouchesLanes(row, Leg(GatePoint(row, from), GatePoint(row, to)));
    }
}

TEST(DcLaneCrossingRegistry, NaxxramasRowMatchesTheScript)
{
    EXPECT_TRUE(DcLaneCrossingRegistry::HasCrossings(533));
    EXPECT_FALSE(DcLaneCrossingRegistry::HasCrossings(0));
    EXPECT_FALSE(DcLaneCrossingRegistry::HasCrossings(552));

    DcLaneCrossingRow const& row = Naxx();
    ASSERT_EQ(row.mapId, 533u);
    EXPECT_EQ(row.walkerEntry, 16027u);
    ASSERT_EQ(row.lanes.size(), 3u);
    ASSERT_EQ(row.gates.size(), 7u);
    EXPECT_FLOAT_EQ(row.lanes[1].startX, 3154.25f);  // the trigger's own spawn
    EXPECT_FLOAT_EQ(row.lanes[1].startY, -3125.7f);
    // Above the blast radius (5yd), and the walk speed of a walk-speed-1.0 creature.
    EXPECT_GT(row.clearance, 5.0f);
    EXPECT_FLOAT_EQ(row.walkerSpeed, 2.5f);
    EXPECT_EQ(DcLaneCrossingRegistry::At(static_cast<uint32>(DcLaneCrossingRegistry::All().size())), nullptr);
}

TEST(DcLaneCrossingRegistry, EveryGateStandsWellOffEveryLane)
{
    DcLaneCrossingRow const& row = Naxx();
    for (int gate = 0; gate < static_cast<int>(row.gates.size()); ++gate)
        EXPECT_GE(LaneDistance2D(row, GatePoint(row, gate)), 8.0f) << "gate " << gate;
}

TEST(DcLaneCrossingRegistry, OneLaneBetweenEachPairOfTimedGates)
{
    // Take-off and landing alternate with a short step that stays out of reach.
    DcLaneCrossingRow const& row = Naxx();
    EXPECT_TRUE(LegIsTimed(row, 0, 1));
    EXPECT_FALSE(LegIsTimed(row, 1, 2));
    EXPECT_TRUE(LegIsTimed(row, 2, 3));
    EXPECT_FALSE(LegIsTimed(row, 3, 4));
    EXPECT_TRUE(LegIsTimed(row, 4, 5));
    EXPECT_FALSE(LegIsTimed(row, 5, 6));
    // A timed leg crosses exactly one lane.
    for (int from : {0, 2, 4})
    {
        Path const leg = Leg(GatePoint(row, from), GatePoint(row, from + 1));
        int touched = 0;
        for (DcLaneCrossingLane const& lane : row.lanes)
        {
            DcLaneCrossingRow single = row;
            single.lanes = {lane};
            touched += PathTouchesLanes(single, leg) ? 1 : 0;
        }
        EXPECT_EQ(touched, 1) << "leg from gate " << from;
    }
}

TEST(DcLaneCrossingRoute, TheLoggedDeathRouteArmsTheCrossing)
{
    DcLaneCrossingRow const& row = Naxx();
    // The leader's spline from the live run: (3097,-3137) -> (3159,-3158).
    Path const route{{3097.0f, -3137.3f, 294.1f}, {3124.4f, -3145.1f, 294.1f}, {3159.2f, -3158.0f, 294.1f}};
    float const contact = RouteLaneContact(row, route, row.armDistance);
    EXPECT_GT(contact, 0.0f);
    EXPECT_LT(contact, row.armDistance);
    EXPECT_EQ(StartGate(row, route.front()), 0);
    EXPECT_EQ(StartGate(row, {3200.0f, -3157.0f, 294.0f}), 6);
    EXPECT_EQ(Direction(row, route, contact, 40.0f), 1);

    // The way back, from past lane 3 to the Patchwerk camp.
    Path const back{{3195.0f, -3160.0f, 294.1f}, {3150.0f, -3150.0f, 294.1f}, {3100.0f, -3137.0f, 294.1f}};
    float const backContact = RouteLaneContact(row, back, row.armDistance);
    EXPECT_GT(backContact, 0.0f);
    EXPECT_EQ(Direction(row, back, backContact, 40.0f), -1);
    EXPECT_NEAR(PathLength(back), 46.1f + 51.7f, 0.5f);
}

TEST(DcLaneCrossingRoute, RoutesThatStayOutDoNotArm)
{
    DcLaneCrossingRow const& row = Naxx();
    // Along the west side, away from the lanes.
    Path const west{{3097.0f, -3137.0f, 294.1f}, {3110.0f, -3160.0f, 294.1f}, {3112.0f, -3200.0f, 294.1f}};
    EXPECT_LT(RouteLaneContact(row, west, row.armDistance), 0.0f);
    // A lane contact beyond the lookahead does not arm yet.
    Path const far{{3040.0f, -3140.0f, 294.1f}, {3159.0f, -3158.0f, 294.1f}};
    EXPECT_LT(RouteLaneContact(row, far, row.armDistance), 0.0f);
    EXPECT_GT(RouteLaneContact(row, far, 200.0f), row.armDistance);
}

TEST(DcLaneCrossingRoute, BotsHoldAtTheGateOnTheirSideOfTheLanes)
{
    DcLaneCrossingRow const& row = Naxx();
    EXPECT_EQ(NearestReachableGate(row, {3100.0f, -3135.0f, 294.1f}), 0);
    EXPECT_EQ(NearestReachableGate(row, {3125.0f, -3150.0f, 294.1f}), 0);
    int const between = NearestReachableGate(row, {3139.5f, -3148.0f, 294.1f});
    EXPECT_TRUE(between == 1 || between == 2) << between;
    int const middle = NearestReachableGate(row, {3159.0f, -3150.0f, 294.1f});
    EXPECT_TRUE(middle == 3 || middle == 4) << middle;
    EXPECT_EQ(NearestReachableGate(row, {3195.0f, -3160.0f, 294.1f}), 6);
    // Standing in lane 1: no straight line is clear, so the nearest gate.
    EXPECT_EQ(NearestReachableGate(row, {3128.6f, -3142.0f, 294.1f}), 0);
}

TEST(DcLaneCrossingForecast, AnEmptyCorridorIsClear)
{
    DcLaneCrossingRow const& row = Naxx();
    Path const leg = Leg(GatePoint(row, 0), GatePoint(row, 1));
    EXPECT_TRUE(PathIsClear(leg, row.crossSpeed, {}, {}, row.clearance, kSlack));
    EXPECT_FALSE(PathIsClear({GatePoint(row, 0)}, row.crossSpeed, {}, {}, row.clearance, kSlack));
    EXPECT_FALSE(PathIsClear(leg, 0.0f, {}, {}, row.clearance, kSlack));
}

TEST(DcLaneCrossingForecast, AWalkerOnTheLineBlocksUntilItHasPassed)
{
    Path const leg{{0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}};
    // A walker crossing the runner's line at x=10 towards -y; the runner is at
    // x=10 after 1.54s at 6.5yd/s.
    Walker meets{{10.0f, 3.85f, 0.0f}, {10.0f, -30.0f, 0.0f}, 2.5f, 15.0f};
    EXPECT_FALSE(PathIsClear(leg, 6.5f, {meets}, {}, 5.3f, kSlack));
    // The same walker 6s further on is 15yd past the line.
    Walker passed = meets;
    passed.pos.y -= 15.0f;
    EXPECT_TRUE(PathIsClear(leg, 6.5f, {passed}, {}, 5.3f, kSlack));
    // One about to despawn never reaches the line.
    Walker gone = meets;
    gone.remaining = 0.5f;
    gone.pos.y = 9.0f;
    EXPECT_TRUE(PathIsClear(leg, 6.5f, {gone}, {}, 5.3f, kSlack));
    // A walker standing at its lane end beside the line still blocks.
    Walker parked{{10.0f, 4.0f, 0.0f}, {10.0f, 4.0f, 0.0f}, 2.5f, 3.0f};
    EXPECT_FALSE(PathIsClear(leg, 6.5f, {parked}, {}, 5.3f, kSlack));
}

TEST(DcLaneCrossingForecast, ASpawnerBlocksPathsItCouldReach)
{
    Path const leg{{0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}};
    // 8yd off the line: inside clearance + growth by the time the runner passes.
    EXPECT_FALSE(PathIsClear(leg, 6.5f, {}, {{{10.0f, 8.0f, 0.0f}, 2.5f}}, 5.3f, kSlack));
    // 20yd off the line: a walker summoned at launch cannot get there in time.
    EXPECT_TRUE(PathIsClear(leg, 6.5f, {}, {{{10.0f, 20.0f, 0.0f}, 2.5f}}, 5.3f, kSlack));
}

TEST(DcLaneCrossingForecast, NaxxramasLegsFindGapsAndEveryGapIsSafe)
{
    // Sweep launch times over three summon cycles for every timed leg, both
    // directions. Each cycle must offer a launch window, and every launch the
    // forecast accepts must stay clear of every poison, including the ones
    // summoned after the launch, by the full clearance.
    DcLaneCrossingRow const& row = Naxx();
    std::vector<Spawner> const spawners = Spawners(row);
    int const last = static_cast<int>(row.gates.size()) - 1;
    for (int from = 0; from < last; ++from)
        for (int dir : {1, -1})
        {
            int const a = dir > 0 ? from : from + 1;
            int const b = dir > 0 ? from + 1 : from;
            if (!LegIsTimed(row, a, b))
                continue;
            Path const leg = Leg(GatePoint(row, a), GatePoint(row, b));
            for (int cycle = 0; cycle < 3; ++cycle)
            {
                int accepted = 0;
                for (int step = 0; step < 500; ++step)
                {
                    float const launch = 30.0f + cycle * kPeriod + step * 0.01f;
                    if (!PathIsClear(leg, row.crossSpeed, WalkersAt(row, launch), spawners, row.clearance, kSlack))
                        continue;
                    ++accepted;
                    if (step % 7 == 0)  // the truth check is slow; sample it
                        EXPECT_GE(TrueClosest(row, leg, row.crossSpeed, launch), row.clearance)
                            << "leg " << a << "->" << b << " launch " << launch;
                }
                EXPECT_GT(accepted, 5) << "leg " << a << "->" << b << " cycle " << cycle;
            }
        }
}

TEST(DcLaneCrossingForecast, LaunchesOffByTheSlackStaySafe)
{
    // The launch can land up to the slack off the snapshot either way: accepted
    // snapshots must still be safe when the runner starts that early or late.
    DcLaneCrossingRow const& row = Naxx();
    std::vector<Spawner> const spawners = Spawners(row);
    for (int from : {0, 2, 4})
    {
        Path const leg = Leg(GatePoint(row, from), GatePoint(row, from + 1));
        for (int step = 0; step < 500; step += 3)
        {
            float const snapshot = 40.0f + step * 0.01f;
            if (!PathIsClear(leg, row.crossSpeed, WalkersAt(row, snapshot), spawners, row.clearance, kSlack))
                continue;
            for (float offset : {-kSlack, kSlack})
                EXPECT_GE(TrueClosest(row, leg, row.crossSpeed, snapshot + offset), row.clearance - 0.05f)
                    << "leg " << from << " snapshot " << snapshot << " offset " << offset;
        }
    }
}
