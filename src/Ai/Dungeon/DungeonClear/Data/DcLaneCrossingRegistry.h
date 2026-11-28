/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCLANECROSSINGREGISTRY_H
#define _PLAYERBOT_DCLANECROSSINGREGISTRY_H

#include <vector>

#include "Define.h"

// Static registry of corridors swept by WALKERS: hazard creatures a script
// summons on a timer and walks down a fixed straight lane, which explode or
// strike on contact and cannot be fought or waited out. The party cannot stand
// in a lane and cannot route around one, so the only way through is to cross
// each lane in a gap between two walkers.
//
// A row describes one such corridor as data: its lanes, and a chain of GATES,
// standing points between the lanes that no walker comes near. The live driver
// (Util/DcLaneCrossing) takes the party over when the leader's route is about to
// touch a lane, gathers every bot on the gate at its end of the chain, and moves
// each bot gate to gate. A leg that touches a lane is launched only when the
// forecast (Util/DcLaneCrossingForecast) finds the bot's whole run clear of every
// live walker and of every walker that could still spawn during it.
//
// Mirrors DcHazardRegistry / DcNavPenaltyRegistry: adding a corridor is a table
// edit inside DungeonClear/, never a core change.
struct DcLaneCrossingLane
{
    // Where the script summons the walker, and where it walks to.
    float startX{0.0f}, startY{0.0f}, startZ{0.0f};
    float endX{0.0f}, endY{0.0f}, endZ{0.0f};
};

struct DcLaneCrossingGate
{
    float x{0.0f}, y{0.0f}, z{0.0f};
};

struct DcLaneCrossingRow
{
    uint32 mapId{0};
    char const* name{""};

    // The walker's creature entry. Only creatures of this entry near the
    // corridor feed the forecast.
    uint32 walkerEntry{0};

    // How close (yd, 2D) a bot may come to a walker: the walker's strike radius
    // plus margin. Also the half-width of a lane for "does this leg touch it".
    float clearance{0.0f};

    // The walker's speed (yd/s). A floor for the growing sphere of a walker that
    // has not spawned yet; a faster live walker raises it.
    float walkerSpeed{0.0f};

    // The velocity every crossing leg is launched at (yd/s). A bot whose run
    // speed is lower crosses at its own speed.
    float crossSpeed{0.0f};

    // How far ahead (yd along the leader's route) a lane contact arms the
    // crossing.
    float armDistance{0.0f};

    // Bots within this of the start gate (2D) are taken into the crossing.
    float gatherRadius{0.0f};

    // Vertical half-extent (yd) of the corridor around the gates.
    float zBand{0.0f};

    std::vector<DcLaneCrossingLane> lanes;

    // In walking order from one end of the corridor to the other. The first and
    // the last gate lie outside every lane; consecutive gates either share a
    // walker-free strip or have exactly one lane between them.
    std::vector<DcLaneCrossingGate> gates;
};

class DcLaneCrossingRegistry
{
public:
    // Every row, in table order. A run stores a row by its index here.
    static std::vector<DcLaneCrossingRow> const& All();

    // The row at `index`, or nullptr when out of range.
    static DcLaneCrossingRow const* At(uint32 index);

    // True iff `mapId` has at least one row. The cheap early-out every caller
    // gates on.
    static bool HasCrossings(uint32 mapId);
};

#endif
