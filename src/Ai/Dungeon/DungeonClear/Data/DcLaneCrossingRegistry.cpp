/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcLaneCrossingRegistry.h"

#include <utility>

namespace
{
    std::vector<DcLaneCrossingRow> BuildRows()
    {
        std::vector<DcLaneCrossingRow> rows;

        // ---- Naxxramas (533): the Living Poison corridor -------------------
        // Between the Embalming Slimes and Patchwerk's hall in the Construct
        // Quarter. A Naxxramas Trigger (16082, one spawn at 3154.25,-3125.7,
        // spawnMask 7) summons three Living Poisons (16027) every 5s, one per
        // lane below, as TEMPSUMMON_TIMED_DESPAWN (15.2 / 14.8 / 14.8s), and walks
        // each straight to its lane end (MovePoint without pathing, walk speed
        // 1.0 = 2.5 yd/s). A poison casts 28433 Explode on itself the moment a
        // player is within 1.5yd plus both combat reaches; the blast covers 5yd.
        // The lanes run north to south across the corridor, so every route east
        // to Patchwerk or Grobbulus crosses all three. Same data in the core's
        // script and mod-individual-progression's 40-man one, so the row holds
        // for every difficulty of the map.
        //
        // Clearance 5.3 is the blast radius plus margin: a bot that stays that
        // far from every poison neither sets one off nor stands in someone
        // else's. The gates are the stops of the archived 40-man crossing, which
        // passed 40 of 40 runs: one before lane 1, a pair between lanes 1 and 2,
        // a pair between lanes 2 and 3, and two past lane 3. Each pair is a
        // landing point and a short step to the take-off point for the next lane.
        // Every gate stands 8yd or more off every lane.
        //
        // The live deaths this row fixes: the leader's spline from (3097,-3137)
        // ran 37yd straight through all three lanes toward Patchwerk and the main
        // tank died near (3132,-3149) on lane 1, six times in one run.
        {
            DcLaneCrossingRow row;
            row.mapId = 533;
            row.name = "Naxxramas - Living Poison";
            row.walkerEntry = 16027;
            row.clearance = 5.3f;
            row.walkerSpeed = 2.5f;
            row.crossSpeed = 6.5f;
            row.armDistance = 35.0f;
            row.gatherRadius = 90.0f;
            row.zBand = 4.0f;
            row.lanes = {
                { 3128.590f, -3118.810f, 293.346f, 3130.322f, -3156.510f, 293.324f },
                { 3154.250f, -3125.700f, 293.430f, 3144.779f, -3158.416f, 293.324f },
                { 3175.420f, -3134.860f, 293.340f, 3158.778f, -3164.201f, 293.312f },
            };
            row.gates = {
                { 3120.5198f, -3142.0590f, 294.06287f },
                { 3138.1973f, -3142.1460f, 294.06287f },
                { 3141.1973f, -3140.1460f, 294.06287f },
                { 3157.1396f, -3145.7231f, 294.06287f },
                { 3161.1396f, -3141.7231f, 294.06287f },
                { 3176.7861f, -3151.6646f, 294.06287f },
                { 3179.7861f, -3154.6646f, 294.06287f },
            };
            rows.push_back(std::move(row));
        }

        return rows;
    }
}

std::vector<DcLaneCrossingRow> const& DcLaneCrossingRegistry::All()
{
    static std::vector<DcLaneCrossingRow> const rows = BuildRows();
    return rows;
}

DcLaneCrossingRow const* DcLaneCrossingRegistry::At(uint32 index)
{
    std::vector<DcLaneCrossingRow> const& rows = All();
    return index < rows.size() ? &rows[index] : nullptr;
}

bool DcLaneCrossingRegistry::HasCrossings(uint32 mapId)
{
    for (DcLaneCrossingRow const& row : All())
        if (row.mapId == mapId)
            return true;
    return false;
}
