/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCDEATHLOG_H
#define _PLAYERBOT_DCDEATHLOG_H

#include "Define.h"

class SpellInfo;
class Unit;

// "Who died, to what?" — written by the server, for every player in a Naxx 40 run.
//
// Until now the only source for a death and its cause was the human's client
// WoWCombatLog, which sees only what happens near the player and stops whenever
// /combatlog is off (a relog turns it off). On 2026-12-01 that hid a whole
// Sapphiron attempt and every Kel'Thuzad attempt. This writes one line per player
// death to DungeonClear.log (logger playerbots.dungeonclear.deaths):
//
//     death: Resguardo (bot) at (3005.1, -3434.2, 293.9) | killer: Instructor Razuvious
//     (entry 351083) | last hits (6s): -0.0s Mana Burn by Instructor Razuvious 4876
//     (overkill 812); -2.1s Melee by ...
//
// How the cause is attributed: the core's damage-modifier hooks
// (ModifySpellDamageTaken / ModifyMeleeDamage / ModifyPeriodicDamageAurasTick) run
// while a hit is calculated and name the spell; OnDamage (Unit::DealDamage) runs
// with the final post-absorb amount and the victim's health not yet reduced. The
// spell noted by the first is joined to the amount of the second when both come
// from the same attacker in the same tick; otherwise the hit is logged with
// spell "?". OnUnitDeath writes the line and forgets the victim.
//
// Diagnostics only: nothing here changes behaviour. Gated on DungeonClear.Enable,
// DungeonClear.DeathLog (conf, default 1, server-only) and a Naxx 40 map, checked
// in that cheap order before any lock is taken — every other map pays one
// IsPlayer() and one map-id compare per damage event.
namespace DcDeathLog
{
    void NoteSpell(Unit* victim, Unit* attacker, SpellInfo const* spellInfo);
    void NoteMelee(Unit* victim, Unit* attacker);
    void OnDamage(Unit* attacker, Unit* victim, uint32 damage);
    void OnDeath(Unit* victim, Unit* killer);

    // Registers the UnitScript that feeds the four functions above.
    void AddScripts();
}

#endif  // _PLAYERBOT_DCDEATHLOG_H
