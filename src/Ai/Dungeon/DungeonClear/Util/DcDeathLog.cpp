/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcDeathLog.h"

#include "DcModuleEnable.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcDifficulty.h"

#include "Creature.h"
#include "Log.h"
#include "Map.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Unit.h"
#include "UnitScript.h"

#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>

namespace
{
    // Hits older than this at death are not worth printing.
    constexpr uint32 HIT_WINDOW_MS = 6000;
    // A spell noted by a modifier hook is joined to the OnDamage that follows it
    // in the same damage pass; anything this old belongs to another hit.
    constexpr uint32 PENDING_MAX_AGE_MS = 50;
    constexpr size_t MAX_HITS = 10;

    struct Hit
    {
        uint32 at;
        std::string attacker;
        std::string spell;
        uint32 amount;
        uint32 overkill;
    };

    struct Track
    {
        ObjectGuid pendingAttacker;
        std::string pendingSpell;
        uint32 pendingAt = 0;
        std::deque<Hit> hits;
    };

    std::mutex sLock;
    std::unordered_map<ObjectGuid, Track> sTracks;

    // Cheapest checks first: this runs for every damage event on the server.
    bool Watched(Unit const* victim)
    {
        if (!victim || !victim->IsPlayer() || victim->GetMapId() != DcDifficulty::NAXX40_MAP_ID)
            return false;
        if (!DcModule::IsEnabled() || !DcSettings::GetBool(ObjectGuid::Empty, "DeathLog"))
            return false;
        return DcDifficulty::IsNaxx40Run(victim->GetMap());
    }

    // Environmental damage (lava, falling) is dealt by the victim to itself; a null
    // source is a despawned DoT caster or a killer the core dropped.
    std::string NameOf(Unit const* unit, Unit const* victim)
    {
        if (!unit)
            return "unknown";
        return unit == victim ? std::string("self/environment") : unit->GetName();
    }

    void Note(Unit* victim, Unit* attacker, std::string spell)
    {
        std::lock_guard<std::mutex> guard(sLock);
        Track& track = sTracks[victim->GetGUID()];
        track.pendingAttacker = attacker ? attacker->GetGUID() : ObjectGuid::Empty;
        track.pendingSpell = std::move(spell);
        track.pendingAt = getMSTime();
    }
}

namespace DcDeathLog
{
    void NoteSpell(Unit* victim, Unit* attacker, SpellInfo const* spellInfo)
    {
        if (!spellInfo || !Watched(victim))
            return;
        char const* name = spellInfo->SpellName[0];
        Note(victim, attacker, Acore::StringFormat("{} ({})", name ? name : "?", spellInfo->Id));
    }

    void NoteMelee(Unit* victim, Unit* attacker)
    {
        if (!Watched(victim))
            return;
        Note(victim, attacker, "Melee");
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32 damage)
    {
        if (!Watched(victim))
            return;

        uint32 const now = getMSTime();
        uint32 const health = victim->GetHealth();
        ObjectGuid const attackerGuid = attacker ? attacker->GetGUID() : ObjectGuid::Empty;

        std::lock_guard<std::mutex> guard(sLock);
        Track& track = sTracks[victim->GetGUID()];
        bool const joined = track.pendingAt && track.pendingAttacker == attackerGuid &&
                            getMSTimeDiff(track.pendingAt, now) <= PENDING_MAX_AGE_MS;
        // A fully absorbed hit still consumes its note, so it cannot label the next one.
        track.pendingAt = 0;
        if (!damage)
            return;
        track.hits.push_back({now, NameOf(attacker, victim), joined ? track.pendingSpell : std::string("?"), damage,
                              damage > health ? damage - health : 0});
        while (track.hits.size() > MAX_HITS)
            track.hits.pop_front();
    }

    void OnDeath(Unit* victim, Unit* killer)
    {
        if (!Watched(victim))
            return;

        Player* player = victim->ToPlayer();
        std::string killerText = NameOf(killer, victim);
        if (Creature const* creature = killer ? killer->ToCreature() : nullptr)
            killerText += Acore::StringFormat(" (entry {})", creature->GetEntry());

        uint32 const now = getMSTime();
        std::string hitsText;
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sTracks.find(victim->GetGUID());
            if (it != sTracks.end())
            {
                // Newest first: the killing blow leads.
                for (auto hit = it->second.hits.rbegin(); hit != it->second.hits.rend(); ++hit)
                {
                    uint32 const age = getMSTimeDiff(hit->at, now);
                    if (age > HIT_WINDOW_MS)
                        break;
                    if (!hitsText.empty())
                        hitsText += "; ";
                    hitsText += Acore::StringFormat("-{:.1f}s {} by {} {}", age / 1000.0f, hit->spell, hit->attacker,
                                                    hit->amount);
                    if (hit->overkill)
                        hitsText += Acore::StringFormat(" (overkill {})", hit->overkill);
                }
                sTracks.erase(it);
            }
        }

        LOG_INFO("playerbots.dungeonclear.deaths",
                 "death: {} ({}) at ({:.1f}, {:.1f}, {:.1f}) | killer: {} | last hits (6s): {}", victim->GetName(),
                 player && GET_PLAYERBOT_AI(player) ? "bot" : "player", victim->GetPositionX(), victim->GetPositionY(),
                 victim->GetPositionZ(), killerText, hitsText.empty() ? "none recorded" : hitsText);
    }
}

namespace
{
    class DungeonClearDeathLogScript : public UnitScript
    {
    public:
        DungeonClearDeathLogScript()
            : UnitScript("DungeonClearDeathLogScript", true,
                         {UNITHOOK_ON_DAMAGE, UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK, UNITHOOK_MODIFY_MELEE_DAMAGE,
                          UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN, UNITHOOK_ON_UNIT_DEATH})
        {
        }

        // The modifier hooks only read: damage is passed by reference and left untouched.
        // The core also runs this hook for heal-over-time ticks; those are not hits.
        void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& /*damage*/,
                                           SpellInfo const* spellInfo) override
        {
            if (spellInfo && spellInfo->IsPositive())
                return;
            DcDeathLog::NoteSpell(target, attacker, spellInfo);
        }

        void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& /*damage*/) override
        {
            DcDeathLog::NoteMelee(target, attacker);
        }

        void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& /*damage*/,
                                    SpellInfo const* spellInfo) override
        {
            DcDeathLog::NoteSpell(target, attacker, spellInfo);
        }

        void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
        {
            DcDeathLog::OnDamage(attacker, victim, damage);
        }

        void OnUnitDeath(Unit* unit, Unit* killer) override { DcDeathLog::OnDeath(unit, killer); }
    };
}

namespace DcDeathLog
{
    void AddScripts() { new DungeonClearDeathLogScript(); }
}
