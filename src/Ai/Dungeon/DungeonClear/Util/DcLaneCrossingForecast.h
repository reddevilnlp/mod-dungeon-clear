/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DC_LANE_CROSSING_FORECAST_H
#define _PLAYERBOT_DC_LANE_CROSSING_FORECAST_H

#include <vector>

#include "Ai/Dungeon/DungeonClear/Data/DcLaneCrossingRegistry.h"

// Pure geometry and timing for DcLaneCrossing: no game state, so every rule the
// live driver relies on is unit-testable (t/TestLaneCrossing.cpp).
//
// The model. A WALKER is a hazard creature on a straight leg: it moves from
// `pos` to `dest` at `speed`, then stands at `dest` until `remaining` seconds
// after the snapshot, when it despawns. A SPAWNER is a point a new walker can
// appear at any instant after the snapshot; nothing is known about it except
// that it cannot be farther than `speed * t` from the spawner `t` seconds on.
// A RUNNER is a bot launched now along a polyline at a fixed velocity.
//
// A path is clear when, for its whole duration, the runner stays more than
// `clearance` from every walker and outside every spawner's growing sphere.
// `slack` is the timing error allowed between the snapshot and the launch, in
// seconds; it widens the clearance by the distance both bodies cover in it.
namespace DcLaneForecast
{
    struct Vec
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct Walker
    {
        Vec pos;
        Vec dest;
        float speed = 0.0f;
        float remaining = 0.0f;
    };

    struct Spawner
    {
        Vec at;
        float speed = 0.0f;
    };

    using Path = std::vector<Vec>;

    // 2D distance between segments ab and cd.
    float SegmentDistance2D(Vec const& a, Vec const& b, Vec const& c, Vec const& d);

    // 2D distance from p to the nearest lane of the row.
    float LaneDistance2D(DcLaneCrossingRow const& row, Vec const& p);

    // True when some leg of `path` comes within `clearance` of a lane: the path
    // needs a timed launch. False means the path is out of every lane's reach.
    bool PathTouchesLanes(DcLaneCrossingRow const& row, Path const& path);

    // How many yards along `route` the first lane contact lies, or -1 when the
    // first `lookahead` yards of it touch none.
    float RouteLaneContact(DcLaneCrossingRow const& row, Path const& route, float lookahead);

    Vec GatePoint(DcLaneCrossingRow const& row, int gate);

    // The gate a body at `p` should hold at: the nearest one it reaches in a
    // straight line without touching a lane. When every straight line touches
    // one (the body stands in a lane), the nearest gate.
    int NearestReachableGate(DcLaneCrossingRow const& row, Vec const& p);

    // The table end the crossing starts from for a party at `p`: the nearer of
    // the first and last gate.
    int StartGate(DcLaneCrossingRow const& row, Vec const& p);

    // Which way `route` walks the gate chain from its lane contact at `contact`
    // yards: +1 when it heads for the last gate, -1 when it heads for gate 0.
    // Read off where the route is `beyond` yards past the contact (or its end).
    int Direction(DcLaneCrossingRow const& row, Path const& route, float contact, float beyond);

    // 2D length of a polyline.
    float PathLength(Path const& path);

    // The three-point leg the driver launches between two gates. The midpoint
    // keeps the spline from being treated as a bare point-to-point move.
    Path Leg(Vec const& from, Vec const& to);

    // The forecast itself: true when a runner launched now along `path` at
    // `speed` keeps clear of every walker and spawner.
    bool PathIsClear(Path const& path, float speed, std::vector<Walker> const& walkers,
                     std::vector<Spawner> const& spawners, float clearance, float slack);
}

#endif
