/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DC_LANE_CROSSING_H
#define _PLAYERBOT_DC_LANE_CROSSING_H

#include "Ai/Dungeon/DungeonClear/Util/ChunkedPathfinder.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonPathFollower.h"

class Player;
class PlayerbotAI;

// The live driver for DcLaneCrossingRegistry rows: corridors swept by walkers
// that cannot be fought (Naxxramas' Living Poison).
//
// The leader's Advance hands it the route. When the route touches a lane within
// the row's armDistance, the crossing takes every bot near the corridor, sends
// each to the gate on its own side of the lanes and then gate to gate to the far
// end. It runs on the map update, not the AI tick, so a launch uses the poison
// positions of the same update: a leg that touches a lane goes only when the
// forecast finds it clear of every live walker and of every walker that could
// still be summoned during it. While it runs the leader's Advance stands down,
// the multiplier holds every driven bot out of combat, and nothing interrupts a
// bot riding a crossing spline. Combat, a pause and a live encounter freeze it;
// 30s without a launch pauses the run.
namespace DcLaneCrossing
{
    enum class Hold
    {
        None,
        Member,  // driven and out of combat: no other movement
        Riding,  // on a crossing spline: nothing at all may interrupt it
    };

    // Arm a crossing for the leader if its route is about to touch a lane. True
    // while a crossing runs (armed now or before); Advance then owns nothing.
    bool TryBegin(PlayerbotAI* leaderAI, ChunkedPathfinder::Result const& path, DungeonFollowerState const& cursor);

    // True while the leader's crossing runs.
    bool Drives(PlayerbotAI* leaderAI);

    // How hard the multiplier must hold `botAI`'s bot.
    Hold HoldOf(PlayerbotAI* botAI);

    // True while the bot rides a spline the crossing launched.
    bool OnCrossingSpline(Player* bot);

    void AddScripts();
}

#endif
