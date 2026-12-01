/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonRosterBuilders.h"
#include "Ai/Dungeon/DungeonClear/Overrides/ObjectiveHookRegistry.h"

#include "Ai/Dungeon/DungeonClear/Action/DcActionShared.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatFlag.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRezRecovery.h"
#include "Ai/Raid/Naxx/NaxxBossHelper.h"
#include "Creature.h"
#include "Group.h"
#include "InstanceScript.h"
#include "Log.h"
#include "MotionMaster.h"
#include "Player.h"
#include "Playerbots.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTargeting.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <list>

// --- Naxxramas (map 533) -----------------------------------------------------
//
// AUTHORED FROM THE CORE DATA (instance_encounters, the world DB spawn rows,
// spell_target_position, instance_naxxramas.cpp) and Individual Progression's
// 40-man spawns; not yet validated live.
//
// The other encounters auto-derive from BossSpawnIndex. The one it drops is:
//
//   * THE FOUR HORSEMEN (DBC bit 8). The encounter is real, but its
//     instance_encounters credit is a CAST-SPELL (59450), not a kill, and
//     BossSpawnIndex only indexes ENCOUNTER_CREDIT_KILL_CREATURE rows (see the
//     MakeBossWithBit note in DungeonRosterBuilders.h). Without the row the clear
//     finishes Gothik (bit 7) and walks back to Patchwerk (bit 9), leaving the
//     Military Quarter unfinished. MakeBossWithBit puts the bit back. Completion
//     rides the encounter mask like any other boss: the core sets bit 8 when the
//     credit spell lands.
//
// ANCHOR: one horseman. Engaging any of them zone-pulls all four, so the ordinary
// boss row (raid muster, engage, pull) needs no event of its own. The 10/25-man
// spawns and IP's 40-man spawns are different creatures, hence two patches:
//
//   * NormalOnly (10N, 25N; raid difficulty 0/1): Baron Rivendare (30549).
//   * HeroicOnly (IP 40-man, raid difficulty 2 — map 533 has no difficulty 3):
//     Highlord Mograine (351037). On 40 a muster objective goes ahead of the row
//     (see "The Four Horsemen 40" below).
//
// ORDER: none needed. Bit 8 sorts between Gothik (7) and Patchwerk (9) on its own.
//
// --- Getting around: the wing portals and the Frostwyrm Lair -----------------
//
// Naxxramas is a hub with four wings. The zone-in lands the raid in the central
// hub, and each wing ends in a dead end. Two kinds of teleport join the route up:
//
//   * WING PORTALS. Killing a wing's last boss (Maexxna, Loatheb, Thaddius, the
//     Horsemen) activates a "Naxxramas Portal" at the end of that wing, which
//     casts 28444 and lands the user in the hub. Without it the clear walks the
//     whole wing back to reach the next one. One Conditional event per wing
//     teleports the raid from the portal to 28444's landing once the wing's last
//     boss is DONE and the leader is still near the portal. The proximity gate
//     keeps it from firing anywhere but at the end of that wing.
//
//   * FROSTWYRM LAIR. Sapphiron and Kel'Thuzad sit in a lair with no walkable
//     link to the rest of the map. at_naxxramas_hub_portal (areatrigger 4156, in
//     the hub) teleports a player there once all four wing bosses are DONE. The
//     event does the same for the raid: all four wing bosses DONE, Kel'Thuzad
//     not, leader in the hub. REPEATABLE so a wipe in the lair, which sends the
//     raid back to the zone-in beside the hub, re-arms it; the proximity gate
//     reads false the moment the raid has left the hub, so it cannot spin.
//
// DONE IS THE INSTANCE SCRIPT'S BOSS STATE, NOT THE ENCOUNTER MASK. The portals
// themselves (ActivateWingPortal) and at_naxxramas_hub_portal key off
// GetBossState(BOSS_*), and so do these conditions. The completion mask did not
// work: IP's 40-man encounters exist only as world-DB dungeonencounter_dbc rows
// (1001-1015, difficulty 2) credited to its own entries, and with the mask as
// the gate the first 40-man run killed Maexxna 50yd from her portal, the event
// never armed, and the raid walked back down the Arachnid Quarter. Boss state
// is the script's own record in both tiers. The BOSS_* ids below are the ones
// naxxramas.h gives both the core and IP scripts.
//
// Both use TeleportParty: the leader walks to the checkpoint (the portal, or the
// hub), the step waits out any fight there, then the whole raid is relocated.
//
// The portal positions are the core's 10/25-man gameobject spawns (spawn mask 3).
// IP's 40-man runs at difficulty 2 and is assumed to use the same rooms.
//
// --- Grobbulus -> Gluth: the Toxic Tunnel (40-man) ---------------------------
//
// Gluth's room has no walkable link to Grobbulus's. The navmesh route back
// runs through Patchwerk's hall and the Construct Quarter (live, after
// Grobbulus 40: 535 usable points, complete=false). Players take the ramp up
// from Grobbulus's floor to the upper walkway, walk the Toxic Tunnel (the
// pipe, seven 351072 "Toxic Tunnel" gas emitters on aura 28370, y -3264 to
// -3194) and drop 20yd off its mouth onto Gluth's floor.
//
// That is a travel OBJECTIVE sharing Gluth's DBC bit (11) as its order key, so
// it runs straight after Grobbulus (bit 10) and before Gluth. It is done when
// the script's BOSS_GLUTH slot reads DONE, so a re-entered instance with Gluth
// dead never walks the pipe. Its event is a PARTY-WIDE chain: every bot walks
// the ramp and the tunnel itself (on-mesh MoveTo legs, short enough that the
// path keeps to the dry walkway), glides 3yd out over the room (a RawPath, off
// the mesh) and jumps straight down. The followers are released together, not
// one behind the other (ReleaseTogether): both gathers below already stop the
// raid in front of the pipe and the drop, so single file to the tunnel only
// costs time. A 90s straggler window instead of 20s: the walk is ~300yd, and
// with the default a 40-man raid would mostly be teleported across.
//
// The raid GATHERS at the tunnel entrance and walks the pipe and drops as one
// body. Live 2026-11-28 without a gather: the leader landed while the followers
// were strung out from the ramp to the walkway, Gluth's aggro put all 40 in
// combat from 150 to 230yd away, and no follower took another step. A second
// run gathered on the lip only, and the lip is in the gas: the last emitter
// stands 7.6yd from it, so the leader waited there in combat. The entrance is
// 17yd short of the first emitter, where the archived transit staged too.
//
// It gathers on the LIP as well. A third run gathered at the entrance only:
// bots run at 7.0 to 9.1yd/s, so over the 119yd pipe the fastest reached the
// lip seconds ahead and dropped alone, and Gluth's fight (playerbots' Gluth
// actions, relevance 61) took the rest in the pipe. The second wait is only that
// spread, a few seconds in the gas, and then the raid drops in one tick.
//
// A follower released late (raised behind the raid, lifted to the leader by
// stranded recovery) starts on the walk leg it stands nearest to
// (ResumeAlongWalk), never past a gather the leader still holds. From step 0
// such a bot walks back down to Grobbulus's floor and up the ramp again, the
// likeliest reading of the bots seen walking back before the entrance gather
// (2026-11-30, no log of it survived).
//
// The legs are the archived 40/40 Gluth transit (retired working tree
// 2026-11-10, DcNaxx40GluthTransit), whose bots walked them under a dry-path
// filter; t/TestNaxxramasRouteProbe checks them against the 533 navmesh.
//
// --- Heigan -> Loatheb: the maggot tunnel (40-man) ---------------------------
//
// Heigan's exit door (181203) opens on a 150yd tunnel to Loatheb's door
// (181496). It holds Eye Stalks, which never move, and Diseased and Rotting
// Maggots (351033/351034) that respawn after 60s. The straight line from
// door to door loses the floor in the two turns, and the Advanced Pull, left
// on, dragged the packs back to camps behind the raid (archive 2026-11-15:
// one camp 117.5yd back).
//
// A travel OBJECTIVE on Loatheb's DBC bit (5), so it runs straight after
// Heigan (4), done when the script's BOSS_LOATHEB slot reads DONE. A started
// persistent objective stands the pull system down. The raid gathers inside
// Heigan's exit door and every bot walks the Detour centreline itself, as one
// RawPath polyline (a party-wide chain needs an off-mesh step), fighting what
// comes, to a camp 25yd short of Loatheb's door; Loatheb's own row and its
// muster take it from there. The points are the archived 40/40 transit
// (DcNaxx40LoathebTransit, cd5e0c2): 152.7yd over 31 dry polygons, its 617
// centreline samples dry on the VMAP. The archive run crossed with 17 maggots
// killed and no deaths. t/TestNaxxramasRouteProbe checks the legs.
//
// --- Thaddius 40: the opening on both platforms ------------------------------
//
// Thaddius 40 (IP boss_thaddius_40) starts NON_ATTACKABLE in his cage. The
// fight opens on his two adds, Stalagg (351001) and Feugen (351002), one on
// each raised platform ~80yd apart. Engaging either one engages Thaddius, and
// he zone-pulls both, so one tank on one add brings the other add too. Each add
// is chained to a Tesla Coil: past 28yd from its spawn the coil shocks the raid
// (4374 every 1.5s). If only one add dies, the other revives it after 5s. So
// the raid has to be split onto both platforms before anyone pulls, and both
// tanks pull at once. Live 2026-11-28 without this: the boss row walked the
// tank straight at Thaddius, who cannot be attacked, and it stood 9yd from him.
//
// An ENCOUNTER OPENER objective on Thaddius's DBC bit (12), ahead of his own
// row, runs a PARTY-WIDE chain split into SIDES. Side 0 is Stalagg's and gets
// the main tank, side 1 is Feugen's and gets the first assist tank, and the
// healers, ranged and melee alternate between them (DcChainSides). The chain:
// everyone to the camp past the door, a gather, each side up its own ramp to
// a wait spot out of the add's sight, a gather, then the two side tanks alone
// walk on to the pull spots 12yd from their adds. The adds aggro at ~23yd.
// The moment BOSS_THADDIUS reads IN_PROGRESS the chain ends for every bot and
// playerbots' Thaddius strategy has the fight. The opener is done while the
// slot reads IN_PROGRESS or DONE and is not latched, so a wipe, which puts the
// slot back to NOT_STARTED, makes it due again and the chain starts over.
//
// The points are the archived Thaddius opening (DC 2d12897, 2026-11-14), which
// split 19/20 bots with six healers a side and pulled both adds together on
// the first try. The camp and wait spots were checked for dry floor (VMAP) and
// navmesh links, and are 77yd+ and ~35yd out of sight of the adds.
//
// --- Gothik 40: the pull from the living side --------------------------------
//
// Gothik the Harvester 40 (IP boss_gothik_40, 351035) waits on a balcony at
// (2642.1,-3387.0,285.5), 18yd above the floor and passive (REACT_PASSIVE), so
// nothing pulls him by walking up. His enter gate (181124) is a DOOR_TYPE_ROOM
// door: it shuts while BOSS_GOTHIK reads IN_PROGRESS, and whoever is still in
// the corridor misses the fight. Without a row the boss row walked the tank at
// a spawn it cannot reach.
//
// An ENCOUNTER OPENER objective on Gothik's DBC bit (7), ahead of his own row,
// on the living-side floor under the balcony (y < -3360.78, the script's
// IN_LIVE_SIDE line). Its event is leader-only: the raid muster on that spot
// (everyone staged on the tank inside the room, topped off and rebuffed), then
// a RangedPull: the tank tags him from there, 24.5yd up, with its ranged
// weapon. It ends when BOSS_GOTHIK reads IN_PROGRESS or DONE, and like the
// Thaddius opening it is due again after a wipe resets the slot.
//
// The whole raid stays on the living side, as the earlier DC work did. With
// nobody on the dead side, his EVENT_CHECK_PLAYERS opens the inner gate at two
// minutes and the adds of both sides come to the raid.
//
// The shot point is the old raid-dev branch's (fix/naxx40-gothik-pull), not
// yet validated live.
//
// The shot also waits for every alive member inside his room's living side
// (x 2633.84-2750.49, y -3434 to -3360.78, z 264-275, the archived opener's
// box, DC 7660464): the muster can release with a ghost still walking back or a
// member rezzed at the gate, and the gate would shut them out. The muster step
// gets the full configurable budget, as the Horsemen's does.
//
// --- Razuvious 40: open with a Mind Controlled Understudy ---------------------
//
// Razuvious 40 (IP, 351036) hits far too hard for a player tank, and the
// playerbots Razuvious 40 tactic has two priests keep Understudies (351084)
// under Mind Control, taunting him in turns. A tank pull gives him the tank
// for the 3s cast and the walk into Mind Control range.
//
// An ENCOUNTER OPENER objective on his DBC bit (6), ahead of his row, at the
// archived opener's camp (DC 6928c30). Its event: the raid muster there; then
// the priest the playerbots roster picks first takes the nearest Understudy
// with Mind Control and sends it at him under Bone Barrier, so the fight
// starts on it; then a tank engage, reached only when no priest or no
// Understudy in reach made the opener impossible. It ends when BOSS_RAZUVIOUS
// reads IN_PROGRESS or DONE and is due again after a wipe. Not yet validated
// live in this form.
//
// --- The Four Horsemen 40: muster inside the gate, hold until DONE -----------
//
// Mograine's boss row alone walked the tank into the room and pulled from 28yd
// with the raid stacked behind it. Playerbots' Naxx 40 Horsemen tactic runs its
// own opening (rest, rebuff, corner staging, coordinated pull) and starts it
// only with the raid mustered inside the gate, at (2555.9,-2996.4,241.4).
//
// An objective on the Horsemen's DBC bit (8), ahead of Mograine's row, at that
// spot. Its event: the raid muster there, an engage step on Mograine (the
// playerbots opening holds it back until its own pull is done), then hold on
// the spot until BOSS_HORSEMAN reads DONE, rewinding when it reads NOT_STARTED
// or FAIL after a wipe. Done only on DONE, so DC stays out of the fight.
//
// Ported from the old raid-dev branch (fix/naxx40-four-horsemen-objective,
// 7c94517 + 716fef8), the pairing of the playerbots tactic's live clears.
//
// --- Kel'Thuzad 40: muster inside the gate, then engage ----------------------
//
// His boss row walked the tank through the gate and on at him, and the raid
// muster only ran once the tank stood at the boss. Live 2026-11-30 14:21:36 the
// encounter started with the tank 91yd from him and the muster ran 5s later, in
// combat. His gate (181228) is a DOOR_TYPE_ROOM door: it shuts while
// BOSS_KELTHUZAD reads IN_PROGRESS, so whoever is still behind it misses the fight.
//
// An ENCOUNTER OPENER objective on his DBC bit (14), ahead of his row, on the
// walkway 11yd past the gate and 100yd from him (he aggroes at 50yd, IP
// boss_kelthuzad_40 MoveInLineOfSight). Its event: the raid muster there, then
// the tank engages him with the raid behind it. It ends when BOSS_KELTHUZAD reads
// IN_PROGRESS or DONE and is due again after a wipe, like the Gothik pull. The
// spot lies on the archived opening's surveyed leg from the gate (ef596f6,
// 66f729d), not yet validated live.

namespace
{
    constexpr uint32 kMapId = 533;

    constexpr uint32 kFourHorsemenBit = 8;

    constexpr uint32 kBaronRivendare   = 30549;   // 10/25-man horseman
    constexpr uint32 kHighlordMograine = 351037;  // Individual Progression 40-man horseman

    // Wing-end bosses (panel placement), per tier: the 10/25-man entries, and
    // Individual Progression's 40-man copies the difficulty-2 roster carries.
    constexpr uint32 kMaexxna    = 15952;
    constexpr uint32 kLoatheb    = 16011;
    constexpr uint32 kThaddius   = 15928;
    constexpr uint32 kMaexxna40  = 351006;
    constexpr uint32 kLoatheb40  = 351020;
    constexpr uint32 kThaddius40 = 351000;

    // The instance script's boss-state slots (naxxramas.h BOSS_*, identical in
    // the core and IP scripts) — a different index space from the DBC bits.
    constexpr uint32 kBossLoatheb   = 5;   // BOSS_LOATHEB
    constexpr uint32 kBossMaexxna   = 8;   // BOSS_MAEXXNA
    constexpr uint32 kBossThaddius  = 9;   // BOSS_THADDIUS
    constexpr uint32 kBossHorsemen  = 12;  // BOSS_HORSEMAN
    constexpr uint32 kBossKelThuzad = 14;  // BOSS_KELTHUZAD

    // Hub landing: spell_target_position of 28444, the wing portals' teleport.
    constexpr float kHubX = 3005.51f, kHubY = -3434.64f, kHubZ = 304.195f;
    // Frostwyrm Lair landing: spell_target_position of 72617 (SapphironTeleportPos).
    constexpr float kLairX = 3498.3f, kLairY = -5349.49f, kLairZ = 144.968f;

    struct WingPortal
    {
        float x, y, z;
    };

    // "Naxxramas Portal" gameobject spawns at the end of each wing.
    constexpr WingPortal kMaexxnaPortal  = {3465.16f, -3940.45f, 308.788f};  // 181575
    constexpr WingPortal kLoathebPortal  = {2909.0f, -4025.02f, 273.475f};   // 181577
    constexpr WingPortal kThaddiusPortal = {3539.02f, -2936.82f, 302.476f};  // 181576
    constexpr WingPortal kHorsemenPortal = {2493.02f, -2921.78f, 241.193f};  // 181578

    // How close the leader must be to a wing portal for its event to arm. Each
    // wing boss dies within ~50yd of its portal (Maexxna's web, the Horsemen's
    // corners), and nothing else on the route comes this close to a wing's end.
    constexpr float kPortalArmRange = 80.0f;
    // The checkpoint reach. Maexxna's portal hangs ~9yd above her floor.
    constexpr float kPortalReach = 15.0f;

    // The four zone-in points (areatrigger_teleport 5191-5194) ring the hub
    // landing ~14yd out and 10yd below it, so both ranges take them in.
    constexpr float kHubArmRange = 30.0f;
    constexpr float kHubReach    = 20.0f;

    // 1-4 and 6 are the 10/25-man events; 5 and 7-10 their IP 40-man copies.
    constexpr uint32 kEventMaexxnaPortal    = 1;
    constexpr uint32 kEventLoathebPortal    = 2;
    constexpr uint32 kEventThaddiusPortal   = 3;
    constexpr uint32 kEventHorsemenPortal   = 4;
    constexpr uint32 kEventHorsemenPortal40 = 5;
    constexpr uint32 kEventFrostwyrmLair    = 6;
    constexpr uint32 kEventMaexxnaPortal40  = 7;
    constexpr uint32 kEventLoathebPortal40  = 8;
    constexpr uint32 kEventThaddiusPortal40 = 9;
    constexpr uint32 kEventFrostwyrmLair40  = 10;
    constexpr uint32 kEventToxicTunnel40    = 11;  // 40-man only

    // --- the Toxic Tunnel ----------------------------------------------------
    constexpr uint32 kGluthBit  = 11;  // DBC bit; Grobbulus is 10
    constexpr uint32 kBossGluth = 2;   // BOSS_GLUTH
    constexpr uint32 kToxicTunnelObjective = 0;  // OBJ(0)

    // On Grobbulus's floor beside the ramp: the objective anchor and where every
    // bot's chain starts.
    constexpr float kTunnelStartX = 3247.7253f, kTunnelStartY = -3306.819f, kTunnelStartZ = 292.59506f;

    // The walk, in order: up the ramp (to z 312), along the upper walkway round
    // the pipe, to the tunnel mouth over Gluth's room. The two points at the
    // ramp's head and the two at the tunnel entrance are where the walkway turns.
    G3D::Vector3 const kTunnelWalk[] = {
        {3221.333f, -3349.333f, 296.84147f},    // the foot of the ramp
        {3216.8f, -3374.4f, 310.75584f},        // the head of the ramp
        {3215.733f, -3374.667f, 312.08761f},    // onto the walkway
        {3194.933f, -3312.267f, 320.31727f},
        {3173.867f, -3295.2f, 320.26614f},      // round the pipe
        {3168.2822f, -3277.4412f, 318.763f},    // the tunnel entrance
        {3168.2822f, -3273.4412f, 318.6679f},
        {3252.5935f, -3189.0203f, 317.9101f},   // the tunnel mouth (the lip)
    };
    // kTunnelWalk[kTunnelEntranceIndex] is the tunnel entrance, where the raid gathers.
    constexpr size_t kTunnelEntranceIndex = 5;
    // 3yd out over the room, a yard above the lip, so the glide clears its edge.
    G3D::Vector3 const kOverGluthRoom{3254.6836f, -3186.8682f, 319.0f};
    // Gluth's floor straight below it; Gluth stands 41yd away.
    constexpr float kGluthLandingX = 3254.6836f, kGluthLandingY = -3186.8682f, kGluthLandingZ = 297.8f;

    // --- the Thaddius 40 opening ---------------------------------------------
    constexpr uint32 kEventThaddiusOpening40 = 12;  // 40-man only
    constexpr uint32 kThaddiusBit = 12;              // DBC bit; Gluth is 11
    constexpr uint32 kThaddiusOpeningObjective = 1;  // OBJ(1)

    // Past the door from Gluth's room (181121), before the fork to the ramps.
    constexpr float kThaddiusCampX = 3433.0f, kThaddiusCampY = -3005.0f, kThaddiusCampZ = 295.613f;
    // Side 0 = Stalagg (spawn 3450.45,-2931.42), side 1 = Feugen (3508.14,-2988.65).
    // The wait spots, ~35yd from the adds and out of their sight...
    G3D::Vector3 const kThaddiusSideHolds[] = {
        {3428.340f, -2958.770f, 309.298f},
        {3480.736f, -3011.429f, 309.241f},
    };
    // ...and the tanks' pull spots, 12yd from them.
    G3D::Vector3 const kThaddiusSidePulls[] = {
        {3442.920f, -2940.690f, 312.021f},
        {3498.890f, -2996.340f, 312.021f},
    };

    // --- the Gothik 40 pull --------------------------------------------------
    constexpr uint32 kEventGothikPull40 = 13;  // 40-man only
    constexpr uint32 kGothikBit = 7;            // DBC bit; Razuvious is 6
    constexpr uint32 kBossGothik = 11;          // BOSS_GOTHIK
    constexpr uint32 kGothikPullObjective = 2;  // OBJ(2)
    constexpr uint32 kGothik40 = 351035;

    // The living-side floor under the balcony, 24.5yd from Gothik.
    constexpr float kGothikPullX = 2659.0f, kGothikPullY = -3387.0f, kGothikPullZ = 267.685f;
    // His sealed room's living side, south of the IN_LIVE_SIDE line: the box the
    // archived opener (DC 7660464) held the shot on until the whole raid stood in it.
    G3D::Vector3 const kGothikRoomMin{2633.84f, -3434.0f, 264.0f};
    G3D::Vector3 const kGothikRoomMax{2750.49f, -3360.78f, 275.0f};

    // --- the Four Horsemen 40 muster -----------------------------------------
    constexpr uint32 kEventHorsemenMuster40 = 14;  // 40-man only
    constexpr uint32 kHorsemenMusterObjective = 3;  // OBJ(3)
    // Inside the gate, where the playerbots Horsemen opening starts.
    constexpr float kHorsemenMusterX = 2555.9f, kHorsemenMusterY = -2996.4f, kHorsemenMusterZ = 241.4f;

    // --- the Kel'Thuzad 40 muster --------------------------------------------
    constexpr uint32 kEventKelThuzadMuster40 = 15;  // 40-man only
    constexpr uint32 kKelThuzadBit = 14;              // DBC bit; Sapphiron is 13
    constexpr uint32 kKelThuzadMusterObjective = 4;   // OBJ(4)
    constexpr uint32 kKelThuzad40 = 351019;
    // On the walkway from the gate (3637.4,-5090.35), 100yd from his spawn (3746.41,-5113.35).
    constexpr float kKelThuzadMusterX = 3648.0f, kKelThuzadMusterY = -5092.6f, kKelThuzadMusterZ = 143.18f;
    // The engage search reaches him from the muster spot.
    constexpr float kKelThuzadSearchRadius = 120.0f;

    // --- the Heigan -> Loatheb maggot tunnel -----------------------------------
    constexpr uint32 kEventMaggotTunnel40 = 16;      // 40-man only
    constexpr uint32 kLoathebBit = 5;                 // DBC bit; Heigan is 4
    constexpr uint32 kMaggotTunnelObjective = 5;      // OBJ(5)

    // Inside Heigan's exit door: the objective anchor and the gather.
    constexpr float kMaggotTunnelStartX = 2769.389f, kMaggotTunnelStartY = -3744.7686f,
                    kMaggotTunnelStartZ = 273.6191f;

    // The Detour centreline through the two turns, to the camp 25yd short of Loatheb's door.
    G3D::Vector3 const kMaggotTunnelWalk[] = {
        {2792.267f, -3748.533f, 273.691f},
        {2823.733f, -3756.0f, 273.691f},
        {2849.067f, -3780.267f, 273.691f},
        {2909.766f, -3793.4153f, 273.58624f},  // the camp
    };

    // The walk as one RawPath: from the gather, through the centreline points, cut into pieces no longer than
    // 12yd (an off-mesh chain's spacing bound). Each leg routes straight on the dry mesh, so the pieces stay on it.
    std::vector<G3D::Vector3> MaggotTunnelPolyline()
    {
        constexpr float kMaxSpacing = 12.0f;
        std::vector<G3D::Vector3> out{{kMaggotTunnelStartX, kMaggotTunnelStartY, kMaggotTunnelStartZ}};
        for (G3D::Vector3 const& next : kMaggotTunnelWalk)
        {
            G3D::Vector3 const from = out.back();
            int const pieces = std::max(1, static_cast<int>(std::ceil((next - from).length() / kMaxSpacing)));
            for (int i = 1; i <= pieces; ++i)
                out.push_back(from + (next - from) * (static_cast<float>(i) / pieces));
        }
        return out;
    }

    // --- the Toxic Tunnel start: wait out Grobbulus's leftovers ----------------
    constexpr uint32 kHookGrobbulusFloorClear40 = 68;

    // Leader-run before the tunnel chain begins. The raid leaves Grobbulus's floor
    // only once no bot there carries a Mutating Injection (it bursts into a cloud
    // where the bot stands) and none is in, or walking into, a Poison Cloud: the
    // chain replaces every bot's spline, so a bot released mid-escape would stop
    // in the gas. The playerbots Grobbulus 40 tactic walks them out meanwhile.
    // Both clear on their own: an injection lasts 10s, a cloud about 75s.
    ObjectiveArriveResult WaitGrobbulusFloorClear40(Player* leader, AiObjectContext* context,
                                                    DungeonBossInfo const& /*info*/)
    {
        Group* group = leader->GetGroup();
        if (!group)
            return ObjectiveArriveResult::Done;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsAlive() || !member->IsInMap(leader) || !leader->InSamePhase(member) ||
                !GET_PLAYERBOT_AI(member) || !Grobbulus40::OnRoomFloor(member))
                continue;
            std::vector<Grobbulus40::Cloud> const* clouds = Grobbulus40::ObserveClouds(member);
            if (member->HasAura(Grobbulus40::SpellMutatingInjection) ||
                (clouds && Grobbulus40::NeedsEscape(member, *clouds)))
            {
                DcActionShared::SetPhase(context, "waiting out Grobbulus's clouds");
                return ObjectiveArriveResult::Running;
            }
        }
        return ObjectiveArriveResult::Done;
    }

    // --- the Razuvious 40 opener -----------------------------------------------
    constexpr uint32 kEventRazuviousOpener40 = 17;    // 40-man only
    constexpr uint32 kRazuviousBit = 6;               // DBC bit; Gothik is 7
    constexpr uint32 kBossRazuvious = 10;             // BOSS_RAZUVIOUS
    constexpr uint32 kRazuviousOpenerObjective = 6;   // OBJ(6)
    constexpr uint32 kHookRazuviousOpener40 = 67;
    constexpr uint32 kRazuvious40 = 351036;
    constexpr uint32 kUnderstudy40 = 351084;
    constexpr uint32 kMindControl = 605;
    constexpr uint32 kBoneBarrier = 29061;
    constexpr uint32 kBoneBarrierCooldownMs = 30000;
    // Mind Control reaches 20yd; the bounding radii are left as margin.
    constexpr float kMindControlRange = 20.0f;
    constexpr float kRazuviousSearchRadius = 80.0f;

    // The archived opener's camp (DC 6928c30): out of aggro, with the nearest
    // Understudy inside Mind Control range of the priest beside the tank.
    constexpr float kRazuviousCampX = 2801.0f, kRazuviousCampY = -3104.0f, kRazuviousCampZ = 268.012f;

    // The priest who opens: the first of the two playerbots Razuvious 40 roster
    // (Razuvious40::MindControlRoster) — a non-healer priest first, else the last
    // healer in group order — so its in-fight rotation keeps this Understudy.
    Player* RazuviousOpenerPriest(Player* tank)
    {
        Group* group = tank->GetGroup();
        if (!group)
            return nullptr;
        Player* lastHealer = nullptr;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member->getClass() != CLASS_PRIEST || !member->IsAlive() || !member->IsInMap(tank) ||
                !GET_PLAYERBOT_AI(member) || !member->HasSpell(kMindControl))
                continue;
            if (!PlayerbotAI::IsHeal(member))
                return member;
            lastHealer = member;
        }
        return lastHealer;
    }

    // Leader-run, after the raid muster at the camp. The priest takes the
    // nearest Understudy with Mind Control, then sends it at Razuvious under
    // Bone Barrier; the fight starts on the Understudy, not on the tank, and
    // the playerbots Razuvious 40 tactic takes over. Without a priest, or with
    // no Understudy in its reach, Done: the tank's engage step pulls instead.
    ObjectiveArriveResult OpenRazuvious40(Player* tank, AiObjectContext* /*context*/,
                                          DungeonBossInfo const& /*info*/)
    {
        InstanceScript* inst = DcTargeting::GetInstanceScript(tank);
        if (!inst)
            return ObjectiveArriveResult::Done;
        EncounterState const state = inst->GetBossState(kBossRazuvious);
        if (state == IN_PROGRESS || state == DONE)
            return ObjectiveArriveResult::Done;
        Creature* boss = tank->FindNearestCreature(kRazuvious40, kRazuviousSearchRadius, /*alive*/ true);
        if (!boss)
            return ObjectiveArriveResult::Done;
        if (DcCombatFlag::AnyPartyEngagement(tank) || DcRezRecovery::IsPending(tank))
            return ObjectiveArriveResult::Running;

        Player* priest = RazuviousOpenerPriest(tank);
        PlayerbotAI* priestAI = priest ? GET_PLAYERBOT_AI(priest) : nullptr;
        if (!priestAI)
        {
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] Razuvious 40 opener: no priest with Mind Control, "
                     "the tank pulls", tank->GetName());
            return ObjectiveArriveResult::Done;
        }

        Unit* charm = priest->GetCharm();
        if (charm && charm->GetEntry() == kUnderstudy40 && charm->IsAlive())
        {
            if (!charm->HasAura(kBoneBarrier) && !charm->HasSpellCooldown(kBoneBarrier))
            {
                charm->CastSpell(charm, kBoneBarrier, true);
                charm->AddSpellCooldown(kBoneBarrier, 0, kBoneBarrierCooldownMs);
            }
            if (charm->GetVictim() != boss)
            {
                charm->Attack(boss, true);
                charm->GetMotionMaster()->MoveChase(boss);
                LOG_INFO("playerbots.dungeonclear", "[DC:{}] Razuvious 40 opener: {} sends its Understudy in",
                         tank->GetName(), priest->GetName());
            }
            return ObjectiveArriveResult::Running;
        }

        // Keep the priest still: moving breaks the channel.
        DcMovement::StopBot(priest, DcMovement::Stop::Hold);
        if (priest->IsNonMeleeSpellCast(false))
            return ObjectiveArriveResult::Running;

        Creature* understudy = nullptr;
        std::list<Creature*> studies;
        priest->GetCreatureListWithEntryInGrid(studies, kUnderstudy40, kRazuviousSearchRadius);
        for (Creature* study : studies)
        {
            if (study->IsAlive() && !study->IsCharmed() && !study->IsInCombat() &&
                (!understudy || priest->GetExactDist(study) < priest->GetExactDist(understudy)))
                understudy = study;
        }
        if (!understudy || !priest->IsWithinDistInMap(understudy, kMindControlRange) ||
            !priest->IsWithinLOSInMap(understudy))
        {
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] Razuvious 40 opener: no Understudy within {}'s reach, "
                     "the tank pulls", tank->GetName(), priest->GetName());
            return ObjectiveArriveResult::Done;
        }

        priest->SetSelection(understudy->GetGUID());
        DcActionShared::DcFaceIfNeeded(priest, understudy);
        if (priestAI->CastSpell(kMindControl, understudy))
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] Razuvious 40 opener: {} casts Mind Control at {:.1f}yd",
                     tank->GetName(), priest->GetName(), priest->GetExactDist(understudy));
        return ObjectiveArriveResult::Running;
    }

    bool BossDone(InstanceScript* inst, uint32 bossId)
    {
        return inst->GetBossState(bossId) == DONE;
    }

    EventCondition WingPortalDue(uint32 bossId, WingPortal portal)
    {
        return [bossId, portal](Player* bot, AiObjectContext* /*context*/)
        {
            InstanceScript* inst = DcTargeting::GetInstanceScript(bot);
            return inst && BossDone(inst, bossId) &&
                   bot->GetDistance(portal.x, portal.y, portal.z) <= kPortalArmRange;
        };
    }

    bool FrostwyrmLairDue(Player* bot, AiObjectContext* /*context*/)
    {
        InstanceScript* inst = DcTargeting::GetInstanceScript(bot);
        return inst && BossDone(inst, kBossMaexxna) && BossDone(inst, kBossLoatheb) &&
               BossDone(inst, kBossThaddius) && BossDone(inst, kBossHorsemen) &&
               !BossDone(inst, kBossKelThuzad) &&
               bot->GetDistance(kHubX, kHubY, kHubZ) <= kHubArmRange;
    }

    DungeonEvent WingPortalEvent(uint32 id, char const* name, uint32 bossId, WingPortal portal,
                                 uint32 wingBoss)
    {
        return EventBuilder(kMapId, id, name)
            .Conditional(WingPortalDue(bossId, portal))
            .PanelAfterBoss(wingBoss)
            .TeleportParty(portal.x, portal.y, portal.z, kHubX, kHubY, kHubZ, kPortalReach)
            .Build();
    }

    // Every event twice, once per tier. The `dc bosses` panel lists an event
    // after its panel boss and HIDES it when that boss is missing from the
    // roster, and the two tiers' rosters carry different entries (Maexxna is
    // 15952 at 10/25; at difficulty 2 BossSpawnIndex builds from IP's
    // dungeonencounter_dbc rows, whose credit is 351006). So the 10/25-man copy is
    // NormalOnly and anchored on the core entry, the 40-man copy HeroicOnly
    // (raid difficulty 2) and anchored on IP's.
    void PushPerTier(std::vector<DungeonEvent>& out, DungeonEvent ev, uint32 id40, uint32 panelBoss40)
    {
        DungeonEvent forty = ev;
        ev.gate = DcDifficultyGate::NormalOnly;
        out.push_back(std::move(ev));

        forty.id = id40;
        forty.gate = DcDifficultyGate::HeroicOnly;
        forty.panelSortAfterBossEntry = panelBoss40;
        out.push_back(std::move(forty));
    }
}

void RegisterNaxxramasEvents(std::vector<DungeonEvent>& out)
{
    PushPerTier(out, WingPortalEvent(kEventMaexxnaPortal, "Take the Arachnid Quarter portal",
                                     kBossMaexxna, kMaexxnaPortal, kMaexxna),
                kEventMaexxnaPortal40, kMaexxna40);
    PushPerTier(out, WingPortalEvent(kEventLoathebPortal, "Take the Plague Quarter portal",
                                     kBossLoatheb, kLoathebPortal, kLoatheb),
                kEventLoathebPortal40, kLoatheb40);
    PushPerTier(out, WingPortalEvent(kEventThaddiusPortal, "Take the Construct Quarter portal",
                                     kBossThaddius, kThaddiusPortal, kThaddius),
                kEventThaddiusPortal40, kThaddius40);
    PushPerTier(out, WingPortalEvent(kEventHorsemenPortal, "Take the Military Quarter portal",
                                     kBossHorsemen, kHorsemenPortal, kBaronRivendare),
                kEventHorsemenPortal40, kHighlordMograine);

    // Listed after Thaddius (DBC bit 12), i.e. just before Sapphiron (13), whichever
    // wing the raid finishes last.
    PushPerTier(out, EventBuilder(kMapId, kEventFrostwyrmLair, "Enter the Frostwyrm Lair")
                         .Conditional(&FrostwyrmLairDue)
                         .Repeatable()
                         .PanelAfterBoss(kThaddius)
                         .TeleportParty(kHubX, kHubY, kHubZ, kLairX, kLairY, kLairZ, kHubReach)
                         .Build(),
                kEventFrostwyrmLair40, kThaddius40);

    // 40-man only: the 10/25-man rooms are the same, but only the 40-man legs
    // have been walked.
    EventBuilder tunnel(kMapId, kEventToxicTunnel40, "Take the Toxic Tunnel to Gluth");
    tunnel.Anchored(kGluthBit)
        .Persistent()
        .PartyWide()
        .HeroicOnly()
        .ReleaseTogether()
        .ResumeAlongWalk()
        .StragglerWindow(90000)
        .Custom(kHookGrobbulusFloorClear40)
        .MoveTo(kTunnelStartX, kTunnelStartY, kTunnelStartZ, /*radius*/ 3.0f);
    for (size_t i = 0; i < std::size(kTunnelWalk); ++i)
    {
        // Everyone waits at the tunnel entrance, out of the gas, and goes on
        // together: Gluth's aggro reaches the whole raid the moment the first
        // bot lands.
        if (i == kTunnelEntranceIndex + 1)
            tunnel.Gather();
        tunnel.MoveTo(kTunnelWalk[i].x, kTunnelWalk[i].y, kTunnelWalk[i].z, /*radius*/ 1.5f);
    }
    // ...and again on the lip, for the spread the pipe opened by run speed.
    out.push_back(tunnel.Gather()
                      .RawPath({kOverGluthRoom}, /*arriveRadius*/ 0.5f)
                      .Jump(kGluthLandingX, kGluthLandingY, kGluthLandingZ, /*radius*/ 2.0f)
                      .Build());

    // The Thaddius 40 opening: camp, gather, each side to its wait spot,
    // gather, the side tanks to their pull spots. Over when the encounter starts.
    out.push_back(EventBuilder(kMapId, kEventThaddiusOpening40, "Split the raid for Thaddius")
                      .Anchored(kThaddiusBit)
                      .Persistent()
                      .PartyWide()
                      .HeroicOnly()
                      .ReleaseTogether()
                      .StragglerWindow(60000)
                      .EndsWhenBossState(kBossThaddius, DcBossStateBit(IN_PROGRESS) | DcBossStateBit(DONE))
                      .MoveTo(kThaddiusCampX, kThaddiusCampY, kThaddiusCampZ, /*radius*/ 4.0f)
                      .Gather()
                      .MoveToSides({std::begin(kThaddiusSideHolds), std::end(kThaddiusSideHolds)}, /*radius*/ 3.0f)
                      .Gather()
                      .MoveToSides({std::begin(kThaddiusSidePulls), std::end(kThaddiusSidePulls)}, /*radius*/ 2.0f)
                      .SideTanksOnly()
                      .Build());

    // The Gothik 40 pull: muster on the living-side floor, then the tank shoots
    // him off the balcony once the whole raid is inside his room (the gate shuts
    // on the pull). The muster gets the full configurable budget, like the
    // Horsemen's. Over when the encounter starts.
    out.push_back(EventBuilder(kMapId, kEventGothikPull40, "Pull Gothik from the living side")
                      .Anchored(kGothikBit)
                      .Persistent()
                      .HeroicOnly()
                      .EndsWhenBossState(kBossGothik, DcBossStateBit(IN_PROGRESS) | DcBossStateBit(DONE))
                      .Custom(DC_HOOK_RAID_MUSTER)
                      .Timeout(1260000)
                      .RangedPull(kGothik40, /*searchRadius*/ 40.0f)
                      .WhenPartyInside(kGothikRoomMin, kGothikRoomMax)
                      .Timeout(300000)
                      .Build());

    // The Razuvious 40 opener: muster at the camp, a priest takes an Understudy
    // and opens the fight with it; the tank's engage only when that cannot be
    // done. Over when the encounter starts.
    out.push_back(EventBuilder(kMapId, kEventRazuviousOpener40, "Open Razuvious with a Mind Control")
                      .Anchored(kRazuviousBit)
                      .Persistent()
                      .HeroicOnly()
                      .EndsWhenBossState(kBossRazuvious, DcBossStateBit(IN_PROGRESS) | DcBossStateBit(DONE))
                      .Custom(DC_HOOK_RAID_MUSTER)
                      .Timeout(1260000)
                      .Custom(kHookRazuviousOpener40)
                      .Timeout(60000)
                      .KillCreatureEngage(kRazuvious40, 1, kRazuviousSearchRadius)
                      .Timeout(120000)
                      .Build());

    // The Four Horsemen 40: muster inside the gate, let the playerbots opening
    // pull, hold there until the encounter is DONE.
    out.push_back(EventBuilder(kMapId, kEventHorsemenMuster40, "Muster for the Four Horsemen")
                      .Anchored(kFourHorsemenBit)
                      .Persistent()
                      .HeroicOnly()
                      .Custom(DC_HOOK_RAID_MUSTER)
                      .Timeout(1260000)
                      .KillCreatureEngage(kHighlordMograine, 1, /*searchRadius*/ 80.0f)
                      .MoveToHoldUntilBossState(kHorsemenMusterX, kHorsemenMusterY, kHorsemenMusterZ,
                                                /*radius*/ 5.0f, kBossHorsemen, DcBossStateBit(DONE))
                      .RestartOnBossState(DcBossStateBit(NOT_STARTED) | DcBossStateBit(FAIL))
                      .Timeout(900000)
                      .Build());

    // Kel'Thuzad 40: muster inside the gate, out of his reach, then engage him.
    // Over when the encounter starts.
    out.push_back(EventBuilder(kMapId, kEventKelThuzadMuster40, "Muster for Kel'Thuzad")
                      .Anchored(kKelThuzadBit)
                      .Persistent()
                      .HeroicOnly()
                      .EndsWhenBossState(kBossKelThuzad, DcBossStateBit(IN_PROGRESS) | DcBossStateBit(DONE))
                      .Custom(DC_HOOK_RAID_MUSTER)
                      .Timeout(240000)
                      .KillCreatureEngage(kKelThuzad40, 1, kKelThuzadSearchRadius)
                      .Timeout(120000)
                      .Build());

    // The maggot tunnel: gather inside Heigan's exit door, then every bot walks
    // the centreline to the camp as one polyline, driven verbatim so pathing
    // never cuts a turn through the slime. 40-man only: only its legs have been
    // walked.
    out.push_back(EventBuilder(kMapId, kEventMaggotTunnel40, "Cross the maggot tunnel to Loatheb")
                      .Anchored(kLoathebBit)
                      .Persistent()
                      .PartyWide()
                      .HeroicOnly()
                      .ReleaseTogether()
                      .StragglerWindow(60000)
                      .MoveTo(kMaggotTunnelStartX, kMaggotTunnelStartY, kMaggotTunnelStartZ, /*radius*/ 3.0f)
                      .Gather()
                      .RawPath(MaggotTunnelPolyline(), /*arriveRadius*/ 2.0f)
                      .Build());
}

void RegisterNaxxramasRoster(std::vector<BossRosterPatch>& t)
{
    using namespace DcRoster;

    // 10N/25N: Baron Rivendare's spawn (creature guid 130963).
    BossRosterPatch normal;
    normal.mapId = kMapId;
    normal.gate = DcDifficultyGate::NormalOnly;
    normal.add.push_back(MakeBossWithBit(kBaronRivendare, kMapId, "The Four Horsemen",
                                         2524.32f, -2951.28f, 245.633f, kFourHorsemenBit));
    t.push_back(std::move(normal));

    // IP 40-man: Highlord Mograine's spawn.
    BossRosterPatch forty;
    forty.mapId = kMapId;
    forty.gate = DcDifficultyGate::HeroicOnly;
    forty.add.push_back(MakeBossWithBit(kHighlordMograine, kMapId, "The Four Horsemen",
                                        2519.95f, -2947.47f, 245.64f, kFourHorsemenBit));
    DungeonBossInfo tunnel = MakeObjective(OBJ(kToxicTunnelObjective), kGluthBit, kMapId,
                                           "Take the Toxic Tunnel to Gluth", kTunnelStartX, kTunnelStartY,
                                           kTunnelStartZ, /*arriveRadius*/ 4.0f, /*gateEntry*/ 0, /*hook*/ 0,
                                           kEventToxicTunnel40);
    tunnel.doneBossStateIndex = kBossGluth;
    forty.add.push_back(std::move(tunnel));
    DungeonBossInfo opening = MakeObjective(OBJ(kThaddiusOpeningObjective), kThaddiusBit, kMapId,
                                            "Split the raid for Thaddius", kThaddiusCampX, kThaddiusCampY,
                                            kThaddiusCampZ, /*arriveRadius*/ 6.0f, /*gateEntry*/ 0, /*hook*/ 0,
                                            kEventThaddiusOpening40);
    opening.doneBossStateIndex = kBossThaddius;
    opening.opensEncounter = true;
    forty.add.push_back(std::move(opening));
    DungeonBossInfo gothik = MakeObjective(OBJ(kGothikPullObjective), kGothikBit, kMapId,
                                           "Pull Gothik from the living side", kGothikPullX, kGothikPullY,
                                           kGothikPullZ, /*arriveRadius*/ 2.0f, /*gateEntry*/ 0, /*hook*/ 0,
                                           kEventGothikPull40);
    gothik.doneBossStateIndex = kBossGothik;
    gothik.opensEncounter = true;
    forty.add.push_back(std::move(gothik));
    DungeonBossInfo horsemen = MakeObjective(OBJ(kHorsemenMusterObjective), kFourHorsemenBit, kMapId,
                                             "Muster for the Four Horsemen", kHorsemenMusterX, kHorsemenMusterY,
                                             kHorsemenMusterZ, /*arriveRadius*/ 5.0f, /*gateEntry*/ 0, /*hook*/ 0,
                                             kEventHorsemenMuster40);
    horsemen.doneBossStateIndex = kBossHorsemen;
    forty.add.push_back(std::move(horsemen));
    DungeonBossInfo kelThuzad = MakeObjective(OBJ(kKelThuzadMusterObjective), kKelThuzadBit, kMapId,
                                              "Muster for Kel'Thuzad", kKelThuzadMusterX, kKelThuzadMusterY,
                                              kKelThuzadMusterZ, /*arriveRadius*/ 3.0f, /*gateEntry*/ 0, /*hook*/ 0,
                                              kEventKelThuzadMuster40);
    kelThuzad.doneBossStateIndex = kBossKelThuzad;
    kelThuzad.opensEncounter = true;
    forty.add.push_back(std::move(kelThuzad));
    DungeonBossInfo maggots = MakeObjective(OBJ(kMaggotTunnelObjective), kLoathebBit, kMapId,
                                            "Cross the maggot tunnel to Loatheb", kMaggotTunnelStartX,
                                            kMaggotTunnelStartY, kMaggotTunnelStartZ, /*arriveRadius*/ 4.0f,
                                            /*gateEntry*/ 0, /*hook*/ 0, kEventMaggotTunnel40);
    maggots.doneBossStateIndex = kBossLoatheb;
    forty.add.push_back(std::move(maggots));
    DungeonBossInfo razuvious = MakeObjective(OBJ(kRazuviousOpenerObjective), kRazuviousBit, kMapId,
                                              "Open Razuvious with a Mind Control", kRazuviousCampX,
                                              kRazuviousCampY, kRazuviousCampZ, /*arriveRadius*/ 2.0f,
                                              /*gateEntry*/ 0, /*hook*/ 0, kEventRazuviousOpener40);
    razuvious.doneBossStateIndex = kBossRazuvious;
    razuvious.opensEncounter = true;
    forty.add.push_back(std::move(razuvious));
    t.push_back(std::move(forty));
}

void RegisterNaxxramasHooks(ObjectiveHookRegistry::HookTable& out)
{
    ObjectiveHookRegistry::AddHook(out, kHookRazuviousOpener40, &OpenRazuvious40);
    ObjectiveHookRegistry::AddHook(out, kHookGrobbulusFloorClear40, &WaitGrobbulusFloorClear40);
}
