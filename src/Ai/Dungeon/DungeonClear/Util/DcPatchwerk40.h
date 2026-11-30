/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCPATCHWERK40_H
#define _PLAYERBOT_DCPATCHWERK40_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

// Patchwerk in Naxxramas 40 (map 533, mod-individual-progression, entry 351028).
// Pure: no game state, so every rule here is pinned by t/TestPatchwerk40.cpp.
// Callers apply these only on a Naxxramas 40 run (DcDifficulty::IsNaxx40Run).
//
// Two facts about the encounter drive the room clear before him:
//
// 1. Which trash comes with him. IP's instance_naxxramas (naxx40Scripts)
//    collects _patchwerkRoomTrash in OnCreatureCreate and, on
//    SetBossState(BOSS_PATCHWERK, IN_PROGRESS), makes every member that is alive
//    and out of combat AttackStart his victim, at any distance. The members are
//    every Patchwork Golem, Mad Scientist, Living Monstrosity and Surgical
//    Assistant (core and 40 entries), plus a Bile Retcher or Sludge Belcher only
//    when its Y is above -3258. Nothing else is linked. IsLinkedTrash is that
//    rule, word for word.
//
// 2. Where he walks. waypoint_data path 3611780 (creature 361178): from his
//    spawn at (3308.5, -3232.1) west to (3107.4, -3145.3), a 60 s wait there,
//    and back the same way. A fight anywhere near that line is a fight he can
//    walk into. Live, 2026-11-30 13:14: the raid fought a dragged scientist pack
//    at a camp 16 yd from his patrol stop, he walked into a healer at 22 yd, and
//    the whole linked set came with him.
namespace DcPatchwerk40
{
    inline constexpr uint32_t kMapId = 533;
    inline constexpr uint32_t kBossEntry = 351028;

    // A Bile Retcher or Sludge Belcher is linked only above this world Y
    // (IP: "GetPositionY() > -3258.0f").
    inline constexpr float kRetcherBelcherMinY = -3258.0f;

    // How far Patchwerk must be from a pack that sits on his patrol before the
    // room clear may pull it. He walks at speed_walk 2 (5 yd/s): from this far
    // a 40-man trash fight of ~20-30 s is over before he can arrive.
    inline constexpr float kPatrolPullBossClear = 120.0f;

    // Spacing of the keep-away discs laid along the patrol for the room-clear
    // lane ranking. Well under the disc radius, so the chain of discs has no gap.
    inline constexpr float kPatrolDiscStep = 6.0f;

    inline bool IsLinkedTrash(uint32_t entry, float worldY)
    {
        switch (entry)
        {
            case 16017:   // Patchwork Golem
            case 16020:   // Mad Scientist
            case 16021:   // Living Monstrosity
            case 16022:   // Surgical Assistant
            case 351021:  // Patchwork Golem (40)
            case 351023:  // Mad Scientist (40)
            case 351024:  // Living Monstrosity (40)
            case 351025:  // Surgical Assistant (40)
                return true;
            case 16018:   // Bile Retcher
            case 16029:   // Sludge Belcher
            case 351022:  // Bile Retcher (40)
            case 351029:  // Sludge Belcher (40)
                return worldY > kRetcherBelcherMinY;
            default:
                return false;
        }
    }

    struct PatrolPoint
    {
        float x;
        float y;
    };

    // Path 3611780, points 1-8: spawn end to the 60 s stop. Points 9-14 walk the
    // same line back, so the polyline is the whole patrol.
    inline constexpr std::array<PatrolPoint, 8> kPatrol = {{
        { 3305.03f, -3231.81f },
        { 3257.44f, -3230.36f },
        { 3232.60f, -3210.97f },
        { 3208.70f, -3188.16f },
        { 3182.32f, -3163.56f },
        { 3161.25f, -3145.45f },
        { 3134.11f, -3140.88f },
        { 3107.40f, -3145.30f },
    }};

    // 2D distance from (x, y) to the patrol polyline.
    inline float DistToPatrol(float x, float y)
    {
        float best = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i + 1 < kPatrol.size(); ++i)
        {
            float const ax = kPatrol[i].x, ay = kPatrol[i].y;
            float const dx = kPatrol[i + 1].x - ax, dy = kPatrol[i + 1].y - ay;
            float const len2 = dx * dx + dy * dy;
            float t = len2 > 0.0f ? ((x - ax) * dx + (y - ay) * dy) / len2 : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            best = std::min(best, std::hypot(x - (ax + t * dx), y - (ay + t * dy)));
        }
        return best;
    }

    // True when a point is closer to the patrol than `keep`.
    inline bool NearPatrol(float x, float y, float keep)
    {
        return DistToPatrol(x, y) < keep;
    }

    // Points every `step` yards along the patrol, both ends included, for laying
    // keep-away discs on it. A non-positive step yields the waypoints alone.
    inline std::vector<PatrolPoint> PatrolSamples(float step)
    {
        std::vector<PatrolPoint> out;
        out.push_back(kPatrol[0]);
        for (std::size_t i = 0; i + 1 < kPatrol.size(); ++i)
        {
            float const ax = kPatrol[i].x, ay = kPatrol[i].y;
            float const dx = kPatrol[i + 1].x - ax, dy = kPatrol[i + 1].y - ay;
            float const len = std::hypot(dx, dy);
            int const n = step > 0.0f ? static_cast<int>(std::ceil(len / step)) : 1;
            for (int k = 1; k <= n; ++k)
            {
                float const t = static_cast<float>(k) / static_cast<float>(n);
                out.push_back({ ax + t * dx, ay + t * dy });
            }
        }
        return out;
    }

    // Whether the room clear may pull a linked pack now. A pack farther than
    // `keep` from the patrol may always go. One on the patrol goes only while
    // Patchwerk is at least `bossClear` from it, so the fight is done before he
    // can walk there. `bossEngaged` (he is already fighting) lifts the rule: there
    // is no patrol left to avoid.
    inline bool MayPullNearPatrol(float packToPatrol, float bossToPack, float keep,
                                  float bossClear, bool bossEngaged)
    {
        if (bossEngaged || packToPatrol >= keep)
            return true;
        return bossToPack >= bossClear;
    }

    // The number of linked units that hold boss travel: every live linked unit,
    // wherever it stands, until the RoomClearTimeout valve gives up on the room.
    // Distance, his sphere, reach and doors do not shrink it: IP pulls them all.
    inline uint32_t HoldCount(uint32_t linkedAlive, bool valveGaveUp)
    {
        return valveGaveUp ? 0u : linkedAlive;
    }
}

#endif  // _PLAYERBOT_DCPATCHWERK40_H
