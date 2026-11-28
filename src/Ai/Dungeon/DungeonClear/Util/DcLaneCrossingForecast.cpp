/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcLaneCrossingForecast.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace DcLaneForecast
{
namespace
{
    constexpr float Epsilon = 1e-4f;

    float Dot2(float ax, float ay, float bx, float by) { return ax * bx + ay * by; }

    float Length3(Vec const& a, Vec const& b)
    {
        float const dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    float Distance2D(Vec const& a, Vec const& b)
    {
        return std::hypot(b.x - a.x, b.y - a.y);
    }

    float PointSegmentDistance2D(Vec const& p, Vec const& a, Vec const& b)
    {
        float const dx = b.x - a.x, dy = b.y - a.y;
        float const lengthSquared = dx * dx + dy * dy;
        float fraction = 0.0f;
        if (lengthSquared > Epsilon)
            fraction = std::clamp(Dot2(p.x - a.x, p.y - a.y, dx, dy) / lengthSquared, 0.0f, 1.0f);
        return std::hypot(p.x - (a.x + dx * fraction), p.y - (a.y + dy * fraction));
    }

    float Cross2(Vec const& o, Vec const& a, Vec const& b)
    {
        return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    }

    Vec LaneStart(DcLaneCrossingLane const& lane) { return {lane.startX, lane.startY, lane.startZ}; }
    Vec LaneEnd(DcLaneCrossingLane const& lane) { return {lane.endX, lane.endY, lane.endZ}; }

    bool LegTouchesLanes(DcLaneCrossingRow const& row, Vec const& a, Vec const& b)
    {
        for (DcLaneCrossingLane const& lane : row.lanes)
            if (SegmentDistance2D(a, b, LaneStart(lane), LaneEnd(lane)) < row.clearance)
                return true;
        return false;
    }

    // Closest approach of two bodies in linear motion over [lo, hi]. `offset` is
    // the separation at time 0 and `relative` its rate of change.
    float MinSeparation(float offsetX, float offsetY, float relativeX, float relativeY, float lo, float hi)
    {
        float const speedSquared = Dot2(relativeX, relativeY, relativeX, relativeY);
        float t = lo;
        if (speedSquared > Epsilon)
            t = std::clamp(-Dot2(offsetX, offsetY, relativeX, relativeY) / speedSquared, lo, hi);
        return std::hypot(offsetX + relativeX * t, offsetY + relativeY * t);
    }

    // True when a runner at a + v * (t - t0), t in [t0, t1], comes inside the
    // sphere of radius base + growth * t around `center`.
    bool EntersGrowingSphere(Vec const& a, float vx, float vy, float t0, float t1, Vec const& center,
                             float base, float growth)
    {
        // Runner relative to the center, written as r + v * t.
        float const rx = a.x - vx * t0 - center.x;
        float const ry = a.y - vy * t0 - center.y;
        // h(t) = |r + v t|^2 - (base + growth t)^2; inside iff h(t) <= 0 (the
        // radius is positive for t >= 0).
        float const qa = Dot2(vx, vy, vx, vy) - growth * growth;
        float const qb = 2.0f * (Dot2(rx, ry, vx, vy) - base * growth);
        float const qc = Dot2(rx, ry, rx, ry) - base * base;
        auto h = [&](float t) { return (qa * t + qb) * t + qc; };
        if (h(t0) <= 0.0f || h(t1) <= 0.0f)
            return true;
        if (qa > Epsilon)
        {
            float const vertex = -qb / (2.0f * qa);
            if (vertex > t0 && vertex < t1 && h(vertex) <= 0.0f)
                return true;
        }
        return false;
    }
}

float SegmentDistance2D(Vec const& a, Vec const& b, Vec const& c, Vec const& d)
{
    float const d1 = Cross2(c, d, a), d2 = Cross2(c, d, b);
    float const d3 = Cross2(a, b, c), d4 = Cross2(a, b, d);
    if (((d1 > 0.0f && d2 < 0.0f) || (d1 < 0.0f && d2 > 0.0f)) &&
        ((d3 > 0.0f && d4 < 0.0f) || (d3 < 0.0f && d4 > 0.0f)))
        return 0.0f;
    return std::min({PointSegmentDistance2D(a, c, d), PointSegmentDistance2D(b, c, d),
                     PointSegmentDistance2D(c, a, b), PointSegmentDistance2D(d, a, b)});
}

float LaneDistance2D(DcLaneCrossingRow const& row, Vec const& p)
{
    float best = std::numeric_limits<float>::max();
    for (DcLaneCrossingLane const& lane : row.lanes)
        best = std::min(best, PointSegmentDistance2D(p, LaneStart(lane), LaneEnd(lane)));
    return best;
}

bool PathTouchesLanes(DcLaneCrossingRow const& row, Path const& path)
{
    for (std::size_t i = 1; i < path.size(); ++i)
        if (LegTouchesLanes(row, path[i - 1], path[i]))
            return true;
    return path.size() == 1 && LaneDistance2D(row, path.front()) < row.clearance;
}

float RouteLaneContact(DcLaneCrossingRow const& row, Path const& route, float lookahead)
{
    constexpr float Step = 0.5f;
    float walked = 0.0f;
    for (std::size_t i = 1; i < route.size() && walked <= lookahead; ++i)
    {
        Vec const& a = route[i - 1];
        Vec const& b = route[i];
        float const length = Distance2D(a, b);
        if (LegTouchesLanes(row, a, b))
        {
            int const samples = std::max(1, static_cast<int>(std::ceil(length / Step)));
            for (int s = 0; s <= samples; ++s)
            {
                float const fraction = static_cast<float>(s) / samples;
                float const along = walked + length * fraction;
                if (along > lookahead)
                    break;
                Vec const p{a.x + (b.x - a.x) * fraction, a.y + (b.y - a.y) * fraction,
                            a.z + (b.z - a.z) * fraction};
                if (LaneDistance2D(row, p) < row.clearance)
                    return along;
            }
        }
        walked += length;
    }
    return -1.0f;
}

Vec GatePoint(DcLaneCrossingRow const& row, int gate)
{
    DcLaneCrossingGate const& g = row.gates[static_cast<std::size_t>(gate)];
    return {g.x, g.y, g.z};
}

int NearestReachableGate(DcLaneCrossingRow const& row, Vec const& p)
{
    int reachable = -1, nearest = -1;
    float reachableDistance = std::numeric_limits<float>::max();
    float nearestDistance = std::numeric_limits<float>::max();
    for (int gate = 0; gate < static_cast<int>(row.gates.size()); ++gate)
    {
        Vec const g = GatePoint(row, gate);
        float const distance = Distance2D(p, g);
        if (distance < nearestDistance)
        {
            nearestDistance = distance;
            nearest = gate;
        }
        if (distance < reachableDistance && !LegTouchesLanes(row, p, g))
        {
            reachableDistance = distance;
            reachable = gate;
        }
    }
    return reachable >= 0 ? reachable : nearest;
}

int StartGate(DcLaneCrossingRow const& row, Vec const& p)
{
    int const last = static_cast<int>(row.gates.size()) - 1;
    return Distance2D(p, GatePoint(row, 0)) <= Distance2D(p, GatePoint(row, last)) ? 0 : last;
}

int Direction(DcLaneCrossingRow const& row, Path const& route, float contact, float beyond)
{
    Vec ahead = route.empty() ? Vec{} : route.back();
    float const target = std::max(contact, 0.0f) + beyond;
    float walked = 0.0f;
    for (std::size_t i = 1; i < route.size(); ++i)
    {
        float const length = Distance2D(route[i - 1], route[i]);
        if (walked + length >= target && length > Epsilon)
        {
            float const f = (target - walked) / length;
            ahead = {route[i - 1].x + (route[i].x - route[i - 1].x) * f,
                     route[i - 1].y + (route[i].y - route[i - 1].y) * f,
                     route[i - 1].z + (route[i].z - route[i - 1].z) * f};
            break;
        }
        walked += length;
    }
    int const last = static_cast<int>(row.gates.size()) - 1;
    return Distance2D(ahead, GatePoint(row, last)) < Distance2D(ahead, GatePoint(row, 0)) ? 1 : -1;
}

float PathLength(Path const& path)
{
    float length = 0.0f;
    for (std::size_t i = 1; i < path.size(); ++i)
        length += Distance2D(path[i - 1], path[i]);
    return length;
}

Path Leg(Vec const& from, Vec const& to)
{
    Vec const mid{(from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f, (from.z + to.z) * 0.5f};
    return {from, mid, to};
}

bool PathIsClear(Path const& path, float speed, std::vector<Walker> const& walkers,
                 std::vector<Spawner> const& spawners, float clearance, float slack)
{
    if (path.size() < 2 || !(speed > 0.0f) || !std::isfinite(speed))
        return false;

    float elapsed = 0.0f;
    for (std::size_t i = 1; i < path.size(); ++i)
    {
        Vec const& a = path[i - 1];
        Vec const& b = path[i];
        float const duration = Length3(a, b) / speed;
        if (!std::isfinite(duration))
            return false;
        if (duration < Epsilon)
            continue;
        float const t0 = elapsed, t1 = elapsed + duration;
        float const vx = (b.x - a.x) / duration, vy = (b.y - a.y) / duration;

        // A launch that lands `slack` late, or a snapshot `slack` stale, is the
        // same error: the walker's clock is off by up to `slack` against the
        // runner's. So the slack moves the walker, never the runner: it widens
        // a walking walker by the distance it covers in the slack, and stretches
        // a standing walker's interval by the slack at both ends.
        for (Walker const& w : walkers)
        {
            if (!(w.remaining > 0.0f))
                continue;
            float const legLength = Distance2D(w.pos, w.dest);
            float const walkTime = w.speed > Epsilon ? std::min(legLength / w.speed, w.remaining) : 0.0f;
            float const wx = walkTime > Epsilon ? (w.dest.x - w.pos.x) / (legLength / w.speed) : 0.0f;
            float const wy = walkTime > Epsilon ? (w.dest.y - w.pos.y) / (legLength / w.speed) : 0.0f;

            // Walking phase [0, walkTime]: walker at pos + (wx, wy) * t.
            // Runner at a + v * (t - t0). Separation = offset + relative * t.
            if (walkTime > Epsilon)
            {
                float const lo = std::max(t0, 0.0f), hi = std::min(t1, walkTime + slack);
                if (lo <= hi &&
                    MinSeparation(a.x - vx * t0 - w.pos.x, a.y - vy * t0 - w.pos.y, vx - wx, vy - wy, lo, hi) <
                        clearance + slack * std::hypot(wx, wy))
                    return false;
            }
            // Standing phase [walkTime, remaining] at the end of the walk.
            float const restX = w.pos.x + wx * walkTime, restY = w.pos.y + wy * walkTime;
            float const lo = std::max(t0, walkTime - slack), hi = std::min(t1, w.remaining + slack);
            if (lo <= hi && MinSeparation(a.x - vx * t0 - restX, a.y - vy * t0 - restY, vx, vy, lo, hi) < clearance)
                return false;
        }

        for (Spawner const& s : spawners)
            if (EntersGrowingSphere(a, vx, vy, t0, t1, s.at, clearance + s.speed * slack, s.speed))
                return false;

        elapsed = t1;
    }
    return elapsed > 0.0f;
}
}
