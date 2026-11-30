// The three world difficulties. No game access: the hooks call these, and the formula test checks the table.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ascent {

enum class Difficulty : int { Normal = 0, Hard = 1, Treacherous = 2 };
constexpr int kDifficulties = 3;

struct DifficultyRow {
    const char* name;      // the stored text form
    const char* shown;     // the form a player reads
    float health;          // creature max health
    float damage;          // a creature's damage on a player or a pet
    float stun;            // the stun a player's hit puts on a creature
    float roll_invuln;     // the part of the dodge roll that voids a hit
};

constexpr DifficultyRow kDifficultyTable[kDifficulties] = {
    {"normal", "Normal", 1.00f, 1.00f, 1.00f, 1.00f},
    {"hard", "Hard", 2.00f, 1.495f, 0.70f, 1.00f},
    {"treacherous", "Treacherous", 3.00f, 1.69f, 0.70f, 0.80f},
};

constexpr const DifficultyRow& difficulty_row(Difficulty d) {
    const int i = static_cast<int>(d);
    return kDifficultyTable[i >= 0 && i < kDifficulties ? i : 0];
}

constexpr float health_multiplier(Difficulty d) { return difficulty_row(d).health; }
constexpr float damage_multiplier(Difficulty d) { return difficulty_row(d).damage; }
constexpr float stun_multiplier(Difficulty d) { return difficulty_row(d).stun; }
constexpr float roll_invuln_multiplier(Difficulty d) { return difficulty_row(d).roll_invuln; }

// Creature::hostile_type: the two kinds no difficulty scales.
constexpr uint8_t kHostilePlayer = 0, kHostilePet = 5;
constexpr bool difficulty_scales(uint8_t hostile_type) { return hostile_type != kHostilePlayer && hostile_type != kHostilePet; }

// The giants: the kinds the game gives a health multiplier of 2500
// (sea crab, troll, dark troll, the three golems, yeti, cyclops, mammoth, lich, rune giant, saurian; cube::EntityType values), tinted
// ones included (10000). A creature of such a kind with a smaller multiplier does not have the large pool and is left alone.
constexpr float kGiantMultiplier = 2500.0f;
constexpr float kBossHealthDefault = 0.5f, kBossHealthMin = 0.1f, kBossHealthMax = 1.0f;

constexpr bool giant_kind(uint32_t entity_type) { return (entity_type >= 107 && entity_type <= 109) || (entity_type >= 111 && entity_type <= 119); }

constexpr float clamp_boss_health(float v) { return !(v >= kBossHealthMin) ? kBossHealthMin : v > kBossHealthMax ? kBossHealthMax : v; }

// What a creature's max health is multiplied by: the giant share first, then the difficulty. Players and pets are never scaled.
constexpr float creature_health_factor(uint8_t hostile_type, uint32_t entity_type, float max_hp_multiplier, float boss_health, Difficulty d) {
    if (hostile_type == 0 || hostile_type == 5) return 1.0f;
    const float boss = giant_kind(entity_type) && max_hp_multiplier >= kGiantMultiplier ? boss_health : 1.0f;
    return boss * health_multiplier(d);
}

// A stun in ms times the multiplier, to the nearest ms. A stun of 0 or less (none) stays as it is.
constexpr int32_t scaled_stun(int32_t ms, Difficulty d) {
    if (ms <= 0) return ms;
    return static_cast<int32_t>(static_cast<double>(ms) * stun_multiplier(d) + 0.5);
}

// What a creature's stun time becomes when it is shortened just after a hit gave it `full` ms and `left` of them remain: the time
// already gone stays gone. -1: leave it (the hit's stun was not given, or this is not it: more than 100 ms have passed).
constexpr int32_t shortened_stun_left(int32_t full, int32_t left, Difficulty d) {
    if (full <= 0 || left <= 0 || left > full || full - left > 100) return -1;
    const int32_t shorter = scaled_stun(full, d);
    if (shorter >= full) return -1;
    const int32_t result = shorter - (full - left);
    return result > 0 ? result : 0;
}

// The roll timer starts at 600 ms and counts down, and a hit is voided while it is above 0. A shorter window keeps the first
// part of the roll: the hit is voided only while the timer is above what is left over at the end.
constexpr int32_t kRollMs = 600;
constexpr int32_t roll_exposed_tail(Difficulty d) {
    return kRollMs - static_cast<int32_t>(static_cast<double>(kRollMs) * roll_invuln_multiplier(d) + 0.5);
}
constexpr bool roll_voids(int32_t roll_time, Difficulty d) { return roll_time > roll_exposed_tail(d); }

// Unknown or empty text is Normal. Surrounding blanks and line ends are ignored.
constexpr Difficulty parse_difficulty(std::string_view text, bool* known = nullptr) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    for (int i = 0; i < kDifficulties; ++i) {
        if (text == std::string_view(kDifficultyTable[i].name)) {
            if (known) *known = true;
            return static_cast<Difficulty>(i);
        }
    }
    if (known) *known = false;
    return Difficulty::Normal;
}

constexpr const char* difficulty_name(Difficulty d) { return difficulty_row(d).name; }

}  // namespace ascent
