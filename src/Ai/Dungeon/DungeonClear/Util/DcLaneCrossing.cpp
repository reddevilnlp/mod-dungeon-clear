/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcLaneCrossing.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <string>
#include <vector>

#include "AllMapScript.h"
#include "Creature.h"
#include "Group.h"
#include "InstanceScript.h"
#include "Log.h"
#include "Map.h"
#include "MapReference.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "Timer.h"

#include "DcModuleEnable.h"
#include "Ai/Dungeon/DungeonClear/Action/DcActionShared.h"
#include "Ai/Dungeon/DungeonClear/Data/DcLaneCrossingRegistry.h"
#include "Ai/Dungeon/DungeonClear/DcApproachState.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLaneCrossingForecast.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRunProgress.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearGeometry.h"

namespace DcLaneCrossing
{
namespace
{
    using DcLaneForecast::Path;
    using DcLaneForecast::Vec;

    // A bot this close to its gate (2D, and on its floor) is standing on it.
    constexpr float ArriveRadius = 0.5f;
    constexpr float FloorBand = 2.0f;
    // Clock error allowed between the snapshot and the launch (s). Both happen
    // in the same map update; this covers the spline's millisecond rounding.
    constexpr float Slack = 0.06f;
    // How far past the lane contact the route is read for its direction.
    constexpr float DirectionLookAhead = 40.0f;
    // A leg that touches a lane and is longer than this is not forecast: the
    // walkers that matter could spawn and walk most of a lane during it.
    constexpr float MaxTimedLegLength = 45.0f;
    // A bot this near its gate walks a straight line to it; farther, the navmesh.
    constexpr float StraightLegLength = 12.0f;
    constexpr float WalkerSearchMargin = 60.0f;
    constexpr uint32 RosterIntervalMs = 1000;
    constexpr uint32 NoProgressMs = 30000;
    constexpr uint32 RearmGuardMs = 10000;
    constexpr uint32 WaitLogMs = 5000;

    Vec Loc(WorldObject const* o) { return {o->GetPositionX(), o->GetPositionY(), o->GetPositionZ()}; }
    Vec Loc(G3D::Vector3 const& v) { return {v.x, v.y, v.z}; }
    float Dist2D(Vec const& a, Vec const& b) { return std::hypot(a.x - b.x, a.y - b.y); }

    bool SplineActive(Unit const* u)
    {
        return u->movespline->Initialized() && !u->movespline->Finalized();
    }

    bool Riding(Player* p, DcRunState const& run)
    {
        return run.laneCrossingSpline && SplineActive(p) && p->movespline->GetId() == run.laneCrossingSpline;
    }

    bool Near(Vec const& a, Vec const& b)
    {
        return Dist2D(a, b) <= ArriveRadius && std::abs(a.z - b.z) < FloorBand;
    }

    bool Parked(Player* p, Vec const& gate) { return !SplineActive(p) && Near(Loc(p), gate); }

    bool HeadingTo(Player* p, Vec const& gate)
    {
        return SplineActive(p) && Near(Loc(p->movespline->FinalDestination()), gate);
    }

    bool CanMove(Player* p)
    {
        return !p->GetVehicle() && !p->GetTransport() && !p->IsRooted() && !p->IsFalling() &&
               !p->HasUnitState(UNIT_STATE_LOST_CONTROL | UNIT_STATE_NOT_MOVE) &&
               !p->HasUnitFlag(UNIT_FLAG_DISABLE_MOVE) && !p->IsMovementPreventedByCasting() &&
               !p->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_CONTROLLED);
    }

    // A bot slower than the row's crossing speed crosses at its own speed, and
    // the forecast is run at that speed.
    float SpeedFor(Player* p, DcLaneCrossingRow const& row)
    {
        float const run = p->GetSpeed(MOVE_RUN);
        return run > 0.0f ? std::min(row.crossSpeed, run) : row.crossSpeed;
    }

    Vec Center(DcLaneCrossingRow const& row)
    {
        Vec sum;
        for (DcLaneCrossingGate const& g : row.gates)
        {
            sum.x += g.x;
            sum.y += g.y;
            sum.z += g.z;
        }
        float const n = static_cast<float>(row.gates.size());
        return {sum.x / n, sum.y / n, sum.z / n};
    }

    // Within the row's gather radius of some gate, on that gate's floor.
    bool NearCorridor(DcLaneCrossingRow const& row, Vec const& p)
    {
        for (DcLaneCrossingGate const& g : row.gates)
            if (std::hypot(p.x - g.x, p.y - g.y) <= row.gatherRadius && std::abs(p.z - g.z) <= row.zBand)
                return true;
        return false;
    }

    // A live bot the crossing may drive: in the owner's map, group and phase.
    Player* Member(Player* owner, ObjectGuid guid)
    {
        Player* m = guid == owner->GetGUID() ? owner : ObjectAccessor::GetPlayer(*owner, guid);
        if (!m || !m->IsInWorld() || !m->IsAlive() || m->GetMap() != owner->GetMap() ||
            m->GetGroup() != owner->GetGroup() || !owner->InSamePhase(m) || !GET_PLAYERBOT_AI(m))
            return nullptr;
        return m;
    }

    // The walkers near the corridor, read once per update and only when a leg
    // that touches a lane is about to be decided.
    struct Snapshot
    {
        bool built = false;
        std::vector<DcLaneForecast::Walker> walkers;
        std::vector<DcLaneForecast::Spawner> spawners;
    };

    void Build(Snapshot& s, Player* owner, DcLaneCrossingRow const& row)
    {
        s.built = true;
        float const radius = Dist2D(Loc(owner), Center(row)) + WalkerSearchMargin;
        std::list<Creature*> found;
        owner->GetCreatureListWithEntryInGrid(found, row.walkerEntry, radius);

        float laneSpeed = row.walkerSpeed;
        for (Creature* c : found)
        {
            if (!c->IsAlive() || !owner->InSamePhase(c))
                continue;
            float remaining = 3600.0f;
            if (TempSummon* summon = c->ToTempSummon())
                if (uint32 const timer = summon->GetTimer())
                    remaining = static_cast<float>(timer) / 1000.0f;

            Movement::MoveSpline const& spline = *c->movespline;
            float const velocity = spline.Velocity();
            // A walker on a straight leg is forecast exactly. Anything else (no
            // leg yet, standing at its end) is taken as a walker that can head
            // anywhere from where it stands. The script walks poisons in a
            // straight line, so the final destination is the whole leg.
            if (SplineActive(c) && !spline.isCyclic() && velocity > 0.0f)
            {
                laneSpeed = std::max(laneSpeed, velocity);
                s.walkers.push_back({Loc(c), Loc(spline.FinalDestination()), velocity, remaining});
            }
            else
                s.spawners.push_back({Loc(c), std::max(row.walkerSpeed, c->GetSpeed(MOVE_WALK))});
        }
        for (DcLaneCrossingLane const& lane : row.lanes)
            s.spawners.push_back({{lane.startX, lane.startY, lane.startZ}, laneSpeed});
    }

    bool Clear(Snapshot& s, Player* owner, DcLaneCrossingRow const& row, Path const& path, float speed)
    {
        if (!s.built)
            Build(s, owner, row);
        return DcLaneForecast::PathIsClear(path, speed, s.walkers, s.spawners, row.clearance, Slack);
    }

    // The way to a gate from wherever the bot stands: a straight line when it is
    // close (the gates stand on open floor), else a navmesh path that pays the
    // map's liquid costs. Empty when the navmesh has no complete path.
    Path PathTo(Player* p, DcLaneCrossingRow const& row, Vec const& gate)
    {
        Vec const from = Loc(p);
        if (Dist2D(from, gate) <= StraightLegLength)
            return DcLaneForecast::Leg(from, gate);

        PathGenerator generator(p);
        generator.SetPathLengthLimit(row.gatherRadius * 2.0f);
        float const magma = DcSettings::GetFloat(ObjectGuid::Empty, "MagmaPathCost");
        generator.SetNavTerrainCost(NAV_WATER, DungeonClearGeometry::WaterAreaCost(
            p->GetMapId(), DcSettings::GetFloat(ObjectGuid::Empty, "WaterPathCost"), magma));
        generator.SetNavTerrainCost(NAV_MAGMA, magma);
        if (!generator.CalculatePath(gate.x, gate.y, gate.z) || !(generator.GetPathType() & PATHFIND_NORMAL) ||
            generator.GetPath().size() < 2 || Dist2D(Loc(generator.GetActualEndPosition()), gate) > 1.0f)
            return {};

        Path path;
        for (G3D::Vector3 const& point : generator.GetPath())
            path.push_back(Loc(point));
        path.front() = from;
        path.back() = gate;
        if (path.size() == 2)
            return DcLaneForecast::Leg(from, gate);
        return path;
    }

    bool Launch(Player* p, PlayerbotAI* ai, Path const& path, float speed)
    {
        p->GetMotionMaster()->Clear();
        if (p->IsSitState())
            p->SetStandState(UNIT_STAND_STATE_STAND);

        Movement::PointsArray points;
        points.reserve(path.size());
        for (Vec const& v : path)
            points.emplace_back(v.x, v.y, v.z);

        // The exact path and speed the forecast checked, held for the whole leg.
        uint32 const before = p->movespline->GetId();
        Movement::MoveSplineInit init(p);
        init.MovebyPath(points);
        init.SetWalk(false);
        init.SetVelocity(speed);
        init.Launch();
        if (!SplineActive(p) || p->movespline->GetId() == before)
            return false;
        DcRun::Of(ai).laneCrossingSpline = p->movespline->GetId();
        return true;
    }

    void RefreshRoster(Player* owner, DcLaneCrossingRow const& row, DcLaneCrossingRun& c, uint32 now)
    {
        c.rosterMs = now ? now : 1;
        std::erase_if(c.members, [&](DcLaneCrossingMember const& m) { return !Member(owner, m.guid); });

        Group* group = owner->GetGroup();
        if (!group)
            return;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* candidate = ref->GetSource();
            Player* p = candidate ? Member(owner, candidate->GetGUID()) : nullptr;
            if (!p || !NearCorridor(row, Loc(p)) ||
                std::ranges::any_of(c.members, [&](DcLaneCrossingMember const& m) { return m.guid == p->GetGUID(); }))
                continue;

            c.members.push_back({p->GetGUID(), DcLaneForecast::NearestReachableGate(row, Loc(p))});
            DcRunState& memberRun = DcRun::Of(GET_PLAYERBOT_AI(p));
            memberRun.laneCrossingOwner = owner->GetGUID();
            // Whatever it was walking (a follow, the leader's route) may run into a lane.
            if (!Riding(p, memberRun) && !p->IsInCombat())
                DcMovement::StopBot(p, DcMovement::Stop::Hold);
        }
    }

    void ResetRoute(AiObjectContext* ctx)
    {
        ctx->GetValue<ChunkedPathfinder::Result&>(DcKey::LongPath)->Reset();
        ctx->GetValue<DungeonFollowerState&>(DcKey::FollowerState)->Get() = DungeonFollowerState{};
        ctx->GetValue<DcApproachState&>(DcKey::ApproachState)->Get().Reset();
        DcActionShared::ClearStall(ctx);
    }

    void Finish(PlayerbotAI* ai, DcRunState& run, DcLaneCrossingRow const& row, uint32 now)
    {
        Player* owner = ai->GetBot();
        DcLaneCrossingRun& c = run.laneCrossing;
        for (DcLaneCrossingMember const& m : c.members)
            if (Player* p = Member(owner, m.guid))
                DcRun::Of(GET_PLAYERBOT_AI(p)).laneCrossingOwner.Clear();
        LOG_INFO("playerbots.dungeonclear", "[DC:{}] lane crossing '{}' complete: {} bots across in {:.1f}s",
                 owner->GetName(), row.name, c.members.size(), getMSTimeDiff(c.startedMs, now) / 1000.0f);
        run.laneCrossing = DcLaneCrossingRun{};
        run.laneCrossingDoneMs = now ? now : 1;
        // The route was built from where the leader stood before the crossing.
        AiObjectContext* ctx = ai->GetAiObjectContext();
        ResetRoute(ctx);
        DcActionShared::SetPhase(ctx, "moving");
    }

    void Update(PlayerbotAI* ai, DcRunState& run)
    {
        Player* owner = ai->GetBot();
        DcLaneCrossingRun& c = run.laneCrossing;
        DcLaneCrossingRow const* row = DcLaneCrossingRegistry::At(c.row);
        if (!run.enabled || !row || row->mapId != owner->GetMapId() || row->gates.empty())
        {
            run.laneCrossing = DcLaneCrossingRun{};
            return;
        }

        uint32 const now = getMSTime();
        InstanceScript const* instance = owner->GetInstanceScript();
        if (run.paused || !owner->IsAlive() || !owner->GetGroup() || (instance && instance->IsEncounterInProgress()))
        {
            c.lastProgressMs = now;
            return;
        }
        DcRunProgress::Stamp(run.progress, now);

        if (getMSTimeDiff(c.rosterMs, now) >= RosterIntervalMs)
            RefreshRoster(owner, *row, c, now);
        if (c.members.empty())
        {
            Finish(ai, run, *row, now);
            return;
        }

        // A fight freezes the crossing: no new leg goes, a bot already over a
        // lane finishes its spline (the multiplier keeps the fight off it).
        for (DcLaneCrossingMember const& m : c.members)
            if (Player* p = Member(owner, m.guid); p && p->IsInCombat())
            {
                c.lastProgressMs = now;
                return;
            }

        int const last = static_cast<int>(row->gates.size()) - 1;
        int const exit = c.dir > 0 ? last : 0;
        Snapshot snapshot;
        bool done = true;
        uint32 launchedAcross = 0;
        std::string waiting;
        auto wait = [&](Player* p, int gate, char const* why)
        {
            if (waiting.empty())
                waiting = Acore::StringFormat("{} at ({:.1f},{:.1f}) for gate {}: {}", p->GetName(), p->GetPositionX(),
                                              p->GetPositionY(), gate, why);
        };

        for (DcLaneCrossingMember& m : c.members)
        {
            Player* p = Member(owner, m.guid);
            if (!p)
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(p);
            DcRunState& memberRun = DcRun::Of(memberAI);
            memberRun.laneCrossingOwner = owner->GetGUID();
            if (Riding(p, memberRun))
            {
                done = false;
                continue;
            }

            Vec gate = DcLaneForecast::GatePoint(*row, m.gate);
            if (!Parked(p, gate))
            {
                done = false;
                if (HeadingTo(p, gate))
                    continue;
                // Knocked or walked off its gate. If a lane now lies between it
                // and that gate, it holds on the gate of its own side instead.
                Vec const at = Loc(p);
                if (DcLaneForecast::PathTouchesLanes(*row, {at, gate}))
                {
                    int const side = DcLaneForecast::NearestReachableGate(*row, at);
                    if (side != m.gate && !DcLaneForecast::PathTouchesLanes(
                                              *row, {at, DcLaneForecast::GatePoint(*row, side)}))
                    {
                        m.gate = side;
                        gate = DcLaneForecast::GatePoint(*row, side);
                    }
                }
                if (!CanMove(p))
                {
                    wait(p, m.gate, "cannot move");
                    continue;
                }
                Path const path = PathTo(p, *row, gate);
                if (path.empty())
                {
                    wait(p, m.gate, "no navmesh path to the gate");
                    if (SplineActive(p))
                        DcMovement::StopBot(p, DcMovement::Stop::Hold);
                    continue;
                }
                float const speed = SpeedFor(p, *row);
                bool const timed = DcLaneForecast::PathTouchesLanes(*row, path);
                if (timed && (DcLaneForecast::PathLength(path) > MaxTimedLegLength ||
                              !Clear(snapshot, owner, *row, path, speed)))
                {
                    wait(p, m.gate, "waiting for a gap to reach its gate");
                    if (SplineActive(p))
                        DcMovement::StopBot(p, DcMovement::Stop::Hold);
                    continue;
                }
                if (Launch(p, memberAI, path, speed))
                {
                    c.lastProgressMs = now;
                    launchedAcross += timed ? 1 : 0;
                }
                continue;
            }

            if (m.gate == exit)
                continue;
            done = false;
            if (!CanMove(p))
            {
                wait(p, m.gate, "cannot move");
                continue;
            }
            int const next = m.gate + c.dir;
            Path const leg = DcLaneForecast::Leg(Loc(p), DcLaneForecast::GatePoint(*row, next));
            float const speed = SpeedFor(p, *row);
            bool const timed = DcLaneForecast::PathTouchesLanes(*row, leg);
            if (timed && !Clear(snapshot, owner, *row, leg, speed))
            {
                wait(p, m.gate, "waiting for a gap in the next lane");
                continue;
            }
            if (Launch(p, memberAI, leg, speed))
            {
                m.gate = next;
                c.lastProgressMs = now;
                launchedAcross += timed ? 1 : 0;
            }
        }

        if (launchedAcross)
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] lane crossing '{}': {} bots launched across a lane "
                     "({} walkers, {} spawn points in the forecast)",
                     owner->GetName(), row->name, launchedAcross, snapshot.walkers.size(), snapshot.spawners.size());

        if (done)
        {
            Finish(ai, run, *row, now);
            return;
        }

        if (!waiting.empty())
        {
            c.waitingFor = waiting;
            if (getMSTimeDiff(c.waitLogMs, now) >= WaitLogMs)
            {
                c.waitLogMs = now ? now : 1;
                LOG_DEBUG("playerbots.dungeonclear", "[DC:{}] lane crossing '{}': {}", owner->GetName(), row->name,
                          waiting);
            }
        }

        if (getMSTimeDiff(c.lastProgressMs, now) >= NoProgressMs)
        {
            run.paused = true;
            run.pauseReason = Acore::StringFormat("{}: no safe crossing for 30s ({}). Resume to retry",
                                                  row->name, c.waitingFor.empty() ? "no reason" : c.waitingFor);
            DcActionShared::SetPhase(ai->GetAiObjectContext(), std::string("waiting at ") + row->name);
            LOG_WARN("playerbots.dungeonclear", "[DC:{}] {}", owner->GetName(), run.pauseReason);
        }
    }

    void Begin(PlayerbotAI* ai, DcRunState& run, uint32 rowIndex, DcLaneCrossingRow const& row, int dir,
               float contact, uint32 now)
    {
        Player* owner = ai->GetBot();
        DcLaneCrossingRun& c = run.laneCrossing;
        c = DcLaneCrossingRun{};
        c.instanceId = owner->GetInstanceId();
        c.row = rowIndex;
        c.dir = dir;
        c.startedMs = now;
        c.lastProgressMs = now;
        RefreshRoster(owner, row, c, now);

        AiObjectContext* ctx = ai->GetAiObjectContext();
        DcActionShared::ClearStall(ctx);
        DcActionShared::SetPhase(ctx, std::string("crossing ") + row.name);
        LOG_INFO("playerbots.dungeonclear",
                 "[DC:{}] lane crossing '{}': the route touches a lane {:.1f}yd ahead -> taking {} bots across, "
                 "gate {} to gate {}",
                 owner->GetName(), row.name, contact, c.members.size(), dir > 0 ? 0 : row.gates.size() - 1,
                 dir > 0 ? row.gates.size() - 1 : 0);
    }

    // The leader's remaining route from its follower cursor, capped at `limit` yards.
    Path RouteAhead(Player* bot, ChunkedPathfinder::Result const& path, DungeonFollowerState const& cursor, float limit)
    {
        Path route{Loc(bot)};
        float length = 0.0f;
        for (std::size_t s = cursor.segmentIdx; s < path.segments.size(); ++s)
        {
            std::vector<G3D::Vector3> const& polyline = path.segments[s].polyline;
            for (std::size_t i = s == cursor.segmentIdx ? cursor.pointIdx : 0; i < polyline.size(); ++i)
            {
                Vec const point = Loc(polyline[i]);
                length += Dist2D(route.back(), point);
                route.push_back(point);
                if (length >= limit)
                    return route;
            }
        }
        return route;
    }

    class DungeonClearLaneCrossingMapScript : public AllMapScript
    {
    public:
        DungeonClearLaneCrossingMapScript()
            : AllMapScript("DungeonClearLaneCrossingMapScript", {ALLMAPHOOK_ON_MAP_UPDATE})
        {
        }

        void OnMapUpdate(Map* map, uint32 /*diff*/) override
        {
            if (!map || !DcLaneCrossingRegistry::HasCrossings(map->GetId()) || !DcModule::IsEnabled())
                return;
            for (MapReference const& ref : map->GetPlayers())
            {
                Player* player = ref.GetSource();
                PlayerbotAI* ai = player ? GET_PLAYERBOT_AI(player) : nullptr;
                if (!ai)
                    continue;
                DcRunState& run = DcRun::Of(ai);
                if (run.laneCrossing.instanceId && run.laneCrossing.instanceId == player->GetInstanceId())
                    Update(ai, run);
            }
        }
    };
}

bool TryBegin(PlayerbotAI* leaderAI, ChunkedPathfinder::Result const& path, DungeonFollowerState const& cursor)
{
    Player* bot = leaderAI ? leaderAI->GetBot() : nullptr;
    if (!bot || !DcLaneCrossingRegistry::HasCrossings(bot->GetMapId()))
        return false;
    if (Drives(leaderAI))
        return true;

    DcRunState& run = DcRun::Of(leaderAI);
    if (!run.enabled || run.paused || !bot->IsAlive() || bot->IsInCombat() || !bot->GetGroup() ||
        path.segments.empty())
        return false;
    if (InstanceScript const* instance = bot->GetInstanceScript(); instance && instance->IsEncounterInProgress())
        return false;
    uint32 const now = getMSTime();
    if (run.laneCrossingDoneMs && getMSTimeDiff(run.laneCrossingDoneMs, now) < RearmGuardMs)
        return false;

    std::vector<DcLaneCrossingRow> const& rows = DcLaneCrossingRegistry::All();
    for (uint32 i = 0; i < rows.size(); ++i)
    {
        DcLaneCrossingRow const& row = rows[i];
        if (row.mapId != bot->GetMapId() || row.gates.empty() || !NearCorridor(row, Loc(bot)))
            continue;
        Path const route = RouteAhead(bot, path, cursor, row.armDistance + DirectionLookAhead);
        float const contact = DcLaneForecast::RouteLaneContact(row, route, row.armDistance);
        if (contact < 0.0f)
            continue;
        Begin(leaderAI, run, i, row, DcLaneForecast::Direction(row, route, contact, DirectionLookAhead), contact,
              now);
        return true;
    }
    return false;
}

bool Drives(PlayerbotAI* leaderAI)
{
    Player* bot = leaderAI ? leaderAI->GetBot() : nullptr;
    if (!bot)
        return false;
    uint32 const instanceId = DcRun::Of(leaderAI).laneCrossing.instanceId;
    return instanceId && instanceId == bot->GetInstanceId();
}

Hold HoldOf(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !DcLaneCrossingRegistry::HasCrossings(bot->GetMapId()))
        return Hold::None;
    DcRunState const& run = DcRun::Of(botAI);
    if (Riding(bot, run))
        return Hold::Riding;
    if (run.laneCrossingOwner.IsEmpty() || bot->IsInCombat())
        return Hold::None;

    Player* owner =
        run.laneCrossingOwner == bot->GetGUID() ? bot : ObjectAccessor::GetPlayer(*bot, run.laneCrossingOwner);
    PlayerbotAI* ownerAI = owner ? GET_PLAYERBOT_AI(owner) : nullptr;
    if (!ownerAI || !Drives(ownerAI))
        return Hold::None;
    DcRunState const& ownerRun = DcRun::Of(ownerAI);
    if (!ownerRun.enabled || ownerRun.paused)
        return Hold::None;
    ObjectGuid const guid = bot->GetGUID();
    return std::ranges::any_of(ownerRun.laneCrossing.members,
                               [&](DcLaneCrossingMember const& m) { return m.guid == guid; })
               ? Hold::Member
               : Hold::None;
}

bool OnCrossingSpline(Player* bot)
{
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    return ai && Riding(bot, DcRun::Of(ai));
}

void AddScripts()
{
    new DungeonClearLaneCrossingMapScript();
}
}
