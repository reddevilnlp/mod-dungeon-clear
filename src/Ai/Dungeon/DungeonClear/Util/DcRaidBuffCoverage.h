/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCRAIDBUFFCOVERAGE_H
#define _PLAYERBOT_DCRAIDBUFFCOVERAGE_H

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Pure kernel for "is the staged raid carrying the buffs that matter?" — the
// outcome measure the pre-boss muster's rebuff round settles on (see
// DcRaidMusterDecision::RebuffSettled for why the per-bot ForceRebuff windows
// alone cannot answer it).
//
// The buffs that matter are the class-wide raid buffs a boss pull is balanced
// around: stamina, stats, intellect, a paladin blessing. Each is a CATEGORY
// with the class that casts it and every aura name that satisfies it (single and
// group variants, ranks share the name). A category only counts when a bot of
// its class is alive and staged — a buff nobody present can cast is skipped,
// never waited on. Intellect only applies to mana users.
//
// Generic: nothing here knows a boss, a raid or a map. Names are compared
// lowercase against SpellInfo::SpellName[0] by the glue.
namespace DcRaidBuffCoverage
{
    // Player class ids (SharedDefines Classes), restated so this header stays
    // engine-free.
    constexpr std::uint8_t CLASS_PALADIN = 2;
    constexpr std::uint8_t CLASS_PRIEST  = 5;
    constexpr std::uint8_t CLASS_MAGE    = 8;
    constexpr std::uint8_t CLASS_DRUID   = 11;

    enum Category : std::uint8_t
    {
        Fortitude = 0,
        Mark,
        Intellect,
        Blessing,
        Count,
    };

    inline char const* CategoryName(std::uint8_t c)
    {
        switch (c)
        {
            case Fortitude: return "fortitude";
            case Mark:      return "mark of the wild";
            case Intellect: return "intellect";
            case Blessing:  return "blessing";
            default:        return "?";
        }
    }

    inline std::uint8_t CasterClass(std::uint8_t c)
    {
        switch (c)
        {
            case Fortitude: return CLASS_PRIEST;
            case Mark:      return CLASS_DRUID;
            case Intellect: return CLASS_MAGE;
            case Blessing:  return CLASS_PALADIN;
            default:        return 0;
        }
    }

    // Which category (if any) an aura of this spell name satisfies. Count = none.
    inline std::uint8_t Classify(std::string_view spellName)
    {
        std::string n(spellName);
        for (char& ch : n)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

        if (n == "power word: fortitude" || n == "prayer of fortitude")
            return Fortitude;
        if (n == "mark of the wild" || n == "gift of the wild")
            return Mark;
        if (n == "arcane intellect" || n == "arcane brilliance" ||
            n == "dalaran intellect" || n == "dalaran brilliance")
            return Intellect;

        // Any of the raid-wide blessings, single or Greater. Not the utility
        // hands (Protection, Freedom, Sacrifice) — those are not a raid buff.
        static constexpr std::array<std::string_view, 6> kBlessings{
            "kings", "might", "wisdom", "sanctuary", "light", "salvation"};
        for (std::string_view b : kBlessings)
        {
            if (n == "blessing of " + std::string(b) ||
                n == "greater blessing of " + std::string(b))
                return Blessing;
        }
        return Count;
    }

    // One staged, living member as the glue saw it.
    struct Member
    {
        bool usesMana = false;
        std::array<bool, Count> has{};   // carries a qualifying aura with enough time left
    };

    struct Result
    {
        std::uint32_t missing = 0;               // (member, category) pairs still missing
        std::array<std::uint32_t, Count> missingBy{};
        std::array<bool, Count> castable{};      // a staged caster of the class is present
    };

    // `casterPresent[c]` — a living, staged BOT of CasterClass(c) is present.
    inline Result Measure(std::vector<Member> const& members,
                          std::array<bool, Count> const& casterPresent)
    {
        Result r;
        r.castable = casterPresent;
        for (Member const& m : members)
        {
            for (std::uint8_t c = 0; c < Count; ++c)
            {
                if (!casterPresent[c])
                    continue;                    // nobody here can cast it: skip, never wait
                if (c == Intellect && !m.usesMana)
                    continue;
                if (!m.has[c])
                {
                    ++r.missing;
                    ++r.missingBy[c];
                }
            }
        }
        return r;
    }

    // "fortitude 3, intellect 1" — empty when nothing is missing.
    inline std::string Describe(Result const& r)
    {
        std::string out;
        for (std::uint8_t c = 0; c < Count; ++c)
        {
            if (!r.missingBy[c])
                continue;
            if (!out.empty())
                out += ", ";
            out += CategoryName(c);
            out += ' ';
            out += std::to_string(r.missingBy[c]);
        }
        return out;
    }
}

#endif  // _PLAYERBOT_DCRAIDBUFFCOVERAGE_H
