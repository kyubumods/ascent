// Formula test of ascent. No game needed: levels.hpp, difficulty.hpp, the save marker and the record reader have no game access.
// Each TEST_CASE names what it checks.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <cfloat>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <cstring>
#include <set>
#include <string>

#include "difficulty.hpp"
#include "levels.hpp"
#include "marker.hpp"
#include "marker_scan.hpp"
#include "ascent_record.hpp"

using namespace ascent;

namespace {

// a/b == c/d for exact fractions.
bool same_fraction(long long a, long long b, long long c, long long d) { return a * d == c * b; }

}  // namespace

TEST_CASE("power is exact at every level, checked by cross-multiplication") {
    // power(L) = k  <=>  k-1 <= 100*(L-1)/(L+19) < k  <=>  (k-1)*(L+19) <= 100*(L-1) < k*(L+19)
    for (long long l = 1; l <= 30000; ++l) {
        const long long k = power(l);
        CAPTURE(l);
        CHECK((k - 1) * (l + 19) <= 100 * (l - 1));
        CHECK(100 * (l - 1) < k * (l + 19));
        CHECK(k >= 1);
        CHECK(k <= 100);
    }
}

TEST_CASE("power at the ends of the vanilla ranges") {
    CHECK(power(1) == 1);
    CHECK(power(2) == 5);   // level 2 is already power 5
    CHECK(power(21) == 51);
    CHECK(power(1981) == 100);
    CHECK(power(1980) == 99);
    CHECK(power(19981) == 100);
    CHECK(power(0) == 1);   // clamped
    CHECK(power(-7) == 1);
}

TEST_CASE("old(N) is the real vanilla level whose curve value is (N-1)/100") {
    CHECK(old_level(1) == doctest::Approx(1.0));
    CHECK(old_level(51) == doctest::Approx(21.0));
    CHECK(old_level(100) == doctest::Approx(1981.0));
    CHECK(old_floor(51) == 21);
    CHECK(old_floor(100) == 1981);
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        // f(old) = (old-1)/(old+19) with old = a/b is (a-b)/(a+19*b); it must equal (N-1)/100 exactly.
        const long long a = old_num(n), b = old_den(n);
        CHECK(same_fraction(a - b, a + 19 * b, n - 1, 100));
        CHECK(old_floor(n) >= 1);
    }
}

TEST_CASE("Level 51 equals vanilla level 21, level 100 equals vanilla level 1981 (level factor)") {
    // A level term f(L) = (L-1)/(L+19): the mod's factor (N-1)/100 must be the same fraction.
    CHECK(same_fraction(51 - 1, 100, 21 - 1, 21 + 19));
    CHECK(same_fraction(100 - 1, 100, 1981 - 1, 1981 + 19));
    CHECK(level_factor(51) == doctest::Approx(0.5));
    CHECK(level_factor(100) == doctest::Approx(0.99));
    CHECK(level_factor(1) == 0.0);
}

TEST_CASE("Levels between vanilla powers") {
    // Level 3 lies between vanilla levels 1 and 2 (powers 1 and 5): f(1) = 0 < 0.02 < f(2) = 1/21.
    CHECK(level_factor(3) == doctest::Approx(0.02));
    CHECK(level_factor(3) > 0.0);
    CHECK(level_factor(3) < 1.0 / 21.0);
    CHECK(old_level(3) > 1.0);
    CHECK(old_level(3) < 2.0);
    // The factor rises with every level, while power() stays flat over some of them.
    for (int n = 2; n <= 100; ++n) CHECK(level_factor(n) > level_factor(n - 1));
}

// ------------------------------------------------------------------------------------ float32

// The emulation is only the game's arithmetic when floats are evaluated as float32. The i686 MinGW default is x87, which
// hides the rounding that these tests are about: build with -msse2 -mfpmath=sse -ffp-contract=off (CMakeLists.txt does).
#ifdef FLT_EVAL_METHOD
static_assert(FLT_EVAL_METHOD == 0, "build the formula test with -msse2 -mfpmath=sse -ffp-contract=off");
#endif

namespace {

// The levels that the game's creature_power turns into N-1 when it gets the exact old(N) rounded to float32.
const std::set<int> kBrokenLevels = {2, 3, 5, 9, 10, 12, 15, 17, 21, 22, 28, 29, 35, 48, 49, 55, 68};

}  // namespace

TEST_CASE("The emulation of creature_power returns what the game returned") {
    // What the game's own function returns for levels 0, 1, 2, 21, 22, 51, 100, 981, 1981.
    CHECK(vanilla_power_f32(0.0f) == -4);
    CHECK(vanilla_power_f32(1.0f) == 1);
    CHECK(vanilla_power_f32(2.0f) == 5);
    CHECK(vanilla_power_f32(21.0f) == 51);
    CHECK(vanilla_power_f32(22.0f) == 52);
    CHECK(vanilla_power_f32(51.0f) == 72);
    CHECK(vanilla_power_f32(100.0f) == 84);
    CHECK(vanilla_power_f32(981.0f) == 99);
    CHECK(vanilla_power_f32(1981.0f) == 100);
    CHECK(vanilla_power_f32(3.0f) == 10);   // = power(3), the exact integer rule
}

TEST_CASE("old_float(N) is the real level at power fraction N + 0.001, rounded to float32") {
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        const long long num = old_float_num(n), den = old_float_den(n);
        // Exact: f = (L-1)/(L+19) with L = num/den is (num-den)/(num+19*den), and it must be (1000*(N-1)+1)/100000.
        CHECK((num - den) * 100000 == (1000LL * (n - 1) + 1) * (num + 19 * den));
        // Nearest float32 of num/den: the halfway points to the two neighbours (25-bit values, exact in a double) lie
        // strictly on either side of it. Multiplying by den stays exact (at most 42 bits), so this is exact arithmetic,
        // and strict inequalities also prove that no level is a tie.
        const float c = old_float(n);
        const double below = (static_cast<double>(c) + static_cast<double>(std::nextafter(c, 0.0f))) / 2;
        const double above = (static_cast<double>(c) + static_cast<double>(std::nextafter(c, 1e30f))) / 2;
        CHECK(below * static_cast<double>(den) < static_cast<double>(num));
        CHECK(static_cast<double>(num) < above * static_cast<double>(den));
        // It sits above the exact old(N), by 0.001 power units: at least one float32 step at the top (1983).
        CHECK(static_cast<double>(c) > old_level(n));
        if (n > 1) CHECK(c > old_float(n - 1));
    }
    CHECK(old_float(1) == doctest::Approx(1.0002).epsilon(1e-6));
    CHECK(old_float(51) == doctest::Approx(21.0008).epsilon(1e-6));   // 1050019/49999: old(51) = 21 plus 8e-4
    CHECK(old_float(100) == doctest::Approx(1983.002).epsilon(1e-6));
    CHECK(old_float(0) == old_float(1));     // every input level is clamped
    CHECK(old_float(250) == old_float(100));
}

TEST_CASE("The game's power sequence returns N on old_float(N), for every N, exactly and perturbed") {
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        const float level = old_float(n);
        CHECK(vanilla_power_f32(level) == n);
    }
    // Every operation of the sequence moved by -1, 0 or +1 float32 steps, in every combination: 3^7 = 2187 per level.
    int checked = 0, wrong = 0;
    for (int n = 1; n <= 100; ++n) {
        const float level = old_float(n);
        PowerNudges nudges{};
        for (int combo = 0; combo < 2187; ++combo) {
            int rest = combo;
            for (int& slot : nudges) {
                slot = rest % 3 - 1;
                rest /= 3;
            }
            ++checked;
            if (vanilla_power_f32(level, nudges) != n) {
                ++wrong;
                INFO("level " << n << ", nudges " << nudges[0] << nudges[1] << nudges[2] << nudges[3] << nudges[4] << nudges[5] << nudges[6]);
                CHECK(vanilla_power_f32(level, nudges) == n);
            }
        }
    }
    CHECK(checked == 218700);
    CHECK(wrong == 0);
}

TEST_CASE("The exact old(N) rounded to float32 fails at 17 levels (the test sees the problem)") {
    std::set<int> failing;
    for (int n = 1; n <= 100; ++n) {
        const int got = vanilla_power_f32(static_cast<float>(old_level(n)));
        CAPTURE(n);
        if (got != n) {
            failing.insert(n);
            CHECK(got == n - 1);   // it is always one short, never off by more
        }
    }
    CHECK(failing == kBrokenLevels);
    CHECK(failing.size() == 17);
    // old_float fixes every one of them.
    for (int n : kBrokenLevels) {
        CAPTURE(n);
        CHECK(vanilla_power_f32(old_float(n)) == n);
    }
    // And the same sequence without bias is the one that perturbation breaks at level 1 (exactly 1.0 sits on the
    // boundary, and a result one step below truncates to 0).
    PowerNudges down{};
    down[6] = -1;
    CHECK(vanilla_power_f32(1.0f, down) == 0);
    CHECK(vanilla_power_f32(old_float(1), down) == 1);
}

TEST_CASE("old_float changes the strength by at most 2.1e-5") {
    double worst = 0;
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        const double err = strength_error(n);
        CHECK(err >= 0.0);                  // the bias is upward
        CHECK(std::fabs(err) < 2.1e-5);     // 2^(3*0.001/100) - 1 = 2.08e-5
        CHECK(std::fabs(err) < 1e-4);       // under 0.01%
        if (std::fabs(err) > worst) worst = std::fabs(err);
    }
    CHECK(worst > 2.0e-5);   // the bound is tight, so a wrong bias would not pass unseen
    CHECK(std::pow(2.0, 3 * 0.001 / 100) - 1 == doctest::Approx(2.0794e-5).epsilon(1e-3));
}

namespace {

// What the table must equal: round half up of 26 * 2^(3*(n-1)/100) * base_kill_xp(n), in double (the table itself is exact; no value
// is within 0.001 of a rounding boundary, so double is enough to see a wrong entry).
double kills_per_level(int n) { return 26.0 * std::pow(2.0, 3.0 * (n - 1) / 100.0); }

// Vanilla's at-level kills to reach vanilla level L, per the HUD's XP table int(1000 f + 50) and the kill XP max(1, 20 f).
double vanilla_kills_to_level(int level) {
    double kills = 0;
    for (int l = 1; l < level; ++l) {
        const double f = vanilla_factor(l);
        kills += static_cast<int>(1000 * f + 50) / std::max(1.0, 20 * f);
    }
    return kills;
}

// At-level kills to reach level N of the mod: the sum of K(1..N-1).
double kills_to(int n) {
    double k = 0;
    for (int l = 1; l < n; ++l) k += static_cast<double>(xp_to_next(l)) / base_kill_xp(l);
    return k;
}

}  // namespace

TEST_CASE("The ramp in the table test") {
    double sum = 0;
    for (int n = 1; n <= 99; ++n) {
        CAPTURE(n);
        const double ratio = static_cast<double>(xp_to_next(n)) / base_kill_xp(n);
        CHECK(std::fabs(ratio - kills_per_level(n)) <= 0.5);
        sum += ratio;
    }
    CHECK(sum >= 8300.0);
    CHECK(sum <= 8600.0);
}

TEST_CASE("xp_to_next at named levels, and its total") {
    CHECK(xp_to_next(1) == 26);
    CHECK(xp_to_next(2) == 27);
    CHECK(xp_to_next(50) == 792);
    CHECK(xp_to_next(99) == 4190);
    CHECK(base_kill_xp(1) == 1);
    CHECK(base_kill_xp(3) == 1);
    CHECK(base_kill_xp(4) == 2);
    CHECK(base_kill_xp(40) == 9);
    CHECK(base_kill_xp(100) == 21);
    // Kills per level (K, rounded): 26 at level 1, 72 at level 50, 200 at level 99.
    CHECK(std::lround(kills_per_level(1)) == 26);
    CHECK(std::lround(kills_per_level(50)) == 72);
    CHECK(std::lround(kills_per_level(99)) == 200);
    // The total is about 118 thousand XP.
    long long total = 0;
    for (int n = 1; n <= 99; ++n) total += xp_to_next(n);
    CHECK(total == 118'224);
    // Every value is the real-valued product rounded to a whole number, and the table never falls.
    for (int n = 1; n <= 99; ++n) {
        CAPTURE(n);
        const double exact = kills_per_level(n) * base_kill_xp(n);
        CHECK(std::fabs(xp_to_next(n) - exact) <= 0.5 + 1e-6);
        if (n > 1) CHECK(xp_to_next(n) >= xp_to_next(n - 1));   // levels 2 and 3 both need 27 (the payout is the same whole number)
    }
}

TEST_CASE("The pace against vanilla") {
    // Level 63 has the power of vanilla level 33 (power 62; 34 is 63): 1.5 to 2 times its at-level kills.
    const double v33 = vanilla_kills_to_level(33);
    CHECK(v33 == doctest::Approx(1871).epsilon(0.01));
    CHECK(kills_to(63) >= 1.5 * v33);
    CHECK(kills_to(63) <= 2.0 * v33);
    // The early game is quick: level 2 after 26 kills, level 5 (vanilla's level 2, 50 kills) within 2.5 times vanilla.
    CHECK(kills_to(2) == doctest::Approx(26.0).epsilon(0.01));
    CHECK(kills_to(5) <= 2.5 * vanilla_kills_to_level(2));
    // Power 34 is vanilla level 11: the climb there takes at most 2.5 times as long.
    CHECK(kills_to(34) <= 2.5 * vanilla_kills_to_level(11));
    // The whole climb is a long endeavour, but far from vanilla's 100,000 kills.
    CHECK(kills_to(100) > 8000);
    CHECK(kills_to(100) < 9000);
}

TEST_CASE("The first level in game") {
    // 26 kills of 1 XP against 26 XP; the 25th kill is not enough.
    KillXpInput in;
    in.level = 1;
    CHECK(kill_xp(in) == 1);
    CHECK(25 * kill_xp(in) < xp_to_next(1));
    CHECK(26 * kill_xp(in) >= xp_to_next(1));
}

TEST_CASE("Kill XP examples") {
    KillXpInput plus4;
    plus4.level = 40;
    plus4.power_base = 4;
    CHECK(kill_xp(plus4) == 18);   // a plus-four monster: 2 x 9

    KillXpInput troll;
    troll.level = 40;
    troll.large_kind = true;
    CHECK(kill_xp(troll) == 180);   // a large kind: 20 x 9

    KillXpInput plain;
    plain.level = 40;
    CHECK(kill_xp(plain) == 9);   // everyone who fought gets this

    KillXpInput x10 = plain;
    x10.flag_x10 = true;
    CHECK(kill_xp(x10) == 90);

    KillXpInput none = plain;
    none.pays_nothing = true;
    none.large_kind = true;
    CHECK(kill_xp(none) == 0);

    // 2^(p/4), rounded, for p 0 to 4 at level 40.
    CHECK(kill_xp({40, 0}) == 9);
    CHECK(kill_xp({40, 1}) == std::lround(9 * std::pow(2.0, 0.25)));
    CHECK(kill_xp({40, 2}) == std::lround(9 * std::pow(2.0, 0.5)));
    CHECK(kill_xp({40, 3}) == std::lround(9 * std::pow(2.0, 0.75)));
    CHECK(kill_xp({40, 4}) == 18);
    // A "+p" monster pays at least one XP more than the plain one: the whole-number base would round it back at levels 1 to 3.
    CHECK(kill_xp({1, 0}) == 1);
    CHECK(kill_xp({1, 1}) == 2);
    CHECK(kill_xp({1, 2}) == 2);
    CHECK(kill_xp({1, 3}) == 2);
    CHECK(kill_xp({1, 4}) == 2);
    CHECK(kill_xp({4, 1}) == 3);   // base 2: 2.38 rounds to 2, so the minimum applies
    for (int level = 1; level <= 100; ++level)
        for (int p = 1; p <= 4; ++p) {
            CAPTURE(level);
            CAPTURE(p);
            CHECK(kill_xp({level, p}) > kill_xp({level, 0}));
            CHECK(kill_xp({level, p}) >= kill_xp({level, p - 1}));
            // away from the minimum it is the rounded product (2^(p/4) of the base)
            if (kill_xp({level, 0}) >= 9) CHECK(kill_xp({level, p}) == std::lround(kill_xp({level, 0}) * std::pow(2.0, p / 4.0)));
        }
    // p outside 0-4 is clamped; levels outside 1-100 are clamped.
    CHECK(kill_xp({40, 9}) == 18);
    CHECK(kill_xp({40, -3}) == 9);
    CHECK(kill_xp({0, 0}) == 1);
    CHECK(kill_xp({5000, 0}) == 21);
}

TEST_CASE("The converted level ranges") {
    struct Row {
        int vlo, vhi, lo, hi;
    };
    const Row table[] = {
        {2, 4, 5, 14},    {3, 6, 10, 21},   {6, 9, 21, 29},   {9, 14, 29, 40},   {14, 21, 40, 51},
        {21, 31, 51, 61}, {31, 47, 61, 70}, {47, 81, 70, 81}, {81, 180, 81, 90}, {180, 19981, 90, 100},
    };
    const auto converted = converted_ranges();
    REQUIRE(converted.size() == std::size(table));
    for (std::size_t i = 0; i < std::size(table); ++i) {
        CAPTURE(i);
        CHECK(kVanillaRanges[i].lo == table[i].vlo);
        CHECK(kVanillaRanges[i].hi == table[i].vhi);
        CHECK(converted[i].lo == table[i].lo);
        CHECK(converted[i].hi == table[i].hi);
        CHECK(convert_range(table[i].vlo, table[i].vhi) == LevelRange{table[i].lo, table[i].hi});
        // Exact: each end is the power k with (k-1)*(L+19) <= 100*(L-1) < k*(L+19).
        for (int l : {table[i].vlo, table[i].vhi}) {
            const long long k = power(l);
            CHECK((k - 1) * (l + 19) <= 100LL * (l - 1));
            CHECK(100LL * (l - 1) < k * (l + 19));
        }
    }
}

TEST_CASE("The top tier") {
    const LevelRange top = converted_ranges().back();
    CHECK(top == LevelRange{90, 100});
    std::set<int> seen;
    std::uint32_t state = 12345;   // a fixed LCG: the test is deterministic
    for (int i = 0; i < 1000; ++i) {
        state = state * 1664525u + 1013904223u;
        const int level = roll_level(top, state >> 8);
        CHECK(level >= 90);
        CHECK(level <= 100);
        seen.insert(level);
    }
    CHECK(seen.size() == 11);
    // Both ends of a range are reachable, and nothing else.
    CHECK(roll_level({5, 14}, 0) == 5);
    CHECK(roll_level({5, 14}, 9) == 14);
    CHECK(roll_level({5, 14}, 10) == 5);
}

TEST_CASE("The ladder") {
    // The game gives an area level only at an even counter i (0, 2, ..., 62): 32 areas, in even steps from 1 to 100.
    CHECK(area_level(0) == 1);
    CHECK(area_level(32) == 52);
    CHECK(area_level(38) == 61);
    CHECK(area_level(62) == 100);
    int previous = 0;
    for (int i = 0; i <= 62; i += 2) {
        CAPTURE(i);
        CHECK(area_level(i) == static_cast<int>(std::floor(1 + 99.0 * (i / 2) / 31)));
        if (i > 0) {
            CHECK(area_level(i) > previous);
            CHECK(area_level(i) - previous <= 4);   // steps of 3 or 4
        }
        previous = area_level(i);
        CHECK(area_level(i) >= 1);
        CHECK(area_level(i) <= 100);
    }
    CHECK(area_level(-4) == 1);   // clamped
    CHECK(area_level(200) == 100);
    CHECK(area_level(33) == area_level(32));   // an odd counter never gets a level; it rounds down
}

TEST_CASE("The dungeons of the ladder") {
    // (i >> 1) odd is a dungeon: counters 2, 6, 10, ..., 62.
    const int expected[] = {4, 10, 16, 23, 29, 36, 42, 48, 55, 61, 68, 74, 80, 87, 93, 100};
    int n = 0;
    for (int i = 2; i <= 62; i += 4) {
        CAPTURE(i);
        REQUIRE(n < 16);
        CHECK(area_level(i) == expected[n]);
        ++n;
    }
    CHECK(n == 16);
}

TEST_CASE("Vanilla's area levels, for the +p roll") {
    CHECK(vanilla_area_level(0) == 1);
    CHECK(vanilla_area_level(62) == 621);
    CHECK(vanilla_area_level(32) == 21);
    for (int i = 0; i <= 62; i += 2) {
        CAPTURE(i);
        // vanilla: int((1/(1 - i/64) - 1)*20 + 1); the exact fraction 1 + 20*i/(64-i) is never within 1e-9 of a whole
        // number from below, so the 1e-9 only absorbs the double's rounding on the whole-number cases.
        CHECK(vanilla_area_level(i) == static_cast<int>((1.0 / (1.0 - i / 64.0) - 1.0) * 20.0 + 1.0 + 1e-9));
#ifdef FLT_EVAL_METHOD
        // The game computes it in float32 (SSE) and truncates: the same whole number, also where the exact value is a whole number.
        static_assert(FLT_EVAL_METHOD == 0, "this test needs float32 evaluation (-msse2 -mfpmath=sse -ffp-contract=off)");
        const volatile float p = static_cast<float>(i) * 0.015625f;
        const volatile float one_over = 1.0f / (1.0f - p);
        const float game = (one_over - 1.0f) * 20.0f + 1.0f;
        CHECK(static_cast<int>(game) == vanilla_area_level(i));
#endif
    }
    CHECK(plus_range(1) == LevelRange{0, 0});
    CHECK(plus_range(4) == LevelRange{0, 0});
    CHECK(plus_range(5) == LevelRange{0, 1});
    CHECK(plus_range(9) == LevelRange{0, 1});
    CHECK(plus_range(10) == LevelRange{0, 2});
    CHECK(plus_range(14) == LevelRange{0, 2});
    CHECK(plus_range(15) == LevelRange{1, 3});
    CHECK(plus_range(18) == LevelRange{1, 3});
    CHECK(plus_range(19) == LevelRange{1, 4});
    CHECK(plus_range(621) == LevelRange{1, 4});
}

TEST_CASE("The patched +p thresholds give vanilla's split") {
    CHECK(kPlusThresholds[0] == 20);
    CHECK(kPlusThresholds[1] == 32);
    CHECK(kPlusThresholds[2] == 45);
    CHECK(kPlusThresholds[3] == 52);
    // Every immediate fits the `cmp eax, imm8` the patch writes.
    for (int t : kPlusThresholds) CHECK((t > 0 && t < 128));
    // For every area of the ladder the mod's compares roll the range that vanilla rolls for the vanilla level of the same counter.
    for (int i = 0; i <= 62; i += 2) {
        CAPTURE(i);
        CHECK(plus_range_mod(area_level(i)) == plus_range(vanilla_area_level(i)));
    }
    // And the thresholds are the tightest: one level below each of them, the lower range applies.
    CHECK(plus_range_mod(19) == LevelRange{0, 0});
    CHECK(plus_range_mod(20) == LevelRange{0, 1});
    CHECK(plus_range_mod(31) == LevelRange{0, 1});
    CHECK(plus_range_mod(32) == LevelRange{0, 2});
    CHECK(plus_range_mod(44) == LevelRange{0, 2});
    CHECK(plus_range_mod(45) == LevelRange{1, 3});
    CHECK(plus_range_mod(51) == LevelRange{1, 3});
    CHECK(plus_range_mod(52) == LevelRange{1, 4});
}

TEST_CASE("An early dungeon keeps its +p") {
    // Counter 18 is a dungeon (18 >> 1 = 9 is odd): vanilla area level 8, mod level 29; the "+p" rolled for level 8 is 0 or 1,
    // and the patched compares give the same on 29.
    CHECK(((18 >> 1) & 1) == 1);
    CHECK(vanilla_area_level(18) == 8);
    CHECK(area_level(18) == 29);
    CHECK(plus_range(vanilla_area_level(18)) == LevelRange{0, 1});
    CHECK(plus_range_mod(area_level(18)) == LevelRange{0, 1});
    // Counter 38 is a level-61 dungeon: vanilla level 30, "+p" 1 to 4.
    CHECK(((38 >> 1) & 1) == 1);
    CHECK(area_level(38) == 61);
    CHECK(vanilla_area_level(38) == 30);
    CHECK(plus_range_mod(61) == LevelRange{1, 4});
}

TEST_CASE("Level 51 has vanilla level 21's abilities") {
    // Vanilla's rank-0 rule is level/2 + power_base + 1, here on vanilla level 21.
    for (int p = 0; p <= 4; ++p) {
        CAPTURE(p);
        CHECK(ability_rank(51, p) == 21 / 2 + p + 1);
    }
    CHECK(ability_rank(100, 0) == 1981 / 2 + 1);
    CHECK(ability_rank(1, 0) == 1);
    for (int n = 2; n <= 100; ++n) CHECK(ability_rank(n, 0) >= ability_rank(n - 1, 0));
}

TEST_CASE("The rank sites: the value written to EAX, then vanilla's displaced instructions") {
    // The two rank sites run `cdq; sub eax,edx; sar eax,1; inc ecx; add eax,ecx` after the hook: EAX = (L - (L >> 31)) >> 1, plus ECX = power_base + 1.
    auto displaced = [](int eax, int power_base) {
        const int edx = eax < 0 ? -1 : 0;
        return ((eax - edx) >> 1) + (power_base + 1);
    };
    for (int n = 1; n <= 100; ++n)
        for (int p = 0; p <= 4; ++p) {
            CAPTURE(n);
            CAPTURE(p);
            CHECK(displaced(ability_site_level(n), p) == ability_rank(n, p));
        }
    CHECK(displaced(ability_site_level(51), 0) == displaced(21, 0));   // level 51 has vanilla level 21's rank
    CHECK(ability_site_level(0) == ability_site_level(1));
    CHECK(ability_site_level(30000) == ability_site_level(100));
    CHECK(ability_site_level(-5) == ability_site_level(1));
}

TEST_CASE("item_level at every level") {
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        const int il = item_level(n);
        CHECK(power(il) <= n);
        if (n < 100) CHECK(power(il + 1) > n);   // the highest such level (every level from 1981 up has power 100)
        if (n >= 51) CHECK(power(il) == n);
    }
    CHECK(item_level(1) == 1);
    CHECK(item_level(4) == 1);
    CHECK(item_level(5) == 2);
    CHECK(item_level(51) == 21);
    CHECK(item_level(61) == 32);   // the chest in a level-61 dungeon: power(32) = 61, power(33) = 62
    CHECK(power(item_level(61)) == 61);
    CHECK(item_level(100) == 1981);
}

TEST_CASE("An item's level is its power; a pet item's level is its stored level") {
    CHECK(item_mod_level(1981) == 100);
    CHECK(item_mod_level(50) == 72);
    CHECK(item_mod_level(21) == 51);
    CHECK(pet_item_mod_level(50) == 50);
    CHECK(pet_item_mod_level(600) == 100);   // a pet from a vanilla world
    CHECK(pet_item_mod_level(0) == 1);
    // The gate compares the level itself: a stored-50 weapon (power 72) is above a level-50 character, and a
    // stored-20 weapon (power 49) is not.
    CHECK(item_mod_level(50) > 50);
    CHECK(item_mod_level(20) == 49);
    CHECK(item_mod_level(20) <= 50);
}

TEST_CASE("Mod items: one stored level and one stat tier for every mod level") {
    // every N from 1 to 100 has its own stored level, its own level, and the stats of vanilla power N: 2^(3*(N-1)/100)
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        const long long stored = item_stored_level(n);
        CHECK(stored == 2000 + n);
        CHECK(item_mod_level(stored) == n);
        CHECK(item_stat_level(static_cast<double>(stored)) == doctest::Approx(n));
        CHECK(item_stat_factor(item_stat_level(static_cast<double>(stored))) == doctest::Approx(std::pow(2.0, 3.0 * (n - 1) / 100.0)));
        CHECK(equip_level_ok(stored, n));
        if (n > 1) CHECK(!equip_level_ok(stored, n - 1));
        if (n > 1) CHECK(item_stat_scale(static_cast<double>(stored), 0) > item_stat_scale(static_cast<double>(stored - 1), 0));   // strictly more
    }
    CHECK(item_stored_level(0) == 2001);
    CHECK(item_stored_level(500) == 2100);
    CHECK(item_mod_level(2101) == 100);   // never above 100
    // 100 distinct tiers, where vanilla's stored levels give 84 powers below the top and no item at 30 of the first 50 levels
    std::set<long long> stored_levels;
    for (int n = 1; n <= 100; ++n) stored_levels.insert(item_stored_level(n));
    CHECK(stored_levels.size() == 100);
    // rarity and upgrades: x2^(1/4) per rarity step, 0.1 mod level per upgrade
    CHECK(item_stat_scale(2051.0, 4) == doctest::Approx(2.0 * item_stat_scale(2051.0, 0)));
    CHECK(item_stat_level(2050.0 + 0.1 * 7) == doctest::Approx(50.7));
    CHECK(item_stat_level(2001.0) == 1.0);
    CHECK(item_stat_level(1995.0) == 1.0);   // between the two ranges: never below 1
}

TEST_CASE("Mod items: the stored level never collides with a vanilla level plus its upgrades") {
    // vanilla stores 1 to 1981; the getters hand over level + 0.1 * upgrade_count, at most 32 upgrades
    for (int l = 1; l <= 1981; ++l) {
        const double with_upgrades = l + 0.1 * 32;
        CHECK(!(with_upgrades > kModItemFloatMin));
    }
    CHECK(kModItemFloatMin < static_cast<double>(item_stored_level(1)));
    // the lowest mod item with no upgrade and the highest vanilla item with all of them are told apart
    CHECK(item_stat_level(2001.0) == 1.0);
    CHECK(item_stat_level(1981.0 + 3.2) == 100.0);
}

TEST_CASE("Vanilla items convert to their power, and their stats are that power's") {
    // a stored 500 is power 97 and has the stats of a mod level-97 item; so does every vanilla level, snapped to its tier
    CHECK(power(500) == 97);
    CHECK(item_mod_level(500) == 97);
    CHECK(item_stat_level(500.0) == 97.0);
    CHECK(item_stat_factor(item_stat_level(500.0)) == doctest::Approx(item_stat_factor(97.0)));
    for (int l = 1; l <= 1981; ++l) {
        CAPTURE(l);
        CHECK(item_mod_level(l) == power(l));
        CHECK(item_stat_level(static_cast<double>(l)) == static_cast<double>(power(l)));   // exact, also on the boundaries (L = 21 gives 51)
    }
    // inside one power band every vanilla item has the same stats: the 1000 stored levels of power 99
    for (int l = 981; l <= 1980; ++l) CHECK(item_stat_scale(l, 2) == item_stat_scale(981, 2));
    CHECK(item_mod_level(1981) == 100);
    // an upgraded vanilla item is the power of its effective level (vanilla adds 0.1 level per upgrade as well)
    CHECK(item_stat_level(2.0 + 0.1 * 3) == 7.0);   // 2.3: 100*1.3/21.3 + 1 = 7.1
    // a vanilla item's stats stay within a power tier of vanilla's own: at most 2.1% apart
    for (int l = 1; l <= 1981; ++l) {
        const double vanilla = std::pow(2.0, 3.0 * (l - 1) / (l + 19.0));
        const double mod = item_stat_factor(power(l));
        CAPTURE(l);
        CHECK(std::fabs(mod / vanilla - 1.0) < 0.0211);   // the snap moves f down by under 0.01: under x2^(0.03)
    }
}

TEST_CASE("item_level_reroll in the mod's scale") {
    CHECK(item_reroll_range(50, 0.05, true) == LevelRange{45, 55});
    CHECK(item_reroll_range(50, 0.05, false) == LevelRange{45, 50});
    CHECK(item_reroll_range(3, 0.05, true) == LevelRange{1, 8});
    CHECK(item_reroll_range(1, 0.05, false) == LevelRange{1, 1});
    CHECK(item_reroll_range(98, 0.05, true) == LevelRange{93, 100});
    CHECK(item_reroll_range(100, 0.05, true) == LevelRange{95, 100});
    for (int n = 1; n <= 100; ++n) {
        const LevelRange r = item_reroll_range(n, 0.05, true);
        CAPTURE(n);
        CHECK(r.lo >= 1);
        CHECK(r.hi <= 100);
        CHECK(r.lo <= n);
        CHECK(n <= r.hi);
    }
}

TEST_CASE("Worn gear of a creature is a mod item of the creature's level") {
    // a level-55 creature's gear: the word the game writes is the Spawn's level; the hook makes it 2000 + N
    CHECK(worn_item_stored(55, 55, true) == 2055);
    CHECK(item_mod_level(worn_item_stored(55, 55, true)) == 55);
    CHECK(worn_item_stored(55, 55, false) == item_level(55));   // the scale is not installed: vanilla's conversion, as for the drops
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        CHECK(item_mod_level(worn_item_stored(n, n, true)) == n);
        CHECK(worn_item_stored(worn_item_stored(n, n, true), n, true) == item_stored_level(n));   // idempotent
        // after the game's downward re-roll (window 0.05) the gear is within 5 levels of the creature's, never above it
        const LevelRange r = item_reroll_range(item_mod_level(worn_item_stored(n, n, true)), 0.05, false);
        CHECK(r.hi == n);
        CHECK(r.lo >= std::max(1, n - 5));
    }
    // a slot that holds something else keeps it: an empty slot (level 1) of a level-55 creature, an item of 2030, an item at 50 for a level-55 spawn
    CHECK(worn_item_stored(1, 55, true) == 1);
    CHECK(worn_item_stored(2030, 55, true) == 2030);
    CHECK(worn_item_stored(50, 55, true) == 50);
    CHECK(worn_item_stored(2055, 2055, true) == 2055);   // a spawn level above 2000 is not a mod level: nothing to convert
    CHECK(worn_item_stored(105, 105, true) == item_stored_level(100));   // a hand-edited level is clamped, as everywhere
}

TEST_CASE("Adaption in the mod scale") {
    // a mod item below the player's level: level 14, a mod item of level 10, rarity 1: 4 steps of 2 * 2^(10/4)
    const long long mod10 = item_stored_level(10);
    CHECK(item_mod_level(mod10) == 10);
    const double step = 2.0 * std::pow(2.0, 10.0 / 4.0);
    CHECK(item_adaption_price(item_mod_level(mod10), 14, 1) >= static_cast<int>(4 * step) - 4);
    CHECK(item_adaption_price(item_mod_level(mod10), 14, 1) <= static_cast<int>(4 * step));
    CHECK(item_adaption_stored(mod10, 14) == item_stored_level(14));
    CHECK(equip_level_ok(item_adaption_stored(mod10, 14), 14));
    // vanilla's own price at the level where the price is on one scale: 19 coins for one step at M = 14 and rarity 0
    CHECK(item_adaption_price(14, 15, 0) == 19);
    // a vanilla item above the player's level: level 14, stored 500 (mod level 97): the price is 0 and the level word is written back as it was
    CHECK(item_adaption_price(item_mod_level(500), 14, 3) == 0);
    CHECK(item_adaption_stored(500, 14) == 500);
    // at the player's own level: nothing to pay, nothing written
    CHECK(item_adaption_price(14, 14, 2) == 0);
    CHECK(item_adaption_stored(item_stored_level(14), 14) == item_stored_level(14));
    // a vanilla item below the player: stored 1 is level 1 and becomes a mod item of the player's level, which passes the gate
    CHECK(item_adaption_stored(1, 30) == item_stored_level(30));
    CHECK(equip_level_ok(item_adaption_stored(1, 30), 30));
    // no adaption lowers an item's mod level, and the result always passes the gate for the player
    for (long long stored : {1LL, 5LL, 21LL, 50LL, 500LL, 1981LL, 2001LL, 2050LL, 2100LL}) {
        for (int n = 1; n <= 100; ++n) {
            CAPTURE(stored);
            CAPTURE(n);
            const long long after = item_adaption_stored(stored, n);
            CHECK(item_mod_level(after) >= item_mod_level(stored));
            if (item_mod_level(stored) <= n) CHECK(equip_level_ok(after, n));
            CHECK(item_adaption_price(item_mod_level(stored), n, 2) >= 0);
        }
    }
    // 0 means "no adaption" and nothing else: the coin-check hook turns a price of 0 into an unpayable one (rarity is a byte; the game's items use 0 to 4)
    for (int rarity = 0; rarity <= 7; ++rarity)
        for (int m = 1; m < 100; ++m)
            for (int n = m + 1; n <= 100; ++n) {
                CAPTURE(rarity);
                CAPTURE(m);
                CAPTURE(n);
                CHECK(item_adaption_price(m, n, rarity) >= 2);
            }
    // the price grows with the gap and never overflows: the largest case (a level-1 item at 100, rarity 4)
    CHECK(item_adaption_price(1, 100, 4) > item_adaption_price(1, 50, 4));
    CHECK(item_adaption_price(1, 100, 4) > 0);
    CHECK(item_adaption_price(96, 100, 7) > 0);
}

TEST_CASE("The six sheet partners of stat_scale take the item tier of the creature's level") {
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        // the creature of level N is rated like a rarity-0 item of level N: the same factor as a mod item's stat scale
        CHECK(creature_stat_scale(n, 0) == doctest::Approx(item_stat_scale(static_cast<double>(item_stored_level(n)), 0)));
    }
    CHECK(creature_stat_scale(0, 0) == creature_stat_scale(1, 0));         // clamped like every input level
    CHECK(creature_stat_scale(250, 0) == creature_stat_scale(100, 0));
    // not item_stat_scale on the bare level: item_stat_scale(50, 0) reads 50 as a vanilla stored level (power 72)
    CHECK(item_stat_scale(50.0, 0) > creature_stat_scale(50, 0));
}

TEST_CASE("The equip gate compares the item's power with the character's level") {
    // above the character's level: a level-50 character, a weapon of stored level 50 (power 72)
    CHECK(!equip_level_ok(50, 50));
    // at the character's level: a level-50 character, a weapon of stored level 20 (power 49)
    CHECK(equip_level_ok(20, 50));
    // stored 21 has power 51: refused at 50, accepted at 51
    CHECK(!equip_level_ok(21, 50));
    CHECK(equip_level_ok(21, 51));
    // an item from a vanilla world (stored 1981, power 100) needs level 100; levels 99 and 100 have the same vanilla power (84), the gate tells them apart
    CHECK(equip_level_ok(1981, 100));
    CHECK(!equip_level_ok(1981, 99));
    CHECK(equip_level_ok(19981, 100));
    CHECK(equip_level_ok(0, 1));
    CHECK(equip_level_ok(-7, 1));
    // a character level out of range is clamped (a level above 100 cannot use more than a power-100 item, below 1 is level 1)
    CHECK(equip_level_ok(1981, 5000));
    CHECK(!equip_level_ok(50, 0));
    for (int n = 1; n <= 100; ++n) {
        // an item made by the game for level N (item_level) is usable at level N, and at no lower level once N is 51 or more
        CHECK(equip_level_ok(item_level(n), n));
        if (n >= 51) CHECK(!equip_level_ok(item_level(n), n - 1));
    }
}

TEST_CASE("The pet gate compares the pet's level with the character's level") {
    CHECK(kPetItemType == 0x13);
    // the character's own pet: level 50 against level 50 (vanilla compares power 72 with power 72, and so does the mod's rule)
    CHECK(pet_equip_level_ok(50, 50));
    CHECK(!pet_equip_level_ok(51, 50));
    CHECK(pet_equip_level_ok(49, 50));
    // a pet from a vanilla world: stored 600 plays as level 100, so a level-100 character may use it, a level-99 one may not
    CHECK(pet_equip_level_ok(600, 100));
    CHECK(!pet_equip_level_ok(600, 99));
    CHECK(pet_equip_level_ok(19981, 100));
    // where the rules disagree: levels 99 and 100 have the same vanilla power (84), the mod's gate tells them apart
    CHECK(power(99) == power(100));
    CHECK(!pet_equip_level_ok(100, 99));
    // an item level of 0 or below is level 1
    CHECK(pet_equip_level_ok(0, 1));
    CHECK(pet_equip_level_ok(-7, 1));
    for (int n = 1; n <= 100; ++n) {
        CHECK(pet_equip_level_ok(n, n));
        if (n > 1) CHECK(!pet_equip_level_ok(n, n - 1));
    }
}

TEST_CASE("Every mod-level input is clamped to 1-100") {
    CHECK(clamp_level(-5) == 1);
    CHECK(clamp_level(0) == 1);
    CHECK(clamp_level(100) == 100);
    CHECK(clamp_level(101) == 100);
    CHECK(clamp_level(1'000'000'000'000LL) == 100);
    CHECK(level_factor(0) == level_factor(1));
    CHECK(level_factor(250) == level_factor(100));
    CHECK(old_level(0) == old_level(1));
    CHECK(old_level(250) == old_level(100));
    CHECK(xp_to_next(-1) == xp_to_next(1));
    CHECK(xp_to_next(100) == 0);   // the cap has no next level
    CHECK(xp_to_next(250) == 0);
    CHECK(base_kill_xp(0) == base_kill_xp(1));
    CHECK(base_kill_xp(250) == base_kill_xp(100));
    CHECK(item_level(0) == item_level(1));
    CHECK(item_level(250) == item_level(100));
    CHECK(ability_rank(0, 0) == ability_rank(1, 0));
    CHECK(ability_rank(250, 0) == ability_rank(100, 0));
}

TEST_CASE("The bonus experience of a quest kill is a tenth of the zone level's xp_to_next") {
    CHECK(quest_bonus_xp(1) == 3);      // 26 / 10, rounded half up
    CHECK(quest_bonus_xp(50) == 79);    // 792 / 10
    CHECK(quest_bonus_xp(99) == 419);   // 4,190 / 10
    // A level-55 quest pays a tenth of what leaving level 55 costs: the zone's table value, not the killer's.
    CHECK(quest_bonus_xp(55) == (xp_to_next(55) + 5) / 10);
    // Level 100 has no next level (xp_to_next is 0), so a level-100 zone and anything above pays like level 99.
    CHECK(quest_bonus_xp(100) == 419);
    CHECK(quest_bonus_xp(1981) == 419);
    // Levels below 1 clamp to 1.
    CHECK(quest_bonus_xp(0) == 3);
    CHECK(quest_bonus_xp(-5) == 3);
    for (int n = 1; n <= 99; ++n) {
        const int b = quest_bonus_xp(n);
        CHECK(std::abs(10 * b - xp_to_next(n)) <= 5);   // a tenth, to within the rounding
        CHECK(b >= 1);
        CHECK(b <= 32767);                              // the quantity is a 16-bit word (the item's level word)
        if (n > 1) CHECK(b >= quest_bonus_xp(n - 1));   // higher zone level, more bonus
    }
    // On the killer's own level it is a tenth of a level; a zone below the killer pays less than that, one above pays more.
    CHECK(quest_bonus_xp(60) < quest_bonus_xp(70));
    CHECK(quest_bonus_xp(70) * 10 <= xp_to_next(70) + 5);
}

TEST_CASE("Several levels from one award") {
    CHECK(xp_to_next(1) == 26);
    CHECK(xp_to_next(2) == 27);
    CHECK(xp_to_next(3) == 27);
    CHECK(xp_to_next(4) == 55);
    // A level-1 character with 80 XP: 80 - 26 = 54 for level 2, 54 - 27 = 27 for level 3, 27 - 27 = 0 for level 4, and 0 < 55.
    CHECK(apply_level_up(1, 80) == LevelUp{4, 0, 3});
    CHECK(apply_level_up(1, 1000) == LevelUp{15, 15, 14});
    // More than levels 1 and 2 need together (53), and the remainder is kept.
    CHECK(apply_level_up(1, 54) == LevelUp{3, 1, 2});
    CHECK(apply_level_up(1, 53) == LevelUp{3, 0, 2});
    CHECK(apply_level_up(1, 52) == LevelUp{2, 26, 1});
    // Below the requirement, nothing happens (and no HP is restored: gained is 0).
    CHECK(apply_level_up(1, 25) == LevelUp{1, 25, 0});
    CHECK(apply_level_up(1, 0) == LevelUp{1, 0, 0});
    CHECK(apply_level_up(1, 26) == LevelUp{2, 0, 1});
}

TEST_CASE("A hand-edited level") {
    // Level 105 plays at level 100 with XP 0, whatever the XP was.
    CHECK(check_loaded(105, 7) == LoadCheck{100, 0, true, true});
    CHECK(check_loaded(105, 0) == LoadCheck{100, 0, true, false});
    CHECK(check_loaded(100000, 5) == LoadCheck{100, 0, true, true});
    CHECK(check_loaded(0, 3) == LoadCheck{1, 3, true, false});
    CHECK(check_loaded(-5, 3) == LoadCheck{1, 3, true, false});
    // Values in range stay as they are.
    CHECK(check_loaded(1, 0) == LoadCheck{1, 0, false, false});
    CHECK(check_loaded(1, 25) == LoadCheck{1, 25, false, false});
    CHECK(check_loaded(100, 0) == LoadCheck{100, 0, false, false});
    // XP at or above xp_to_next is lowered to one less; a level-100 character keeps none.
    CHECK(check_loaded(1, 26) == LoadCheck{1, 25, false, true});
    CHECK(check_loaded(1, 9999) == LoadCheck{1, 25, false, true});
    CHECK(check_loaded(99, xp_to_next(99)) == LoadCheck{99, xp_to_next(99) - 1, false, true});
    CHECK(check_loaded(100, 1) == LoadCheck{100, 0, false, true});
    CHECK(check_loaded(1, -4) == LoadCheck{1, 0, false, true});
    // A clamped level is judged at the new level: level 0 becomes 1 and its XP must fit level 1's bar.
    CHECK(check_loaded(0, 40) == LoadCheck{1, 25, true, true});
}

TEST_CASE("The first level in game, through the level-up rule") {
    // 26 kills of 1 XP each (level-1 monsters, X(1) = 1): the 25th is not enough, the 26th takes the character to level 2.
    int level = 1, xp = 0;
    for (int kill = 1; kill <= 26; ++kill) {
        xp += base_kill_xp(1);
        const LevelUp r = apply_level_up(level, xp);
        level = r.level;
        xp = r.xp;
        CAPTURE(kill);
        CHECK(level == (kill < 26 ? 1 : 2));
    }
    CHECK(xp == 0);
}

TEST_CASE("The cap") {
    long long total = 0;
    for (int n = 1; n <= 99; ++n) total += xp_to_next(n);
    CHECK(total == 118'224);   // the XP from level 1 to level 100 (about 118 thousand), summed from the table
    CHECK(apply_level_up(1, 3'000'000) == LevelUp{100, 0, 99});
    CHECK(apply_level_up(1, static_cast<int>(total)) == LevelUp{100, 0, 99});
    CHECK(apply_level_up(1, static_cast<int>(total) - 1) == LevelUp{99, xp_to_next(99) - 1, 98});
    CHECK(apply_level_up(99, xp_to_next(99) + 5000) == LevelUp{100, 0, 1});
    // A level-100 character gains nothing and its XP stays 0, whatever it is awarded.
    CHECK(apply_level_up(100, 0) == LevelUp{100, 0, 0});
    CHECK(apply_level_up(100, 88) == LevelUp{100, 0, 0});
    CHECK(apply_level_up(100, 2'000'000'000) == LevelUp{100, 0, 0});
    CHECK(apply_level_up(100, -5) == LevelUp{100, 0, 0});
}

TEST_CASE("The level-up rule leaves levels outside 1-100 as the game holds them") {
    // Vanilla guards `0 < level`: a level of 0 or below is not touched (clamp_level would turn it into 1).
    CHECK(apply_level_up(0, 5000) == LevelUp{0, 5000, 0});
    CHECK(apply_level_up(-3, 5000) == LevelUp{-3, 5000, 0});
    // A vanilla pet's level above 100 keeps its number (the game caps a pet at its owner's level), gains nothing, and has no XP left.
    CHECK(apply_level_up(600, 777) == LevelUp{600, 0, 0});
    CHECK(apply_level_up(101, 0) == LevelUp{101, 0, 0});
    // Negative XP is left as it is below the cap.
    CHECK(apply_level_up(5, -7) == LevelUp{5, -7, 0});
}

TEST_CASE("The level-up rule is vanilla's loop: no XP is lost or invented") {
    // For every level and every award around the thresholds: the XP spent on the levels gained plus the remainder is the award.
    for (int start = 1; start <= 99; ++start) {
        for (int award : {0, 1, xp_to_next(start) - 1, xp_to_next(start), xp_to_next(start) + 1, 3 * xp_to_next(start), 100000}) {
            const LevelUp r = apply_level_up(start, award);
            CAPTURE(start);
            CAPTURE(award);
            CHECK(r.level >= start);
            CHECK(r.level <= 100);
            CHECK(r.gained == r.level - start);
            if (r.level < 100) {
                long long spent = 0;
                for (int n = start; n < r.level; ++n) spent += xp_to_next(n);
                CHECK(spent + r.xp == award);
                CHECK(r.xp >= 0);
                CHECK(r.xp < xp_to_next(r.level));
            } else {
                CHECK(r.xp == 0);
            }
        }
    }
}

TEST_CASE("The XP bar never divides by 0") {
    for (long long level = -3; level <= 300; ++level) {
        CAPTURE(level);
        CHECK(hud_xp_to_next(level) > 0);
    }
    CHECK(hud_xp_to_next(1) == 26);
    CHECK(hud_xp_to_next(50) == xp_to_next(50));
    CHECK(hud_xp_to_next(99) == xp_to_next(99));
    CHECK(hud_xp_to_next(100) == 1);     // the cap: an empty bar, not 0/0
    CHECK(hud_xp_to_next(600) == 1);     // a vanilla pet above the cap
    CHECK(hud_xp_to_next(0) == 26);     // clamped to level 1, like the other formulas
}

TEST_CASE("The award line shows both ends and the HP beside the game's max HP") {
    CHECK(award_text(1000, 1, 0, 3, 80, 320.14f, 320.14f) ==
          "ascent: awarded 1000 XP: level 1 XP 0 -> level 3 XP 80, hp 320.1 of max 320.1");
}

TEST_CASE("Status of a new character") {
    CHECK(status_text(1, 0) == "ascent: level 1, XP 0, xp_to_next 26, level factor 0.00");
    CHECK(status_text(51, 1234) == "ascent: level 51, XP 1234, xp_to_next 809, level factor 0.50");
    CHECK(status_text(100, 0) == "ascent: level 100, XP 0, xp_to_next 0, level factor 0.99 (cap)");
    CHECK(status_text(105, 0).find("[outside 1-100: counted as 100]") != std::string::npos);
    CHECK(status_text(0, 0).find("[outside 1-100: counted as 1]") != std::string::npos);
}

TEST_CASE("levels xp takes a whole number of XP") {
    CHECK(parse_xp_amount("500") == 500);
    CHECK(parse_xp_amount("  500  ") == 500);
    CHECK(parse_xp_amount("1000000000") == 1'000'000'000LL);
    CHECK(parse_xp_amount("1000000001") == 0);
    CHECK(parse_xp_amount("") == 0);
    CHECK(parse_xp_amount("0") == 0);
    CHECK(parse_xp_amount("-5") == 0);
    CHECK(parse_xp_amount("5.5") == 0);
    CHECK(parse_xp_amount("12abc") == 0);
    CHECK(parse_xp_amount("99999999999999999999") == 0);
    CHECK(std::string(kXpNeedsOption).find("dev_commands") != std::string::npos);
}

TEST_CASE("The reported server version is not vanilla's, byte for byte") {
    CHECK(kProtocolVersion != 3u);
    CHECK(protocol_version_bytes(3u) == std::array<uint8_t, 4>{0x03, 0x00, 0x00, 0x00});
    CHECK(protocol_version_bytes(kProtocolVersion) == std::array<uint8_t, 4>{0x03, 0x00, 0x4C, 0x4B});
}

TEST_CASE("The refusal reply is the client's version reply, not vanilla's bare 3") {
    CHECK(kRefusalReply == 17u);
    CHECK(protocol_version_bytes(kRefusalReply) == std::array<uint8_t, 4>{0x11, 0x00, 0x00, 0x00});
}

TEST_CASE("The server's level check refuses a level outside 1 to 100") {
    CHECK_FALSE(player_level_refused(1));
    CHECK_FALSE(player_level_refused(100));
    CHECK(player_level_refused(0));
    CHECK(player_level_refused(101));
    CHECK(player_level_refused(105));
    CHECK(player_level_refused(-1));
    CHECK(player_level_refused(1981));   // a vanilla level 1981 character
}

TEST_CASE("The strength sites write old_float of the clamped level") {
    for (int n = 1; n <= 100; ++n) {
        CAPTURE(n);
        CHECK(strength_level(static_cast<float>(n)) == old_float(n));
        CHECK(kOldFloatTable[static_cast<std::size_t>(n)] == old_float(n));
    }
    // what the game holds as a level float: a vanilla creature above 100, a level below 1, and the largest 32-bit value
    CHECK(strength_level(101.0f) == old_float(100));
    CHECK(strength_level(30000.0f) == old_float(100));
    CHECK(strength_level(2147483648.0f) == old_float(100));
    CHECK(strength_level(0.0f) == old_float(1));
    CHECK(strength_level(-4.0f) == old_float(1));
    CHECK(strength_level(-2147483648.0f) == old_float(1));
    // not a level: unchanged
    CHECK(std::isnan(strength_level(std::numeric_limits<float>::quiet_NaN())));
    CHECK(strength_level(std::numeric_limits<float>::infinity()) == std::numeric_limits<float>::infinity());
    CHECK(strength_level(1e20f) == 1e20f);
}

TEST_CASE("A level-N creature has the strength of the vanilla level old(N)") {
    // 2^(3*f(level)) is the max-HP level term: at the written level it is the vanilla term of old(N) to within 0.01%
    auto term = [](double level) { return std::pow(2.0, 3.0 * vanilla_factor(level)); };
    const double vanilla_21 = term(21.0), vanilla_1981 = term(1981.0);
    CHECK(term(strength_level(51.0f)) == doctest::Approx(vanilla_21).epsilon(1e-4));       // level 51 equals vanilla level 21
    CHECK(term(strength_level(100.0f)) == doctest::Approx(vanilla_1981).epsilon(1e-4));    // level 100 equals vanilla level 1981
    // between vanilla powers: level 3 is strictly between vanilla levels 1 and 2 (powers 1 and 5)
    const double level3 = term(strength_level(3.0f));
    CHECK(level3 > term(1.0));
    CHECK(level3 < term(2.0));
    // and the term grows with the level, one strict step at a time
    for (int n = 1; n < 100; ++n) CHECK(term(strength_level(static_cast<float>(n))) < term(strength_level(static_cast<float>(n + 1))));
}

TEST_CASE("The replaced creature_power returns the level, 1 to 100") {
    for (int n = 1; n <= 100; ++n) CHECK(creature_power_of(n) == n);
    CHECK(creature_power_of(0) == 1);
    CHECK(creature_power_of(-4) == 1);
    CHECK(creature_power_of(101) == 100);
    CHECK(creature_power_of(1981) == 100);
    // and it agrees with the game's own sequence on old_float(N) (the check that the replacement can be told apart from vanilla)
    for (int n = 1; n <= 100; ++n) CHECK(vanilla_power_f32(old_float(n)) == creature_power_of(n));
}

TEST_CASE("Kill XP of a victim as the game holds it") {
    // Through the raw values the hook reads: Creature+0x190, +0x1A8, the appearance flags (+0x7E) and is_giant_creature.
    CHECK(kill_xp_of_victim(1, 0, 0, false) == 1);        // the first level in game: 26 of them make 26 XP
    CHECK(kill_xp_of_victim(40, 4, 0, false) == 18);      // a plus-four monster
    CHECK(kill_xp_of_victim(40, 0, 0, true) == 180);      // a large kind
    CHECK(kill_xp_of_victim(40, 0, 0, false) == 9);       // everyone who fought: each player gets this
    // flag 0x200 pays x10 and flag 0x800 pays nothing, whatever else is set; other flag bits change nothing
    CHECK(kill_xp_of_victim(40, 0, 0x200, false) == 90);
    CHECK(kill_xp_of_victim(40, 0, 0x200, true) == 1800);   // vanilla multiplies both factors, one after the other
    CHECK(kill_xp_of_victim(40, 4, 0x800, true) == 0);
    CHECK(kill_xp_of_victim(40, 0, 0x800 | 0x200, false) == 0);
    CHECK(kill_xp_of_victim(40, 0, 0xFFFF & ~0x200 & ~0x800, false) == 9);
    // a victim outside 1-100 or with power_base above 4 is clamped; 0 and negative levels count as 1
    CHECK(kill_xp_of_victim(1261, 0, 0, false) == 21);
    CHECK(kill_xp_of_victim(0, 0, 0, false) == 1);
    CHECK(kill_xp_of_victim(-7, 0, 0, false) == 1);
    CHECK(kill_xp_of_victim(40, 200, 0, false) == 18);
    // the value is written into the game as a float and the game truncates it: it must be a whole number, exact in float32
    for (int level = 1; level <= 100; ++level)
        for (unsigned p = 0; p <= 4; ++p)
            for (bool large : {false, true})
                for (unsigned flags : {0u, 0x200u, 0x800u}) {
                    const int xp = kill_xp_of_victim(level, p, flags, large);
                    CHECK(xp >= 0);
                    CHECK(static_cast<int>(static_cast<float>(xp)) == xp);
                }
}

TEST_CASE("The creature survey counts levels outside 1-100 and keeps a range per kind") {
    CreatureSurvey empty;
    CHECK(empty.lines() == std::vector<std::string>{"ascent: creatures: none"});

    CreatureSurvey s;
    s.add(78, 29, 0);
    s.add(78, 40, 2);
    s.add(78, 33, 1);
    s.add(40, 100, 0);
    s.add(40, 1261, 4);   // a vanilla-scale level: counted as outside
    s.add(40, 0, 0);
    const std::vector<std::string> lines = s.lines();
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "ascent: creatures: 6, levels 0 to 1261, 2 outside 1-100");
    CHECK(lines[1] == "ascent: creature type 40: 3, levels 0 to 1261, +p 0 to 4");   // ordered by entity type
    CHECK(lines[2] == "ascent: creature type 78: 3, levels 29 to 40, +p 0 to 2");
}

TEST_CASE("the save marker's key and value have the layout the game's map expects") {
    const auto key = marker_key();
    REQUIRE(key.size() == 0x1C);
    uint32_t seed = 0, size = 0, capacity = 0;
    std::memcpy(&seed, key.data(), 4);
    std::memcpy(&size, key.data() + 4 + 0x10, 4);
    std::memcpy(&capacity, key.data() + 4 + 0x14, 4);
    CHECK(seed == 0x4B4C5631);
    CHECK(std::string(reinterpret_cast<const char*>(key.data() + 4)) == "kyubu-levels");   // inline buffer, NUL-terminated
    CHECK(size == 12);
    CHECK(capacity == 15);   // an inline string: the game never frees it
    const auto value = marker_value();
    REQUIRE(value.size() == 24);
    CHECK(std::string(reinterpret_cast<const char*>(value.data()), 4) == "KLV1");
    CHECK(value[4] == 1);
    for (std::size_t i = 5; i < 24; ++i) CHECK(value[i] == 0);
}

// ---- the marker scan reads an MSVC std::map built as the game builds it ----
#if UINTPTR_MAX == 0xFFFFFFFFu
namespace {
struct FakeNode {
    alignas(4) uint8_t b[0x48] = {};
    uint32_t addr() const { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(b)); }
    void link(uint32_t left, uint32_t right) { std::memcpy(b, &left, 4); std::memcpy(b + 8, &right, 4); }
    void key(uint32_t seed, const std::string& name) {
        std::memcpy(b + 0x10, &seed, 4);
        const uint32_t size = static_cast<uint32_t>(name.size()), cap = 15;
        std::memcpy(b + 0x14 + 0x10, &size, 4);
        std::memcpy(b + 0x14 + 0x14, &cap, 4);
        std::memcpy(b + 0x14, name.c_str(), name.size() + 1);
    }
    void value(const uint8_t* v, std::size_t n) { std::memcpy(b + 0x30, v, n); }
};
bool read_here(uint32_t address, void* out, std::size_t n) { std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), n); return true; }
// The head (nil, isnil = 1), a root with the given seed and name, a left child with seed 5 and a right child with seed 0x7FFFFFFF.
struct FakeMap {
    FakeNode head, root, left, right;
    uint32_t map_object = 0;   // the map object: the head's address
    FakeMap(uint32_t seed, const std::string& name, const uint8_t* v) {
        head.b[0xD] = 1;
        const uint32_t root_addr = root.addr();
        std::memcpy(head.b + 4, &root_addr, 4);
        root.link(left.addr(), right.addr());
        root.key(seed, name);
        root.value(v, 24);
        left.link(head.addr(), head.addr()); left.b[0xD] = 0; left.key(5, "testopia");
        right.link(head.addr(), head.addr()); right.b[0xD] = 0; right.key(0x7FFFFFFF, "other");
        map_object = head.addr();
    }
};
}  // namespace

TEST_CASE("scan_marker: none, ok and damaged on a map built as the game builds it") {
    const auto good = marker_value();
    const uint32_t seed = kMarkerSeed;
    auto state = [](FakeMap& m) { return scan_marker(read_here, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&m.map_object))); };
    SUBCASE("the marker is the root") {
        FakeMap m(seed, kMarkerName, good.data());
        CHECK(state(m) == MarkerState::ok);
    }
    SUBCASE("the marker is a leaf below two other worlds") {
        FakeMap m(100, "world", good.data());   // the root is a vanilla world; make the right child the marker
        m.right.key(seed, kMarkerName);
        m.right.value(good.data(), 24);
        CHECK(state(m) == MarkerState::ok);
    }
    SUBCASE("no marker: only worlds") {
        FakeMap m(100, "world", good.data());
        CHECK(state(m) == MarkerState::none);
    }
    SUBCASE("the marker's seed with another name is not the marker") {
        FakeMap m(seed, "kyubu-levelz", good.data());
        CHECK(state(m) == MarkerState::none);
    }
    SUBCASE("the marker's name with another seed is not the marker") {
        FakeMap m(seed + 1, kMarkerName, good.data());
        CHECK(state(m) == MarkerState::none);
    }
    SUBCASE("the entry is there with another value") {
        auto bad = good;
        bad[4] = 2;
        FakeMap m(seed, kMarkerName, bad.data());
        CHECK(state(m) == MarkerState::damaged);
        bad = good;
        bad[23] = 1;
        FakeMap m2(seed, kMarkerName, bad.data());
        CHECK(state(m2) == MarkerState::damaged);
    }
    SUBCASE("an empty map, a null map and a cyclic tree end with none") {
        FakeMap m(100, "world", good.data());
        m.head.b[4] = m.head.b[5] = m.head.b[6] = m.head.b[7] = 0;   // no root
        CHECK(state(m) == MarkerState::none);
        CHECK(scan_marker(read_here, 0) == MarkerState::none);
        FakeMap c(100, "world", good.data());
        c.left.link(c.root.addr(), c.root.addr());   // the children point back at the root
        c.right.link(c.root.addr(), c.root.addr());
        CHECK(state(c) == MarkerState::none);
    }
    SUBCASE("memory that cannot be read ends with none") {
        FakeMap m(seed, kMarkerName, good.data());
        CHECK(scan_marker([](uint32_t, void*, std::size_t) { return false; }, m.map_object) == MarkerState::none);
    }
}
#endif

// the difficulty table: three difficulties and their numbers
TEST_CASE("difficulty: the table") {
    const struct { Difficulty d; float health, damage, stun, roll; } rows[] = {
        {Difficulty::Normal, 1.00f, 1.00f, 1.00f, 1.00f},
        {Difficulty::Hard, 2.00f, 1.495f, 0.70f, 1.00f},
        {Difficulty::Treacherous, 3.00f, 1.69f, 0.70f, 0.80f},
    };
    for (const auto& r : rows) {
        CHECK(health_multiplier(r.d) == r.health);
        CHECK(damage_multiplier(r.d) == r.damage);
        CHECK(stun_multiplier(r.d) == r.stun);
        CHECK(roll_invuln_multiplier(r.d) == r.roll);
    }
}

TEST_CASE("difficulty: who is scaled") {
    CHECK_FALSE(difficulty_scales(kHostilePlayer));
    CHECK_FALSE(difficulty_scales(kHostilePet));
    for (int kind : {1, 2, 3, 4, 6}) CHECK(difficulty_scales(static_cast<uint8_t>(kind)));
}

TEST_CASE("difficulty: stun and roll") {
    CHECK(scaled_stun(3000, Difficulty::Normal) == 3000);
    CHECK(scaled_stun(3000, Difficulty::Hard) == 2100);
    CHECK(scaled_stun(3000, Difficulty::Treacherous) == 2100);
    CHECK(scaled_stun(0, Difficulty::Hard) == 0);
    // shortened after the hit: at once, one 20 ms step later, and not at all
    CHECK(shortened_stun_left(3000, 3000, Difficulty::Hard) == 2100);
    CHECK(shortened_stun_left(3000, 2980, Difficulty::Hard) == 2080);
    CHECK(shortened_stun_left(3000, 3000, Difficulty::Normal) == -1);
    CHECK(shortened_stun_left(3000, 0, Difficulty::Hard) == -1);      // no stun was given
    CHECK(shortened_stun_left(500, 3000, Difficulty::Hard) == -1);    // a longer stun stands
    CHECK(shortened_stun_left(3000, 2100, Difficulty::Hard) == -1);   // already short
    CHECK(shortened_stun_left(100, 20, Difficulty::Hard) == 0);
    // the timer counts down from 600: a hit 500 ms into the roll finds 100 left
    CHECK(roll_voids(100, Difficulty::Normal));
    CHECK(roll_voids(100, Difficulty::Hard));
    CHECK_FALSE(roll_voids(100, Difficulty::Treacherous));
    CHECK(roll_voids(121, Difficulty::Treacherous));
    CHECK_FALSE(roll_voids(120, Difficulty::Treacherous));
    CHECK_FALSE(roll_voids(0, Difficulty::Normal));
}

TEST_CASE("difficulty: the stored text") {
    for (Difficulty d : {Difficulty::Normal, Difficulty::Hard, Difficulty::Treacherous}) {
        bool known = false;
        CHECK(parse_difficulty(difficulty_name(d), &known) == d);
        CHECK(known);
    }
    bool known = true;
    CHECK(parse_difficulty("brutal", &known) == Difficulty::Normal);
    CHECK_FALSE(known);
    CHECK(parse_difficulty("") == Difficulty::Normal);
    CHECK(parse_difficulty("hard\r\n") == Difficulty::Hard);
}

// giants' health: giants only, the share before the difficulty
TEST_CASE("boss health: which creatures") {
    for (uint32_t type : {107u, 108u, 109u, 111u, 112u, 113u, 114u, 115u, 116u, 117u, 118u, 119u}) CHECK(giant_kind(type));
    for (uint32_t type : {0u, 101u, 106u, 110u, 120u}) CHECK_FALSE(giant_kind(type));
    CHECK(creature_health_factor(1, 108, 2500.0f, 0.5f, Difficulty::Normal) == 0.5f);
    CHECK(creature_health_factor(1, 108, 10000.0f, 0.5f, Difficulty::Normal) == 0.5f);   // tinted
    CHECK(creature_health_factor(1, 108, 2500.0f, 0.5f, Difficulty::Hard) == doctest::Approx(1.0f));
    CHECK(creature_health_factor(1, 108, 100.0f, 0.5f, Difficulty::Normal) == 1.0f);      // no large pool
    CHECK(creature_health_factor(1, 106, 2500.0f, 0.5f, Difficulty::Normal) == 1.0f);     // not a giant kind
    CHECK(creature_health_factor(1, 106, 100.0f, 0.5f, Difficulty::Hard) == 2.0f);
    CHECK(creature_health_factor(0, 108, 2500.0f, 0.5f, Difficulty::Hard) == 1.0f);
    CHECK(creature_health_factor(5, 108, 2500.0f, 0.5f, Difficulty::Hard) == 1.0f);
}

TEST_CASE("boss health: the option's range") {
    CHECK(clamp_boss_health(0.5f) == 0.5f);
    CHECK(clamp_boss_health(0.0f) == kBossHealthMin);
    CHECK(clamp_boss_health(3.0f) == kBossHealthMax);
    CHECK(clamp_boss_health(std::nanf("")) == kBossHealthMin);
}

TEST_CASE("recipes: which are rewritten") {
    // Gear and consumables taught at level 2 up to the character's level.
    for (const int type : {1, 3, 4, 5, 6, 7, 8, 9}) CHECK(ascent::recipe_needs_mod_level(type, 10, 10));
    CHECK(ascent::recipe_needs_mod_level(3, 10, 20));
    // Materials and other types keep their word.
    for (const int type : {0, 2, 11, 12, 19}) CHECK_FALSE(ascent::recipe_needs_mod_level(type, 10, 10));
    // Level 1, a level above the character and an already converted recipe stay.
    CHECK_FALSE(ascent::recipe_needs_mod_level(1, 1, 10));
    CHECK_FALSE(ascent::recipe_needs_mod_level(3, 11, 10));
    CHECK_FALSE(ascent::recipe_needs_mod_level(3, 2010, 100));
}

TEST_CASE("recipes: a crafted item has the level learnt") {
    for (const int n : {10, 20, 80, 100}) {
        const long long word = ascent::item_stored_level(n);
        CHECK(ascent::item_mod_level(word) == n);
        CHECK(ascent::equip_level_ok(word, n));
        CHECK_FALSE(ascent::recipe_needs_mod_level(3, word, n));
    }
}


// the difficulty line leaves the per-world record, and every other line stays for its own mod
namespace {
bool take_difficulty(std::string_view name, std::string_view value, ascent_record::Option& out) {
    bool known = false;
    const Difficulty d = parse_difficulty(value, &known);
    if (name != "difficulty" || !known) return false;
    out = {"difficulty", difficulty_name(d)};
    return true;
}
}  // namespace

TEST_CASE("record: the difficulty is taken, the other lines stay as they were") {
    std::string stored;
    const auto store = [&](const ascent_record::Option& o) { stored += o.key + "=" + o.value + ";"; return true; };
    CHECK(ascent_record::take_lines("difficulty = treacherous\r\nsleep_speed = 4\r\n# kept\r\n", take_difficulty, store) == "sleep_speed = 4\r\n# kept\r\n");
    CHECK(stored == "difficulty=treacherous;");
}

TEST_CASE("record: the one-line form, and nothing left means no file") {
    std::string stored;
    const auto store = [&](const ascent_record::Option& o) { stored += o.value; return true; };
    CHECK(ascent_record::take_lines("hard\r\n", take_difficulty, store).empty());
    CHECK(stored == "hard");
    CHECK(ascent_record::take_lines("difficulty = hard\n\n", take_difficulty, store).empty());
}

TEST_CASE("record: what cannot be understood or stored stays") {
    int offered = 0;
    const auto refuse = [&](const ascent_record::Option&) { ++offered; return false; };
    CHECK(ascent_record::take_lines("brutal\n", take_difficulty, refuse) == "brutal\n");
    CHECK(offered == 0);
    CHECK(ascent_record::take_lines("difficulty = hard\nnonsense", take_difficulty, refuse) == "difficulty = hard\nnonsense");
    CHECK(offered == 1);
}
