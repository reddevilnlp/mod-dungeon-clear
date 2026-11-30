/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcRaidMuster.h"

#include "DcRun.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcDifficulty.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRaidBuffCoverage.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRaidMusterDecision.h"
#include "Ai/Dungeon/DungeonClear/Util/DcStatusPublisher.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearTuning.h"
#include "Group.h"
#include "Log.h"
#include "Map.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Timer.h"
#include <array>
#include <string>
#include <vector>

namespace
{
// --- RAID pre-boss muster (Plan C; see DcRaidMusterDecision.h) -----------

// The muster pushed the rest targets to full so bots actually eat/drink to
// the bars; retract on release — but never clobber an override the player
// set by hand (we only retract what we applied).
void RetractMusterRestOverride(Player* bot, DcRunState& run)
{
    if (!run.musterRestOverride)
        return;
    DcSettings::ResetOverride(bot->GetGUID(), "RestHealthPct");
    DcSettings::ResetOverride(bot->GetGUID(), "RestManaPct");
    run.musterRestOverride = false;
}

void ApplyMusterRestOverride(Player* bot, DcRunState& run)
{
    if (run.musterRestOverride)
        return;
    // A hand-set override outranks the muster: if the player pinned either
    // rest target for this run, leave both alone.
    if (DcSettings::HasOverride(bot->GetGUID(), "RestHealthPct") ||
        DcSettings::HasOverride(bot->GetGUID(), "RestManaPct"))
        return;
    DcSettings::SetOverride(bot->GetGUID(), "RestHealthPct", 100.0, nullptr);
    DcSettings::SetOverride(bot->GetGUID(), "RestManaPct", 100.0, nullptr);
    run.musterRestOverride = true;
}

// One ForceRebuff round: every same-map bot member opens a rebuff window
// (group-variant buffs, reagents, buff-first multiplier — all the stock
// machinery). The worldbuff strategy (simulated flasks/food) is installed
// by DcStrategyGate on raid maps, so its auras land during the same window.
void IssueRebuffRound(Player* bot)
{
    Group* group = bot->GetGroup();
    if (!group)
        return;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || !member->IsAlive() || member->GetMapId() != bot->GetMapId())
            continue;
        PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
        if (!memberAI)
            continue;  // humans buff themselves
        if (!memberAI->HasStrategy("force rebuff", BOT_STATE_NON_COMBAT))
            memberAI->ChangeStrategy("+force rebuff", BOT_STATE_NON_COMBAT);
        memberAI->forceRebuff.Begin(/*replyToReadyCheck*/ false);
    }
}

// Close every rebuff window this muster opened. ForceRebuffState::Begin is
// its own 2-minute window, and while it is pending stock buff triggers
// bypass their check intervals and the buff-first multiplier zeroes healing
// out of combat — a window left open outlives the muster and keeps the raid
// buffing into the walk-in and the pull. End() is the off-switch; the
// always-on "force rebuff" strategy stays installed (AiFactory gives it to
// every bot), it simply has nothing pending to drive.
void CancelRebuffRound(Player* bot)
{
    Group* group = bot->GetGroup();
    if (!group)
        return;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member->GetMapId() != bot->GetMapId())
            continue;
        if (PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member))
            memberAI->forceRebuff.End();
    }
}

// Which buff categories `member` carries with enough time left to last the
// pull (DcRaidBuffCoverage). One pass over its applied auras.
std::array<bool, DcRaidBuffCoverage::Count> BuffsCarried(Player* member)
{
    std::array<bool, DcRaidBuffCoverage::Count> has{};
    for (auto const& [spellId, app] : member->GetAppliedAuras())
    {
        (void)spellId;
        Aura const* aura = app ? app->GetBase() : nullptr;
        SpellInfo const* info = aura ? aura->GetSpellInfo() : nullptr;
        if (!info || !info->SpellName[0])
            continue;
        std::uint8_t const c = DcRaidBuffCoverage::Classify(info->SpellName[0]);
        if (c >= DcRaidBuffCoverage::Count)
            continue;
        int32 const left = aura->GetDuration();
        if (left < 0 || static_cast<uint32>(left) >= DC_RAID_MUSTER_BUFF_MIN_LEFT_MS)
            has[c] = true;
    }
    return has;
}

// Comma list of up to `cap` names, "+N more" past it.
std::string NameList(std::vector<std::string> const& names, std::size_t cap = 4)
{
    std::string out;
    for (std::size_t i = 0; i < names.size() && i < cap; ++i)
    {
        if (i)
            out += ", ";
        out += names[i];
    }
    if (names.size() > cap)
        out += " +" + std::to_string(names.size() - cap) + " more";
    return out;
}

// One walk of the same-map group: everything the muster reads this tick.
struct MusterSnapshot
{
    bool staged = true;
    bool topped = true;
    bool rebuffPending = false;
    bool deadHealer = false;
    std::vector<std::string> unstaged;      // living bots outside the spread
    std::vector<std::string> dead;          // corpses on this map
    std::vector<std::string> rebuffHolders; // bots whose ForceRebuff window is still open
    DcRaidBuffCoverage::Result buffs;
};

MusterSnapshot TakeSnapshot(Player* bot, float spread, bool measureBuffs)
{
    MusterSnapshot s;
    Group* group = bot->GetGroup();
    if (!group)
        return s;

    std::vector<DcRaidBuffCoverage::Member> recipients;
    std::array<bool, DcRaidBuffCoverage::Count> casterPresent{};
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member->GetMapId() != bot->GetMapId())
            continue;
        PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
        bool const isBot = memberAI != nullptr;
        if (!member->IsAlive())
        {
            // Dead members are the rez ladder's (the trigger yields to it while
            // it works); the muster only remembers them — for the dead-healer
            // stretch of its ceiling and for the release line.
            s.dead.push_back(member->GetName());
            if (PlayerbotAI::IsHeal(member))
                s.deadHealer = true;
            continue;
        }

        // Humans are never gated on for staging, and only held to loose
        // margins for topping — a muster must not deadlock on a player who is
        // standing where they mean to stand.
        float const hpBar = isBot ? 99.0f : 90.0f;
        float const mpBar = isBot ? 99.0f : 80.0f;
        if (member->GetHealthPct() < hpBar)
            s.topped = false;
        bool const usesMana = member->GetMaxPower(POWER_MANA) > 0;
        if (usesMana && member->GetPowerPct(POWER_MANA) < mpBar)
            s.topped = false;

        bool const inSpread = member == bot || bot->GetDistance(member) <= spread;
        if (isBot)
        {
            if (!inSpread)
            {
                s.staged = false;
                s.unstaged.push_back(member->GetName());
            }
            if (memberAI->forceRebuff.IsPending())
            {
                s.rebuffPending = true;
                s.rebuffHolders.push_back(member->GetName());
            }
        }

        // Buff coverage counts only the staged raid: a member out of range can
        // neither be buffed nor buff anyone, and the straggler path owns it.
        if (!measureBuffs || !inSpread)
            continue;
        if (isBot)
            for (std::uint8_t c = 0; c < DcRaidBuffCoverage::Count; ++c)
                if (member->getClass() == DcRaidBuffCoverage::CasterClass(c))
                    casterPresent[c] = true;
        DcRaidBuffCoverage::Member m;
        m.usesMana = usesMana;
        m.has = BuffsCarried(member);
        recipients.push_back(m);
    }
    if (measureBuffs)
        s.buffs = DcRaidBuffCoverage::Measure(recipients, casterPresent);
    return s;
}

char const* SettleText(DcRaidMusterDecision::RebuffSettle r)
{
    switch (r)
    {
        case DcRaidMusterDecision::RebuffSettle::WindowsClosed: return "every bot finished buffing";
        case DcRaidMusterDecision::RebuffSettle::Covered:       return "raid buffs up";
        case DcRaidMusterDecision::RebuffSettle::Stalled:       return "remaining buffs stalled, skipped";
        default:                                                return "pending";
    }
}

// THE e792514 MUSTER, verbatim, for every raid but Naxxramas 40. The rework in
// 94a3316 (gap re-arm, dead-healer stretch, outcome-based rebuff settle, the
// release shortfall line) was written and tested for Naxxramas 40 only, so
// everywhere else the muster stages, tops off and rebuffs exactly as before.
// Decide's new inputs stay at their defaults here (rearmGapMs 0: no re-arm;
// deadHealer false: no stretch) and cancelRebuffOnDone is off, which makes it
// the e792514 decision (t/TestRaidMuster: LegacyInputsMatchE792514Decide).
bool HoldsE792514(Player* bot, PlayerbotAI* botAI, AiObjectContext* context,
                  DungeonBossInfo const& next)
{
    DcRunState& run = DcRun::Of(context);
    uint32 const now = getMSTime();

    // A different boss re-arms a fresh muster (kill/skip/`dc go`).
    if (run.musterBossEntry != next.entry)
    {
        RetractMusterRestOverride(bot, run);
        run.musterBossEntry = next.entry;
        run.musterPhase = static_cast<uint8>(DcRaidMusterDecision::Phase::Idle);
        run.musterPhaseSinceMs = 0;
        run.musterArmedMs = 0;
        run.musterRebuffIssuedMs = 0;
    }

    // Snapshots. Humans are never gated on for staging, and only held to
    // loose margins for topping — a muster must not deadlock on a player
    // who is standing where they mean to stand.
    bool staged = true;
    bool topped = true;
    bool rebuffPending = false;
    float const spread = DcSettings::GetFloat(bot, "PartyMaxSpread");
    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsAlive() || member->GetMapId() != bot->GetMapId())
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            bool const isBot = memberAI != nullptr;
            float const hpBar = isBot ? 99.0f : 90.0f;
            float const mpBar = isBot ? 99.0f : 80.0f;
            if (member->GetHealthPct() < hpBar)
                topped = false;
            if (member->GetMaxPower(POWER_MANA) > 0 &&
                member->GetPowerPct(POWER_MANA) < mpBar)
                topped = false;
            if (!isBot)
                continue;
            if (member != bot && bot->GetDistance(member) > spread)
                staged = false;
            if (memberAI->forceRebuff.IsPending())
                rebuffPending = true;
        }
    }

    DcRaidMusterDecision::Inputs in;
    in.staged = staged;
    in.topped = topped;
    in.rebuffDone = run.musterRebuffIssuedMs != 0 && !rebuffPending;
    in.nowMs = now;
    in.phaseSinceMs = run.musterPhaseSinceMs;
    in.armedSinceMs = run.musterArmedMs;
    in.restTimeoutMs = DcSettings::GetUInt(bot, "RaidMusterRestTimeoutSecs") * 1000;
    in.rebuffTimeoutMs = DcSettings::GetUInt(bot, "RaidMusterRebuffTimeoutSecs") * 1000;
    in.totalTimeoutMs = DcSettings::GetUInt(bot, "RaidMusterTotalTimeoutSecs") * 1000;
    // The one Decide input that differs from its default: the e792514 decision
    // did not close the windows on a successful round.
    in.cancelRebuffOnDone = false;

    auto const before = static_cast<DcRaidMusterDecision::Phase>(run.musterPhase);
    DcRaidMusterDecision::Verdict const v = DcRaidMusterDecision::Decide(before, in);

    if (v.phase != before)
    {
        run.musterPhase = static_cast<uint8>(v.phase);
        run.musterPhaseSinceMs = now;
        switch (v.phase)
        {
            case DcRaidMusterDecision::Phase::Resting:
                // Only reachable as Idle -> Resting: the muster arming for
                // this boss. Stamp the whole-muster budget here.
                run.musterArmedMs = now;
                ApplyMusterRestOverride(bot, run);
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] raid muster: staging at {} — topping the raid "
                         "off to full before the pull", bot->GetName(), next.name);
                DcStatusPublisher::SendAddonMessage(
                    botAI, "CHAT	Mustering at " + next.name +
                               " — topping off before the pull.");
                break;
            case DcRaidMusterDecision::Phase::Rebuffing:
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] raid muster: {}rebuff round for {}",
                         bot->GetName(), v.timedOut ? "(rest timed out) " : "",
                         next.name);
                break;
            case DcRaidMusterDecision::Phase::Ready:
                RetractMusterRestOverride(bot, run);
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] raid muster: {} for {} — releasing the pull",
                         bot->GetName(),
                         !v.timedOut ? "raid staged, topped and buffed"
                         : DcRaidMusterDecision::Expired(now, run.musterArmedMs,
                                                         in.totalTimeoutMs)
                             ? "muster budget spent; buffs cancelled, going with "
                               "what we have"
                             : "rebuff timed out; going with what we have",
                         next.name);
                break;
            default:
                break;
        }
    }
    if (v.beginRebuff)
    {
        IssueRebuffRound(bot);
        run.musterRebuffIssuedMs = now;
    }
    if (v.cancelRebuff)
        CancelRebuffRound(bot);
    return v.hold;
}
}

// Full-stop muster gate: stage the raid at the standoff, top off to full, run
// the rebuff round, THEN release. True while the boss engage must hold this
// tick. 5-man dungeons never enter (raid maps only) — their pre-pull flow
// (Smart Rest bossPull, rest floors) is untouched.
//
// Called from BOTH DungeonClearAtBossTrigger (every tick, so the budgets are
// sampled on wall-clock) and DungeonClearEngageBossAction (the action-side half
// of the guard). Re-entrant within a tick: the phase transitions and their side
// effects — the rest override, the rebuff round, the announcements — all hang
// off `v.phase != before`, so the second call this tick is a pure read.
bool DcRaidMuster::Holds(Player* bot, PlayerbotAI* botAI, AiObjectContext* context,
                         DungeonBossInfo const& next)
{
    Map* const map = bot->GetMap();
    if (!map || !map->IsRaid() || next.kind != DungeonAnchorKind::Boss)
        return false;

    // Naxxramas 40 runs the reworked muster below; every other raid the e792514 one.
    if (!DcDifficulty::IsNaxx40Run(map))
        return HoldsE792514(bot, botAI, context, next);

    DcRunState& run = DcRun::Of(context);
    uint32 const now = getMSTime();

    // A different boss re-arms a fresh muster (kill/skip/`dc go`).
    if (run.musterBossEntry != next.entry)
    {
        RetractMusterRestOverride(bot, run);
        run.musterBossEntry = next.entry;
        run.musterPhase = static_cast<uint8>(DcRaidMusterDecision::Phase::Idle);
        run.musterPhaseSinceMs = 0;
        run.musterArmedMs = 0;
        run.musterRebuffIssuedMs = 0;
        run.musterLastEvalMs = 0;
        run.musterRearms = 0;
        run.musterBuffBestMissing = 0xFFFFFFFFu;
        run.musterBuffImprovedMs = 0;
    }

    auto const before = static_cast<DcRaidMusterDecision::Phase>(run.musterPhase);
    float const spread = DcSettings::GetFloat(bot, "PartyMaxSpread");
    // Buff coverage is only worth measuring while a round is running.
    MusterSnapshot const snap =
        TakeSnapshot(bot, spread, before == DcRaidMusterDecision::Phase::Rebuffing);

    // The rebuff round's settle: windows closed, the buffs that matter are up,
    // or what is left has stopped landing (DcRaidMusterDecision::RebuffSettled).
    DcRaidMusterDecision::RebuffSettle settle = DcRaidMusterDecision::RebuffSettle::Pending;
    if (before == DcRaidMusterDecision::Phase::Rebuffing && run.musterRebuffIssuedMs != 0)
    {
        if (snap.buffs.missing < run.musterBuffBestMissing)
        {
            run.musterBuffBestMissing = snap.buffs.missing;
            run.musterBuffImprovedMs = now;
        }
        DcRaidMusterDecision::RebuffInputs r;
        r.issued = true;
        r.windowsClosed = !snap.rebuffPending;
        r.missing = snap.buffs.missing;
        r.nowMs = now;
        r.issuedMs = run.musterRebuffIssuedMs;
        r.lastImprovedMs = run.musterBuffImprovedMs;
        r.settleMs = DC_RAID_MUSTER_REBUFF_SETTLE_MS;
        r.stallMs = DC_RAID_MUSTER_REBUFF_STALL_MS;
        settle = DcRaidMusterDecision::RebuffSettled(r);
    }

    DcRaidMusterDecision::Inputs in;
    in.staged = snap.staged;
    in.topped = snap.topped;
    in.rebuffDone = settle != DcRaidMusterDecision::RebuffSettle::Pending;
    in.nowMs = now;
    in.phaseSinceMs = run.musterPhaseSinceMs;
    in.armedSinceMs = run.musterArmedMs;
    in.restTimeoutMs = DcSettings::GetUInt(bot, "RaidMusterRestTimeoutSecs") * 1000;
    in.rebuffTimeoutMs = DcSettings::GetUInt(bot, "RaidMusterRebuffTimeoutSecs") * 1000;
    in.totalTimeoutMs = DcSettings::GetUInt(bot, "RaidMusterTotalTimeoutSecs") * 1000;
    in.lastEvalMs = run.musterLastEvalMs;
    in.rearmGapMs = DC_RAID_MUSTER_REARM_GAP_MS;
    in.rearms = run.musterRearms;
    in.maxRearms = DC_RAID_MUSTER_MAX_REARMS;
    in.deadHealer = snap.deadHealer;
    in.deadHealerGraceMs = DC_RAID_MUSTER_DEAD_HEALER_GRACE_MS;

    DcRaidMusterDecision::Verdict const v = DcRaidMusterDecision::Decide(before, in);
    run.musterLastEvalMs = now;

    if (v.rearmed)
    {
        // Started over: every clock re-stamps as if the muster had just armed.
        // The phase may read Resting -> Resting, so this cannot hang off the
        // phase-change switch below.
        uint32 const gap = now - in.lastEvalMs;
        ++run.musterRearms;
        run.musterPhase = static_cast<uint8>(v.phase);
        run.musterPhaseSinceMs = now;
        run.musterArmedMs = now;
        run.musterRebuffIssuedMs = 0;
        run.musterBuffBestMissing = 0xFFFFFFFFu;
        run.musterBuffImprovedMs = 0;
        ApplyMusterRestOverride(bot, run);
        LOG_INFO("playerbots.dungeonclear",
                 "[DC:{}] raid muster: re-arming for {} — the raid was held elsewhere for "
                 "{}ms (fight, rez or straggler); staging and topping off again ({}/{})",
                 bot->GetName(), next.name, gap, uint32(run.musterRearms),
                 DC_RAID_MUSTER_MAX_REARMS);
    }
    else if (v.phase != before)
    {
        run.musterPhase = static_cast<uint8>(v.phase);
        run.musterPhaseSinceMs = now;
        switch (v.phase)
        {
            case DcRaidMusterDecision::Phase::Resting:
                // Only reachable as Idle -> Resting: the muster arming for
                // this boss. Stamp the whole-muster budget here.
                run.musterArmedMs = now;
                ApplyMusterRestOverride(bot, run);
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] raid muster: staging at {} — topping the raid "
                         "off to full before the pull", bot->GetName(), next.name);
                DcStatusPublisher::SendAddonMessage(
                    botAI, "CHAT	Mustering at " + next.name +
                               " — topping off before the pull.");
                break;
            case DcRaidMusterDecision::Phase::Rebuffing:
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] raid muster: {}rebuff round for {}{}{}",
                         bot->GetName(), v.timedOut ? "(rest timed out) " : "",
                         next.name,
                         snap.unstaged.empty() ? "" : " — still out of range: ",
                         NameList(snap.unstaged));
                break;
            case DcRaidMusterDecision::Phase::Ready:
            {
                RetractMusterRestOverride(bot, run);
                std::string why;
                if (!v.timedOut)
                    why = std::string("raid staged, topped and buffed (") +
                          SettleText(settle) + ")";
                else if (DcRaidMusterDecision::Expired(now, run.musterArmedMs,
                                                       DcRaidMusterDecision::EffectiveTotalMs(in)))
                    why = "muster budget spent; buffs cancelled, going with what we have";
                else
                    why = "rebuff timed out; going with what we have";
                // Say what the pull is going out without, so the next wipe is
                // readable from this one line.
                std::string shortfall;
                if (!snap.dead.empty())
                    shortfall += " | dead: " + NameList(snap.dead);
                if (!snap.unstaged.empty())
                    shortfall += " | out of range: " + NameList(snap.unstaged);
                std::string const missing = DcRaidBuffCoverage::Describe(snap.buffs);
                if (!missing.empty())
                    shortfall += " | buffs missing: " + missing;
                if (v.timedOut && !snap.rebuffHolders.empty())
                    shortfall += " | still buffing: " + NameList(snap.rebuffHolders);
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] raid muster: {} for {} — releasing the pull{}",
                         bot->GetName(), why, next.name, shortfall);
                break;
            }
            default:
                break;
        }
    }
    if (v.beginRebuff)
    {
        IssueRebuffRound(bot);
        run.musterRebuffIssuedMs = now;
        run.musterBuffBestMissing = 0xFFFFFFFFu;
        run.musterBuffImprovedMs = 0;
    }
    if (v.cancelRebuff)
        CancelRebuffRound(bot);
    return v.hold;
}
