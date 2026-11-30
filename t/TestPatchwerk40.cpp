/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

// Naxxramas 40 Patchwerk (DcPatchwerk40.h): IP's linked-trash rule, his patrol
// geometry, the near-patrol pull gate and the boss-travel hold. Pure: no world.

#include "gtest/gtest.h"

#include <cmath>
#include <cstdint>

#include "Ai/Dungeon/DungeonClear/Util/DcPatchwerk40.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearMath.h"

namespace
{
// Sphere 35.5 (logged live) + RoomAggroPartyMargin 10 (conf default).
constexpr float kKeep = 45.5f;
}

// ---- linked set: IP instance_naxxramas OnCreatureCreate ------------------------

TEST(DcPatchwerk40Test, GolemScientistMonstrosityAssistantAreLinkedAtAnyY)
{
    for (uint32_t e : { 16017u, 16020u, 16021u, 16022u, 351021u, 351023u, 351024u, 351025u })
    {
        EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(e, -3100.0f)) << e;
        EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(e, -3383.0f)) << e;  // the far golems
        EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(e, -3258.0f)) << e;
    }
}

TEST(DcPatchwerk40Test, RetcherAndBelcherAreLinkedOnlyAboveYMinus3258)
{
    for (uint32_t e : { 16018u, 16029u, 351022u, 351029u })
    {
        EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(e, -3257.9f)) << e;
        EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(e, -3180.0f)) << e;
        // IP's test is a strict "> -3258": the boundary itself is out.
        EXPECT_FALSE(DcPatchwerk40::IsLinkedTrash(e, -3258.0f)) << e;
        EXPECT_FALSE(DcPatchwerk40::IsLinkedTrash(e, -3342.5f)) << e;
    }
}

TEST(DcPatchwerk40Test, OtherHostilesInTheQuarterAreNotLinked)
{
    // The near[H] histogram of the live room-trash line: death-touched warriors,
    // plague ghouls / spirits, 16861, other-wing 351xxx, the Embalming Slimes,
    // and Patchwerk himself.
    for (uint32_t e : { 16157u, 16158u, 16448u, 16449u, 16451u, 16452u, 16861u,
                        351003u, 351004u, 351010u, 351011u, 351026u, 351028u, 0u })
        EXPECT_FALSE(DcPatchwerk40::IsLinkedTrash(e, -3150.0f)) << e;
}

TEST(DcPatchwerk40Test, LiveSpawnsClassifyAsIpDoes)
{
    // World DB, spawnMask 4.
    EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(351029, -3179.7f));  // 361323, patrols near his walk
    EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(351022, -3084.0f));  // 361321
    EXPECT_FALSE(DcPatchwerk40::IsLinkedTrash(351022, -3342.5f)); // retcher south of the band
    EXPECT_TRUE(DcPatchwerk40::IsLinkedTrash(351021, -3358.8f));  // golem south, linked anyway
}

// ---- patrol geometry: waypoint_data 3611780 ------------------------------------

TEST(DcPatchwerk40Test, WaypointsAreOnThePatrol)
{
    for (DcPatchwerk40::PatrolPoint const& p : DcPatchwerk40::kPatrol)
        EXPECT_NEAR(DcPatchwerk40::DistToPatrol(p.x, p.y), 0.0f, 0.01f);
    // Midpoint of the first leg.
    EXPECT_NEAR(DcPatchwerk40::DistToPatrol(3281.235f, -3231.085f), 0.0f, 0.01f);
}

TEST(DcPatchwerk40Test, TheLiveWipeCampsWereOnThePatrol)
{
    // 2026-11-30 13:13-13:14: both advanced-pull camps the lane chose.
    EXPECT_TRUE(DcPatchwerk40::NearPatrol(3091.5f, -3160.0f, kKeep));
    EXPECT_TRUE(DcPatchwerk40::NearPatrol(3079.0f, -3171.0f, kKeep));
    // Where he engaged the healer.
    EXPECT_TRUE(DcPatchwerk40::NearPatrol(3120.1f, -3143.2f, kKeep));
}

TEST(DcPatchwerk40Test, ThePacksNorthOfTheStopAreOffThePatrol)
{
    // Scientist / assistant packs 49-63yd from his walk: pullable, provided the
    // lane drags them away from it.
    EXPECT_FALSE(DcPatchwerk40::NearPatrol(3109.1f, -3095.0f, kKeep));  // 361314, 49yd
    EXPECT_FALSE(DcPatchwerk40::NearPatrol(3063.4f, -3112.8f, kKeep));  // 361935
    EXPECT_FALSE(DcPatchwerk40::NearPatrol(3022.4f, -3149.7f, kKeep));  // the west pack
    // The patrolling Belcher 361323, 38yd off: on it.
    EXPECT_TRUE(DcPatchwerk40::NearPatrol(3135.6f, -3179.7f, kKeep));
    // His spawn room is on it; the far south golems are not.
    EXPECT_TRUE(DcPatchwerk40::NearPatrol(3308.5f, -3232.1f, kKeep));
    EXPECT_FALSE(DcPatchwerk40::NearPatrol(3141.2f, -3358.8f, kKeep));
}

TEST(DcPatchwerk40Test, PatrolSamplesCoverTheWalkWithoutGaps)
{
    std::vector<DcPatchwerk40::PatrolPoint> const s =
        DcPatchwerk40::PatrolSamples(DcPatchwerk40::kPatrolDiscStep);
    ASSERT_GE(s.size(), DcPatchwerk40::kPatrol.size());
    EXPECT_FLOAT_EQ(s.front().x, DcPatchwerk40::kPatrol.front().x);
    EXPECT_FLOAT_EQ(s.front().y, DcPatchwerk40::kPatrol.front().y);
    EXPECT_NEAR(s.back().x, DcPatchwerk40::kPatrol.back().x, 0.01f);
    EXPECT_NEAR(s.back().y, DcPatchwerk40::kPatrol.back().y, 0.01f);
    for (std::size_t i = 1; i < s.size(); ++i)
    {
        float const gap = std::hypot(s[i].x - s[i - 1].x, s[i].y - s[i - 1].y);
        EXPECT_LE(gap, DcPatchwerk40::kPatrolDiscStep + 0.01f) << i;
        EXPECT_GT(gap, 0.0f) << i;
        EXPECT_NEAR(DcPatchwerk40::DistToPatrol(s[i].x, s[i].y), 0.0f, 0.01f) << i;
    }
    // The disc step is far below any keep, so the disc chain has no hole a camp
    // could sit in.
    EXPECT_LT(DcPatchwerk40::kPatrolDiscStep, kKeep / 4.0f);
}

// ---- near-patrol pull gate -----------------------------------------------------

TEST(DcPatchwerk40Test, APackOffThePatrolIsAlwaysPullable)
{
    EXPECT_TRUE(DcPatchwerk40::MayPullNearPatrol(49.0f, 10.0f, kKeep, 120.0f, false));
    EXPECT_TRUE(DcPatchwerk40::MayPullNearPatrol(kKeep, 0.0f, kKeep, 120.0f, false));
}

TEST(DcPatchwerk40Test, APackOnThePatrolWaitsUntilHeIsFarFromIt)
{
    float const clear = DcPatchwerk40::kPatrolPullBossClear;
    EXPECT_FALSE(DcPatchwerk40::MayPullNearPatrol(38.0f, 44.0f, kKeep, clear, false));
    EXPECT_FALSE(DcPatchwerk40::MayPullNearPatrol(38.0f, clear - 0.1f, kKeep, clear, false));
    EXPECT_TRUE(DcPatchwerk40::MayPullNearPatrol(38.0f, clear, kKeep, clear, false));
    EXPECT_TRUE(DcPatchwerk40::MayPullNearPatrol(38.0f, 181.0f, kKeep, clear, false));  // he is home
}

TEST(DcPatchwerk40Test, AnEngagedBossLiftsThePatrolGate)
{
    EXPECT_TRUE(DcPatchwerk40::MayPullNearPatrol(0.0f, 0.0f, kKeep, 120.0f, true));
}

// ---- boss-travel hold ----------------------------------------------------------

namespace
{
// DcAdvanceAction's room-aggro gate as wired for Patchwerk 40.
bool AdvanceHeld(uint32_t linkedAlive, bool valveGaveUp, bool inWindow)
{
    uint32_t const hold = DcPatchwerk40::HoldCount(linkedAlive, valveGaveUp);
    return !DungeonClearMath::AdvanceMayApproachBoss(/*roomAggroBoss*/ true, hold > 0, inWindow);
}
}

TEST(DcPatchwerk40Test, HoldCountIsTheLinkedSetUntilTheValveGivesUp)
{
    EXPECT_EQ(DcPatchwerk40::HoldCount(63, false), 63u);
    EXPECT_EQ(DcPatchwerk40::HoldCount(1, false), 1u);
    EXPECT_EQ(DcPatchwerk40::HoldCount(0, false), 0u);
    EXPECT_EQ(DcPatchwerk40::HoldCount(63, true), 0u);
}

TEST(DcPatchwerk40Test, AdvanceHoldsWhileAnyLinkedUnitLives)
{
    EXPECT_TRUE(AdvanceHeld(63, false, true));
    // One linked unit left, even one his sphere hides from the pickable list.
    EXPECT_TRUE(AdvanceHeld(1, false, true));
}

TEST(DcPatchwerk40Test, AdvancePullsHimDeliberatelyOnceTheLinkedSetIsDead)
{
    EXPECT_FALSE(AdvanceHeld(0, false, true));
}

TEST(DcPatchwerk40Test, TheValveStillOpensTheWay)
{
    EXPECT_FALSE(AdvanceHeld(12, true, true));
}

TEST(DcPatchwerk40Test, OutsideTheRoomClearWindowTheWalkInIsNotHeld)
{
    EXPECT_FALSE(AdvanceHeld(63, false, false));
}
