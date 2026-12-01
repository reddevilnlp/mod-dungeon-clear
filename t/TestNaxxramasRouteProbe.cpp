/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

// Navmesh probe for the Naxxramas 40 Toxic Tunnel chain (map 533, event 11)
// and the maggot tunnel to Loatheb (event 16). The Toxic Tunnel:
// Grobbulus's floor, up the ramp, along the walkway, through the pipe, a glide
// out over Gluth's room and a drop onto his floor.
//
// Every bot walks the MoveTo legs itself with MovePoint(generatePath), so each
// leg must route on the mesh, stay close to its straight line (a leg that
// routes the long way round is a leg that leaves the walkway), and end on dry
// ground: Naxxramas slime is meshed NAV_WATER, so a ground-only snap that
// disagrees with the permissive one is a point standing in slime (the
// TestAzjolNerubRouteProbe liquid test). The off-mesh end is checked the other
// way round: the glide point hangs in the air, the landing stands on Gluth's
// dry floor and routes on to him, and the lip has no short way down, which is
// why the jump exists at all.
//
// Not a committed regression: reads the mmaps dir from env DC_PROBE_MMAPS and
// GTEST_SKIPs when unset, same contract as the other route probes.
//
//   DC_PROBE_MMAPS=/path/with/mmaps ./dungeon_clear_tests --gtest_filter='DcNaxxramasRouteProbe.*'

#include "gtest/gtest.h"
#include "NavHarness.h"

#include "MapDefines.h"

#include "Ai/Dungeon/DungeonClear/Data/DungeonEventRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcThaddiusJumpDecision.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace
{
    constexpr uint32_t kMap = 533;
    constexpr uint32 kToxicTunnelEvent = 11;
    constexpr uint32 kMaggotTunnelEvent = 16;
    constexpr float kGluth[3] = {3283.09f, -3156.96f, 297.788f};

    // A ground-only snap more than this below the permissive one is liquid.
    constexpr float kDryTolerance = 1.0f;
    // A walk leg may be at most this much longer than its straight line.
    constexpr float kDetourFactor = 1.6f;

    struct Mesh
    {
        std::shared_ptr<dtNavMesh> mesh;
        char const* skip = nullptr;
    };

    Mesh Load()
    {
        Mesh m;
        char const* dir = std::getenv("DC_PROBE_MMAPS");
        if (!dir || !*dir)
        {
            m.skip = "set DC_PROBE_MMAPS to a dir containing mmaps/ for map 533";
            return m;
        }
        m.mesh = DcNavHarness::LoadMap(dir, kMap);
        if (!m.mesh)
            m.skip = "no map-533 navmesh under DC_PROBE_MMAPS";
        return m;
    }

    std::vector<G3D::Vector3> WalkPoints(DungeonEvent const& ev)
    {
        std::vector<G3D::Vector3> out;
        for (EventStep const& s : ev.steps)
            if (s.kind == EventStepKind::MoveTo)
                out.emplace_back(s.x, s.y, s.z);
        return out;
    }

    // The same, with every point of a RawPath leg: a walk authored as one polyline.
    std::vector<G3D::Vector3> WalkAndPathPoints(DungeonEvent const& ev)
    {
        std::vector<G3D::Vector3> out;
        for (EventStep const& s : ev.steps)
        {
            if (s.kind == EventStepKind::MoveTo)
                out.emplace_back(s.x, s.y, s.z);
            else if (s.kind == EventStepKind::RawPath)
            {
                for (G3D::Vector3 const& p : s.path)
                {
                    if (out.empty() || (p - out.back()).length() > 0.01f)
                        out.push_back(p);
                }
            }
        }
        return out;
    }

    bool Dry(dtNavMesh const* mesh, G3D::Vector3 const& p, float& drop)
    {
        G3D::Vector3 any, ground;
        if (!DcNavHarness::NearestPoint(mesh, p.x, p.y, p.z, 2.0f, 4.0f, any))
            return false;
        if (!DcNavHarness::NearestPoint(mesh, p.x, p.y, p.z, 2.0f, 4.0f, ground, NAV_GROUND))
        {
            drop = 1e9f;
            return true;
        }
        drop = std::fabs(any.z - ground.z) + std::hypot(any.x - ground.x, any.y - ground.y);
        return true;
    }
}

TEST(DcNaxxramasRouteProbe, EveryWalkLegRoutesOnDryGround)
{
    Mesh const m = Load();
    if (m.skip)
        GTEST_SKIP() << m.skip;
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    std::vector<G3D::Vector3> const pts = WalkPoints(*ev);
    ASSERT_GE(pts.size(), 2u);

    std::printf("=== Naxxramas (533) Toxic Tunnel walk ===\n");
    for (size_t i = 0; i < pts.size(); ++i)
    {
        float drop = 0.0f;
        bool const onMesh = Dry(m.mesh.get(), pts[i], drop);
        std::printf("  [point %2zu] (%.2f, %.2f, %.2f) onMesh=%d ground-drop %.2f\n", i, pts[i].x, pts[i].y,
                    pts[i].z, onMesh, drop);
        EXPECT_TRUE(onMesh) << "walk point " << i << " is off the navmesh";
        EXPECT_LT(drop, kDryTolerance) << "walk point " << i << " stands in the slime";
        if (i == 0)
            continue;
        DcNavHarness::RouteResult const r = DcNavHarness::Route(
            m.mesh.get(), kMap, pts[i - 1].x, pts[i - 1].y, pts[i - 1].z, pts[i].x, pts[i].y, pts[i].z);
        float const straight = std::hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
        std::printf("  [leg %2zu] reachable=%d complete=%d len2d=%.1f straight=%.1f %s\n", i, r.reachable,
                    r.corridorComplete, r.routeLength2d, straight, r.failureReason.c_str());
        EXPECT_TRUE(r.reachable && r.corridorComplete) << "leg " << i << " does not route";
        EXPECT_LE(r.routeLength2d, straight * kDetourFactor + 3.0f) << "leg " << i << " leaves its line";
    }
}

TEST(DcNaxxramasRouteProbe, TheDropLandsOnGluthsFloor)
{
    Mesh const m = Load();
    if (m.skip)
        GTEST_SKIP() << m.skip;
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    ASSERT_GE(ev->steps.size(), 3u);
    EventStep const& glide = ev->steps[ev->steps.size() - 2];
    EventStep const& drop = ev->steps.back();
    ASSERT_EQ(glide.kind, EventStepKind::RawPath);
    ASSERT_EQ(drop.kind, EventStepKind::Jump);
    G3D::Vector3 const over = glide.path.back();
    G3D::Vector3 const landing(drop.x, drop.y, drop.z);
    G3D::Vector3 const lip = WalkPoints(*ev).back();

    // The glide point hangs over the room: the walkway's mesh ends well short of
    // it. (Detour matches polys by bounding box, so a hit is measured by where
    // the nearest point on the poly is, not by whether there is one.)
    G3D::Vector3 snapped;
    if (DcNavHarness::NearestPoint(m.mesh.get(), over.x, over.y, over.z, 0.5f, 3.0f, snapped))
    {
        float const clear = std::hypot(snapped.x - over.x, snapped.y - over.y);
        std::printf("  [glide] (%.2f, %.2f, %.2f) walkway edge %.2fyd behind it\n", over.x, over.y, over.z, clear);
        EXPECT_GT(clear, 1.5f) << "the glide point is standing on the walkway: the lip runs further out";
    }

    // The landing is dry floor, level with the authored height.
    float wet = 0.0f;
    ASSERT_TRUE(Dry(m.mesh.get(), landing, wet)) << "the landing is off the navmesh";
    EXPECT_LT(wet, kDryTolerance) << "the landing is in liquid";
    ASSERT_TRUE(DcNavHarness::NearestPoint(m.mesh.get(), landing.x, landing.y, landing.z, 1.0f, 3.0f, snapped));
    std::printf("  [landing] (%.2f, %.2f, %.2f) -> floor %.2f\n", landing.x, landing.y, landing.z, snapped.z);
    EXPECT_NEAR(snapped.z, landing.z, 1.0f);

    // From the landing Gluth is a short walk.
    DcNavHarness::RouteResult const toGluth =
        DcNavHarness::Route(m.mesh.get(), kMap, landing.x, landing.y, landing.z, kGluth[0], kGluth[1], kGluth[2]);
    std::printf("  [route] landing -> Gluth reachable=%d complete=%d len2d=%.1f\n", toGluth.reachable,
                toGluth.corridorComplete, toGluth.routeLength2d);
    EXPECT_TRUE(toGluth.reachable && toGluth.corridorComplete);
    EXPECT_LT(toGluth.routeLength2d, 60.0f);

    // And from the lip it is not: walking down is the long way round, which is
    // what the drop replaces.
    DcNavHarness::RouteResult const fromLip =
        DcNavHarness::Route(m.mesh.get(), kMap, lip.x, lip.y, lip.z, landing.x, landing.y, landing.z);
    std::printf("  [route] lip -> landing reachable=%d complete=%d len2d=%.1f\n", fromLip.reachable,
                fromLip.corridorComplete, fromLip.routeLength2d);
    EXPECT_TRUE(!fromLip.corridorComplete || fromLip.routeLength2d > 150.0f);
}

// Thaddius (DcThaddiusJump): the jump points and the landings stand on the mesh;
// no walk leads from an add platform onto Thaddius's platform (the "lower
// route" ends under it, on the floor, so the jump is the only way across); and
// the floor walks back up to both jump points, so a bot that fell can retry.
TEST(DcNaxxramasRouteProbe, ThaddiusPlatformIsReachedOnlyByTheJump)
{
    Mesh const m = Load();
    if (m.skip)
        GTEST_SKIP() << m.skip;
    using namespace DcThaddiusJump;
    G3D::Vector3 const centre(CENTER_X, CENTER_Y, 303.2f);
    G3D::Vector3 const camp(3433.0f, -3005.0f, 295.6f);

    std::printf("=== Naxxramas (533) Thaddius jump ===\n");
    for (Side const& s : SIDES)
    {
        G3D::Vector3 jump, land;
        ASSERT_TRUE(DcNavHarness::NearestPoint(m.mesh.get(), s.jumpX, s.jumpY, s.jumpZ, 1.0f, 2.0f, jump,
                                               NAV_GROUND));
        ASSERT_TRUE(DcNavHarness::NearestPoint(m.mesh.get(), s.landX, s.landY, s.landZ, 1.0f, 2.0f, land,
                                               NAV_GROUND));
        EXPECT_NEAR(jump.z, s.jumpZ, 0.5f);
        EXPECT_NEAR(land.z, s.landZ, 0.5f);
        EXPECT_FALSE(OnPlatform(jump.x, jump.y, jump.z));
        EXPECT_TRUE(OnPlatform(land.x, land.y, land.z));

        DcNavHarness::RouteResult const walk =
            DcNavHarness::Route(m.mesh.get(), kMap, jump.x, jump.y, jump.z, centre.x, centre.y, centre.z);
        G3D::Vector3 const end = walk.points.empty() ? jump : walk.points.back();
        std::printf("  [walk] jump (%.1f,%.1f) -> centre: complete=%d len2d=%.1f ends (%.1f,%.1f,%.1f)\n",
                    s.jumpX, s.jumpY, walk.corridorComplete, walk.routeLength2d, end.x, end.y, end.z);
        EXPECT_FALSE(walk.corridorComplete && OnPlatform(end.x, end.y, end.z))
            << "a walk reaches the platform: the jump is not the only way";

        DcNavHarness::RouteResult const back =
            DcNavHarness::Route(m.mesh.get(), kMap, camp.x, camp.y, camp.z, jump.x, jump.y, jump.z);
        std::printf("  [walk] camp -> jump (%.1f,%.1f): complete=%d len2d=%.1f\n", s.jumpX, s.jumpY,
                    back.corridorComplete, back.routeLength2d);
        EXPECT_TRUE(back.reachable && back.corridorComplete) << "a fallen bot cannot walk back up";
    }
}

// The Heigan -> Loatheb maggot tunnel (event 16): every leg routes on dry
// ground and keeps to its line through the two turns.
TEST(DcNaxxramasRouteProbe, MaggotTunnelLegsRouteOnDryGround)
{
    Mesh const m = Load();
    if (m.skip)
        GTEST_SKIP() << m.skip;
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kMaggotTunnelEvent);
    ASSERT_NE(ev, nullptr);
    std::vector<G3D::Vector3> const pts = WalkAndPathPoints(*ev);
    ASSERT_GE(pts.size(), 2u);

    std::printf("=== Naxxramas (533) maggot tunnel walk ===\n");
    for (size_t i = 0; i < pts.size(); ++i)
    {
        float drop = 0.0f;
        bool const onMesh = Dry(m.mesh.get(), pts[i], drop);
        std::printf("  [point %2zu] (%.2f, %.2f, %.2f) onMesh=%d ground-drop %.2f\n", i, pts[i].x, pts[i].y,
                    pts[i].z, onMesh, drop);
        EXPECT_TRUE(onMesh) << "walk point " << i << " is off the navmesh";
        EXPECT_LT(drop, kDryTolerance) << "walk point " << i << " stands in the slime";
        if (i == 0)
            continue;
        DcNavHarness::RouteResult const r = DcNavHarness::Route(
            m.mesh.get(), kMap, pts[i - 1].x, pts[i - 1].y, pts[i - 1].z, pts[i].x, pts[i].y, pts[i].z);
        float const straight = std::hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
        std::printf("  [leg %2zu] reachable=%d complete=%d len2d=%.1f straight=%.1f %s\n", i, r.reachable,
                    r.corridorComplete, r.routeLength2d, straight, r.failureReason.c_str());
        EXPECT_TRUE(r.reachable && r.corridorComplete) << "leg " << i << " does not route";
        EXPECT_LE(r.routeLength2d, straight * kDetourFactor + 3.0f) << "leg " << i << " leaves its line";
    }
}
