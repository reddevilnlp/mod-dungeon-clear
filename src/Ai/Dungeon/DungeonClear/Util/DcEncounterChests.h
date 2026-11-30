/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCENCOUNTERCHESTS_H
#define _PLAYERBOT_DCENCOUNTERCHESTS_H

#include <algorithm>
#include <array>
#include <cstdint>

// Chests that ARE an encounter's loot — the boss drops nothing, the script
// spawns (or respawns) a chest on completion and the reward sits in that. These
// are looted even with DungeonClear.IgnoreChests on (the default): that setting
// exists to stop the tank detouring to trash chests off the route, and applied to
// these it silently throws the encounter's whole reward away.
//
// Only chests the STOCK loot pipeline can open belong here: every lock below is a
// skill-less LOCK_KEY_SKILL (Lock.dbc 57 = OPEN/TREASURE, 1634 = QUICK_OPEN), so
// OpenLootAction's generic opening spell works. A key-item chest (Mechanar's Cache
// of the Legion) needs its own hook, and the Karazhan chess conductor opens the
// Dust Covered Chest itself, so neither is listed.
namespace DcEncounterChests
{
    inline constexpr std::array<uint32_t, 10> ENTRIES = {
        169243,  // Chest of The Seven — BRD Tomb of the Seven, respawned on TYPE_TOMB_OF_SEVEN DONE (lock 57)
        190663,  // Dark Runed Chest — CoS Mal'ganis, normal (lock 1634)
        193597,  // Dark Runed Chest — CoS Mal'ganis, heroic
        191349,  // Cache of Eregos — Oculus, normal (lock 1634)
        193603,  // Cache of Eregos — Oculus, heroic
        190586,  // Tribunal Chest — Halls of Stone, normal (lock 1634)
        193996,  // Tribunal Chest — Halls of Stone, heroic
        181366,  // Four Horsemen Chest — Naxxramas 10, summoned on the last Horseman's death (lock 1634)
        193426,  // Four Horsemen Chest — Naxxramas 25
        361000,  // Four Horsemen Chest — Naxxramas 40 (mod-individual-progression), summoned by a player
    };

    inline constexpr bool IsEncounterChest(uint32_t goEntry)
    {
        return std::find(ENTRIES.begin(), ENTRIES.end(), goEntry) != ENTRIES.end();
    }

    // The list as it stood at e792514, before the three Four Horsemen chests.
    // Outside Naxxramas 40 the loot policy keeps exactly these: 181366 / 193426
    // are Naxxramas 10 / 25 chests, so listing them everywhere would change
    // those raids too.
    inline constexpr std::array<uint32_t, 7> LEGACY_ENTRIES = {
        169243, 190663, 193597, 191349, 193603, 190586, 193996,
    };

    inline constexpr bool IsEncounterChestFor(uint32_t goEntry, bool naxx40)
    {
        return naxx40 ? IsEncounterChest(goEntry)
                      : std::find(LEGACY_ENTRIES.begin(), LEGACY_ENTRIES.end(), goEntry) !=
                            LEGACY_ENTRIES.end();
    }

    // --- The leader's hold for an unopened encounter chest -------------------
    // Listing a chest only stops the loot policy from throwing it away. The stock
    // pipeline still sees a gameobject only within Playerbots.LootDistance (15yd
    // by default), and a summoned chest often lands farther than that from where
    // the raid stands: the Four Horsemen chest appears on the Horsemen platform,
    // ~66yd from the Naxxramas 40 muster at the gate. So after a kill the leader
    // walks to an unopened encounter chest within kScanRangeYd, puts it on its own
    // loot stack once inside the hand-off range, and the advance waits for it.
    // The hold ends when the chest leaves GO_READY (someone opened it) or after
    // kHoldMs, so a chest nobody can open never stalls the run.
    inline constexpr float kScanRangeYd = 80.0f;
    inline constexpr float kHandOffYd = 10.0f;
    inline constexpr uint32_t kHoldMs = 60u * 1000u;

    enum class HoldStep : uint8_t
    {
        None,     // no unopened chest: the advance carries on
        Walk,     // walk the leader to the chest
        HandOff,  // in range: put it on the loot stack, yield to the loot pipeline
        GiveUp,   // held for kHoldMs and still shut: drop it for the rest of the run
    };

    // kHandOffYd, kept 3yd inside lootDistance so stock's GetLoot(lootDistance)
    // can see the chest from the hand-off point, and never below 3yd.
    inline constexpr float HandOffRange(float lootDistance)
    {
        float const inside = lootDistance - 3.0f;
        float const r = inside < kHandOffYd ? inside : kHandOffYd;
        return r < 3.0f ? 3.0f : r;
    }

    inline constexpr HoldStep DecideHold(bool chestPending, float distYd, uint32_t heldMs, float handOffYd)
    {
        if (!chestPending)
            return HoldStep::None;
        if (heldMs >= kHoldMs)
            return HoldStep::GiveUp;
        return distYd > handOffYd ? HoldStep::Walk : HoldStep::HandOff;
    }
}

#endif  // _PLAYERBOT_DCENCOUNTERCHESTS_H
