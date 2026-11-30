/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCTHADDIUSJUMPDECISION_H
#define _PLAYERBOT_DCTHADDIUSJUMPDECISION_H

#include <cmath>
#include <cstdint>

// PURE kernel for Naxxramas Thaddius: the jump from the add platforms onto
// Thaddius's platform. Every member makes the jump. A member that misses it, or
// falls, walks back up to the jump point and jumps again. Nobody takes the floor.
//
// The room (map 533, the same for every tier). Stalagg and Feugen stand on two
// raised platforms (z ~312.7). Thaddius stands on a third, in the middle (z
// ~303.2), with a gap between it and each add platform. Below all three runs
// the floor (z ~293-297), which joins the ramps up to the add platforms through
// the camp at the room's door. The navmesh has NO walkable link from the floor
// onto Thaddius's platform (t/TestNaxxramasRouteProbe.cpp). A path from an add
// platform to Thaddius goes down the ramp, across the floor and ends UNDER his
// platform, at (3518,-2928,292.8), 10yd below the fight.
//
// That path is the "lower route" seen live. Playerbots' Thaddius transition
// action (ThaddiusMoveToPlatformAction) jumps only a bot standing within 3yd of
// the add platform's top. Every other bot, including one that fell, gets a
// pathed MoveTo the centre, which is that floor route. Its polarity action
// (Thaddius phase) does the same pathed move at the bot's own height, so a bot
// still on an add platform when Thaddius wakes walks the floor too.
//
// The rule (DungeonClearThaddiusJump{Trigger,Action}, both engines, every bot):
// once both adds are down (neither alive and selectable) while the encounter
// is IN_PROGRESS, a member in the room and not on Thaddius's platform walks to
// the jump point of the nearer add platform, the same points playerbots uses,
// and jumps from there to its landing. A jump that has not put it on the
// platform after JUMP_SETTLE_MS is over: the bot is somewhere else (the floor,
// the gap), and the rule sends it back to the jump point.
namespace DcThaddiusJump
{
    constexpr uint32_t MAP_ID = 533;
    // naxxramas.h BOSS_THADDIUS (the instance boss-state slot).
    constexpr uint32_t BOSS_STATE_THADDIUS = 9;

    // Stalagg and Feugen: the core's 10/25-man entries and Individual
    // Progression's 40-man copies.
    constexpr uint32_t NPC_STALAGG = 15929;
    constexpr uint32_t NPC_FEUGEN = 15930;
    constexpr uint32_t NPC_STALAGG_40 = 351001;
    constexpr uint32_t NPC_FEUGEN_40 = 351002;
    constexpr float ADD_SEARCH_RANGE = 200.0f;

    // One add platform: its jump point (the top, at the gap) and the landing
    // across the gap on Thaddius's platform. Playerbots' points
    // (NaxxActions_Thaddius.cpp), Z snapped to the 533 navmesh.
    struct Side
    {
        float jumpX, jumpY, jumpZ;
        float landX, landY, landZ;
    };
    constexpr Side SIDES[2] = {
        {3462.99f, -2918.90f, 312.70f, 3471.36f, -2910.65f, 303.91f},  // Stalagg's
        {3520.65f, -2976.51f, 312.71f, 3528.80f, -2967.04f, 303.93f},  // Feugen's
    };

    // Thaddius's platform: within PLATFORM_RADIUS of its centre at the
    // platform's height. The landings are 44.6 and 41.9yd out. Above it,
    // the add platforms' own floor (z > 310) reaches to ~42yd of the centre, so
    // it is told apart by height. A raised part of the platform itself
    // (z > 310) sits within ~30yd of the centre and counts as the platform.
    constexpr float CENTER_X = 3512.19f, CENTER_Y = -2928.58f;
    constexpr float PLATFORM_RADIUS = 50.0f;
    constexpr float PLATFORM_Z_MIN = 300.5f;  // the floor is 297 and lower
    constexpr float PLATFORM_Z_MAX = 309.0f;  // the add platforms are 310 and higher
    constexpr float RAISED_RADIUS = 36.0f;

    // The room: both add platforms, the ramps, the floor and the camp at the
    // door. Nobody outside it is touched.
    constexpr float ROOM_X_MIN = 3395.0f, ROOM_X_MAX = 3585.0f;
    constexpr float ROOM_Y_MIN = -3040.0f, ROOM_Y_MAX = -2860.0f;
    constexpr float ROOM_Z_MIN = 285.0f, ROOM_Z_MAX = 325.0f;

    // At the jump point: within JUMP_READY (2D) and no more than JUMP_DROP below
    // it. A bot still on the ramp is not there yet.
    constexpr float JUMP_READY = 2.0f;
    constexpr float JUMP_DROP = 2.0f;
    // How long a jump owns the bot before the rule looks again. The arc is 11.7yd
    // at run speed (1.7s at 7yd/s) plus the landing.
    constexpr uint32_t JUMP_SETTLE_MS = 3000;

    inline float Dist2d(float ax, float ay, float bx, float by)
    {
        return std::hypot(ax - bx, ay - by);
    }

    inline bool InRoom(float x, float y, float z)
    {
        return x >= ROOM_X_MIN && x <= ROOM_X_MAX && y >= ROOM_Y_MIN && y <= ROOM_Y_MAX &&
               z >= ROOM_Z_MIN && z <= ROOM_Z_MAX;
    }

    inline bool OnPlatform(float x, float y, float z)
    {
        float const d = Dist2d(x, y, CENTER_X, CENTER_Y);
        if (z >= PLATFORM_Z_MIN && z <= PLATFORM_Z_MAX)
            return d <= PLATFORM_RADIUS;
        return z > PLATFORM_Z_MAX && d <= RAISED_RADIUS;
    }

    // The add platform whose jump point is nearer (2D).
    inline uint8_t NearerSide(float x, float y)
    {
        return Dist2d(x, y, SIDES[0].jumpX, SIDES[0].jumpY) <= Dist2d(x, y, SIDES[1].jumpX, SIDES[1].jumpY) ? 0 : 1;
    }

    enum class Act : uint8_t
    {
        None,      // on the platform, outside the room, or the adds still stand
        Settle,    // a jump is in the air or just landed: keep the tick, issue nothing
        WalkUp,    // walk to the jump point (x, y, z)
        Jump,      // jump to the landing (x, y, z)
    };

    struct Inputs
    {
        float x = 0.0f, y = 0.0f, z = 0.0f;
        bool encounterInProgress = false;
        bool addsDown = false;          // neither add alive and selectable
        uint32_t sinceJumpMs = 0;       // since this bot's last jump; 0 = none
    };

    struct Verdict
    {
        Act act = Act::None;
        uint8_t side = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    inline Verdict Decide(Inputs const& in)
    {
        Verdict v;
        if (!in.encounterInProgress || !in.addsDown)
            return v;
        if (!InRoom(in.x, in.y, in.z))
            return v;
        // First: half the arc already reads as over the platform, and handing
        // the tick on there would let a pathed move cut the jump short.
        if (in.sinceJumpMs && in.sinceJumpMs < JUMP_SETTLE_MS)
        {
            v.act = Act::Settle;
            return v;
        }
        if (OnPlatform(in.x, in.y, in.z))
            return v;

        v.side = NearerSide(in.x, in.y);
        Side const& s = SIDES[v.side];
        if (Dist2d(in.x, in.y, s.jumpX, s.jumpY) <= JUMP_READY && in.z >= s.jumpZ - JUMP_DROP)
        {
            v.act = Act::Jump;
            v.x = s.landX;
            v.y = s.landY;
            v.z = s.landZ;
            return v;
        }
        v.act = Act::WalkUp;
        v.x = s.jumpX;
        v.y = s.jumpY;
        v.z = s.jumpZ;
        return v;
    }
}

#endif  // _PLAYERBOT_DCTHADDIUSJUMPDECISION_H
