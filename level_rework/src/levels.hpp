// level_rework formulas (change add-level-rework, design D8). No game access: the hooks call these, and
// tests/test_levels.cpp checks them. The tables and rules are exact integer arithmetic. Floating point appears only where the
// game's own floats are involved: level_factor, kill_xp's 2^(p/4), and the float32 section (old_float and the emulation).
//
// Notation, as in the level-progression spec:
//   f(L)      = 1 - 1/(0.05*(L-1) + 1) = (L-1)/(L+19)     vanilla's level curve (exact rational)
//   power(L)  = floor(100*f(L) + 1)                        vanilla power of a vanilla level L
//   old(N)    = 1 + 20*(N-1)/(101-N)                       the real vanilla level with f(old(N)) = (N-1)/100
//   old_float(N) = float32 of the level at power fraction N + 0.001   what the hooks write into the game (design D2a)
//   K(N)      = 26 * 2^(3*(N-1)/100)                       at-level kills from level N to N+1: the item stat scale, 26 to 200
//   X(L)      = round((8 + 2*L)/10)                        base kill XP of a level-L monster: 1 at level 1, 21 at level 100
// N is a mod level (1 to 100); L is a vanilla level (1 and up). Every mod-level input is clamped to 1-100.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace level_rework {

inline constexpr int kMinLevel = 1;
inline constexpr int kMaxLevel = 100;

// Clamps a mod level to 1-100.
constexpr int clamp_level(long long n) { return n < kMinLevel ? kMinLevel : n > kMaxLevel ? kMaxLevel : static_cast<int>(n); }

// ---------------------------------------------------------------------------------------- vanilla scale

// power(L) for a vanilla level L (clamped to 1 and up): floor(100*(L-1)/(L+19)) + 1, exact.
constexpr int power(long long vanilla_level) {
    const long long l = vanilla_level < 1 ? 1 : vanilla_level;
    return static_cast<int>(100 * (l - 1) / (l + 19) + 1);
}

// old(N) as the exact fraction old_num(N)/old_den(N): (101-N + 20*(N-1)) / (101-N). old(51) = 21, old(100) = 1981.
constexpr long long old_den(int n) { return 101 - clamp_level(n); }
constexpr long long old_num(int n) { const int c = clamp_level(n); return (101 - c) + 20 * (c - 1); }
constexpr double old_level(int n) { return static_cast<double>(old_num(n)) / static_cast<double>(old_den(n)); }

// floor(old(N)): the whole vanilla level that a level-N creature's abilities are computed from.
constexpr int old_floor(int n) { return static_cast<int>(old_num(n) / old_den(n)); }

// The value every strength site uses in place of f(level): (N-1)/100 (design D2).
constexpr double level_factor(int n) { return (clamp_level(n) - 1) / 100.0; }

// ------------------------------------------------------------------------------------------------ float32

// The game computes in float32, and its two integer sites (creature_power 0x446510 and the copy in can_equip_item
// 0x43ECDD) truncate 100*f + 1. Fed old(N) rounded to float32, they return N-1 for 17 of the 100 levels. So the hooks
// write old_float(N) instead: the real level whose power fraction 100*f + 1 is N + 0.001 (design D2a).
//   p = (N-1+0.001)/100 = (1000*(N-1) + 1)/100000,  old_float(N) = float32(1 + 20*p/(1-p)).
// With m = 1000*(N-1) that is the exact fraction (100019 + 19*m) / (99999 - m), rounded once to float32.
constexpr long long old_float_num(int n) { return 100019 + 19 * 1000LL * (clamp_level(n) - 1); }
constexpr long long old_float_den(int n) { return 99999 - 1000LL * (clamp_level(n) - 1); }
constexpr float old_float(int n) {
    // Both integers are exact in a double, and the division rounds once; the narrowing to float32 rounds a second time.
    // The test proves that no level lands on a float32 tie, so the result is the nearest float32 of the exact fraction.
    return static_cast<float>(static_cast<double>(old_float_num(n)) / static_cast<double>(old_float_den(n)));
}

// f(L) of a real-valued vanilla level, in double: (L-1)/(L+19).
constexpr double vanilla_factor(double vanilla_level) { return (vanilla_level - 1) / (vanilla_level + 19); }

// Relative change of the strength term 2^(3*f) that old_float(N) causes against the exact old(N): 2^(3*(f(old_float(N)) -
// (N-1)/100)) - 1. At most 2^(3*0.001/100) - 1, about 2.1e-5 (spec level-progression, "Strength by level": 0.01%).
inline double strength_error(int n) {
    return std::pow(2.0, 3.0 * (vanilla_factor(static_cast<double>(old_float(n))) - level_factor(n))) - 1.0;
}

// old_float(N) for N 1-100, evaluated by the compiler: the strength hooks read this table, so the value does not depend on the
// floating-point mode the mod's DLL is built with (the i686 MinGW default is x87, and a run-time division there could round twice).
constexpr std::array<float, kMaxLevel + 1> make_old_float_table() {
    std::array<float, kMaxLevel + 1> t{};
    for (int n = kMinLevel; n <= kMaxLevel; ++n) t[static_cast<std::size_t>(n)] = old_float(n);
    return t;
}
inline constexpr std::array<float, kMaxLevel + 1> kOldFloatTable = make_old_float_table();

// What a strength site writes: the level the game loaded as a float (the integer Creature+0x190 after cvtdq2ps) becomes
// old_float(clamp(level)). A vanilla creature above 100 (or below 1) counts as 100 (1), like every other formula. A value that is
// not a plausible level (a NaN, or outside the 32-bit range that cvtdq2ps can produce) is returned unchanged: a site that does not
// hold what the mapping says must not turn into a made-up level.
inline float strength_level(float level_as_float) {
    if (!(level_as_float >= -2147483648.0f && level_as_float <= 2147483648.0f)) return level_as_float;
    const long long n = static_cast<long long>(level_as_float);
    return kOldFloatTable[static_cast<std::size_t>(clamp_level(n))];
}

// creature_power (0x446510), replaced: a creature's power is its level, 1 to 100, with no float rounding (design D2a).
constexpr int creature_power_of(long long level) { return clamp_level(level); }

// The float32 sequence of creature_power (0x446510; can_equip_item 0x43ECDD runs the same one), step by step:
//   x = level - 1;  x *= 0.05;  x += 1;  q = 1/x;  y = 1 - q;  y *= 100;  y += 1;  truncate toward zero (cvttss2si).
// 0.05, 1 and 100 are float32 constants of the image (0x6FBDB4, 0x744D10, 0x6FC0B4). `nudges[i]` moves the result of
// step i by that many float32 steps (0 = exact), to stand for a rounding that differs by one unit in the last place.
// It only means the game's arithmetic when the compiler evaluates float expressions in float32 (FLT_EVAL_METHOD == 0):
// the i686 MinGW default is x87 (2), and its extended precision hides exactly the error this function exists to show.
// Build the caller with -msse2 -mfpmath=sse -ffp-contract=off; the formula test asserts FLT_EVAL_METHOD itself.
inline constexpr int kPowerSteps = 7;
using PowerNudges = std::array<int, kPowerSteps>;

inline float nudge_ulps(float value, int steps) {
    for (; steps > 0; --steps) value = std::nextafter(value, std::numeric_limits<float>::infinity());
    for (; steps < 0; ++steps) value = std::nextafter(value, -std::numeric_limits<float>::infinity());
    return value;
}

inline int vanilla_power_f32(float level, const PowerNudges& nudges = {}) {
    const float one = 1.0f, k005 = 0.05f, k100 = 100.0f;
    float x = nudge_ulps(level - one, nudges[0]);
    x = nudge_ulps(x * k005, nudges[1]);
    x = nudge_ulps(x + one, nudges[2]);
    const float q = nudge_ulps(one / x, nudges[3]);
    float y = nudge_ulps(one - q, nudges[4]);
    y = nudge_ulps(y * k100, nudges[5]);
    y = nudge_ulps(y + one, nudges[6]);
    return static_cast<int>(y);
}

// ------------------------------------------------------------------------------------------- experience

// X(L): the base kill XP of a level-L monster, (8 + 2L)/10 rounded half up (an integer: 1 for levels 1 to 3, 9 at level 40,
// 21 at level 100). The game keeps XP in whole numbers, so the table below is built from this whole number, and a monster of
// the player's own level then takes exactly K(N) kills (to within half a kill).
constexpr int base_kill_xp(int level) { return (13 + 2 * clamp_level(level)) / 10; }

// xp_to_next(N) = round half up of K(N) * X(N) for N 1-99, with K(N) = 26 * 2^(3*(N-1)/100) and X(N) = base_kill_xp (design D3).
// K grows with the item stat scale: a level is worth +2.1% strength, and costs 2.1% more kills than the one before. It is 26 kills
// at level 1, 72 at 50 and 200 at 99; level 63 takes 3,255 at-level kills in all (vanilla's level 33, the same power, takes 1,871),
// and level 100 takes 8,458. XP is 26 at level 1, 792 at level 50 and 4,190 at level 99: 118,224 in all.
// The values are a table, computed once in 60-digit decimal arithmetic (the nearest any value comes to a rounding boundary is
// 0.001), so no machine's pow can move one. The formula test recomputes the formula and compares. Level 100 is the cap and has no
// next level: 0 (so is any level above 100).
inline constexpr std::array<int, 99> kXpToNext = {{
    26, 27, 27, 55, 57, 58, 59, 60, 92,
    94, 96, 98, 100, 136, 139, 142, 145, 148,
    189, 193, 197, 201, 205, 252, 257, 262, 268,
    274, 326, 333, 340, 347, 354, 413, 422, 431,
    440, 449, 516, 527, 538, 549, 560, 636, 649,
    663, 677, 691, 776, 792, 809, 826, 843, 939,
    959, 979, 1000, 1021, 1129, 1153, 1177, 1202, 1227,
    1349, 1377, 1406, 1436, 1466, 1604, 1638, 1672, 1707,
    1743, 1898, 1938, 1979, 2020, 2063, 2238, 2285, 2333,
    2382, 2432, 2629, 2684, 2741, 2798, 2857, 3079, 3144,
    3210, 3277, 3346, 3596, 3672, 3749, 3828, 3908, 4190,
}};

constexpr int xp_to_next(int n) {
    const int c = clamp_level(n);
    return c >= kMaxLevel ? 0 : kXpToNext[static_cast<std::size_t>(c - 1)];
}

// The XP bar's divisor (creature_xp_to_next, 0x445360). The HUD divides the XP by it (0x490E41, 0x490E80, 0x491901, 0x49193C), so it
// must never be 0: at the cap xp_to_next is 0 and the XP is 0, and 0/0 is a NaN that skips the HUD's clamp to 1.0. The cap shows
// 1, an empty bar. Any level is accepted (the formulas clamp it to 1-100).
constexpr int hud_xp_to_next(long long level) {
    const int n = xp_to_next(clamp_level(level));
    return n > 0 ? n : 1;
}

// The result of the replaced creature_level_up (design D3): vanilla's `while xp >= xp_to_next(level): xp -= it, level++`, with
// the cap. `gained` is the number of levels climbed; the hook restores HP only when it is above 0.
struct LevelUp {
    int level;
    int xp;
    int gained;
    friend constexpr bool operator==(const LevelUp&, const LevelUp&) = default;
};

// A level below 1 is left alone, as vanilla's `0 < level` guard does. A level from 100 up gains nothing and its XP is set to 0
// (level-progression, "Level range and cap"): that includes the remainder of a climb that ends at 100. A level above 100
// (a vanilla pet) keeps its number here: the game caps a pet at its owner's level, and the load check clamps the player.
constexpr LevelUp apply_level_up(int level, int xp) {
    if (level < kMinLevel) return {level, xp, 0};
    int gained = 0;
    while (level < kMaxLevel && xp >= xp_to_next(level)) {
        xp -= xp_to_next(level);
        ++level;
        ++gained;
    }
    if (level >= kMaxLevel) xp = 0;
    return {level, xp, gained};
}

// The load check of a marked character (level-compat, "Values in range on load"): a level outside 1 to 100 is clamped into it, and
// XP at or above the level's xp_to_next is lowered to one less (XP of a level-100 character to 0). Negative XP becomes 0. The two
// flags say what was changed, for the message.
struct LoadCheck {
    int level;
    int xp;
    bool level_changed;
    bool xp_changed;
    friend constexpr bool operator==(const LoadCheck&, const LoadCheck&) = default;
};

constexpr LoadCheck check_loaded(long long level, long long xp) {
    const int l = clamp_level(level);
    long long x = xp;
    if (l >= kMaxLevel || x < 0) x = 0;
    else if (x >= xp_to_next(l)) x = xp_to_next(l) - 1;
    return {l, static_cast<int>(x), l != level, x != xp};
}

// What a monster pays (level-progression, "Kill experience"). The flags are the ones vanilla multiplies by: the ten
// large kinds (x20), appearance flag 0x200 (x10), and appearance flag 0x800 (pays nothing). power_base is the "+p"
// of the monster, 0 to 4.
struct KillXpInput {
    int level = 1;
    int power_base = 0;
    bool large_kind = false;
    bool flag_x10 = false;
    bool pays_nothing = false;
};

inline int kill_xp(const KillXpInput& in) {
    if (in.pays_nothing) return 0;
    const int p = in.power_base < 0 ? 0 : in.power_base > 4 ? 4 : in.power_base;
    double plain = base_kill_xp(in.level);
    if (in.large_kind) plain *= 20;
    if (in.flag_x10) plain *= 10;
    const int plain_xp = static_cast<int>(plain);
    const int xp = static_cast<int>(std::floor(plain * std::pow(2.0, p / 4.0) + 0.5));
    // The base is a whole number of XP (1 for levels 1 to 3), so 2^(p/4) alone rounds a +1 or +2 monster back to the plain payout
    // there. A "+p" monster pays at least one XP more than the same monster without it.
    return (p > 0 && xp <= plain_xp) ? plain_xp + 1 : xp;
}

// The appearance flags (Creature+0x7E, data.appearance.flags) that applyHit's death branch tests (0x594BAE to 0x594BD0).
inline constexpr unsigned kKillXpX10Flag = 0x200;
inline constexpr unsigned kKillXpNoneFlag = 0x800;

// kill_xp for a victim as the game holds it: its raw level (any value; the formulas clamp it to 1-100, so a vanilla-scale monster
// pays like a level-100 one until 5.1), its power_base byte, its appearance flags and whether is_giant_creature says it is one of the
// ten large kinds. Applied the way vanilla does, one factor after the other (a large kind with flag 0x200 pays x200).
inline int kill_xp_of_victim(long long level, unsigned power_base, unsigned appearance_flags, bool large_kind) {
    KillXpInput in;
    in.level = clamp_level(level);
    in.power_base = power_base > 4 ? 4 : static_cast<int>(power_base);
    in.large_kind = large_kind;
    in.flag_x10 = (appearance_flags & kKillXpX10Flag) != 0;
    in.pays_nothing = (appearance_flags & kKillXpNoneFlag) != 0;
    return kill_xp(in);
}

// The bonus experience of a zone-completion kill (the "Defeat X" quest; design D3): a tenth of the XP that a character of
// the quest zone's level needs for the next level, whoever kills the target. A level-55 quest pays xp_to_next(55)/10, so it pays more
// than a level-54 one and less than a level-56 one, and about a tenth of a level to a character of its own level. Rounded half up. A
// level above 98 pays like level 99, since level 100 is the cap and has no next level (xp_to_next(100) is 0).
constexpr int quest_bonus_xp(long long zone_level) {
    const int c = clamp_level(zone_level);
    return (xp_to_next(c < kMaxLevel ? c : kMaxLevel - 1) + 5) / 10;
}

// -------------------------------------------------------------------------------------- creature levels

struct LevelRange {
    int lo;
    int hi;
    friend constexpr bool operator==(const LevelRange&, const LevelRange&) = default;
};

// The range of mod levels for a vanilla range [lo, hi]: [power(lo), power(hi)].
constexpr LevelRange convert_range(int vanilla_lo, int vanilla_hi) { return {power(vanilla_lo), power(vanilla_hi)}; }

// The ten vanilla per-kind ranges (Server.exe 0x40EA30 and Cube.exe 0x444610 have the same table): the default
// range 2-4 and the nine tiers of the named kinds.
inline constexpr std::array<LevelRange, 10> kVanillaRanges = {{
    {2, 4}, {3, 6}, {6, 9}, {9, 14}, {14, 21}, {21, 31}, {31, 47}, {47, 81}, {81, 180}, {180, 19981},
}};

// The mod ranges of kVanillaRanges, in order: 5-14, 10-21, 21-29, 29-40, 40-51, 51-61, 61-70, 70-81, 81-90, 90-100.
constexpr std::array<LevelRange, 10> converted_ranges() {
    std::array<LevelRange, 10> out{};
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = convert_range(kVanillaRanges[i].lo, kVanillaRanges[i].hi);
    return out;
}

// A survey of the live creatures, for the dev command `levels creatures`: how many, their levels, and per entity type the
// count, the levels and the "+p" seen. The spec says no creature has a level outside 1-100, so the first line counts them.
struct CreatureSurvey {
    struct Kind {
        int count = 0;
        int lo = std::numeric_limits<int>::max(), hi = std::numeric_limits<int>::min();
        int p_lo = 255, p_hi = 0;
    };
    std::map<unsigned, Kind> kinds;
    int total = 0, outside = 0;
    int lo = std::numeric_limits<int>::max(), hi = std::numeric_limits<int>::min();

    void add(unsigned entity_type, int level, int power_base) {
        Kind& k = kinds[entity_type];
        ++k.count;
        k.lo = std::min(k.lo, level);
        k.hi = std::max(k.hi, level);
        k.p_lo = std::min(k.p_lo, power_base);
        k.p_hi = std::max(k.p_hi, power_base);
        ++total;
        if (level < kMinLevel || level > kMaxLevel) ++outside;
        lo = std::min(lo, level);
        hi = std::max(hi, level);
    }

    std::vector<std::string> lines() const {
        std::vector<std::string> out;
        char buf[160];
        if (total == 0) {
            out.push_back("level_rework: creatures: none");
            return out;
        }
        std::snprintf(buf, sizeof buf, "level_rework: creatures: %d, levels %d to %d, %d outside 1-100", total, lo, hi, outside);
        out.push_back(buf);
        for (const auto& [type, k] : kinds) {
            std::snprintf(buf, sizeof buf, "level_rework: creature type %u: %d, levels %d to %d, +p %d to %d", type, k.count, k.lo, k.hi, k.p_lo, k.p_hi);
            out.push_back(buf);
        }
        return out;
    }
};

// A whole number, evenly distributed over [range.lo, range.hi], from any unsigned random value.
constexpr int roll_level(const LevelRange& range, std::uint32_t random) {
    const std::uint32_t span = static_cast<std::uint32_t>(range.hi - range.lo) + 1;
    return range.lo + static_cast<int>(random % span);
}

// Area ladder. The game's region generator runs a counter i from 0 to 63 over the missions sorted by distance, and only an
// EVEN i gives a mission an area level: at most 32 areas, at i = 0, 2, ..., 62 (a mission with (i >> 1) odd is a dungeon). The mod
// level of the area at counter i is floor(1 + 99*(i/2)/31), so the areas climb in even steps from 1 to 100. The argument is the game's own counter; an odd value rounds down.
constexpr int kAreaLastCounter = 62;

constexpr int area_level(int counter) {
    const int i = counter < 0 ? 0 : counter > kAreaLastCounter ? kAreaLastCounter : counter;
    return 1 + 99 * (i / 2) / 31;
}

// Vanilla's level of the area at counter i, int((1/(1 - i/64) - 1)*20 + 1) = 1 + floor(20*i/(64-i)), 1 to 621 at the last even counter.
// The "+p" roll still thresholds on this.
constexpr int vanilla_area_level(int counter) {
    const int i = counter < 0 ? 0 : counter > kAreaLastCounter ? kAreaLastCounter : counter;
    return 1 + 20 * i / (64 - i);
}

// The "+p" range vanilla rolls for a vanilla area level (creature-levels, "Area and dungeon levels").
constexpr LevelRange plus_range(int vanilla_level) {
    if (vanilla_level < 5) return {0, 0};
    if (vanilla_level < 10) return {0, 1};
    if (vanilla_level < 15) return {0, 2};
    if (vanilla_level < 19) return {1, 3};
    return {1, 4};
}

// The game rolls "+p" by comparing the area level in memory with 5, 10, 15 and 19 (eight compares, four for a plain mission and four for
// a dungeon). The mod stores mod levels there, so each vanilla threshold T becomes the mod level of the first even counter whose
// vanilla level reaches T: the compares then split the areas exactly as vanilla does (the ladder rises with the counter, so the
// split is the same). The values are 20, 32, 45 and 52.
constexpr int plus_threshold(int vanilla_threshold) {
    for (int i = 0; i <= kAreaLastCounter; i += 2)
        if (vanilla_area_level(i) >= vanilla_threshold) return area_level(i);
    return area_level(kAreaLastCounter) + 1;
}
constexpr int kPlusThresholds[4] = {plus_threshold(5), plus_threshold(10), plus_threshold(15), plus_threshold(19)};

// The "+p" range for a mod area level, by the patched thresholds (what the game rolls after 5.2's patch).
constexpr LevelRange plus_range_mod(int mod_level) {
    if (mod_level < kPlusThresholds[0]) return {0, 0};
    if (mod_level < kPlusThresholds[1]) return {0, 1};
    if (mod_level < kPlusThresholds[2]) return {0, 2};
    if (mod_level < kPlusThresholds[3]) return {1, 3};
    return {1, 4};
}

// Monster ability rank: vanilla's rank-0 rule level/2 + power_base + 1, on the vanilla level floor(old(N)).
// The half is an integer halving in vanilla (cdq, sub eax,edx, sar eax,1 at 0x43F643 and 0x447EB5: a shift for a level above 0).
constexpr int ability_rank(int n, int power_base) {
    const int p = power_base < 0 ? 0 : power_base > 4 ? 4 : power_base;
    return old_floor(n) / 2 + p + 1;
}

// What the two rank sites write into EAX (M4): the vanilla level of a level-N creature. The displaced instructions go on to
// halve it and add power_base + 1, so the rank is ability_rank(n, power_base). N is clamped to 1-100 like every input level.
constexpr int ability_site_level(int n) { return old_floor(n); }

// ---------------------------------------------------------------------------------------------- items

// The vanilla level used to make an item from a creature, dungeon or area of level N: the highest whole vanilla
// level whose power is at most N. ceil(old(N+1)) - 1 = ceil(20*N/(100-N)) for N < 100, and 1981 for N = 100.
constexpr int item_level(int n) {
    const int c = clamp_level(n);
    if (c >= kMaxLevel) return 1981;
    const long long num = 20LL * c;
    const long long den = 100 - c;
    return static_cast<int>((num + den - 1) / den);
}

// A mod item stores 2000 + N (N = 1-100, design D5 and decision 5 of the review). Vanilla stores 1 to 1981, and an upgrade adds at most 3.2
// to the float that the item getters hand to stat_scale, so no vanilla value reaches kModItemFloatMin. The stored level of an item
// the game makes is therefore never mistaken for a vanilla one, and every vanilla level keeps its meaning.
inline constexpr long long kModItemBase = 2000;
inline constexpr double kModItemFloatMin = 1992.0;   // above 1981 + 3.2, below 2001: a float level above this is a mod item's
constexpr long long item_stored_level(int n) { return kModItemBase + clamp_level(n); }

// An item's level in the mod, 1 to 100: N for a mod item (stored 2001 and up, clamped to 100), power(stored level) for a vanilla item.
// A pet item's level is its stored level, clamped.
constexpr int item_mod_level(long long stored_level) {
    return stored_level > kModItemBase ? clamp_level(stored_level - kModItemBase) : power(stored_level);
}

// What stat_scale uses in place of f(level): one tier per mod level, (M-1)/100 (design D5).
// L is the float the getters pass, the stored level plus 0.1 per upgrade. A mod item (L above kModItemFloatMin) is level L - 2000, upgrades
// included; a vanilla item is the power of L, whole: floor(100*f(L) + 1), so a stored 500 (power 97) has the stats of a mod level-97 item.
// Never below 1. Not capped at 100: a fully upgraded level-100 item is stronger by 2^(3*0.032).
inline double item_stat_level(double l) {
    if (l > kModItemFloatMin) return std::max(1.0, l - static_cast<double>(kModItemBase));
    if (l < 1.0) return 1.0;
    // 100*(L-1)/(L+19) + 1, a whole number at an exact power boundary (L = 21 gives 51): the epsilon keeps rounding from dropping it by one.
    return std::floor(100.0 * (l - 1.0) / (l + 19.0) + 1.0 + 1e-9);
}
// std::pow, not std::exp2: the MinGW i686 exp2 is off by up to 2% (exp2(2.88) = 7.3759 against 7.3615), enough to show in the game.
inline double item_stat_factor(double mod_level) { return std::pow(2.0, 3.0 * (mod_level - 1.0) / 100.0); }
// stat_scale for an item: the factor of its level times 2^(rarity/4).
inline double item_stat_scale(double l, int rarity) { return item_stat_factor(item_stat_level(l)) * std::pow(2.0, rarity / 4.0); }
constexpr int pet_item_mod_level(long long stored_level) { return clamp_level(stored_level); }

// The six creature partners on the character sheet (stat_scale(Creature+0x190, 0) beside each item rating): the rating compares an
// item's scale with the creature's. The items are on the mod's tiers now, so the creature's level N takes the same tier: the stats of a
// level-N item, rarity 0. Not item_stat_scale, which reads a float below kModItemFloatMin as a vanilla stored level.
inline double creature_stat_scale(double level, int rarity) {
    return item_stat_factor(static_cast<double>(clamp_level(static_cast<long long>(std::lround(level))))) * std::pow(2.0, rarity / 4.0);
}

// The adaption screen (design decision 6). The game's own loop runs on the level the hook gives it: M = the item's mod level in place
// of the stored level, so the price is vanilla's formula on M: N - M steps of 2 * 2^((rarity - 1 + M) / 4), each added to a float and
// truncated (cvttss2si), 0 when M is N or more and at least 2 otherwise (the smallest step is 2 * 2^0). The mod's coin-check hook relies on that: a
// price of 0 is the one that means "no adaption". This is the model the test checks; the mod does not call it.
inline int item_adaption_price(int mod_level, int player_level, int rarity) {
    const int m = clamp_level(mod_level);
    const int n = clamp_level(player_level);
    if (m >= n) return 0;
    const float exponent = static_cast<float>(rarity - 1 + m) * 0.25f;
    const float step = static_cast<float>(std::pow(2.0, static_cast<double>(exponent))) * 2.0f;
    float total = 0.0f;
    for (int i = m; i < n; ++i) {
        const float next = total + step;
        total = next >= 2147483520.0f ? 2147483520.0f : static_cast<float>(static_cast<long long>(next));
    }
    return static_cast<int>(total);
}

// What the confirmed adaption stores over a gear item's level word (the store at 0x47CCFE; ESI is the player's level N): `2000 + N` when the
// item's mod level is below N, else its stored level again, so a level at or above N is never lowered (a vanilla item of stored 500 stays 500).
constexpr long long item_adaption_stored(long long stored_level, long long player_level) {
    const int n = clamp_level(player_level);
    return item_mod_level(stored_level) < n ? item_stored_level(n) : stored_level;
}

// The gear a creature wears. spawn_equipment (0x5C6170) gives each of a Spawn's nine worn items the Spawn's own level word (+0x34, a
// mod level N) as its level, and the creature set-up re-rolls it downward (item_level_reroll, window 0.05). Left as it is, the word is read as a
// vanilla stored level: a level-55 creature wears power 73 gear and drops items of power 68 to 73. The hook rewrites the word the game wrote:
// `2000 + N` once the item scale is installed (item_level(N) before), so that the re-roll and the drop stay in the mod's scale. A word that is
// not the Spawn's level (an empty slot, an item already converted, a level above 2000) is left alone, so a second call changes nothing.
constexpr long long worn_item_stored(long long stored_level, long long spawn_level, bool scale_installed) {
    if (stored_level != spawn_level || stored_level < 1 || stored_level > kModItemBase) return stored_level;
    return scale_installed ? item_stored_level(static_cast<int>(spawn_level)) : item_level(static_cast<int>(spawn_level));
}

// item_level_reroll (0x4C7D20) in the mod's scale: vanilla re-rolls an item's level between f - window and, when `upper` is set, f + window
// (the cap 0x701A24 is 0.9999) on the power scale, and f = (M-1)/100, so the window is a whole number of mod levels: round(100*window), 5 for the
// kill drop's 0.05. Both ends are clamped to 1-100; vanilla's level 1 floor and its early return below level 2 are the range [1, 1] here.
inline LevelRange item_reroll_range(int mod_level, double window, bool upper) {
    const int m = clamp_level(mod_level);
    const int r = static_cast<int>(std::lround(100.0 * window));
    return {clamp_level(m - r), upper ? clamp_level(m + r) : m};
}

// The equip gate for every item but a pet (D5): the item's level in the mod (its power) is at most the character's level itself.
// Vanilla compares power(item level) with power(character level), which lets a level-50 character use power-72 items.
constexpr bool equip_level_ok(long long item_level_stored, long long character_level) {
    return item_mod_level(item_level_stored) <= clamp_level(character_level);
}

// A pet item is an ItemData of type 0x13 (M13). The equip gate lets a character of level N use it only if its mod level is at
// most N (vanilla compares power(item level) with power(N), which a level-600 pet from a vanilla world would fail at N = 100).
inline constexpr unsigned kPetItemType = 0x13;
constexpr bool pet_equip_level_ok(long long item_level_stored, long long character_level) {
    return pet_item_mod_level(item_level_stored) <= character_level;
}

// --------------------------------------------------------------------------------------- console text

// The `levels` command's status line. `level` and `xp` are the game's raw values; the formulas clamp the level to 1-100.
inline std::string status_text(long long level, long long xp) {
    const int n = clamp_level(level);
    char buf[192];
    int len = std::snprintf(buf, sizeof buf, "level_rework: level %lld, XP %lld, xp_to_next %d, level factor %.2f", level, xp,
                            xp_to_next(n), level_factor(n));
    if (n == kMaxLevel && len > 0 && len < static_cast<int>(sizeof buf)) len += std::snprintf(buf + len, sizeof buf - len, " (cap)");
    std::string out(buf);
    if (level != n) out += " [outside 1-100: counted as " + std::to_string(n) + "]";
    return out;
}

// `levels xp <amount>`: the amount is a whole number from 1 to 1,000,000,000 (a dev command: nothing larger is useful).
// Returns 0 when the text is not such a number.
inline long long parse_xp_amount(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.empty() || text.size() > 10) return 0;
    long long v = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
    }
    return v >= 1 && v <= 1'000'000'000LL ? v : 0;
}

// The line `levels xp <amount>` logs after the award: the level and XP before and after, and the player's HP beside the game's own
// max HP, so that "its HP equals its new max HP" can be read from the log.
inline std::string award_text(long long amount, int level_before, int xp_before, int level_after, int xp_after, float hp, float max_hp) {
    char buf[224];
    std::snprintf(buf, sizeof buf, "level_rework: awarded %lld XP: level %d XP %d -> level %d XP %d, hp %.1f of max %.1f", amount, level_before,
                  xp_before, level_after, xp_after, static_cast<double>(hp), static_cast<double>(max_hp));
    return buf;
}

inline constexpr const char* kXpNeedsOption =
    "level_rework: levels xp is refused: the option dev_commands is off (set it to true in kyubu/config/level_rework.toml)";

// ---------------------------------------------------------------------------------------- protocol version (design D7)

// The version a refusing server reports to the client in place of vanilla's 3. 0x4B4C = "KL", then the
// marker's format number (level-compat spec). Client: the 4-byte immediate of `mov [ebp-0x25F4], 3` at 0x470159 (Cube.exe).
// The join gate is the loader's (mod.toml `gate = true`; loader/src/game/join_gate.cpp
// derives the value and patches both ends). kProtocolVersion is only the version a refused client is told the server has (reply 17).
inline constexpr uint32_t kProtocolVersion = 0x4B4C0001;
// The reply of a modded server to a client of the wrong version: the client's own "different version" reply, followed by the
// server's version. Vanilla's refusal is a bare 3.
inline constexpr uint32_t kRefusalReply = 17;

// The little-endian bytes of a version as the game stores and sends it: what patch_bytes writes over the immediate.
constexpr std::array<uint8_t, 4> protocol_version_bytes(uint32_t version) {
    return {static_cast<uint8_t>(version), static_cast<uint8_t>(version >> 8), static_cast<uint8_t>(version >> 16),
            static_cast<uint8_t>(version >> 24)};
}

// The server's level check (design D7, spec "Server checks a player's level"): a creature update whose level is outside 1 to 100.
constexpr bool player_level_refused(int32_t level) { return level < kMinLevel || level > kMaxLevel; }

}  // namespace level_rework
