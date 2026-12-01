/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

// Authored-data lints for Naxxramas (533): the Four Horsemen roster patch (their
// cast-spell credit hides them from BossSpawnIndex) and the teleports that join
// the wings up (wing portals to the hub, the hub to the Frostwyrm Lair). No world
// state: these pin the bit, the per-tier anchor, the clear order and the event
// shapes the runtime relies on. The Toxic Tunnel legs are checked against the
// 533 navmesh by t/TestNaxxramasRouteProbe.cpp.

#include "gtest/gtest.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

#include "Ai/Dungeon/DungeonClear/Data/DungeonEventRegistry.h"
#include "Ai/Dungeon/DungeonClear/Overrides/BossRosterRegistry.h"
#include "Ai/Dungeon/DungeonClear/Overrides/ObjectiveHookRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcDifficulty.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPartyWideChain.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRawPathDrive.h"
#include "Ai/Dungeon/DungeonClear/Util/DcThaddiusJumpDecision.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearGeometry.h"

namespace
{
    constexpr uint32 kMap = 533;
    constexpr uint32 kGothik = 16060;
    constexpr uint32 kPatchwerk = 16028;
    constexpr uint32 kRivendare = 30549;
    constexpr uint32 kMograine = 351037;
    constexpr uint32 kHorsemenMusterAnchor = BossRosterRegistry::ObjectiveEntry(3);

    DungeonBossInfo Static(uint32 entry, uint32 index)
    {
        DungeonBossInfo b;
        b.entry = entry;
        b.encounterIndex = index;
        b.mapId = kMap;
        return b;
    }

    // What BossSpawnIndex derives: every encounter but the Horsemen (bit 8).
    std::vector<DungeonBossInfo> DerivedBase()
    {
        return {
            Static(15956, 0), Static(15953, 1), Static(15952, 2), Static(15954, 3),
            Static(15936, 4), Static(16011, 5), Static(16061, 6), Static(kGothik, 7),
            Static(kPatchwerk, 9), Static(15931, 10), Static(15932, 11), Static(15928, 12),
            Static(15989, 13), Static(15990, 14),
        };
    }

    size_t IndexOf(std::vector<DungeonBossInfo> const& v, uint32 entry)
    {
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].entry == entry)
                return i;
        return v.size();
    }

    // The Horsemen row for `key`: exactly one, anchored on `anchor` at (x, y, z),
    // on bit 8, right after `before` (Gothik, or the 40-man muster) and before Patchwerk.
    void ExpectHorsemen(DcDiffKey key, uint32 anchor, uint32 otherAnchor, float x, float y, float z,
                        size_t rows = 15, uint32 before = kGothik)
    {
        auto const out = BossRosterRegistry::Apply(kMap, key, DerivedBase());
        ASSERT_EQ(out.size(), rows);
        EXPECT_EQ(IndexOf(out, otherAnchor), out.size()) << "the other tier's horseman leaked in";

        size_t const h = IndexOf(out, anchor);
        ASSERT_LT(h, out.size());
        DungeonBossInfo const& row = out[h];
        EXPECT_EQ(row.kind, DungeonAnchorKind::Boss);
        EXPECT_STREQ(row.name.c_str(), "The Four Horsemen");
        EXPECT_EQ(row.encounterIndex, 8u) << "completion rides the real DBC bit";
        EXPECT_EQ(row.orderOverride, -1) << "bit 8 orders itself";
        EXPECT_EQ(row.doneBossStateIndex, -1);
        EXPECT_EQ(BossOrderKey(row), 8u);
        EXPECT_NEAR(row.x, x, 0.01f);
        EXPECT_NEAR(row.y, y, 0.01f);
        EXPECT_NEAR(row.z, z, 0.01f);

        EXPECT_EQ(IndexOf(out, before) + 1, h) << "Horsemen right after " << before;
        EXPECT_EQ(h + 1, IndexOf(out, kPatchwerk)) << "Patchwerk right after the Horsemen";
    }
}

TEST(DcNaxxramasTest, FourHorsemenOn10Man)
{
    ExpectHorsemen(DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_NORMAL), kRivendare, kMograine,
                   2524.32f, -2951.28f, 245.633f);
}

TEST(DcNaxxramasTest, FourHorsemenOn25Man)
{
    ExpectHorsemen(DcDiffKey::Raid(RAID_DIFFICULTY_25MAN_NORMAL), kRivendare, kMograine,
                   2524.32f, -2951.28f, 245.633f);
}

TEST(DcNaxxramasTest, FourHorsemenOnIndividualProgression40Man)
{
    // Individual Progression runs its 40-man Naxxramas at raid difficulty 2.
    // Rows 16 to 22 are the Toxic Tunnel, Thaddius opening, Gothik pull, Horsemen muster,
    // Kel'Thuzad muster, maggot tunnel and Razuvious opener objectives.
    ExpectHorsemen(DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_HEROIC), kMograine, kRivendare,
                   2519.95f, -2947.47f, 245.64f, 22, kHorsemenMusterAnchor);
}

namespace
{
    // 28444's landing in the hub.
    constexpr float kHubX = 3005.51f, kHubY = -3434.64f, kHubZ = 304.195f;

    // A conditional, non-repeatable wing-portal event: one TeleportParty from the
    // portal to the hub, listed after the wing's last boss.
    void ExpectWingPortal(uint32 id, uint32 panelBoss, DcDifficultyGate gate,
                          float x, float y, float z)
    {
        DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, id);
        ASSERT_NE(ev, nullptr) << "event " << id;
        EXPECT_EQ(ev->activation, EventActivation::Conditional);
        EXPECT_TRUE(static_cast<bool>(ev->condition));
        EXPECT_FALSE(ev->repeatable) << "one trip per wing per run";
        EXPECT_EQ(ev->gate, gate);
        EXPECT_EQ(ev->panelSortAfterBossEntry, panelBoss);
        EXPECT_EQ(ev->panelGatesBossEntry, 0u);
        ASSERT_EQ(ev->steps.size(), 1u);
        EventStep const& s = ev->steps[0];
        EXPECT_EQ(s.kind, EventStepKind::TeleportParty);
        EXPECT_NEAR(s.x, x, 0.01f);
        EXPECT_NEAR(s.y, y, 0.01f);
        EXPECT_NEAR(s.z, z, 0.01f);
        EXPECT_NEAR(s.landX, kHubX, 0.01f);
        EXPECT_NEAR(s.landY, kHubY, 0.01f);
        EXPECT_NEAR(s.landZ, kHubZ, 0.01f);
    }

    std::vector<uint32> ConditionalIds(DcDiffKey key)
    {
        std::vector<uint32> ids;
        for (DungeonEvent const* ev : DungeonEventRegistry::Conditional(kMap, key))
            ids.push_back(ev->id);
        std::sort(ids.begin(), ids.end());
        return ids;
    }
}

TEST(DcNaxxramasTest, WingPortalsTeleportToTheHub)
{
    // Each portal once per tier, listed after the wing boss that tier's roster
    // carries (the panel hides an event whose boss is not in the roster).
    constexpr auto N = DcDifficultyGate::NormalOnly;
    constexpr auto H = DcDifficultyGate::HeroicOnly;
    ExpectWingPortal(1, 15952, N, 3465.16f, -3940.45f, 308.788f);   // Maexxna
    ExpectWingPortal(7, 351006, H, 3465.16f, -3940.45f, 308.788f);
    ExpectWingPortal(2, 16011, N, 2909.0f, -4025.02f, 273.475f);    // Loatheb
    ExpectWingPortal(8, 351020, H, 2909.0f, -4025.02f, 273.475f);
    ExpectWingPortal(3, 15928, N, 3539.02f, -2936.82f, 302.476f);   // Thaddius
    ExpectWingPortal(9, 351000, H, 3539.02f, -2936.82f, 302.476f);
    ExpectWingPortal(4, kRivendare, N, 2493.02f, -2921.78f, 241.193f);  // Horsemen
    ExpectWingPortal(5, kMograine, H, 2493.02f, -2921.78f, 241.193f);
}

class DcNaxxramasLairTest : public ::testing::TestWithParam<std::tuple<uint32, DcDifficultyGate, uint32>>
{
};

TEST_P(DcNaxxramasLairTest, HubTeleportsToTheFrostwyrmLair)
{
    auto const [id, gate, thaddius] = GetParam();
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, id);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->activation, EventActivation::Conditional);
    EXPECT_TRUE(static_cast<bool>(ev->condition));
    EXPECT_TRUE(ev->repeatable) << "a wipe in the lair sends the raid back to the hub";
    EXPECT_EQ(ev->gate, gate);
    EXPECT_EQ(ev->panelSortAfterBossEntry, thaddius) << "listed just before Sapphiron";
    ASSERT_EQ(ev->steps.size(), 1u);
    EventStep const& s = ev->steps[0];
    EXPECT_EQ(s.kind, EventStepKind::TeleportParty);
    EXPECT_NEAR(s.x, kHubX, 0.01f);
    EXPECT_NEAR(s.y, kHubY, 0.01f);
    EXPECT_NEAR(s.z, kHubZ, 0.01f);
    // 72617's landing.
    EXPECT_NEAR(s.landX, 3498.3f, 0.01f);
    EXPECT_NEAR(s.landY, -5349.49f, 0.01f);
    EXPECT_NEAR(s.landZ, 144.968f, 0.01f);
}

INSTANTIATE_TEST_SUITE_P(DcNaxxramas, DcNaxxramasLairTest,
                         ::testing::Values(std::make_tuple(6u, DcDifficultyGate::NormalOnly, 15928u),
                                           std::make_tuple(10u, DcDifficultyGate::HeroicOnly, 351000u)));

TEST(DcNaxxramasTest, EachTierGetsOneCopyOfEveryEvent)
{
    std::vector<uint32> const normal = {1, 2, 3, 4, 6};
    std::vector<uint32> const forty = {5, 7, 8, 9, 10};
    EXPECT_EQ(ConditionalIds(DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_NORMAL)), normal);
    EXPECT_EQ(ConditionalIds(DcDiffKey::Raid(RAID_DIFFICULTY_25MAN_NORMAL)), normal);
    EXPECT_EQ(ConditionalIds(DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_HEROIC)), forty);
}

// Naxxramas slime (LiquidType 21, aura 28801) is meshed as NAV_WATER, so on map 533 routes
// cost water like magma instead of preferring a short wade through it.
TEST(DcNaxxramas, SlimeIsCostedLikeMagma)
{
    EXPECT_TRUE(DungeonClearGeometry::DamagingWaterMap(533));
    EXPECT_FLOAT_EQ(DungeonClearGeometry::WaterAreaCost(533, 3.0f, 20.0f), 20.0f);
    // An owner who set water above magma keeps the higher of the two.
    EXPECT_FLOAT_EQ(DungeonClearGeometry::WaterAreaCost(533, 30.0f, 20.0f), 30.0f);

    // Everywhere else water keeps its own cost.
    EXPECT_FALSE(DungeonClearGeometry::DamagingWaterMap(409));   // Molten Core
    EXPECT_FLOAT_EQ(DungeonClearGeometry::WaterAreaCost(409, 3.0f, 20.0f), 3.0f);
}

// --- Grobbulus -> Gluth: the Toxic Tunnel (40-man) ---------------------------

namespace
{
    constexpr uint32 kGrobbulus = 15931;  // DerivedBase's bit-10 row
    constexpr uint32 kGluth = 15932;      // DerivedBase's bit-11 row
    constexpr uint32 kToxicTunnelEvent = 11;
    constexpr uint32 kToxicTunnelAnchor = BossRosterRegistry::ObjectiveEntry(0);

    DcDiffKey const k40 = DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_HEROIC);

    // The seven 351072 "Toxic Tunnel" gas emitters of the 40-man spawn (mask 4).
    constexpr float kGasEmitters[][3] = {
        {3223.02f, -3218.73f, 316.371f}, {3208.17f, -3234.59f, 315.457f}, {3178.61f, -3263.67f, 316.428f},
        {3217.32f, -3224.75f, 316.058f}, {3190.63f, -3252.56f, 315.568f}, {3237.07f, -3207.6f, 317.365f},
        {3246.76f, -3193.86f, 317.33f},
    };

    G3D::Vector3 End(EventStep const& s)
    {
        if (s.kind == EventStepKind::RawPath)
            return s.path.back();
        return {s.x, s.y, s.z};
    }

    // 2D distance from `p` to the segment a-b.
    float DistToSegment2d(G3D::Vector3 const& p, G3D::Vector3 const& a, G3D::Vector3 const& b)
    {
        float const abx = b.x - a.x, aby = b.y - a.y;
        float const apx = p.x - a.x, apy = p.y - a.y;
        float const t = std::clamp((apx * abx + apy * aby) / (abx * abx + aby * aby), 0.0f, 1.0f);
        return std::hypot(apx - abx * t, apy - aby * t);
    }
}

TEST(DcNaxxramasTest, ToxicTunnelRunsBetweenGrobbulusAndGluthOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const tunnel = IndexOf(out, kToxicTunnelAnchor);
    ASSERT_LT(tunnel, out.size());
    DungeonBossInfo const& row = out[tunnel];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kToxicTunnelEvent);
    EXPECT_EQ(row.encounterIndex, 11u) << "Gluth's bit is the order key";
    EXPECT_EQ(IndexOf(out, kGrobbulus) + 1, tunnel) << "the tunnel right after Grobbulus";
    EXPECT_EQ(tunnel + 1, IndexOf(out, kGluth)) << "Gluth right after the tunnel";
}

TEST(DcNaxxramasTest, ToxicTunnelIsFortyManOnly)
{
    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const out = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(out, kToxicTunnelAnchor), out.size()) << "difficulty " << d;
    }
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
}

// Done by the script's BOSS_GLUTH slot, so an instance with Gluth dead never
// walks the pipe, and a Gluth pull in progress does not reopen it.
TEST(DcNaxxramasTest, ToxicTunnelIsDoneOnceGluthIs)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const tunnel = IndexOf(out, kToxicTunnelAnchor);
    ASSERT_LT(tunnel, out.size());
    DungeonBossInfo const& row = out[tunnel];
    EXPECT_EQ(row.doneBossStateIndex, 2) << "BOSS_GLUTH";
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*IN_PROGRESS*/ 1, 0), DcAnchorDoneVia::None);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*NOT_STARTED*/ 0, 0), DcAnchorDoneVia::None);
}

TEST(DcNaxxramasTest, ToxicTunnelIsAPartyWideWalkGlideAndDrop)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->activation, EventActivation::Anchored);
    EXPECT_TRUE(ev->persistent) << "one-way: nobody walks back up from Gluth's floor";
    EXPECT_TRUE(ev->partyWide) << "every bot walks the tunnel and jumps itself";
    ASSERT_GE(ev->steps.size(), 4u);

    // The leader first waits out Grobbulus's clouds and injections on his floor:
    // a leader-only step, so the chain (and the followers) start after it.
    EXPECT_EQ(ev->steps[0].kind, EventStepKind::Custom);
    EXPECT_TRUE(ObjectiveHookRegistry::Has(ev->steps[0].hookId));

    // Then starts on the objective anchor.
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const tunnel = IndexOf(out, kToxicTunnelAnchor);
    ASSERT_LT(tunnel, out.size());
    EventStep const& first = ev->steps[1];
    EXPECT_EQ(first.kind, EventStepKind::MoveTo);
    EXPECT_NEAR(first.x, out[tunnel].x, 0.01f);
    EXPECT_NEAR(first.y, out[tunnel].y, 0.01f);
    EXPECT_NEAR(first.z, out[tunnel].z, 0.01f);

    // On-mesh walk legs, then exactly one glide and one drop.
    size_t const n = ev->steps.size();
    for (size_t i = 1; i + 2 < n; ++i)
        EXPECT_EQ(ev->steps[i].kind, EventStepKind::MoveTo) << "step " << i;
    EventStep const& lip = ev->steps[n - 3];
    EventStep const& glide = ev->steps[n - 2];
    EventStep const& drop = ev->steps[n - 1];
    ASSERT_EQ(glide.kind, EventStepKind::RawPath);
    ASSERT_EQ(drop.kind, EventStepKind::Jump);
    EXPECT_TRUE(drop.lastMovementStep);

    // The glide leaves the lip and clears it: out over the room, not lower.
    G3D::Vector3 const over = End(glide);
    EXPECT_LT((over - End(lip)).length(), 4.0f);
    EXPECT_GE(over.z, lip.z);
    EXPECT_LT(glide.radius, 1.0f) << "the lip is 3yd away: a wide arrival ends the glide before it starts";

    // The drop falls straight down onto Gluth's floor.
    EXPECT_LT(std::hypot(drop.x - over.x, drop.y - over.y), 0.5f);
    EXPECT_NEAR(over.z - drop.z, 21.2f, 1.0f);
    EXPECT_NEAR(drop.z, 297.8f, 0.5f) << "Gluth's floor";
    EXPECT_LT(std::hypot(drop.x - 3283.09f, drop.y + 3156.96f), 45.0f) << "lands in Gluth's room";

    // Each walk leg is short enough to keep the path on the walkway.
    for (size_t i = 2; i + 2 < n; ++i)
        EXPECT_LT((End(ev->steps[i]) - End(ev->steps[i - 1])).length(), 125.0f) << "leg " << i;

    // The last walk leg is the pipe itself: every gas emitter sits on it.
    G3D::Vector3 const entrance = End(ev->steps[n - 4]);
    for (auto const& g : kGasEmitters)
        EXPECT_LT(DistToSegment2d({g[0], g[1], g[2]}, entrance, End(lip)), 8.0f)
            << "emitter (" << g[0] << ", " << g[1] << ") off the tunnel leg";
}

// A forty-bot chain over a ~300yd walk: every follower leaves with the leader
// (the gathers resync them before the pipe and the drop), and the stragglers
// get 90s after the leader lands instead of the five-man default (20s).
TEST(DcNaxxramasTest, ToxicTunnelReleasesTheRaidTogether)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_TRUE(ev->chainReleaseTogether);
    EXPECT_EQ(DcPartyWideChain::SpacingMs(*ev), 0u);
    EXPECT_EQ(DcPartyWideChain::StragglerMs(*ev), 90000u);

    // The leader has just started its first step: every follower may go now.
    DcChainRelease::Ahead leader;
    leader.known = true;
    leader.startedMs = 5000;
    EXPECT_TRUE(DcChainRelease::MayStart(leader, DcChainRelease::ReleaseAfterStep(*ev), 5000,
                                         DcPartyWideChain::SpacingMs(*ev)));
    // ...but not before it has started.
    leader.startedMs = 0;
    EXPECT_FALSE(DcChainRelease::MayStart(leader, DcChainRelease::ReleaseAfterStep(*ev), 5000,
                                          DcPartyWideChain::SpacingMs(*ev)));
}

// The raid gathers twice. First at the tunnel entrance, out of the gas, then on
// the lip, in front of the glide, for the spread the 119yd pipe opens by run
// speed, so the whole raid drops together. A gather's waiting point is the end
// of the step before it.
TEST(DcNaxxramasTest, ToxicTunnelGathersAtTheEntranceAndOnTheLip)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    ASSERT_EQ(ev->chainGatherSteps.size(), 2u);
    uint32 const entrance = ev->chainGatherSteps[0];
    uint32 const lip = ev->chainGatherSteps[1];
    size_t const n = ev->steps.size();
    for (uint32 i = 0; i < n; ++i)
        EXPECT_EQ(DcChainGather::HoldsBefore(*ev, i), i == entrance || i == lip) << "step " << i;

    // The first waits at the tunnel entrance, clear of every gas emitter.
    ASSERT_GT(entrance, 0u);
    G3D::Vector3 const atEntrance = End(ev->steps[entrance - 1]);
    EXPECT_LT(std::hypot(atEntrance.x - 3168.28f, atEntrance.y + 3277.44f), 1.0f);
    for (auto const& e : kGasEmitters)
        EXPECT_GT((atEntrance - G3D::Vector3(e[0], e[1], e[2])).length(), 15.0f)
            << "the raid would wait in the gas of (" << e[0] << ", " << e[1] << ")";

    // The second is in front of the glide, so every bot leaves the lip at once.
    EXPECT_EQ(lip, n - 2);
    EXPECT_EQ(ev->steps[lip].kind, EventStepKind::RawPath);
}

TEST(DcPartyWideChainTest, GatherMarksTheNextStep)
{
    DungeonEvent const none = EventBuilder(kMap, 99, "t").MoveTo(1, 2, 3).Jump(4, 5, 6).Build();
    EXPECT_TRUE(none.chainGatherSteps.empty());
    EXPECT_FALSE(DcChainGather::HoldsBefore(none, 0));
    EXPECT_FALSE(DcChainGather::HoldsBefore(none, 1));
    EXPECT_EQ(DcChainGather::GatherAt(none, 1), DcChainGather::NONE);

    DungeonEvent const ev =
        EventBuilder(kMap, 99, "t").MoveTo(1, 2, 3).Gather().MoveTo(2, 3, 4).Gather().Jump(4, 5, 6).Build();
    ASSERT_EQ(ev.chainGatherSteps.size(), 2u);
    EXPECT_EQ(ev.chainGatherSteps[0], 1u);
    EXPECT_EQ(ev.chainGatherSteps[1], 2u);
    EXPECT_EQ(DcChainGather::GatherAt(ev, 0), DcChainGather::NONE);
    EXPECT_EQ(DcChainGather::GatherAt(ev, 1), 0);
    EXPECT_EQ(DcChainGather::GatherAt(ev, 2), 1);

    // Waiting at gather g = at (or past) its step, or done with the chain (a bot
    // handed to the straggler net is not waited for).
    EXPECT_FALSE(DcChainGather::IsWaiting(ev, 0, 0, false));
    EXPECT_TRUE(DcChainGather::IsWaiting(ev, 0, 1, false));
    EXPECT_TRUE(DcChainGather::IsWaiting(ev, 0, 2, false));
    EXPECT_FALSE(DcChainGather::IsWaiting(ev, 1, 1, false)) << "at the first gather, not yet the second";
    EXPECT_TRUE(DcChainGather::IsWaiting(ev, 1, 2, false));
    EXPECT_TRUE(DcChainGather::IsWaiting(ev, 1, 0, true));
    EXPECT_FALSE(DcChainGather::IsWaiting(ev, DcChainGather::NONE, 5, false));
}

TEST(DcPartyWideChainTest, GatherOpensWhenAllAreHereOrTheWindowRunsOut)
{
    // The leader: everyone alive here, or the window has passed.
    EXPECT_FALSE(DcChainGather::LeaderMayOpen(38, 39, 0, 90000));
    EXPECT_FALSE(DcChainGather::LeaderMayOpen(38, 39, 89999, 90000));
    EXPECT_TRUE(DcChainGather::LeaderMayOpen(38, 39, 90000, 90000));
    EXPECT_TRUE(DcChainGather::LeaderMayOpen(39, 39, 0, 90000));
    EXPECT_TRUE(DcChainGather::LeaderMayOpen(0, 0, 0, 90000)) << "a leader alone does not wait";

    // A follower: when the leader opens it, or well after the leader's own
    // window, so a dead leader cannot hold the raid on the lip for ever.
    EXPECT_TRUE(DcChainGather::FollowerMayGo(true, 0, 90000));
    EXPECT_FALSE(DcChainGather::FollowerMayGo(false, 90000, 90000));
    EXPECT_FALSE(DcChainGather::FollowerMayGo(false, 90000 + DcChainGather::FOLLOWER_SLACK_MS - 1, 90000));
    EXPECT_TRUE(DcChainGather::FollowerMayGo(false, 90000 + DcChainGather::FOLLOWER_SLACK_MS, 90000));
}

TEST(DcPartyWideChainTest, SpacingAndStragglerWindowDefaultWhenUnset)
{
    DungeonEvent ev;
    EXPECT_EQ(DcPartyWideChain::SpacingMs(ev), DcPartyWideChain::DC_CHAIN_SPACING_MS);
    EXPECT_EQ(DcPartyWideChain::StragglerMs(ev), DcPartyWideChain::DC_CHAIN_STRAGGLER_MS);
    DungeonEvent const built = EventBuilder(kMap, 99, "t").ChainSpacing(250).StragglerWindow(5000).Build();
    EXPECT_EQ(DcPartyWideChain::SpacingMs(built), 250u);
    EXPECT_EQ(DcPartyWideChain::StragglerMs(built), 5000u);

    // The release rule reads the event's spacing.
    DcChainRelease::Ahead ahead;
    ahead.known = true;
    ahead.startedMs = 1000;
    EXPECT_FALSE(DcChainRelease::MayStart(ahead, 5, 1249, DcPartyWideChain::SpacingMs(built)));
    EXPECT_TRUE(DcChainRelease::MayStart(ahead, 5, 1250, DcPartyWideChain::SpacingMs(built)));
}

// The escort generator turns a two-point path into a PATHED MoveTo, which would
// clamp a raw glide back onto the navmesh. A two-point raw window gets its
// midpoint, so it is still driven verbatim.
TEST(DcRawPathDriveTest, TwoPointWindowStaysRaw)
{
    G3D::Vector3 const pos(0.0f, 0.0f, 10.0f);
    std::vector<G3D::Vector3> const one = {{4.0f, 0.0f, 12.0f}};
    auto const w = DcRawPathDrive::Window(one, 0, pos, 30);
    ASSERT_EQ(w.size(), 3u);
    EXPECT_TRUE(w[0] == pos);
    EXPECT_TRUE(w[1] == G3D::Vector3(2.0f, 0.0f, 11.0f));
    EXPECT_TRUE(w[2] == one[0]);

    // The same when the cursor is on the last point of a longer path.
    std::vector<G3D::Vector3> const three = {{1, 0, 10}, {2, 0, 10}, {6, 0, 10}};
    auto const tail = DcRawPathDrive::Window(three, 2, pos, 30);
    ASSERT_EQ(tail.size(), 3u);
    EXPECT_TRUE(tail[1] == G3D::Vector3(3.0f, 0.0f, 10.0f));

    // Longer windows are left alone, and the cap holds.
    auto const all = DcRawPathDrive::Window(three, 0, pos, 30);
    ASSERT_EQ(all.size(), 4u);
    EXPECT_TRUE(all[1] == three[0]);
    EXPECT_EQ(DcRawPathDrive::Window(three, 0, pos, 3).size(), 3u);
}

// --- Thaddius 40: the opening on both platforms ------------------------------

namespace
{
    constexpr uint32 kThaddius = 15928;  // DerivedBase's bit-12 row
    constexpr uint32 kThaddiusOpeningEvent = 12;
    constexpr uint32 kThaddiusOpeningAnchor = BossRosterRegistry::ObjectiveEntry(1);
    constexpr uint32 kBossThaddiusSlot = 9;  // BOSS_THADDIUS
    // IP boss_thaddius_40's summon points.
    G3D::Vector3 const kStalagg{3450.45f, -2931.42f, 312.091f};
    G3D::Vector3 const kFeugen{3508.14f, -2988.65f, 312.092f};

    float Dist2d(G3D::Vector3 const& a, float x, float y)
    {
        return std::hypot(a.x - x, a.y - y);
    }
}

TEST(DcNaxxramasTest, ThaddiusOpeningRunsBetweenGluthAndThaddiusOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const opening = IndexOf(out, kThaddiusOpeningAnchor);
    ASSERT_LT(opening, out.size());
    DungeonBossInfo const& row = out[opening];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kThaddiusOpeningEvent);
    EXPECT_EQ(row.encounterIndex, 12u) << "Thaddius's bit is the order key";
    EXPECT_EQ(IndexOf(out, kGluth) + 1, opening) << "the opening right after Gluth";
    EXPECT_EQ(opening + 1, IndexOf(out, kThaddius)) << "Thaddius right after the opening";

    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const other = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(other, kThaddiusOpeningAnchor), other.size()) << "difficulty " << d;
    }
}

// An encounter opener: done while the fight is on or won, due again after a
// wipe resets the slot to NOT_STARTED (or FAIL).
TEST(DcNaxxramasTest, ThaddiusOpeningIsDoneWhileTheFightIsOnAndDueAfterAWipe)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const opening = IndexOf(out, kThaddiusOpeningAnchor);
    ASSERT_LT(opening, out.size());
    DungeonBossInfo const& row = out[opening];
    EXPECT_TRUE(row.opensEncounter);
    EXPECT_EQ(row.doneBossStateIndex, static_cast<int32>(kBossThaddiusSlot));
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*IN_PROGRESS*/ 1, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*NOT_STARTED*/ 0, 0), DcAnchorDoneVia::None);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*FAIL*/ 2, 0), DcAnchorDoneVia::None);

    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kThaddiusOpeningEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->endBossStateIndex, static_cast<int32>(kBossThaddiusSlot));
    for (uint32 state : {1u, 3u})
        EXPECT_TRUE(DcPartyWideChain::EndedBy(*ev, state)) << state;
    for (uint32 state : {0u, 2u})
        EXPECT_FALSE(DcPartyWideChain::EndedBy(*ev, state)) << state;
}

// Camp, gather, each side to its wait spot, gather, the side tanks alone on to
// their pull spots: one point per side, side 0 Stalagg's, side 1 Feugen's.
TEST(DcNaxxramasTest, ThaddiusOpeningSplitsTheRaidOntoBothPlatforms)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kThaddiusOpeningEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
    EXPECT_TRUE(ev->partyWide);
    EXPECT_TRUE(ev->chainReleaseTogether);
    ASSERT_EQ(ev->steps.size(), 3u);
    EXPECT_TRUE(ev->steps[0].sidePoints.empty()) << "the whole raid to the camp";
    ASSERT_EQ(ev->chainGatherSteps, (std::vector<uint32>{1, 2}));

    EventStep const& hold = ev->steps[1];
    EventStep const& pull = ev->steps[2];
    ASSERT_EQ(hold.sidePoints.size(), 2u);
    ASSERT_EQ(pull.sidePoints.size(), 2u);
    EXPECT_FALSE(hold.sideTanksOnly);
    EXPECT_TRUE(pull.sideTanksOnly);
    EXPECT_TRUE(pull.lastMovementStep);

    G3D::Vector3 const adds[] = {kStalagg, kFeugen};
    for (size_t side = 0; side < 2; ++side)
    {
        G3D::Vector3 const& own = adds[side];
        G3D::Vector3 const& other = adds[1 - side];
        // The wait spot: past the add's ~23yd aggro, well clear of the other add.
        float const holdOwn = Dist2d(own, hold.sidePoints[side].x, hold.sidePoints[side].y);
        EXPECT_GT(holdOwn, 30.0f) << "side " << side;
        EXPECT_LT(holdOwn, 45.0f) << "side " << side;
        EXPECT_GT(Dist2d(other, hold.sidePoints[side].x, hold.sidePoints[side].y), 60.0f) << "side " << side;
        // The pull spot: inside the add's aggro, still on its own platform.
        float const pullOwn = Dist2d(own, pull.sidePoints[side].x, pull.sidePoints[side].y);
        EXPECT_LT(pullOwn, 20.0f) << "side " << side;
        EXPECT_GT(Dist2d(other, pull.sidePoints[side].x, pull.sidePoints[side].y), 60.0f) << "side " << side;
    }
    // ForSide puts the side's own point on the step; side 0's is the default.
    EXPECT_FLOAT_EQ(hold.x, hold.sidePoints[0].x);
    EventStep const feugenSide = DcChainSides::ForSide(hold, 1);
    EXPECT_FLOAT_EQ(feugenSide.x, hold.sidePoints[1].x);
    EXPECT_FLOAT_EQ(feugenSide.y, hold.sidePoints[1].y);
    EXPECT_FLOAT_EQ(feugenSide.z, hold.sidePoints[1].z);
}

// The side rule: the main tank leads side 0 and the first assist tank side 1,
// whatever the group order; everyone else alternates within their role, so a
// 4/16/20 raid splits 2/8/10 a side.
TEST(DcPartyWideChainTest, SidesSplitTheRaidByRole)
{
    using namespace DcChainSides;
    std::vector<Member> raid;
    Member assist0{Role::Tank, 1};
    Member main{Role::Tank, 0};
    Member spare{Role::Tank, NO_TANK_RANK};
    Member assist1{Role::Tank, 2};
    raid.push_back(assist0);
    raid.push_back(main);
    raid.push_back(spare);
    raid.push_back(assist1);
    for (int i = 0; i < 16; ++i)
        raid.push_back({Role::Healer, NO_TANK_RANK});
    for (int i = 0; i < 10; ++i)
        raid.push_back({Role::Ranged, NO_TANK_RANK});
    for (int i = 0; i < 10; ++i)
        raid.push_back({Role::Melee, NO_TANK_RANK});

    std::vector<Assignment> const a = Assign(raid, 2);
    ASSERT_EQ(a.size(), raid.size());
    EXPECT_TRUE(a[1].sideTank);
    EXPECT_EQ(a[1].side, 0) << "the main tank leads side 0";
    EXPECT_TRUE(a[0].sideTank);
    EXPECT_EQ(a[0].side, 1) << "the first assist tank leads side 1";
    EXPECT_FALSE(a[2].sideTank);
    EXPECT_FALSE(a[3].sideTank);
    EXPECT_NE(a[2].side, a[3].side) << "the two spare tanks split";

    uint32 count[2][4] = {};
    for (size_t i = 0; i < raid.size(); ++i)
        ++count[a[i].side][static_cast<uint8>(raid[i].role)];
    for (int side = 0; side < 2; ++side)
    {
        EXPECT_EQ(count[side][static_cast<uint8>(Role::Tank)], 2u) << side;
        EXPECT_EQ(count[side][static_cast<uint8>(Role::Healer)], 8u) << side;
        EXPECT_EQ(count[side][static_cast<uint8>(Role::Ranged)], 5u) << side;
        EXPECT_EQ(count[side][static_cast<uint8>(Role::Melee)], 5u) << side;
    }

    // One tank only: it leads side 0, and side 1 has no tank to pull.
    std::vector<Assignment> const solo = Assign({{Role::Tank, 0}, {Role::Healer, NO_TANK_RANK}}, 2);
    EXPECT_TRUE(solo[0].sideTank);
    EXPECT_EQ(solo[0].side, 0);
    EXPECT_FALSE(solo[1].sideTank);
    EXPECT_TRUE(Assign(raid, 0)[1].side == 0) << "no sides: everyone on side 0, no side tanks";
    EXPECT_FALSE(Assign(raid, 0)[1].sideTank);
}

// --- Gothik 40: the pull from the living side --------------------------------

namespace
{
    constexpr uint32 kRazuvious = 16061;  // DerivedBase's bit-6 row
    constexpr uint32 kGothikPullEvent = 13;
    constexpr uint32 kGothikPullAnchor = BossRosterRegistry::ObjectiveEntry(2);
    constexpr uint32 kBossGothikSlot = 11;  // BOSS_GOTHIK
    constexpr uint32 kGothik40 = 351035;
    // IP's spawn (creature 361293): the balcony.
    G3D::Vector3 const kGothikBalcony{2642.14f, -3386.96f, 285.492f};
    // boss_gothik_40: IN_LIVE_SIDE is y < POS_Y_GATE, inside POS_X_SOUTH..POS_X_NORTH.
    constexpr float kGateY = -3360.78f;
    constexpr float kSouthX = 2633.84f;
    constexpr float kNorthX = 2750.49f;
}

TEST(DcNaxxramasTest, GothikPullRunsBetweenRazuviousAndGothikOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const pull = IndexOf(out, kGothikPullAnchor);
    ASSERT_LT(pull, out.size());
    DungeonBossInfo const& row = out[pull];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kGothikPullEvent);
    EXPECT_EQ(row.encounterIndex, 7u) << "Gothik's bit is the order key";
    EXPECT_EQ(IndexOf(out, kRazuvious) + 1, pull) << "the pull right after Razuvious";
    EXPECT_EQ(pull + 1, IndexOf(out, kGothik)) << "Gothik right after the pull";

    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const other = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(other, kGothikPullAnchor), other.size()) << "difficulty " << d;
    }
}

// Done while the fight is on or won, due again after a wipe; the event ends on
// the same states and starts over after the reset.
TEST(DcNaxxramasTest, GothikPullIsDoneWhileTheFightIsOnAndDueAfterAWipe)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const pull = IndexOf(out, kGothikPullAnchor);
    ASSERT_LT(pull, out.size());
    DungeonBossInfo const& row = out[pull];
    EXPECT_TRUE(row.opensEncounter);
    EXPECT_EQ(row.doneBossStateIndex, static_cast<int32>(kBossGothikSlot));
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*IN_PROGRESS*/ 1, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*NOT_STARTED*/ 0, 0), DcAnchorDoneVia::None);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*FAIL*/ 2, 0), DcAnchorDoneVia::None);

    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kGothikPullEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->endBossStateIndex, static_cast<int32>(kBossGothikSlot));
    for (uint32 state : {1u, 3u})
        EXPECT_TRUE(DcPartyWideChain::EndedBy(*ev, state)) << state;
    for (uint32 state : {0u, 2u})
        EXPECT_FALSE(DcPartyWideChain::EndedBy(*ev, state)) << state;
}

// The raid musters on the living-side floor, then the tank shoots Gothik off
// the balcony from there: inside his room, on the living side, in Shoot's
// 8-30yd, and never walking a step toward him.
TEST(DcNaxxramasTest, GothikPullMustersThenShootsFromTheLivingSide)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const pull = IndexOf(out, kGothikPullAnchor);
    ASSERT_LT(pull, out.size());
    DungeonBossInfo const& row = out[pull];
    EXPECT_LT(row.y, kGateY) << "on the living side of the inner gate";
    EXPECT_GT(row.x, kSouthX);
    EXPECT_LT(row.x, kNorthX);
    float const shot = std::sqrt((row.x - kGothikBalcony.x) * (row.x - kGothikBalcony.x) +
                                 (row.y - kGothikBalcony.y) * (row.y - kGothikBalcony.y) +
                                 (row.z - kGothikBalcony.z) * (row.z - kGothikBalcony.z));
    // The arrival radius on top must still leave the shot inside 8-30yd.
    EXPECT_GT(shot - row.arriveRadius, 8.0f);
    EXPECT_LT(shot + row.arriveRadius, 30.0f);

    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kGothikPullEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
    EXPECT_EQ(ev->activation, EventActivation::Anchored);
    EXPECT_TRUE(ev->persistent);
    EXPECT_FALSE(ev->partyWide) << "the muster gathers the raid; the shot is the tank's";
    EXPECT_FALSE(ev->stepsOwnMovement) << "the tank is held on the anchor while it shoots";
    ASSERT_EQ(ev->steps.size(), 2u);
    EXPECT_EQ(ev->steps[0].kind, EventStepKind::Custom);
    EXPECT_EQ(ev->steps[0].hookId, DC_HOOK_RAID_MUSTER);
    EXPECT_TRUE(ObjectiveHookRegistry::Has(ev->steps[0].hookId));
    EventStep const& tag = ev->steps[1];
    EXPECT_EQ(tag.kind, EventStepKind::RangedPull);
    EXPECT_EQ(tag.creatureEntry, kGothik40);
    EXPECT_GT(tag.radius, shot + row.arriveRadius) << "the search reaches the balcony";
    EXPECT_GT(tag.timeoutMs, 0u);
}

// The muster has the full budget (like the Horsemen's), and the shot waits for
// the whole raid inside the room: the living side, within the gate lines, on
// the floor rather than the balcony. The anchor itself lies inside that box.
TEST(DcNaxxramasTest, GothikPullWaitsForTheWholeRaidInsideTheRoom)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kGothikPullEvent);
    ASSERT_NE(ev, nullptr);
    ASSERT_EQ(ev->steps.size(), 2u);
    EXPECT_EQ(ev->steps[0].timeoutMs, 1260000u);

    EventStep const& tag = ev->steps[1];
    EXPECT_EQ(tag.partyBoxMin.x, kSouthX);
    EXPECT_EQ(tag.partyBoxMax.x, kNorthX);
    EXPECT_EQ(tag.partyBoxMax.y, kGateY);
    EXPECT_LT(tag.partyBoxMin.y, tag.partyBoxMax.y);
    EXPECT_LT(tag.partyBoxMax.z, kGothikBalcony.z) << "the balcony is not part of the room";

    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const pull = IndexOf(out, kGothikPullAnchor);
    ASSERT_LT(pull, out.size());
    DungeonBossInfo const& row = out[pull];
    EXPECT_GT(row.x - row.arriveRadius, tag.partyBoxMin.x);
    EXPECT_LT(row.x + row.arriveRadius, tag.partyBoxMax.x);
    EXPECT_GT(row.y - row.arriveRadius, tag.partyBoxMin.y);
    EXPECT_LT(row.y + row.arriveRadius, tag.partyBoxMax.y);
    EXPECT_GT(row.z, tag.partyBoxMin.z);
    EXPECT_LT(row.z, tag.partyBoxMax.z);
}

// The builder sets the box on a RangedPull only, and leaves other steps alone.
TEST(DcNaxxramasTest, WhenPartyInsideSetsOnlyARangedPull)
{
    G3D::Vector3 const lo{1.0f, 2.0f, 3.0f}, hi{4.0f, 5.0f, 6.0f};
    DungeonEvent const ev = EventBuilder(kMap, 9001, "box")
                                .Anchored(0)
                                .Wait(1000)
                                .WhenPartyInside(lo, hi)
                                .RangedPull(kGothik40, 40.0f)
                                .WhenPartyInside(lo, hi)
                                .Build();
    ASSERT_EQ(ev.steps.size(), 2u);
    EXPECT_EQ(ev.steps[0].partyBoxMin, ev.steps[0].partyBoxMax) << "a Wait has no box";
    EXPECT_EQ(ev.steps[1].partyBoxMin, lo);
    EXPECT_EQ(ev.steps[1].partyBoxMax, hi);
}

// The builder: the entry and the search radius on the step, and it is not a
// movement step, so no chain would ever drive it.
TEST(DcNaxxramasTest, RangedPullStepCarriesItsTarget)
{
    DungeonEvent const ev = EventBuilder(kMap, 900, "ranged pull")
                                .Anchored(0)
                                .RangedPull(kGothik40)
                                .RangedPull(kGothik40, 25.0f)
                                .Build();
    ASSERT_EQ(ev.steps.size(), 2u);
    EXPECT_EQ(ev.steps[0].kind, EventStepKind::RangedPull);
    EXPECT_EQ(ev.steps[0].creatureEntry, kGothik40);
    EXPECT_FLOAT_EQ(ev.steps[0].radius, 60.0f);
    EXPECT_FLOAT_EQ(ev.steps[1].radius, 25.0f);
    EXPECT_FALSE(IsMovementStepKind(EventStepKind::RangedPull));
    EXPECT_FALSE(IsOffMeshStepKind(EventStepKind::RangedPull));
}

// --- The Four Horsemen 40: muster inside the gate ----------------------------

namespace
{
    constexpr uint32 kHorsemenMusterEvent = 14;
    constexpr uint32 kBossHorsemenSlot = 12;  // BOSS_HORSEMAN
}

TEST(DcNaxxramasTest, HorsemenMusterRunsBetweenGothikAndTheHorsemenOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const muster = IndexOf(out, kHorsemenMusterAnchor);
    ASSERT_LT(muster, out.size());
    DungeonBossInfo const& row = out[muster];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kHorsemenMusterEvent);
    EXPECT_EQ(row.encounterIndex, 8u) << "the Horsemen's bit is the order key";
    EXPECT_EQ(IndexOf(out, kGothik) + 1, muster) << "the muster right after Gothik";
    EXPECT_EQ(muster + 1, IndexOf(out, kMograine)) << "Mograine's row right after the muster";
    // Inside the gate, where the playerbots opening starts (within 12yd of it).
    EXPECT_NEAR(row.x, 2555.9f, 0.01f);
    EXPECT_NEAR(row.y, -2996.4f, 0.01f);
    EXPECT_NEAR(row.z, 241.4f, 0.01f);

    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const other = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(other, kHorsemenMusterAnchor), other.size()) << "difficulty " << d;
    }
}

// Done only once the encounter is won, so DC holds the raid out of the fight.
TEST(DcNaxxramasTest, HorsemenMusterIsDoneOnlyWhenTheEncounterIsDone)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const muster = IndexOf(out, kHorsemenMusterAnchor);
    ASSERT_LT(muster, out.size());
    DungeonBossInfo const& row = out[muster];
    EXPECT_FALSE(row.opensEncounter);
    EXPECT_EQ(row.doneBossStateIndex, static_cast<int32>(kBossHorsemenSlot));
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    for (uint32 state : {0u, 1u, 2u})
        EXPECT_EQ(AnchorDoneByInstanceValues(row, state, 0), DcAnchorDoneVia::None) << state;
}

// Muster, engage Mograine (held by the playerbots opening until its pull), then
// hold on the spot until DONE, starting over after a wipe.
TEST(DcNaxxramasTest, HorsemenMusterEngagesMograineThenHoldsUntilDone)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kHorsemenMusterEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
    EXPECT_EQ(ev->activation, EventActivation::Anchored);
    EXPECT_TRUE(ev->persistent);
    EXPECT_FALSE(ev->partyWide);
    ASSERT_EQ(ev->steps.size(), 3u);
    EXPECT_EQ(ev->steps[0].kind, EventStepKind::Custom);
    EXPECT_EQ(ev->steps[0].hookId, DC_HOOK_RAID_MUSTER);
    EXPECT_TRUE(ObjectiveHookRegistry::Has(ev->steps[0].hookId));
    EXPECT_EQ(ev->steps[1].kind, EventStepKind::KillCreature);
    EXPECT_EQ(ev->steps[1].creatureEntry, kMograine);
    EXPECT_TRUE(ev->steps[1].engage);
    EventStep const& hold = ev->steps[2];
    EXPECT_EQ(hold.kind, EventStepKind::MoveTo);
    EXPECT_EQ(hold.bossStateId, static_cast<int32>(kBossHorsemenSlot));
    EXPECT_EQ(DecideBossStateGate(1, hold.bossStateClearMask, hold.restartOnBossStateMask),
              BossStateGateVerdict::Hold);
    EXPECT_EQ(DecideBossStateGate(2, hold.bossStateClearMask, hold.restartOnBossStateMask),
              BossStateGateVerdict::Restart);
    EXPECT_EQ(DecideBossStateGate(0, hold.bossStateClearMask, hold.restartOnBossStateMask),
              BossStateGateVerdict::Restart);
    EXPECT_EQ(DecideBossStateGate(3, hold.bossStateClearMask, hold.restartOnBossStateMask),
              BossStateGateVerdict::Clear);
}

// --- Kel'Thuzad 40: muster inside the gate, then engage ----------------------

namespace
{
    constexpr uint32 kSapphiron = 15989;  // DerivedBase's bit-13 row
    constexpr uint32 kKelThuzad = 15990;  // DerivedBase's bit-14 row
    constexpr uint32 kKelThuzadMusterEvent = 15;
    constexpr uint32 kKelThuzadMusterAnchor = BossRosterRegistry::ObjectiveEntry(4);
    constexpr uint32 kBossKelThuzadSlot = 14;  // BOSS_KELTHUZAD
    constexpr uint32 kKelThuzad40 = 351019;
    // IP's spawn of 351019, his aggro range (MoveInLineOfSight) and his gate (181228).
    G3D::Vector3 const kKelThuzadSpawn{3746.41f, -5113.35f, 142.031f};
    constexpr float kKelThuzadAggro = 50.0f;
    G3D::Vector3 const kKelThuzadGate{3637.4f, -5090.35f, 143.231f};

    float Distance2d(DungeonBossInfo const& row, G3D::Vector3 const& p)
    {
        return std::sqrt((row.x - p.x) * (row.x - p.x) + (row.y - p.y) * (row.y - p.y));
    }
}

TEST(DcNaxxramasTest, KelThuzadMusterRunsBetweenSapphironAndKelThuzadOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const muster = IndexOf(out, kKelThuzadMusterAnchor);
    ASSERT_LT(muster, out.size());
    DungeonBossInfo const& row = out[muster];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kKelThuzadMusterEvent);
    EXPECT_EQ(row.encounterIndex, 14u) << "Kel'Thuzad's bit is the order key";
    EXPECT_EQ(IndexOf(out, kSapphiron) + 1, muster) << "the muster right after Sapphiron";
    EXPECT_EQ(muster + 1, IndexOf(out, kKelThuzad)) << "Kel'Thuzad right after the muster";

    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const other = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(other, kKelThuzadMusterAnchor), other.size()) << "difficulty " << d;
    }
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kKelThuzadMusterEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
}

// Past the gate, which shuts on the fight, and twice his aggro range from him.
TEST(DcNaxxramasTest, KelThuzadMusterStandsInsideTheGateOutOfHisReach)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const muster = IndexOf(out, kKelThuzadMusterAnchor);
    ASSERT_LT(muster, out.size());
    DungeonBossInfo const& row = out[muster];
    EXPECT_GT(row.x, kKelThuzadGate.x + row.arriveRadius) << "inside the gate, on his side";
    EXPECT_GT(Distance2d(row, kKelThuzadSpawn) - row.arriveRadius, 1.9f * kKelThuzadAggro);
    EXPECT_NEAR(row.z, kKelThuzadGate.z, 1.0f) << "on the walkway, not the chamber floor";
}

// Done while the fight is on or won, due again after a wipe; the event ends on
// the same states and starts over after the reset.
TEST(DcNaxxramasTest, KelThuzadMusterIsDoneWhileTheFightIsOnAndDueAfterAWipe)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const muster = IndexOf(out, kKelThuzadMusterAnchor);
    ASSERT_LT(muster, out.size());
    DungeonBossInfo const& row = out[muster];
    EXPECT_TRUE(row.opensEncounter);
    EXPECT_EQ(row.doneBossStateIndex, static_cast<int32>(kBossKelThuzadSlot));
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*IN_PROGRESS*/ 1, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*NOT_STARTED*/ 0, 0), DcAnchorDoneVia::None);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*FAIL*/ 2, 0), DcAnchorDoneVia::None);

    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kKelThuzadMusterEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->endBossStateIndex, static_cast<int32>(kBossKelThuzadSlot));
    for (uint32 state : {1u, 3u})
        EXPECT_TRUE(DcPartyWideChain::EndedBy(*ev, state)) << state;
    for (uint32 state : {0u, 2u})
        EXPECT_FALSE(DcPartyWideChain::EndedBy(*ev, state)) << state;
}

// The raid muster on the spot, then the tank engages him from there.
TEST(DcNaxxramasTest, KelThuzadMusterMustersThenEngages)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const muster = IndexOf(out, kKelThuzadMusterAnchor);
    ASSERT_LT(muster, out.size());
    DungeonBossInfo const& row = out[muster];

    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kKelThuzadMusterEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->activation, EventActivation::Anchored);
    EXPECT_TRUE(ev->persistent);
    EXPECT_FALSE(ev->partyWide) << "the muster gathers the raid; the engage is the tank's";
    ASSERT_EQ(ev->steps.size(), 2u);
    EXPECT_EQ(ev->steps[0].kind, EventStepKind::Custom);
    EXPECT_EQ(ev->steps[0].hookId, DC_HOOK_RAID_MUSTER);
    EXPECT_TRUE(ObjectiveHookRegistry::Has(ev->steps[0].hookId));
    EXPECT_GT(ev->steps[0].timeoutMs, 0u);
    EventStep const& engage = ev->steps[1];
    EXPECT_EQ(engage.kind, EventStepKind::KillCreature);
    EXPECT_EQ(engage.creatureEntry, kKelThuzad40);
    EXPECT_TRUE(engage.engage);
    EXPECT_GT(engage.radius, Distance2d(row, kKelThuzadSpawn) + row.arriveRadius) << "the search reaches him";
    EXPECT_GT(engage.timeoutMs, 0u);
}

// --- the Toxic Tunnel: a late follower never walks back -----------------------
//
// Live, some bots walked back before the entrance gather. A follower released
// late started on step 0, Grobbulus's floor, wherever it stood. It now starts
// on the walk leg it stands nearest to.
TEST(DcNaxxramasTest, ToxicTunnelResumesALateFollowerAlongTheWalk)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kToxicTunnelEvent);
    ASSERT_NE(ev, nullptr);
    ASSERT_TRUE(ev->chainResumeAlongWalk);
    ASSERT_EQ(ev->chainGatherSteps.size(), 2u);
    uint32 const entranceGather = ev->chainGatherSteps[0];
    uint32 const entranceStep = entranceGather - 1;  // the MoveTo that ends at the entrance

    // On the objective anchor: the whole walk (step 0 is the leader's wait).
    EXPECT_LE(DcChainResume::StartStep(*ev, End(ev->steps[1]), 0).stepIndex, 2u);

    // Standing on the entrance: straight there, then the wait. Nothing behind it.
    DcChainResume::Start const atEntrance = DcChainResume::StartStep(*ev, End(ev->steps[entranceStep]), 0);
    EXPECT_EQ(atEntrance.stepIndex, entranceStep);
    EXPECT_EQ(atEntrance.gathersPassed, 0u);

    // Halfway along every leg up to the entrance: that leg's end, never an
    // earlier step.
    for (uint32 i = 2; i <= entranceStep; ++i)
    {
        G3D::Vector3 const mid = (End(ev->steps[i - 1]) + End(ev->steps[i])) * 0.5f;
        EXPECT_EQ(DcChainResume::StartStep(*ev, mid, 0).stepIndex, i) << "leg " << i;
    }

    // Past the entrance while the leader still holds the gather: it waits there
    // like everyone else, it does not walk into the pipe alone.
    G3D::Vector3 const inPipe = (End(ev->steps[entranceGather]) + End(ev->steps[entranceGather + 1])) * 0.5f;
    EXPECT_EQ(DcChainResume::StartStep(*ev, inPipe, 0).stepIndex, entranceStep);

    // Once the leader has opened it, a bot in the pipe goes on from there and
    // counts the gather as passed.
    DcChainResume::Start const opened = DcChainResume::StartStep(*ev, inPipe, 1);
    EXPECT_EQ(opened.stepIndex, entranceGather + 1);
    EXPECT_EQ(opened.gathersPassed, 1u);

    // Never past the walk: the glide and the drop are always taken from the lip.
    G3D::Vector3 const landing = End(ev->steps.back());
    EXPECT_LT(DcChainResume::StartStep(*ev, landing, 2).stepIndex, ev->steps.size() - 2);
}

TEST(DcPartyWideChainTest, ResumeIsOffUnlessAsked)
{
    DungeonEvent const plain = EventBuilder(kMap, 99, "t").MoveTo(0, 0, 0).MoveTo(10, 0, 0).MoveTo(20, 0, 0).Build();
    EXPECT_FALSE(plain.chainResumeAlongWalk);
    EXPECT_EQ(DcChainResume::StartStep(plain, G3D::Vector3(19, 0, 0), 0).stepIndex, 0u);

    DungeonEvent const walk =
        EventBuilder(kMap, 99, "t").ResumeAlongWalk().MoveTo(0, 0, 0).MoveTo(10, 0, 0).MoveTo(20, 0, 0).Build();
    EXPECT_EQ(DcChainResume::StartStep(walk, G3D::Vector3(-5, 0, 0), 0).stepIndex, 0u) << "before the start";
    EXPECT_EQ(DcChainResume::StartStep(walk, G3D::Vector3(4, 1, 0), 0).stepIndex, 1u);
    EXPECT_EQ(DcChainResume::StartStep(walk, G3D::Vector3(15, -1, 0), 0).stepIndex, 2u);
    EXPECT_EQ(DcChainResume::StartStep(walk, G3D::Vector3(30, 0, 0), 0).stepIndex, 2u) << "past the end";

    // Height outweighs ground distance: a bot on the floor under the last leg
    // belongs to the floor-level leg.
    DungeonEvent const ramp = EventBuilder(kMap, 99, "t")
                                  .ResumeAlongWalk()
                                  .MoveTo(0, 0, 0)
                                  .MoveTo(0, 20, 0)
                                  .MoveTo(30, 20, 10)
                                  .MoveTo(30, 0, 10)
                                  .Build();
    EXPECT_EQ(DcChainResume::StartStep(ramp, G3D::Vector3(5, 2, 0), 0).stepIndex, 1u);
    EXPECT_EQ(DcChainResume::StartStep(ramp, G3D::Vector3(26, 2, 10), 0).stepIndex, 3u);

    // An off-mesh step ends the candidates.
    DungeonEvent const hop = EventBuilder(kMap, 99, "t")
                                 .ResumeAlongWalk()
                                 .MoveTo(0, 0, 0)
                                 .MoveTo(10, 0, 0)
                                 .Jump(20, 0, 0)
                                 .MoveTo(30, 0, 0)
                                 .Build();
    EXPECT_EQ(DcChainResume::StartStep(hop, G3D::Vector3(30, 0, 0), 0).stepIndex, 1u);
}

// --- Thaddius: everyone jumps onto the platform ------------------------------
//
// Live: some bots came the lower way instead of jumping. The navmesh has no
// walkable link from the floor onto Thaddius's platform: the floor route from an
// add platform ends under it (t/TestNaxxramasRouteProbe.cpp).
namespace
{
    DcThaddiusJump::Inputs Fight(float x, float y, float z)
    {
        DcThaddiusJump::Inputs in;
        in.x = x;
        in.y = y;
        in.z = z;
        in.encounterInProgress = true;
        in.addsDown = true;
        return in;
    }
}

TEST(DcNaxxramasTest, ThaddiusPlatformIsToldApartByHeight)
{
    using namespace DcThaddiusJump;
    for (Side const& s : SIDES)
    {
        EXPECT_TRUE(OnPlatform(s.landX, s.landY, s.landZ)) << "the landing";
        EXPECT_FALSE(OnPlatform(s.jumpX, s.jumpY, s.jumpZ)) << "the jump point is on the add platform";
        EXPECT_TRUE(InRoom(s.jumpX, s.jumpY, s.jumpZ));
        // The jump: across the gap and down onto the platform.
        EXPECT_LT(Dist2d(s.jumpX, s.jumpY, s.landX, s.landY), 13.0f);
        EXPECT_NEAR(s.jumpZ - s.landZ, 8.8f, 0.5f);
    }
    EXPECT_TRUE(OnPlatform(CENTER_X, CENTER_Y, 303.2f)) << "Thaddius's spot";
    EXPECT_TRUE(OnPlatform(3539.02f, -2936.82f, 302.9f)) << "the wing portal behind him";
    // Where the floor route ends: right under the centre, 10yd down.
    EXPECT_FALSE(OnPlatform(3518.0f, -2928.2f, 292.8f));
    // The camp past the door and the gap under the Stalagg jump.
    EXPECT_FALSE(OnPlatform(3433.0f, -3005.0f, 295.6f));
    EXPECT_TRUE(InRoom(3433.0f, -3005.0f, 295.6f));
    EXPECT_FALSE(OnPlatform(3474.0f, -2933.0f, 296.3f));
    // The raid's wait spots on the ramps (the opening chain).
    EXPECT_FALSE(OnPlatform(3428.34f, -2958.77f, 309.8f));
    EXPECT_FALSE(OnPlatform(3480.74f, -3011.43f, 309.7f));
    // Gluth's room is not the Thaddius room.
    EXPECT_FALSE(InRoom(3283.09f, -3156.96f, 297.8f));
}

TEST(DcNaxxramasTest, ThaddiusJumpWaitsForBothAddsAndTheFight)
{
    using namespace DcThaddiusJump;
    Inputs in = Fight(SIDES[0].jumpX, SIDES[0].jumpY, SIDES[0].jumpZ);
    in.addsDown = false;
    EXPECT_EQ(Decide(in).act, Act::None) << "the adds still stand";
    in.addsDown = true;
    in.encounterInProgress = false;
    EXPECT_EQ(Decide(in).act, Act::None) << "no fight";
    in.encounterInProgress = true;
    EXPECT_EQ(Decide(in).act, Act::Jump);
    // On the platform, nothing to do.
    EXPECT_EQ(Decide(Fight(CENTER_X, CENTER_Y, 303.2f)).act, Act::None);
}

TEST(DcNaxxramasTest, ThaddiusJumpGoesFromTheNearerAddPlatform)
{
    using namespace DcThaddiusJump;
    for (uint8 k = 0; k < 2; ++k)
    {
        Side const& s = SIDES[k];
        Verdict const jump = Decide(Fight(s.jumpX + 0.5f, s.jumpY, s.jumpZ));
        EXPECT_EQ(jump.act, Act::Jump);
        EXPECT_EQ(jump.side, k);
        EXPECT_NEAR(jump.x, s.landX, 0.01f);
        EXPECT_NEAR(jump.y, s.landY, 0.01f);
        EXPECT_NEAR(jump.z, s.landZ, 0.01f);
    }
    // Still on the Stalagg platform, short of its edge: walk on.
    Verdict const up = Decide(Fight(3441.0f, -2942.0f, 312.3f));
    EXPECT_EQ(up.act, Act::WalkUp);
    EXPECT_EQ(up.side, 0);
    EXPECT_NEAR(up.x, SIDES[0].jumpX, 0.01f);
    // Under the jump point but on the floor: not "there", walk back up.
    EXPECT_EQ(Decide(Fight(SIDES[0].jumpX, SIDES[0].jumpY, 296.0f)).act, Act::WalkUp);
}

TEST(DcNaxxramasTest, ThaddiusJumpSendsAFallenBotBackUpNotAlongTheFloor)
{
    using namespace DcThaddiusJump;
    // In the air: the arc owns the bot, over the gap and already over the
    // platform's edge alike.
    Inputs air = Fight(3467.0f, -2914.0f, 313.0f);
    air.sinceJumpMs = 900;
    EXPECT_EQ(Decide(air).act, Act::Settle);
    air.z = 306.0f;
    ASSERT_TRUE(OnPlatform(air.x, air.y, air.z));
    EXPECT_EQ(Decide(air).act, Act::Settle);
    // Landed and settled: nothing more to do.
    air.sinceJumpMs = JUMP_SETTLE_MS;
    EXPECT_EQ(Decide(air).act, Act::None);
    // Down in the gap after the settle: back to the jump point it fell from.
    Inputs fell = Fight(3474.0f, -2933.0f, 296.3f);
    fell.sinceJumpMs = JUMP_SETTLE_MS;
    Verdict const v = Decide(fell);
    EXPECT_EQ(v.act, Act::WalkUp);
    EXPECT_EQ(v.side, 0);
    EXPECT_NEAR(v.z, SIDES[0].jumpZ, 0.01f) << "the add platform's top, never the centre";
    // The end of the floor route, under the centre: back up, too.
    Verdict const under = Decide(Fight(3518.0f, -2928.2f, 292.8f));
    EXPECT_EQ(under.act, Act::WalkUp);
    EXPECT_GT(under.z, 310.0f);
}

// --- the Naxx-40-only switch (DcDifficulty::IsNaxx40) ---------------------------
//
// Every behaviour change on feat/naxx40 after e792514 branches on this. It is
// map 533 at raid difficulty 2 (mod-individual-progression's 40-man) and
// nothing else: Naxxramas 10 / 25 share the map, and no other map matches.
TEST(DcNaxxramasTest, Naxx40KeyIsMap533RaidDifficulty2Only)
{
    EXPECT_TRUE(DcDifficulty::IsNaxx40(533, DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_HEROIC)));
    EXPECT_FALSE(DcDifficulty::IsNaxx40(533, DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_NORMAL)));
    EXPECT_FALSE(DcDifficulty::IsNaxx40(533, DcDiffKey::Raid(RAID_DIFFICULTY_25MAN_NORMAL)));
    EXPECT_FALSE(DcDifficulty::IsNaxx40(533, DcDiffKey::Raid(RAID_DIFFICULTY_25MAN_HEROIC)));
    EXPECT_FALSE(DcDifficulty::IsNaxx40(533, DcDiffKey::Dungeon(2)));
    for (uint32 map : {409u, 469u, 531u, 532u, 603u, 615u, 616u})
        for (uint32 d = 0; d < 4; ++d)
            EXPECT_FALSE(DcDifficulty::IsNaxx40(map, DcDiffKey::Raid(d))) << map << "/" << d;
}

// ResumeAlongWalk is pure data: only events that opt in change, and every one
// that does is a Naxxramas heroic-gated event, which on map 533 only the 40-man
// (raid difficulty 2) runs. Without the flag StartStep is step 0, the e792514
// start (DcPartyWideChainTest.ResumeIsOffUnlessAsked pins the flag-off case).
TEST(DcNaxxramasTest, ResumeAlongWalkIsSetOnlyOnNaxx40Events)
{
    int flagged = 0;
    for (DungeonEvent const& ev : DungeonEventRegistry::AllEvents())
    {
        if (!ev.chainResumeAlongWalk)
            continue;
        ++flagged;
        EXPECT_EQ(ev.mapId, kMap) << ev.name;
        EXPECT_EQ(ev.gate, DcDifficultyGate::HeroicOnly) << ev.name;
        EXPECT_FALSE(DcGateMatches(ev.gate, DcDiffKey::Raid(RAID_DIFFICULTY_10MAN_NORMAL))) << ev.name;
        EXPECT_FALSE(DcGateMatches(ev.gate, DcDiffKey::Raid(RAID_DIFFICULTY_25MAN_NORMAL))) << ev.name;
    }
    EXPECT_GE(flagged, 1);
}

// --- Heigan -> Loatheb: the maggot tunnel (40-man) ---------------------------

namespace
{
    constexpr uint32 kHeigan = 15936;   // DerivedBase's bit-4 row
    constexpr uint32 kLoatheb = 16011;  // DerivedBase's bit-5 row
    constexpr uint32 kMaggotTunnelEvent = 16;
    constexpr uint32 kMaggotTunnelAnchor = BossRosterRegistry::ObjectiveEntry(5);
    constexpr uint32 kBossLoathebSlot = 5;  // BOSS_LOATHEB
    // Heigan's exit door (181203), from the plague-wing survey.
    constexpr float kHeiganExitDoorX = 2771.5f, kHeiganExitDoorY = -3737.3f;
    // The archived transit's camp, 25yd short of Loatheb's door (181496).
    G3D::Vector3 const kArchivedCamp{2909.766f, -3793.4153f, 273.58624f};
}

TEST(DcNaxxramasTest, MaggotTunnelRunsBetweenHeiganAndLoathebOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const tunnel = IndexOf(out, kMaggotTunnelAnchor);
    ASSERT_LT(tunnel, out.size());
    DungeonBossInfo const& row = out[tunnel];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kMaggotTunnelEvent);
    EXPECT_EQ(row.encounterIndex, 5u) << "Loatheb's bit is the order key";
    EXPECT_EQ(IndexOf(out, kHeigan) + 1, tunnel) << "the tunnel right after Heigan";
    EXPECT_EQ(tunnel + 1, IndexOf(out, kLoatheb)) << "Loatheb right after the tunnel";

    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const other = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(other, kMaggotTunnelAnchor), other.size()) << "difficulty " << d;
    }
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kMaggotTunnelEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
}

// Done by the script's BOSS_LOATHEB slot: an instance with Loatheb dead never
// walks the tunnel again, and a Loatheb pull does not reopen it.
TEST(DcNaxxramasTest, MaggotTunnelIsDoneOnceLoathebIs)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const tunnel = IndexOf(out, kMaggotTunnelAnchor);
    ASSERT_LT(tunnel, out.size());
    DungeonBossInfo const& row = out[tunnel];
    EXPECT_FALSE(row.opensEncounter);
    EXPECT_EQ(row.doneBossStateIndex, static_cast<int32>(kBossLoathebSlot));
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*IN_PROGRESS*/ 1, 0), DcAnchorDoneVia::None);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*NOT_STARTED*/ 0, 0), DcAnchorDoneVia::None);
}

// The raid gathers inside Heigan's exit door, then every bot walks the
// centreline itself, released together, to the camp short of Loatheb's door.
TEST(DcNaxxramasTest, MaggotTunnelGathersAtTheDoorAndWalksTheRaidToTheCamp)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kMaggotTunnelEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->activation, EventActivation::Anchored);
    EXPECT_TRUE(ev->persistent) << "a started objective stands the pull system down";
    EXPECT_TRUE(ev->partyWide);
    EXPECT_TRUE(ev->chainReleaseTogether);
    EXPECT_EQ(DcPartyWideChain::StragglerMs(*ev), 60000u);
    ASSERT_EQ(ev->steps.size(), 2u);
    EXPECT_EQ(ev->steps[0].kind, EventStepKind::MoveTo);
    EXPECT_EQ(ev->steps[1].kind, EventStepKind::RawPath) << "the centreline is driven verbatim";
    ASSERT_GE(ev->steps[1].path.size(), 4u);

    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const tunnel = IndexOf(out, kMaggotTunnelAnchor);
    ASSERT_LT(tunnel, out.size());
    EventStep const& first = ev->steps.front();
    EXPECT_NEAR(first.x, out[tunnel].x, 0.01f);
    EXPECT_NEAR(first.y, out[tunnel].y, 0.01f);
    EXPECT_NEAR(first.z, out[tunnel].z, 0.01f);
    EXPECT_LT(std::hypot(first.x - kHeiganExitDoorX, first.y - kHeiganExitDoorY), 10.0f)
        << "the gather is at Heigan's exit door";

    // One gather, before the first leg.
    ASSERT_EQ(ev->chainGatherSteps.size(), 1u);
    EXPECT_EQ(ev->chainGatherSteps[0], 1u);

    // The polyline starts on the gather and goes on in short pieces.
    std::vector<G3D::Vector3> const& walk = ev->steps[1].path;
    EXPECT_LT((walk.front() - End(first)).length(), 0.01f);
    for (size_t i = 1; i < walk.size(); ++i)
        EXPECT_LE((walk[i] - walk[i - 1]).length(), 12.01f) << "piece " << i;

    // The walk ends on the archived camp.
    EXPECT_LT((End(ev->steps.back()) - kArchivedCamp).length(), 0.01f);
}

// --- Razuvious 40: open with a Mind Controlled Understudy -------------------

namespace
{
    constexpr uint32 kRazuviousOpenerEvent = 17;
    constexpr uint32 kRazuviousOpenerAnchor = BossRosterRegistry::ObjectiveEntry(6);
    constexpr uint32 kBossRazuviousSlot = 10;  // BOSS_RAZUVIOUS
    constexpr uint32 kRazuvious40 = 351036;
    constexpr uint32 kRazuviousOpenerHook = 67;
    // The archived opener's camp (DC 6928c30).
    G3D::Vector3 const kArchivedRazuviousCamp{2801.0f, -3104.0f, 268.012f};
}

TEST(DcNaxxramasTest, RazuviousOpenerRunsRightBeforeRazuviousOn40Man)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const opener = IndexOf(out, kRazuviousOpenerAnchor);
    ASSERT_LT(opener, out.size());
    DungeonBossInfo const& row = out[opener];
    EXPECT_EQ(row.kind, DungeonAnchorKind::Objective);
    EXPECT_EQ(row.eventId, kRazuviousOpenerEvent);
    EXPECT_EQ(row.encounterIndex, 6u) << "Razuvious's bit is the order key";
    EXPECT_EQ(opener + 1, IndexOf(out, kRazuvious)) << "Razuvious right after the opener";
    EXPECT_LT((G3D::Vector3(row.x, row.y, row.z) - kArchivedRazuviousCamp).length(), 0.01f);

    for (Difficulty d : {RAID_DIFFICULTY_10MAN_NORMAL, RAID_DIFFICULTY_25MAN_NORMAL})
    {
        auto const other = BossRosterRegistry::Apply(kMap, DcDiffKey::Raid(d), DerivedBase());
        EXPECT_EQ(IndexOf(other, kRazuviousOpenerAnchor), other.size()) << "difficulty " << d;
    }
}

TEST(DcNaxxramasTest, RazuviousOpenerIsDoneWhileTheFightIsOnAndDueAfterAWipe)
{
    auto const out = BossRosterRegistry::Apply(kMap, k40, DerivedBase());
    size_t const opener = IndexOf(out, kRazuviousOpenerAnchor);
    ASSERT_LT(opener, out.size());
    DungeonBossInfo const& row = out[opener];
    EXPECT_TRUE(row.opensEncounter);
    EXPECT_EQ(row.doneBossStateIndex, static_cast<int32>(kBossRazuviousSlot));
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*IN_PROGRESS*/ 1, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*DONE*/ 3, 0), DcAnchorDoneVia::BossState);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*NOT_STARTED*/ 0, 0), DcAnchorDoneVia::None);
    EXPECT_EQ(AnchorDoneByInstanceValues(row, /*FAIL*/ 2, 0), DcAnchorDoneVia::None);

    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kRazuviousOpenerEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->endBossStateIndex, static_cast<int32>(kBossRazuviousSlot));
    for (uint32 state : {1u, 3u})
        EXPECT_TRUE(DcPartyWideChain::EndedBy(*ev, state)) << state;
    for (uint32 state : {0u, 2u})
        EXPECT_FALSE(DcPartyWideChain::EndedBy(*ev, state)) << state;
}

// Muster, the Mind Control opener, and the tank's engage only as the fallback.
TEST(DcNaxxramasTest, RazuviousOpenerMustersThenMindControlsThenEngages)
{
    DungeonEvent const* ev = DungeonEventRegistry::Find(kMap, kRazuviousOpenerEvent);
    ASSERT_NE(ev, nullptr);
    EXPECT_EQ(ev->gate, DcDifficultyGate::HeroicOnly);
    EXPECT_EQ(ev->activation, EventActivation::Anchored);
    EXPECT_TRUE(ev->persistent);
    EXPECT_FALSE(ev->partyWide);
    ASSERT_EQ(ev->steps.size(), 3u);
    EXPECT_EQ(ev->steps[0].kind, EventStepKind::Custom);
    EXPECT_EQ(ev->steps[0].hookId, DC_HOOK_RAID_MUSTER);
    EXPECT_EQ(ev->steps[0].timeoutMs, 1260000u);
    EXPECT_EQ(ev->steps[1].kind, EventStepKind::Custom);
    EXPECT_EQ(ev->steps[1].hookId, kRazuviousOpenerHook);
    EXPECT_TRUE(ObjectiveHookRegistry::Has(kRazuviousOpenerHook));
    EXPECT_GT(ev->steps[1].timeoutMs, 0u);
    EXPECT_EQ(ev->steps[2].kind, EventStepKind::KillCreature);
    EXPECT_EQ(ev->steps[2].creatureEntry, kRazuvious40);
    EXPECT_TRUE(ev->steps[2].engage);
}
