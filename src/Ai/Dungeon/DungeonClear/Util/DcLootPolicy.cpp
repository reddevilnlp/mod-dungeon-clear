/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcLootPolicy.h"

#include "DcEncounterChests.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "DungeonClearMath.h"
#include "DungeonClearTuning.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "AttackersValue.h"
#include "CellImpl.h"
#include "Creature.h"
#include "CreatureGroups.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "ItemTemplate.h"
#include "LootMgr.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "InstanceScript.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "ModelIgnoreFlags.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "Chat.h"
#include "ServerFacade.h"
#include "Timer.h"
#include "Util/DcPlayerbotsConfig.h"
#include "World.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "Ai/Dungeon/DungeonClear/Util/ChunkedPathfinder.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonPathFollower.h"
#include "Ai/Dungeon/DungeonClear/Util/NavmeshSnap.h"
#include "Ai/Dungeon/DungeonClear/Value/DungeonClearLiveBossValue.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcDifficulty.h"

namespace
{
    // The loot this bot would commit to NEXT: stock's chosen target when it has
    // one, else the nearest thing in the available stack. One body, so the
    // "is there anything to judge?" guard and the drain loop below can never
    // disagree about what the next pickup is (they are the same question).
    LootObject NextLootCandidate(AiObjectContext* ctx)
    {
        LootObject target = ctx->GetValue<LootObject>(DcKey::Stock::LootTarget)->Get();
        if (target.guid.IsEmpty())
            if (LootObjectStack* stack =
                    ctx->GetValue<LootObjectStack*>(DcKey::Stock::AvailableLoot)->Get())
                target = stack->GetLoot(DC_PB_CONFIG(LootDistance, lootDistance));
        return target;
    }
}

void DcLootPolicy::StripSkippedLoot(PlayerbotAI* botAI)
{
    if (!botAI)
        return;

    AiObjectContext* ctx = botAI->GetAiObjectContext();
    std::map<ObjectGuid, uint32>& skip =
        ctx->GetValue<std::map<ObjectGuid, uint32>&>(DcKey::LootSkip)->Get();
    if (skip.empty())
        return;  // happy path: nothing was ever given up on.

    uint32 const now = getMSTime();
    LootObjectStack* stack = ctx->GetValue<LootObjectStack*>(DcKey::Stock::AvailableLoot)->Get();

    for (auto it = skip.begin(); it != skip.end();)
    {
        // Sticky entries (permanent skip reason — empty / below-floor / un-
        // takeable by nature) never expire; only DisableDungeonClear clears them.
        if (it->second != LOOT_SKIP_STICKY && now >= it->second)
        {
            // Expired — drop it so a residual transient block can be retried
            // once (a second looter who has since left the corpse, own loot
            // we couldn't reach in time). NOT for group rolls: a roll we lose
            // is gone for us and a roll we win auto-delivers, so roll-locked
            // loot is recorded sticky upstream, never here.
            it = skip.erase(it);
            continue;
        }
        if (stack)
            stack->Remove(it->first);  // keep it out of "has available loot"
        ++it;
    }

    // can-loot reads "loot target", not the stack, so a bot parked within 3yd
    // of a skipped corpse would keep can-loot true (and keep yielding) unless we
    // also drop the committed target here.
    LootObject const target = ctx->GetValue<LootObject>(DcKey::Stock::LootTarget)->Get();
    if (!target.guid.IsEmpty() && skip.find(target.guid) != skip.end())
        ctx->GetValue<LootObject>(DcKey::Stock::LootTarget)->Set(LootObject());
}
void DcLootPolicy::GiveUpCurrentLoot(PlayerbotAI* botAI, uint32 ttlMs)
{
    if (!botAI)
        return;

    AiObjectContext* ctx = botAI->GetAiObjectContext();

    // Prefer the target stock already committed to; otherwise the nearest loot
    // we'd pick next. Either is what kept the yield armed.
    ObjectGuid guid = ctx->GetValue<LootObject>(DcKey::Stock::LootTarget)->Get().guid;
    if (guid.IsEmpty())
        if (LootObjectStack* stack = ctx->GetValue<LootObjectStack*>(DcKey::Stock::AvailableLoot)->Get())
            guid = stack->GetLoot(DC_PB_CONFIG(LootDistance, lootDistance)).guid;
    if (guid.IsEmpty())
        return;  // nothing of our own to give up on (tank waiting on a follower)

    std::map<ObjectGuid, uint32>& skip =
        ctx->GetValue<std::map<ObjectGuid, uint32>&>(DcKey::LootSkip)->Get();
    if (ttlMs == LOOT_SKIP_STICKY)
    {
        skip[guid] = LOOT_SKIP_STICKY;  // never expires (permanent skip reason)
        return;
    }
    // A real ttl: store the expiry. Guard the one-tick window every ~49 days
    // where getMSTime() + ttlMs wraps to exactly the sticky sentinel — bump it
    // off 0 so a transient skip is never mistaken for a permanent one.
    uint32 expiry = getMSTime() + ttlMs;
    if (expiry == LOOT_SKIP_STICKY)
        expiry = 1u;
    skip[guid] = expiry;
}
bool DcLootPolicy::MaybeGiveUpCampedLoot(PlayerbotAI* botAI, uint32 campTimeoutMs, uint32 giveUpTtlMs)
{
    if (!botAI)
        return false;

    AiObjectContext* ctx = botAI->GetAiObjectContext();
    ObjectGuid& campGuid = ctx->GetValue<ObjectGuid>(DcKey::LootCampGuid)->RefGet();

    // Only meaningful once the bot is standing in interaction range of a corpse
    // (can-loot true). While merely walking toward one (has-available-loot), the
    // broader loot-yield timeout — which budgets for the walk — applies instead.
    if (!ctx->GetValue<bool>(DcKey::Stock::CanLoot)->Get())
    {
        campGuid = ObjectGuid::Empty;  // not camping -> reset the clock
        return false;
    }

    LootObject const target = ctx->GetValue<LootObject>(DcKey::Stock::LootTarget)->Get();
    if (target.guid.IsEmpty())
    {
        campGuid = ObjectGuid::Empty;
        return false;
    }

    // Gathering nodes (skinning / mining / herbalism) carry a non-zero skillId
    // and a legitimate multi-second cast — don't mistake the channel for a stuck
    // corpse. Only plain creature / chest loot is subject to the camp cutoff.
    if (target.skillId != 0)
        return false;

    uint32& campStart = ctx->GetValue<uint32>(DcKey::LootCampStart)->RefGet();
    uint32 const now = getMSTime();

    if (campGuid != target.guid)
    {
        // Just arrived at a (new) corpse -> start its camp clock.
        campGuid = target.guid;
        campStart = now;
        return false;
    }

    if (now - campStart < campTimeoutMs)
        return false;  // still within the brief grace a normal pickup needs

    // Standing on the same corpse, in range, well past a normal loot's window:
    // its loot is un-finishable for this bot. Blacklist it now and strip it so
    // the loot flags drop this tick, instead of burning the full loot-yield
    // timeout (and, for the tank, holding the whole party) on it.
    GiveUpCurrentLoot(botAI, giveUpTtlMs);
    StripSkippedLoot(botAI);
    campGuid = ObjectGuid::Empty;
    return true;
}
bool DcLootPolicy::MaybeSkipUnworthyLoot(PlayerbotAI* botAI)
{
    if (!botAI)
        return false;

    Player* bot = botAI->GetBot();
    AiObjectContext* ctx = botAI->GetAiObjectContext();

    // NOTHING TO JUDGE -> don't resolve the settings. This runs unconditionally at
    // the top of every follow-tank / advance tick of every bot, and the common case
    // by far is a bot with no loot in range at all. Each DcSettings read below
    // costs a registry scan plus a run-owner resolve (FindLeaderTank: a
    // process-wide mutex and an ObjectAccessor lookup) — paid, before this guard,
    // on every tick that had nothing to do. The peek is exactly the resolve the
    // loop's first iteration would perform, so the guard is free and the outcome
    // ("no target -> break -> return false") is unchanged.
    LootObject target = NextLootCandidate(ctx);
    if (target.guid.IsEmpty())
        return false;

    uint32 const minQuality = DcSettings::GetUInt(bot, "LootMinQuality");
    // When set, the tank never stops for chests (or any other world object) —
    // only creature corpses are worth a detour. Default on: chests routinely
    // sat off the route and snared the navmesh approach. See DungeonClear.conf.
    bool const ignoreChests = DcSettings::GetBool(bot, "IgnoreChests");

    // Drain EVERY in-range unworthy corpse this tick, not just the single
    // nearest. Each pass judges the loot the bot would commit to next — stock's
    // chosen target if set, else the nearest in the stack (the same selection
    // GiveUpCurrentLoot blacklists, so the two stay aligned). When that corpse
    // is below the floor, we blacklist + strip it so the loot flags drop for it,
    // then re-evaluate the now-nearest remaining corpse and repeat.
    //
    // Judging only one per tick (the old behavior) made the tank stutter when
    // backtracking through a field of skipped corpses: it stripped one corpse
    // but "has available loot" stayed true for the rest, so the advance loot-
    // yield halted it (StopMoving) for as many ticks as there were corpses. By
    // clearing them all in a single tick the tank never stops for loot it won't
    // take — it walks straight through, held only by the party-spread gate. The
    // loop terminates because every skip removes the corpse from the stack (via
    // StripSkippedLoot), so GetLoot can't return it again; the cap is a belt-
    // and-braces guard against an unexpectedly large cluster.
    bool skippedAny = false;
    constexpr int kMaxDrain = 32;
    for (int i = 0; i < kMaxDrain; ++i)
    {
        // i == 0 reuses the candidate the guard above already resolved (the same
        // call, so the loop is unchanged); later passes re-resolve after a skip.
        if (i)
            target = NextLootCandidate(ctx);
        if (target.guid.IsEmpty())
            break;  // nothing left to judge

        // Classify the next pickup. Dungeon-clear stops for creature CORPSES
        // that hold loot we'd take, and (only when IgnoreChests is off) for
        // genuine treasure CHESTS; everything else is skipped so the bot never
        // detours onto it.
        bool keep = false;
        if (Creature* creature = botAI->GetCreature(target.guid))
        {
            // A corpse. Worth a stop only if it carries loot this bot can
            // actually take (above the quality floor, not locked in someone
            // else's roll). A skinnable-only corpse has no normal loot here, so
            // CorpseHasTakeableLoot is false and it is skipped like a gathering
            // node — the bot does not stop merely to skin.
            keep = CorpseHasTakeableLoot(bot, creature, minQuality);
        }
        else if (GameObject* go = botAI->GetGameObject(target.guid))
        {
            // A gameobject. With IgnoreChests on (the default) no world object
            // is ever worth a detour — the bot stops only for corpses — EXCEPT an
            // encounter chest, which holds a boss's whole reward (the Chest of the
            // Seven was being skipped like trash; see DcEncounterChests). With it
            // off, stop only for real chests. Herbalism / mining gathering veins
            // are also chest-type gameobjects, but are gated by a profession-
            // skill lock — skillId carries that profession — so exclude them;
            // every non-chest gameobject (fishing hole, lever, quest object) is
            // excluded by type.
            // Outside Naxxramas 40 the e792514 list (DcEncounterChests::LEGACY_ENTRIES).
            keep = (!ignoreChests ||
                    DcEncounterChests::IsEncounterChestFor(go->GetEntry(),
                                                           DcDifficulty::IsNaxx40Run(bot->GetMap()))) &&
                   go->GetGoType() == GAMEOBJECT_TYPE_CHEST &&
                   target.skillId != SKILL_HERBALISM && target.skillId != SKILL_MINING;
        }
        // else: loose item loot or an unresolvable guid -> not a corpse or chest.

        if (keep)
            break;  // nearest is worth a stop -> let the loot pipeline run

        // Not a corpse-with-loot or a chest -> blacklist + strip now so the loot
        // flags drop this tick and the bot skips the detour entirely (the
        // proactive analogue of the camp/yield timeouts firing after a wasted
        // walk). Sticky: every reason we get here is permanent for the run, so
        // the corpse must never re-arm the yield on a later backtrack.
        GiveUpCurrentLoot(botAI, LOOT_SKIP_STICKY);
        StripSkippedLoot(botAI);
        skippedAny = true;
    }
    return skippedAny;
}
bool DcLootPolicy::CorpseHasTakeableLoot(Player* bot, Creature* creature, uint32 minQuality)
{
    if (!bot || !creature)
        return true;  // can't classify -> never skip on our account

    Loot const& loot = creature->loot;

    // Bags full -> only money is takeable (it needs no slot). Managed bots
    // auto-sell so this is rare, but it's a genuine un-finishable case the camp
    // timeout used to absorb. "bag space" is percent USED; 100 == no free slot.
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    bool const bagsFull =
        botAI && botAI->GetAiObjectContext()->GetValue<uint8>(DcKey::Stock::BagSpace)->Get() >= 100;

    for (LootItem const& item : loot.items)
    {
        if (item.is_looted)
            continue;

        // Won by / reserved for someone else. (A roll we WIN delivers the item
        // automatically; we never come back to the corpse for it, so skipping
        // here loses nothing.)
        if (item.rollWinnerGUID && item.rollWinnerGUID != bot->GetGUID())
            continue;

        // Above-threshold group-loot item under an unresolved roll: not
        // free-lootable by us now (and won items arrive without re-looting).
        if (item.is_blocked && item.rollWinnerGUID != bot->GetGUID())
            continue;

        // Round-robin / explicitly-allowed looter set that excludes us.
        if (!item.freeforall && !item.GetAllowedLooters().empty() &&
            !item.GetAllowedLooters().count(bot->GetGUID()))
            continue;

        // Faction / condition / quest eligibility (mirrors the server's own
        // visibility check).
        if (!item.AllowedForPlayer(bot, creature->GetGUID()))
            continue;

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.itemid);
        if (!proto)
            continue;

        // Quest / quest-starter items always qualify, regardless of the floor.
        bool const questItem = item.needs_quest || proto->StartQuest != 0;
        if (!questItem && proto->Quality < minQuality)
            continue;

        if (bagsFull)
            continue;  // would take it, but nowhere to put it

        return true;  // at least one item worth a stop
    }

    // No qualifying item. Gold earns a stop ONLY with no quality floor set
    // (minQuality 0 == stock "loot everything"); once a floor is set, gold-only
    // corpses are skipped so the floor genuinely cuts the number of stops.
    return loot.gold > 0 && minQuality == 0;
}

std::string DcLootPolicy::DescribePendingBossLoot(Player* driver, std::vector<DungeonBossInfo> const& bosses)
{
    if (!driver)
        return "";
    Group* group = driver->GetGroup();
    if (!group)
        return "";

    if (std::size_t const rolls = group->GetRolls().size())
        return std::to_string(rolls) + " loot roll(s) still open";

    // An encounter whose reward is a chest (Cache of Eregos, Dark Runed Chest on
    // a last boss) leaves nothing on the corpse: the chest is the loot.
    // Naxxramas 40 only; everywhere else the e792514 check (rolls, corpses).
    if (DcDifficulty::IsNaxx40Run(driver->GetMap()))
        if (GameObject* chest = FindUnopenedEncounterChest(driver, kPendingBossLootRange))
            return chest->GetName() + " has not been opened";

    Map* map = driver->GetMap();
    if (!map)
        return "";

    std::unordered_set<uint32> bossEntries;
    for (DungeonBossInfo const& info : bosses)
        if (info.kind == DungeonAnchorKind::Boss && info.entry)
            bossEntries.insert(info.entry);
    if (bossEntries.empty())
        return "";

    ItemQualities const threshold = group->GetLootThreshold();
    for (auto const& kv : map->GetCreatureBySpawnIdStore())
    {
        Creature* c = kv.second;
        if (!c || c->IsAlive() || !bossEntries.count(c->GetEntry()))
            continue;
        if (!c->HasDynamicFlag(UNIT_DYNFLAG_LOOTABLE) || c->GetLootRecipientGroup() != group)
            continue;
        if (!c->IsWithinDist(driver, kPendingBossLootRange))
            continue;
        for (LootItem const& item : c->loot.items)
        {
            if (item.is_looted || item.freeforall || item.is_underthreshold)
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.itemid);
            if (!proto || proto->Quality < uint32(threshold))
                continue;
            return c->GetName() + " has not been looted";
        }
    }
    return "";
}

namespace
{
    // Shut, lootable by `bot`, and not given up on. The chest's own loot rules
    // (groupLootRules, the recipient a script copied from the boss) decide who
    // may open it; IsLootAllowedFor is the server's own answer to that.
    bool IsUnopenedEncounterChest(Player* bot, GameObject* go, std::vector<ObjectGuid> const& givenUp)
    {
        if (!go || !DcEncounterChests::IsEncounterChest(go->GetEntry()) || go->GetGoType() != GAMEOBJECT_TYPE_CHEST)
            return false;
        if (!go->isSpawned() || go->getLootState() != GO_READY || go->GetGoState() != GO_STATE_READY)
            return false;
        if (go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NOT_SELECTABLE) || !go->IsLootAllowedFor(bot))
            return false;
        return std::find(givenUp.begin(), givenUp.end(), go->GetGUID()) == givenUp.end();
    }

    struct UnopenedEncounterChestCheck
    {
        Player* bot;
        std::vector<ObjectGuid> const& givenUp;
        float range;

        bool operator()(GameObject* go)
        {
            if (!IsUnopenedEncounterChest(bot, go, givenUp) || !bot->IsWithinDistInMap(go, range))
                return false;
            range = bot->GetDistance(go);  // nearest wins
            return true;
        }
    };

    std::vector<ObjectGuid> const& GivenUpChests(Player* bot)
    {
        static std::vector<ObjectGuid> const kNone;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        return botAI ? DcRun::Of(botAI).encounterChestsGivenUp : kNone;
    }
}

GameObject* DcLootPolicy::FindUnopenedEncounterChest(Player* bot, float range)
{
    if (!bot || !bot->IsInWorld())
        return nullptr;
    GameObject* found = nullptr;
    UnopenedEncounterChestCheck check{bot, GivenUpChests(bot), range};
    Acore::GameObjectLastSearcher<UnopenedEncounterChestCheck> searcher(bot, found, check);
    Cell::VisitObjects(bot, searcher, range);
    return found;
}

DcLootPolicy::ChestHold DcLootPolicy::HoldForEncounterChest(PlayerbotAI* botAI)
{
    if (!botAI)
        return ChestHold::None;
    Player* bot = botAI->GetBot();
    DcRunState& rs = DcRun::Of(botAI);

    // Holding: re-check the held chest itself, no scan. Not holding: scan at most
    // once a second — chests appear on a kill, so a second's latency is nothing,
    // and the leader's every-tick grid visit is not.
    GameObject* chest = nullptr;
    if (!rs.encounterChestGuid.IsEmpty())
    {
        chest = botAI->GetGameObject(rs.encounterChestGuid);
        if (!IsUnopenedEncounterChest(bot, chest, rs.encounterChestsGivenUp))
            chest = nullptr;
    }
    else if (!rs.Throttled(DcThrottle::EncounterChestScan, 1000))
        chest = FindUnopenedEncounterChest(bot, DcEncounterChests::kScanRangeYd);

    uint32 const now = getMSTime();
    if (!chest)
    {
        if (!rs.encounterChestGuid.IsEmpty())
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] encounter chest opened (or gone) after {}s -> advancing",
                     bot->GetName(), getMSTimeDiff(rs.encounterChestSinceMs, now) / IN_MILLISECONDS);
        rs.encounterChestGuid.Clear();
        rs.encounterChestSinceMs = 0;
        return ChestHold::None;
    }

    if (rs.encounterChestGuid != chest->GetGUID())
    {
        rs.encounterChestGuid = chest->GetGUID();
        rs.encounterChestSinceMs = now ? now : 1u;
        LOG_INFO("playerbots.dungeonclear",
                 "[DC:{}] holding the advance for {} (entry {}) at {:.1f}yd, up to {}s",
                 bot->GetName(), chest->GetName(), chest->GetEntry(), bot->GetExactDist(chest),
                 DcEncounterChests::kHoldMs / IN_MILLISECONDS);
    }

    float const handOff = DcEncounterChests::HandOffRange(DC_PB_CONFIG(LootDistance, lootDistance));
    switch (DcEncounterChests::DecideHold(true, bot->GetExactDist(chest),
                                          getMSTimeDiff(rs.encounterChestSinceMs, now), handOff))
    {
        case DcEncounterChests::HoldStep::GiveUp:
            LOG_INFO("playerbots.dungeonclear",
                     "[DC:{}] {} still shut after {}s -> giving up on it, advancing", bot->GetName(),
                     chest->GetName(), DcEncounterChests::kHoldMs / IN_MILLISECONDS);
            rs.encounterChestsGivenUp.push_back(chest->GetGUID());
            rs.encounterChestGuid.Clear();
            rs.encounterChestSinceMs = 0;
            return ChestHold::None;
        case DcEncounterChests::HoldStep::Walk:
            if (!rs.ThrottledIssue(DcThrottle::EncounterChestWalk, chest->GetPositionX(), chest->GetPositionY(),
                                   chest->GetPositionZ(), 1.0f, 2000))
                bot->GetMotionMaster()->MovePoint(0, chest->GetPositionX(), chest->GetPositionY(),
                                                  chest->GetPositionZ(), FORCED_MOVEMENT_NONE, 0.0f, 0.0f,
                                                  /*generatePath*/ true, /*forceDestination*/ false);
            return ChestHold::Walking;
        case DcEncounterChests::HoldStep::HandOff:
            // Stock only puts a gameobject on the stack when one of its own scans
            // finds it; put it there now so "has available loot" arms this tick
            // and the loot yield plus the stock open take it from here.
            if (LootObjectStack* stack =
                    botAI->GetAiObjectContext()->GetValue<LootObjectStack*>(DcKey::Stock::AvailableLoot)->Get())
                stack->Add(chest->GetGUID());
            return ChestHold::HandedOff;
        case DcEncounterChests::HoldStep::None:
            break;
    }
    return ChestHold::None;
}
