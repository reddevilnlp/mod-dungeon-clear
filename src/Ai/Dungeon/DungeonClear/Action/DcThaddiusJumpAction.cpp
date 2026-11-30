/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include <algorithm>
#include <cmath>

#include "Creature.h"
#include "InstanceScript.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "Timer.h"

#include "Ai/Dungeon/DungeonClear/Action/DungeonClearActions.h"
#include "Ai/Dungeon/DungeonClear/DcRunState.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Trigger/DungeonClearTriggers.h"
#include "Ai/Dungeon/DungeonClear/Util/DcDifficulty.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcThaddiusJumpDecision.h"

// Naxxramas Thaddius: the PER-BOT glue of "everyone jumps onto his platform".
// The geometry and the rule are DcThaddiusJump (Util/DcThaddiusJumpDecision.h);
// this feeds it a live bot and carries the verdict out.
//
// A rung in BOTH engines, above playerbots' Thaddius actions (61): those are
// the movers that walk a bot down the ramp and under the platform, so the only
// way to keep them off it is to outrank them. A bot that fell into the gap is
// often out of combat on the floor, on the non-combat engine.
namespace
{
    namespace J = DcThaddiusJump;

    // An add counts as standing while it is alive and selectable. Stalagg and
    // Feugen only feign death: they stay alive at 1 HP, NOT_SELECTABLE, until
    // Thaddius's tesla overload kills them or one revives the other.
    bool AddStands(Player* bot, uint32 entry)
    {
        Creature* add = bot->FindNearestCreature(entry, J::ADD_SEARCH_RANGE, /*alive*/ true);
        return add && !add->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
    }

    J::Verdict Probe(Player* bot, PlayerbotAI* botAI)
    {
        J::Verdict none;
        if (!bot || !botAI || bot->isDead() || bot->GetMapId() != J::MAP_ID)
            return none;

        DcRunState& st = DcRun::Of(botAI);
        float const x = bot->GetPositionX(), y = bot->GetPositionY(), z = bot->GetPositionZ();
        if (!J::InRoom(x, y, z))
            return none;

        // Members of a running clear only.
        Player* tank = botAI->GetAiObjectContext()->GetValue<Player*>(DcKey::PartyTank)->Get();
        if (!tank)
            return none;

        InstanceScript* inst = bot->GetInstanceScript();
        J::Inputs in;
        in.x = x;
        in.y = y;
        in.z = z;
        in.encounterInProgress = inst && inst->GetBossState(J::BOSS_STATE_THADDIUS) == IN_PROGRESS;
        if (!in.encounterInProgress)
        {
            st.thaddiusJumpMs = 0;
            st.thaddiusJumps = 0;
            return none;
        }
        in.sinceJumpMs = st.thaddiusJumpMs ? std::max<uint32>(1, GetMSTimeDiffToNow(st.thaddiusJumpMs)) : 0;
        bool const settling = in.sinceJumpMs && in.sinceJumpMs < J::JUMP_SETTLE_MS;
        if (!settling && J::OnPlatform(x, y, z))
        {
            st.thaddiusJumpMs = 0;  // landed: a later fall is a new episode
            return none;
        }
        in.addsDown = !AddStands(bot, J::NPC_STALAGG_40) && !AddStands(bot, J::NPC_FEUGEN_40) &&
                      !AddStands(bot, J::NPC_STALAGG) && !AddStands(bot, J::NPC_FEUGEN);
        return J::Decide(in);
    }
}

bool DungeonClearThaddiusJumpTrigger::IsActive()
{
    // Map first: registered in both engines on every bot, and everywhere outside
    // Naxxramas it must cost one integer compare.
    if (!bot || bot->isDead() || bot->GetMapId() != J::MAP_ID)
        return false;
    // Naxxramas 40 only: Naxxramas 10 / 25 share map 533 and keep the e792514
    // Thaddius (no DC jump rung).
    if (!DcDifficulty::IsNaxx40Run(bot->GetMap()))
        return false;
    if (bot->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_FLEEING | UNIT_STATE_CONFUSED | UNIT_STATE_ROOT))
        return false;
    return Probe(bot, botAI).act != J::Act::None;
}

bool DungeonClearThaddiusJumpAction::Execute(Event /*event*/)
{
    if (!bot || !botAI)
        return false;

    J::Verdict const v = Probe(bot, botAI);
    DcRunState& st = DcRun::Of(botAI);
    switch (v.act)
    {
        case J::Act::None:
            return false;  // raced onto the platform between the trigger and here

        case J::Act::Settle:
            // The arc is in the air (or just down): any other mover would cut it.
            return true;

        case J::Act::Jump:
        {
            MotionMaster* mm = bot->GetMotionMaster();
            if (!mm)
                return false;
            float const speed = bot->GetSpeed(MOVE_RUN);
            mm->Clear();
            DcMovement::ClearMovementWait(bot);
            mm->MoveJump(v.x, v.y, v.z, speed, speed, 1);
            st.thaddiusJumpMs = getMSTime();
            ++st.thaddiusJumps;
            LOG_INFO("playerbots.dungeonclear",
                     "[DC:{}] Thaddius: jumping from the {} platform at ({:.1f},{:.1f},{:.1f}) to "
                     "({:.1f},{:.1f},{:.1f}) (jump {})",
                     bot->GetName(), v.side == 0 ? "Stalagg" : "Feugen", bot->GetPositionX(),
                     bot->GetPositionY(), bot->GetPositionZ(), v.x, v.y, v.z, st.thaddiusJumps);
            return true;
        }

        case J::Act::WalkUp:
        {
            // A missed jump: say so once, where the bot ended up.
            if (st.thaddiusJumpMs)
            {
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] Thaddius: jump {} did not reach the platform, at ({:.1f},{:.1f},{:.1f}) "
                         "-> back up to the {} jump point",
                         bot->GetName(), st.thaddiusJumps, bot->GetPositionX(), bot->GetPositionY(),
                         bot->GetPositionZ(), v.side == 0 ? "Stalagg" : "Feugen");
                st.thaddiusJumpMs = 0;
            }

            // Already walking there: keep the tick and issue nothing. The walk
            // back from the floor is ~190yd round by the camp, and a re-issue
            // would only restart it; handing the tick on would let the next
            // mover in line turn the bot round.
            if (bot->isMoving() && bot->movespline && !bot->movespline->Finalized())
            {
                G3D::Vector3 const end = bot->movespline->FinalDestination();
                if (J::Dist2d(end.x, end.y, v.x, v.y) <= J::JUMP_READY && std::fabs(end.z - v.z) <= 3.0f)
                    return true;
            }

            if (!DcMoveTo(bot->GetMapId(), v.x, v.y, v.z, /*idle*/ false, /*react*/ false,
                          /*normal_only*/ false, /*exact_waypoint*/ false, MovementPriority::MOVEMENT_COMBAT))
                return false;
            LOG_DEBUG("playerbots.dungeonclear",
                      "[DC:{}] Thaddius: off the platform at ({:.1f},{:.1f},{:.1f}), walking to the {} "
                      "jump point",
                      bot->GetName(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
                      v.side == 0 ? "Stalagg" : "Feugen");
            return true;
        }
    }
    return false;
}
