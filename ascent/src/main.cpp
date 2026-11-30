// ascent: levels 1 to 100 and three world difficulties. It replaces the level-up and the XP bar's divisor, gives every
// creature strength site the level factor of the mod level, pays its own kill XP, converts the creature levels by kind,
// puts the areas on its level ladder, gates equipment, pets and consumables on the character's level, and gives the items
// one level and one stat tier per mod level. On Server.exe it does everything that has a twin there: the level-up (the
// killer's pet), the strength sites, the kill XP, the quest bonus quantity, the creature levels, the areas, the ability
// rank, the item levels, the item scale and the difficulty. The server has no HUD, no equip gate, no pet box, no adaption
// and no save marker, so those are the client's. The version check of a join is the loader's (mod.toml `gate = true`).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cubeworld/cubeworld.h>

#include "ascent_import.hpp"
#include "difficulty.hpp"
#include "kyubu.hpp"
#include "levels.hpp"
#include "marker.hpp"
#include "marker_scan.hpp"
#include "world_menu.hpp"

namespace {

kyubu::Mod* g_mod = nullptr;
bool g_server_host = false;   // running in Server.exe: the HUD, gate, box, adaption and save hooks do not exist there

// The controller, for the dev commands that walk the World: cube::game_controller (a global: resolve_symbol gives the address of
// the pointer).
uintptr_t game_controller() {
    uintptr_t global = g_mod->symbol("cube::game_controller");
    uint32_t controller = 0;
    if (!global || g_mod->api()->mem_read(global, &controller, sizeof controller) != KY_OK) return 0;
    return controller;
}

constexpr uint32_t kDataOffset = offsetof(cube_Creature, data);

// What creature_get reads of a creature, on `m`'s side.
bool creature_info(kyubu::Mod& m, KyubuCreature c, KyubuCreatureInfo& info) {
    info = {};
    info.size = sizeof info;
    return c && m.api()->creature_get(m.handle(), c, &info) == KY_OK;
}

bool player_info(KyubuCreature& player, KyubuCreatureInfo& info) {
    player = 0;
    return g_mod->api()->creature_player(g_mod->handle(), &player) == KY_OK && creature_info(*g_mod, player, info);
}

// Which of the simulation events the primary instance could subscribe: an installer that needs one stays out without it.
struct Events {
    bool xp = false, items = false, creature_levels = false, area_levels = false, hits = false;
};
Events g_events;

// Set by the installers: a handler does nothing until its feature is on.
bool g_kill_xp_on = false, g_quest_on = false, g_creature_levels_on = false, g_area_levels_on = false, g_item_levels_on = false,
     g_difficulty_on = false;

// A world is loaded (lifecycle.world_enter to world_exit).
bool g_in_world = false;

// Stuns to shorten at the next World step (see combat_hit_applied).
struct StunToShorten {
    const kyubu::Mod* owner;   // the instance that saw the hit: its handles are of the right side
    int64_t target_id;
    int32_t full_ms;
};
std::vector<StunToShorten> g_stuns;   // the game thread that steps the World only

// ------------------------------------------------------------------------------------------------ the level-up

// creature_level_up is replaced outright: the mod's table, the cap of 100 and XP 0 at the cap (levels.hpp apply_level_up).
// The game calls it for the player and its pet (twice from kill_record_apply, and for the type-13 item XP of
// GameController::update); one replacement serves them all. It is a __thiscall with ONE stack argument, the World, which
// the callee pops (`ret 4`) and never reads: a handler that takes no argument leaves the caller's stack 4 bytes off and
// the game freezes at the first kill. creature_xp_to_next is the XP bar's own copy of the formula: its six callers are in
// the HUD, and it takes no stack argument (`ret`). Neither handler calls the original. The next slot of a replaced function
// is never used.
cw_cube_Creature_maxHp_fn g_max_hp = nullptr;
cw_creature_level_up_fn g_level_up_next = nullptr;
cw_creature_xp_to_next_fn g_xp_to_next_next = nullptr;
uintptr_t g_level_up_address = 0;   // the game's address: a call there enters the hook chain, as the game's own callers do

void CW_FASTCALL level_up_hook(cube_Creature* creature, void* /*edx*/, cube_World* /*world*/) {
    if (!creature) return;
    cube_CreatureData& d = creature->data;
    const ascent::LevelUp r = ascent::apply_level_up(d.level, d.current_xp);
    d.level = r.level;
    d.current_xp = r.xp;
    // Vanilla sets the HP to the max HP of the new level on every level gained, and only then; at the cap nothing is restored,
    // so a level-100 character does not heal on every kill. maxHp reads the level written just above.
    if (r.gained > 0) d.hp = g_max_hp(creature, nullptr);
}

int32_t CW_FASTCALL xp_to_next_hook(cube_Creature* creature) {
    return ascent::hud_xp_to_next(creature ? creature->data.level : 1);
}

// Installs both hooks, or none: a level-up that did not restore the HP, or a bar that disagrees with the level-up, would be worse
// than vanilla's. Returns whether the replacement is in place.
bool install_level_up(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    g_max_hp = reinterpret_cast<cw_cube_Creature_maxHp_fn>(mod.symbol(CW_SYM_cube_Creature_maxHp));
    g_level_up_address = mod.symbol(CW_SYM_creature_level_up);
    if (!g_max_hp || !g_level_up_address || (!g_server_host && !mod.symbol(CW_SYM_creature_xp_to_next))) {
        mod.error("ascent: the level-up symbols are unavailable: levels stay vanilla (no cap, vanilla XP table)");
        return false;
    }
    KyubuId level_up_id = 0, xp_bar_id = 0;
    KyubuResult r = api->hook_symbol(mod.handle(), CW_SYM_creature_level_up, reinterpret_cast<void*>(&level_up_hook), 0,
                                     reinterpret_cast<void**>(&g_level_up_next), &level_up_id);
    if (r != KY_OK) {
        mod.error("ascent: could not hook creature_level_up (result %d): levels stay vanilla", static_cast<int>(r));
        return false;
    }
    // The XP bar is the HUD's: Server.exe has no copy of creature_xp_to_next. There creature_level_up is reached for the killer's pet only
    // (from kill_record_apply): the joined player levels up on its own client, from the kill record the server sends (see the kill XP).
    if (g_server_host) {
        mod.info("ascent: level-up replaced (cap %d, xp_to_next(1) = %d); no XP bar on the server", ascent::kMaxLevel, ascent::xp_to_next(1));
        return true;
    }
    r = api->hook_symbol(mod.handle(), CW_SYM_creature_xp_to_next, reinterpret_cast<void*>(&xp_to_next_hook), 0,
                         reinterpret_cast<void**>(&g_xp_to_next_next), &xp_bar_id);
    if (r != KY_OK) {
        mod.error("ascent: could not hook creature_xp_to_next (result %d): the level-up is vanilla again", static_cast<int>(r));
        api->unhook(mod.handle(), level_up_id);
        return false;
    }
    mod.info("ascent: level-up and XP bar replaced (cap %d, xp_to_next(1) = %d)", ascent::kMaxLevel, ascent::xp_to_next(1));
    return true;
}

bool g_level_up_installed = false;

// ----------------------------------------------------------------------------------------------- strength

// Every level term of a creature's strength is the curve inlined in SSE: `movd xmm,[reg+0x190]; cvtdq2ps xmm,xmm`, then f. A site is
// the instruction after the cvtdq2ps, where the register holds the level as a float; the handler writes old_float(N) there
// (levels.hpp strength_level) and the function goes on as vanilla. The register is 2 at the creature stat functions and 0 at the two
// hitCreature sites (a level_curve call's argument is about to be stored from XMM0). The two price sites of
// cube::SkillWidget::respecCost are not hooked: respecs keep the vanilla price.
struct StrengthSite {
    const char* symbol;
    unsigned reg;
};
constexpr StrengthSite kStrengthSites[] = {
    {CW_SYM_cube_Creature_maxHpLevelSite, 2},
    {CW_SYM_cube_Creature_armorLevelSite, 2},
    {CW_SYM_cube_Creature_resistanceLevelSite, 2},
    {CW_SYM_creature_damage_level_site, 2},
    {CW_SYM_creature_damage_level_site_flag8, 2},
    {CW_SYM_creature_damage_level_site_flag10, 2},
    {CW_SYM_creature_projectile_damage_level_site, 2},
    {CW_SYM_creature_projectile_damage_level_site_flag8, 2},
    {CW_SYM_creature_projectile_damage_level_site_flag10, 2},
    {CW_SYM_creature_crit_level_site, 2},
    {CW_SYM_creature_tempo_level_site, 2},
    {CW_SYM_creature_damage_alt_level_site, 2},
    {CW_SYM_cube_World_hitAttackerLevelSite, 0},
    {CW_SYM_cube_World_hitTargetLevelSite, 0},
};

void KYUBU_CALL strength_site(KyubuCpuContext* ctx, void* user) {
    float& level = ctx->xmm[reinterpret_cast<uintptr_t>(user)].f32[0];
    level = ascent::strength_level(level);
}

// creature_power is replaced by the level itself: the game's truncates 100*f + 1, which float rounding would turn into N-1.
// A __fastcall with the creature in ECX and no stack argument.
cw_creature_power_fn g_power_next = nullptr;

int32_t CW_FASTCALL creature_power_hook(cube_Creature* creature) {
    return ascent::creature_power_of(creature ? creature->data.level : 1);
}

// Installs every site and the power replacement, or none: a creature with one term on the old scale and the rest on the new would be
// worse than vanilla's. Returns whether all are in place.
bool install_strength(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    constexpr std::size_t kSites = sizeof kStrengthSites / sizeof kStrengthSites[0];
    uintptr_t address[kSites];
    for (std::size_t i = 0; i < kSites; ++i) {
        address[i] = mod.symbol(kStrengthSites[i].symbol);
        if (!address[i]) {
            mod.error("ascent: the strength site %s is unavailable: strength stays vanilla (levels are on the old scale)", kStrengthSites[i].symbol);
            return false;
        }
    }
    // creature_power has two callers on Cube.exe (the equip gate's and the pet box's) and no twin on Server.exe: nothing there reads it.
    if (!g_server_host && !mod.symbol(CW_SYM_creature_power)) {
        mod.error("ascent: creature_power is unavailable: strength stays vanilla (levels are on the old scale)");
        return false;
    }
    KyubuId ids[kSites + 1];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    for (std::size_t i = 0; i < kSites; ++i) {
        const KyubuResult r = api->hook_mid(mod.handle(), address[i], &strength_site, reinterpret_cast<void*>(static_cast<uintptr_t>(kStrengthSites[i].reg)), &ids[done]);
        if (r != KY_OK) {
            mod.error("ascent: could not hook %s (result %d): strength stays vanilla", kStrengthSites[i].symbol, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    if (g_server_host) {
        mod.info("ascent: strength sites hooked (%d level terms; no creature_power on the server)", static_cast<int>(kSites));
        return true;
    }
    const KyubuResult r = api->hook_symbol(mod.handle(), CW_SYM_creature_power, reinterpret_cast<void*>(&creature_power_hook), 0,
                                           reinterpret_cast<void**>(&g_power_next), &ids[done]);
    if (r != KY_OK) {
        mod.error("ascent: could not hook creature_power (result %d): strength stays vanilla", static_cast<int>(r));
        undo();
        return false;
    }
    ++done;
    mod.info("ascent: strength sites hooked (%d level terms, creature_power replaced)", static_cast<int>(kSites));
    return true;
}

// ------------------------------------------------------------------------------------------------------------------ kill XP

// sim.xp_reward with KY_XP_KILL: raised once a death, with the XP the game gives (20*f(level + power), x20 for a large kind, x10 for
// flag 0x200, 0 for flag 0x800). The handler writes the ascent amount (levels.hpp kill_xp_of_victim); the game puts it in the kill
// record of every player in the threat map, so each of them gets the full amount, and the record runs the level-up. On a server the
// record goes to the joined client, whose own creature_level_up hook levels it with this XP.
std::atomic<int> g_kill_logged{0};

void kill_xp_reward(KyubuXpRewardData& r) {
    if (!g_kill_xp_on) return;
    const bool giant = r.giant != 0;
    const int xp = ascent::kill_xp_of_victim(r.level, static_cast<uint8_t>(r.power), r.appearance_flags, giant);
    r.amount = xp;
    if (g_server_host && g_kill_logged.fetch_add(1) < 20)
        g_mod->info("ascent: kill XP at level %d (+%d, flags 0x%X, giant %d): %d XP", static_cast<int>(r.level), static_cast<int>(r.power),
                    static_cast<unsigned>(r.appearance_flags), giant ? 1 : 0, xp);
}

bool install_kill_xp(kyubu::Mod& mod) {
    if (!g_events.xp) {
        mod.error("ascent: no sim.xp_reward event: kill XP stays vanilla (vanilla XP against the new level table)");
        return false;
    }
    g_kill_xp_on = true;
    mod.info("ascent: kill XP replaced (X(L) = round((8 + 2L)/10), x20 large kinds, x10 flag 0x200, 2^(p/4) for +p, at least 1 more)");
    return true;
}

// --------------------------------------------------------------------------------------------------------- quest bonus

// A zone-completion kill (the "Defeat X" quest) makes a reward item whose quantity the game computes from the mission zone's level
// (KY_XP_REWARD_ITEM), and taking it pays the local player 10 XP a unit (KY_XP_REWARD_PAID). The mod makes the quantity the XP itself
// (a tenth of the XP that a character of the zone's level needs for the next level, levels.hpp quest_bonus_xp) and the unit 1 XP, so
// the player gets exactly that amount. "+p" does not change the bonus. The bonus is at most 419 and the quantity holds up to 32,767.
// The quantity is set where the World is simulated, the unit on the client that takes the item (a modded server only takes modded
// clients).
void quest_reward_item(KyubuXpRewardData& r) {
    if (!g_quest_on) return;
    const int32_t vanilla_units = r.amount;
    r.amount = ascent::quest_bonus_xp(r.level);
    g_mod->info("ascent: quest bonus at zone level %d (+p %d): %d XP (vanilla: %d units of 10 XP)", static_cast<int>(r.level),
                static_cast<int>(r.power), static_cast<int>(r.amount), static_cast<int>(vanilla_units));
}

void quest_reward_paid(KyubuXpRewardData& r) {
    if (g_quest_on) r.amount = r.quantity;
}

void xp_reward(KyubuEvent& ev) {
    KyubuXpRewardData* r = kyubu::Mod::data<KyubuXpRewardData>(ev);
    if (!r) return;
    if (r->source == KY_XP_KILL) kill_xp_reward(*r);
    else if (r->source == KY_XP_REWARD_ITEM) quest_reward_item(*r);
    else if (r->source == KY_XP_REWARD_PAID) quest_reward_paid(*r);
}

bool install_quest_bonus(kyubu::Mod& mod) {
    // The quantity without the unit would pay ten times too much: both, or neither.
    std::string why;
    if (!g_events.xp || (!g_server_host && !mod.game_available("xp_payout", &why))) {
        mod.error("ascent: the quest bonus cannot be replaced (%s): the bonus stays vanilla (10 XP per unit, far too much against the new table)",
                  why.empty() ? "no sim.xp_reward event" : why.c_str());
        return false;
    }
    g_quest_on = true;
    mod.info("ascent: quest bonus replaced (a tenth of xp_to_next at the zone's level, 1 XP per unit)");
    return true;
}

// ----------------------------------------------------------------------------------------------- creature levels

// worldgen.creature_level gives each entity type its vanilla level range (1 to 19,981), from which the generators roll a Spawn's
// level. Both ends are converted with power(): a vanilla [31, 47] becomes [61, 70], so a creature has the mod level whose strength
// is the vanilla creature's (the strength sites then give it that strength). The event is raised on the zone threads, so the log
// line that shows the first conversion of each entity type uses an atomic flag per type.
std::atomic<uint8_t> g_range_logged[256];

void creature_level(KyubuEvent& ev) {
    KyubuCreatureLevelData* d = kyubu::Mod::data<KyubuCreatureLevelData>(ev);
    if (!g_creature_levels_on || !d) return;
    const int vanilla_lo = d->min_level, vanilla_hi = d->max_level;
    const ascent::LevelRange r = ascent::convert_range(vanilla_lo, vanilla_hi);
    d->min_level = r.lo;
    d->max_level = r.hi;
    if (d->entity_type < 256 && g_range_logged[d->entity_type].exchange(1) == 0)
        g_mod->info("ascent: creature level range of type %u: vanilla [%d, %d] -> [%d, %d]", static_cast<unsigned>(d->entity_type),
                    vanilla_lo, vanilla_hi, r.lo, r.hi);
}

bool install_creature_levels(kyubu::Mod& mod) {
    if (!g_events.creature_levels) {
        mod.error("ascent: no worldgen.creature_level event: creature levels stay vanilla (a creature is weaker than its vanilla self)");
        return false;
    }
    g_creature_levels_on = true;
    mod.info("ascent: creature levels converted by kind (vanilla [lo, hi] -> [power(lo), power(hi)])");
    return true;
}

// ---------------------------------------------------------------------------------------------------------- ability ranks

// A creature that is not the player and has skill level 0 for an ability's track gets rank = level/2 + power_base + 1 in ability_power
// (ability_power_rank_site) and in creature_attack_speed (creature_attack_speed_rank_site). At both sites EAX holds the level and ECX the power_base,
// and the eight displaced bytes (cdq, sub, sar, inc, add) halve the level and add power_base + 1. The handler writes the vanilla level of a
// level-N creature into EAX (levels.hpp ability_site_level), so the rank is the one of a vanilla creature of the same power. Both sites or none.
void KYUBU_CALL ability_rank_site(KyubuCpuContext* ctx, void*) {
    ctx->eax = static_cast<uint32_t>(ascent::ability_site_level(static_cast<int>(ctx->eax)));
}

bool install_ability_ranks(kyubu::Mod& mod) {
    static const char* const kSymbols[2] = {CW_SYM_ability_power_rank_site, CW_SYM_creature_attack_speed_rank_site};
    const KyubuApi* api = mod.api();
    uintptr_t address[2];
    for (int i = 0; i < 2; ++i) {
        address[i] = mod.symbol(kSymbols[i]);
        if (!address[i]) {
            mod.error("ascent: the rank site %s is unavailable: monster ability ranks stay vanilla (a monster's abilities follow its level on the new scale)", kSymbols[i]);
            return false;
        }
    }
    KyubuId ids[2];
    for (int i = 0; i < 2; ++i) {
        const KyubuResult r = api->hook_mid(mod.handle(), address[i], &ability_rank_site, nullptr, &ids[i]);
        if (r != KY_OK) {
            mod.error("ascent: could not hook %s (result %d): monster ability ranks stay vanilla", kSymbols[i], static_cast<int>(r));
            if (i > 0) api->unhook(mod.handle(), ids[0]);
            return false;
        }
    }
    mod.info("ascent: monster ability ranks computed from the vanilla level floor(old(N)) (level 51 -> rank of vanilla level 21)");
    return true;
}

// ---------------------------------------------------------------------------------------------------------- area levels

// A region's missions get an area level by a counter 0 to 63 (only the even ones), int((1/(1 - i/64) - 1)*20 + 1), 1 to 621.
// Dungeons and plain missions then roll their "+p" by comparing that level with 5, 10, 15 and 19. The tiles and the spawns read the
// mission's level afterwards.
// The mod writes the ladder's level (worldgen.area_level; levels.hpp area_level), so everything downstream sees the mod level, and
// sets the four compare levels to the mod levels where vanilla's thresholds fall (levels.hpp kPlusThresholds): the "+p" split is
// then vanilla's.
std::atomic<int> g_area_logged{0};
std::atomic<int> g_area_unexpected{0};

void area_level(KyubuEvent& ev) {
    KyubuAreaLevelData* d = kyubu::Mod::data<KyubuAreaLevelData>(ev);
    if (!g_area_levels_on || !d) return;
    const int counter = d->index;
    const int vanilla = d->level;
    if (counter < 0 || counter > ascent::kAreaLastCounter || (counter & 1) != 0) {
        if (g_area_unexpected.exchange(1) == 0)
            g_mod->warn("ascent: area level asked with counter %d (expected an even number 0 to 62): the level stays vanilla", counter);
        return;
    }
    const int level = ascent::area_level(counter);
    d->level = level;
    if (g_area_logged.fetch_add(1) < 64)
        g_mod->info("ascent: area counter %d (%s): vanilla level %d -> level %d", counter, d->dungeon ? "dungeon" : "area", vanilla, level);
}

// All or nothing: the thresholds first (a mod level against vanilla's thresholds would roll too many "+p"), then the level.
bool install_area_levels(kyubu::Mod& mod) {
    if (!g_events.area_levels) {
        mod.error("ascent: no worldgen.area_level event: area levels stay vanilla (a dungeon is off the mod scale)");
        return false;
    }
    const KyubuResult r = mod.api()->area_plus_levels_set(mod.handle(), ascent::kPlusThresholds);
    if (r != KY_OK) {
        mod.error("ascent: could not set the +p levels (result %d): area levels stay vanilla", static_cast<int>(r));
        return false;
    }
    g_area_levels_on = true;
    mod.info("ascent: area levels on the ladder (counter i -> floor(1 + 99*(i/2)/31), 1 to 100); +p thresholds %d, %d, %d, %d in place of 5, 10, 15, 19",
             ascent::kPlusThresholds[0], ascent::kPlusThresholds[1], ascent::kPlusThresholds[2], ascent::kPlusThresholds[3]);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------- pets

// The pet is a whole ItemData in its owner's Creature at +0x1020 (type 0x13, level at +0x1030, XP at +0x1024).
// - Summon: cube::World::update copies the item's level into the pet creature (an existing pet or a new one), and then the
//   companion setup (cube::World::initCompanion) caps it at the owner's level (`cmp [pet+0x190], [owner+0x190]`).
//   The owner is level 100 at most, so a pet from a vanilla world (level 600) is at most level 100 without a hook: the mod adds none.
//   The pet's HP is not a problem either: the strength sites clamp the level to 100.
// - The equip test (item_equip_rule): a pet item is gated on its own level (levels.hpp pet_equip_level_ok), every other item on its
//   power against the character's level (equip_level_ok; vanilla compares power with power); the class rule stays vanilla's.
// - item_tooltip: the pet branch prints the stored level (clamped here), and the red tint compares item_power with the player's power,
//   which is the player's level now: for a pet item the compare gets the pet's level.
// All three are installed or none (a pet that is gated by power but shown by level, or the reverse, would disagree with itself).
int32_t KYUBU_CALL equip_rule(const KyubuItemRuleQuery* q, void*) {
    const bool level_ok = q->item.type == ascent::kPetItemType ? ascent::pet_equip_level_ok(q->item.level, q->creature_level)
                                                               : ascent::equip_level_ok(q->item.level, q->creature_level);
    return level_ok ? KY_RULE_YES_IF_CLASS : KY_RULE_NO;
}

void KYUBU_CALL pet_box_level_site(KyubuCpuContext* ctx, void*) {
    ctx->eax = static_cast<uint32_t>(ascent::pet_item_mod_level(static_cast<int>(ctx->eax)));
}

void KYUBU_CALL pet_box_compare_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->ebx);
    if (item && item->type == ascent::kPetItemType) ctx->eax = static_cast<uint32_t>(ascent::pet_item_mod_level(item->level));
}

bool install_pets(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    struct Site {
        const char* symbol;
        KyubuMidHookFn fn;
    };
    const Site sites[] = {
        {"ascent:pet_box_level_site", &pet_box_level_site},
        {"ascent:pet_box_compare_site", &pet_box_compare_site},
    };
    constexpr std::size_t kSites = sizeof sites / sizeof sites[0];
    uintptr_t address[kSites];
    for (std::size_t i = 0; i < kSites; ++i) {
        address[i] = mod.symbol(sites[i].symbol);
        if (!address[i]) {
            mod.error("ascent: a pet symbol is unavailable (%s): pets stay vanilla (the gate and the box use power)", sites[i].symbol);
            return false;
        }
    }
    KyubuId ids[kSites];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    for (std::size_t i = 0; i < kSites; ++i) {
        const KyubuResult r = api->hook_mid(mod.handle(), address[i], sites[i].fn, nullptr, &ids[done]);
        if (r != KY_OK) {
            mod.error("ascent: could not hook %s (result %d): pets stay vanilla", sites[i].symbol, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    const KyubuResult r = api->item_equip_rule(mod.handle(), &equip_rule, nullptr);
    if (r != KY_OK) {
        mod.error("ascent: could not set the equip rule (result %d): pets stay vanilla", static_cast<int>(r));
        undo();
        return false;
    }
    mod.info("ascent: equip gate on the character's level (an item's power, a pet's level); the pet box uses the pet's level (the summon is capped by the owner's level, as in vanilla)");
    return true;
}

// ----------------------------------------------------------------------------------------------------------- item levels

// item.generate: a generator called with a creature's, a dungeon's or an area's level N (a mod level) makes an item of level
// item_level(N), the highest vanilla level whose power is at most N. Only the generators of a kill, a spawn's loot, a mission's
// reward and an area are converted: a store, a stored level or the elite item (KY_ITEM_FROM_OTHER) are not.
#if defined(_MSC_VER)
#include <intrin.h>
#define ASCENT_RETURN_ADDRESS() (reinterpret_cast<uintptr_t>(_ReturnAddress()))
#else
#define ASCENT_RETURN_ADDRESS() (reinterpret_cast<uintptr_t>(__builtin_return_address(0)))
#endif

// Set by install_item_scale once every reader of the stored level is hooked: only then do the generators store `2000 + N`.
// Until then, and if any of those hooks fails, they keep making vanilla `item_level(N)` items, which the unhooked readers understand.
bool g_item_scale_installed = false;

const char* item_source_word(uint32_t source) {
    return source == KY_ITEM_FROM_KILL ? "kill" : source == KY_ITEM_FROM_SPAWN ? "spawn"
           : source == KY_ITEM_FROM_REWARD ? "reward" : source == KY_ITEM_FROM_AREA ? "area" : "other";
}

void item_generate(KyubuEvent& ev) {
    KyubuItemGenerateData* d = kyubu::Mod::data<KyubuItemGenerateData>(ev);
    if (!g_item_levels_on || !d || d->source == KY_ITEM_FROM_OTHER) return;
    const int16_t level = static_cast<int16_t>(d->level);
    const int result = static_cast<int>(g_item_scale_installed ? ascent::item_stored_level(level) : ascent::item_level(level));
    g_mod->info("ascent: item level %d -> %d (%s)", static_cast<int>(level), result, item_source_word(d->source));
    d->level = result;
}

bool install_item_levels(kyubu::Mod& mod) {
    if (!g_events.items) {
        mod.error("ascent: no item.generate event: generated items keep vanilla levels");
        return false;
    }
    g_item_levels_on = true;
    mod.info("ascent: generated items of creature, dungeon and area levels use item_level(N) (the highest vanilla level with power at most N) until the item scale is installed");
    return true;
}

// ----------------------------------------------------------------------------------------------------- the item scale

// An item the mod makes stores `2000 + N`. Every reader of that word is hooked here:
// - item_power returns the mod level (the "+N" of names, the info box's Power line, the received message, the gate's callers).
// - stat_scale and stat_scale_eighth give an item's callers the mod tiers, found by return address. The 6 creature partners of the sheet's item
//   ratings get the same tier for the creature's level (creature_stat_scale); the 3 other creature callers keep the original.
// - item_level_reroll re-rolls a mod item between whole mod levels, with the game's own rand; a vanilla item goes to the original.
// - the adaption: two mid hooks hand the game's price loop (price and draw) the item's mod level, and the store keeps a level at or above the
//   player's; a price of 0 (the level is at or above the player's) is made unpayable at the coin check, so the click does nothing, flag included.
// All of it is installed or none, and the generators store `2000 + N` only when it is (g_item_scale_installed).
// On Server.exe the same item scale applies to the stat getters the server has: stat_scale has 12 callers there, 11 of them the item
// sites 07 to 11 and 15 to 20 of the Cube.exe list (ascent_server.toml), and stat_scale_eighth has two (sites 1 and 3). There is no
// item_power, no sheet partner site, no `item_regeneration` site and no adaption, so those are not looked up. A server item stored as
// `2000 + N` is what a modded client's item_power and item box read; the server never prints a level.
cw_stat_scale_fn g_stat_scale_next = nullptr;
cw_stat_scale_eighth_fn g_stat_scale_eighth_next = nullptr;
cw_item_power_fn g_item_power_next = nullptr;
cw_item_level_reroll_fn g_item_reroll_next = nullptr;
int (CW_CDECL* g_game_rand)() = nullptr;
constexpr std::size_t kStatItemSites = 20, kStatPartnerSites = 6, kStatEighthSites = 3;
constexpr std::size_t kServerStatItemSites = 11, kServerStatEighthSites = 2;   // the sites that have a twin on Server.exe
uintptr_t g_stat_item_sites[kStatItemSites] = {};
uintptr_t g_stat_partner_sites[kStatPartnerSites] = {};
uintptr_t g_stat_eighth_sites[kStatEighthSites] = {};
bool g_stat_site_seen[kStatItemSites + kStatPartnerSites + kStatEighthSites] = {};

// The index of `address` in a list, or -1.
int site_index(const uintptr_t* list, std::size_t n, uintptr_t address) {
    for (std::size_t i = 0; i < n; ++i)
        if (list[i] == address) return static_cast<int>(i);
    return -1;
}

// The first use of each routed site is logged once, so that the log shows which of the routed sites the game reached.
void note_stat_site(std::size_t slot, const char* kind, uintptr_t caller) {
    if (g_stat_site_seen[slot]) return;
    g_stat_site_seen[slot] = true;
    g_mod->info("ascent: stat scale reached by %s site 0x%08X", kind, static_cast<unsigned>(caller));
}

float CW_CDECL stat_scale_hook(float level, int32_t rarity) {
    const uintptr_t caller = ASCENT_RETURN_ADDRESS();
    int i = site_index(g_stat_item_sites, kStatItemSites, caller);
    if (i >= 0) {
        note_stat_site(static_cast<std::size_t>(i), "item", caller);
        return static_cast<float>(ascent::item_stat_scale(level, rarity));
    }
    i = site_index(g_stat_partner_sites, kStatPartnerSites, caller);
    if (i >= 0) {
        note_stat_site(kStatItemSites + static_cast<std::size_t>(i), "sheet partner", caller);
        return static_cast<float>(ascent::creature_stat_scale(level, rarity));
    }
    return g_stat_scale_next(level, rarity);
}

float CW_CDECL stat_scale_eighth_hook(float level, int32_t rarity) {
    const uintptr_t caller = ASCENT_RETURN_ADDRESS();
    const int i = site_index(g_stat_eighth_sites, kStatEighthSites, caller);
    if (i < 0) return g_stat_scale_eighth_next(level, rarity);
    note_stat_site(kStatItemSites + kStatPartnerSites + static_cast<std::size_t>(i), "item/8", caller);
    return static_cast<float>(ascent::item_stat_scale(level, rarity) / 8.0);
}

// A pet item's level is its stored level (clamped); a mod item's is N; every other stored level (at most 2000) goes to the original, which
// is the power of the level exactly as the game computes it.
int32_t CW_FASTCALL item_power_hook(cube_ItemData* item) {
    if (item && item->type == ascent::kPetItemType) return ascent::pet_item_mod_level(item->level);
    if (item && item->level > ascent::kModItemBase) return ascent::item_mod_level(item->level);
    return g_item_power_next(item);
}

void CW_FASTCALL item_level_reroll_hook(cube_ItemData* self, void* edx, float window, bool upper) {
    if (!self || self->level <= ascent::kModItemBase) return g_item_reroll_next(self, edx, window, upper);
    const ascent::LevelRange range = ascent::item_reroll_range(ascent::item_mod_level(self->level), window, upper);
    const int span = range.hi - range.lo + 1;
    const int16_t before = self->level;
    self->level = static_cast<int16_t>(ascent::item_stored_level(range.lo + g_game_rand() % span));
    static int logged = 0;   // the first few only: the log stays short
    if (logged < 10) {
        ++logged;
        g_mod->info("ascent: item level reroll %d -> %d (range %d to %d)", static_cast<int>(before), static_cast<int>(self->level), range.lo, range.hi);
    }
}

void KYUBU_CALL adaption_price_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->edx);
    if (item) ctx->ebx = static_cast<uint32_t>(ascent::item_mod_level(item->level));
}

void KYUBU_CALL adaption_draw_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->ecx);
    if (item) ctx->esi = static_cast<uint32_t>(ascent::item_mod_level(item->level));
}

// The click handler asks the price once for the coin check (adaption_free_site is that call's return) and jumps past the payment, the
// store, the adapted flag and the effect when the player has fewer coins than that. A price of 0 means the level is at or above the
// player's (the smallest step is 2 coins), so the hook turns it into a price no player can pay: nothing happens and the item does not
// change. The draw does not call adaption_price, so the screen still shows 0. The store hook below stays as a backstop.
void KYUBU_CALL adaption_free_site(KyubuCpuContext* ctx, void*) {
    if (ctx->eax == 0) ctx->eax = 0x7FFFFFFF;
}

// The adaption screen's preview (the "after" box of the widget's draw) copies the slot item and writes the player's level N over the copy's
// level word (`mov [ebp-0x378], ax`, AX = N, ESI = the slot item), then prints it. Without this hook the preview shows a vanilla item of
// stored level N (POWER 40 at N = 14, in red), while the store writes 2000 + N. The hook gives the copy the word that the store will write.
void KYUBU_CALL adaption_preview_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->esi);
    if (!item) return;
    const long long stored = ascent::item_adaption_stored(item->level, static_cast<int16_t>(ctx->eax & 0xFFFF));
    ctx->eax = (ctx->eax & 0xFFFF0000u) | (static_cast<uint32_t>(stored) & 0xFFFFu);
}

void KYUBU_CALL adaption_store_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->eax);
    if (item) ctx->esi = static_cast<uint32_t>(ascent::item_adaption_stored(item->level, static_cast<int32_t>(ctx->esi))) & 0xFFFF;
}

bool install_item_scale(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    char name[48];
    bool missing = false;
    std::size_t found_item = 0, found_eighth = 0;
    // On the server a site the file does not list is expected (no twin); the counts are checked below, so a lost one is still an error.
    auto find = [&](const char* format, std::size_t index, uintptr_t* out, std::size_t* found) {
        std::snprintf(name, sizeof name, format, static_cast<unsigned>(index));
        *out = mod.symbol(name);
        if (*out) {
            if (found) ++*found;
        } else if (!g_server_host) {
            mod.error("ascent: a symbol of the item scale is unavailable (%s): items keep vanilla levels and stats", name);
            missing = true;
        }
    };
    for (std::size_t i = 0; i < kStatItemSites; ++i) find("ascent:stat_item_site_%02u", i + 1, &g_stat_item_sites[i], &found_item);
    for (std::size_t i = 0; i < kStatEighthSites; ++i) find("ascent:stat_eighth_site_%u", i + 1, &g_stat_eighth_sites[i], &found_eighth);
    if (!g_server_host)
        for (std::size_t i = 0; i < kStatPartnerSites; ++i) find("ascent:stat_sheet_partner_%u", i + 1, &g_stat_partner_sites[i], nullptr);
    if (g_server_host && (found_item != kServerStatItemSites || found_eighth != kServerStatEighthSites)) {
        mod.error("ascent: the server's item scale sites are incomplete (%u of %u item, %u of %u eighth): items keep vanilla levels and stats",
                  static_cast<unsigned>(found_item), static_cast<unsigned>(kServerStatItemSites), static_cast<unsigned>(found_eighth),
                  static_cast<unsigned>(kServerStatEighthSites));
        return false;
    }
    if (missing) return false;
    const uintptr_t rand_slot = mod.symbol("ascent:crt_rand_import");
    uintptr_t price_site = 0, draw_site = 0, store_site = 0, free_site = 0, preview_site = 0;
    if (!g_server_host) {
        price_site = mod.symbol("ascent:adaption_price_site");
        draw_site = mod.symbol("ascent:adaption_draw_site");
        store_site = mod.symbol(CW_SYM_adaption_commit_level_site);
        free_site = mod.symbol("ascent:adaption_free_site");
        preview_site = mod.symbol("ascent:adaption_preview_site");
    }
    if (!rand_slot || (!g_server_host && (!price_site || !draw_site || !store_site || !free_site || !preview_site))) {
        mod.error("ascent: an adaption or rand symbol is unavailable: items keep vanilla levels and stats");
        return false;
    }
    g_game_rand = *reinterpret_cast<int (CW_CDECL**)()>(rand_slot);
    if (!g_game_rand) {
        mod.error("ascent: the game's rand import is empty: items keep vanilla levels and stats");
        return false;
    }
    KyubuId ids[9];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    struct Hook {
        const char* symbol;
        void* handler;
        void** next;
    };
    const Hook hooks[4] = {
        {CW_SYM_item_power, reinterpret_cast<void*>(&item_power_hook), reinterpret_cast<void**>(&g_item_power_next)},
        {CW_SYM_stat_scale, reinterpret_cast<void*>(&stat_scale_hook), reinterpret_cast<void**>(&g_stat_scale_next)},
        {CW_SYM_stat_scale_eighth, reinterpret_cast<void*>(&stat_scale_eighth_hook), reinterpret_cast<void**>(&g_stat_scale_eighth_next)},
        {CW_SYM_item_level_reroll, reinterpret_cast<void*>(&item_level_reroll_hook), reinterpret_cast<void**>(&g_item_reroll_next)},
    };
    for (const Hook& h : hooks) {
        if (g_server_host && h.next == reinterpret_cast<void**>(&g_item_power_next)) continue;   // no item_power on the server
        const KyubuResult r = api->hook_symbol(mod.handle(), h.symbol, h.handler, 0, h.next, &ids[done]);
        if (r != KY_OK) {
            mod.error("ascent: could not hook %s (result %d): items keep vanilla levels and stats", h.symbol, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    struct Site {
        uintptr_t address;
        KyubuMidHookFn fn;
        const char* what;
    };
    const Site sites[5] = {{preview_site, &adaption_preview_site, "the adaption preview"},
                           {price_site, &adaption_price_site, "the adaption price"},
                           {draw_site, &adaption_draw_site, "the adaption draw"},
                           {free_site, &adaption_free_site, "the adaption coin check"},
                           {store_site, &adaption_store_site, "the adaption store"}};
    for (const Site& s : sites) {
        if (g_server_host) break;   // the adaption is the client's
        const KyubuResult r = api->hook_mid(mod.handle(), s.address, s.fn, nullptr, &ids[done]);
        if (r != KY_OK) {
            mod.error("ascent: could not hook %s (result %d): items keep vanilla levels and stats", s.what, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    g_item_scale_installed = true;
    if (g_server_host) {
        mod.info("ascent: item scale installed: stat_scale (%u item sites), stat_scale_eighth (%u sites) and item_level_reroll use mod levels; generated items store 2000 + N",
                 static_cast<unsigned>(found_item), static_cast<unsigned>(found_eighth));
        return true;
    }
    mod.info("ascent: item scale installed: item_power, stat_scale (%u item, %u sheet partner sites), stat_scale_eighth, item_level_reroll and the adaption use mod levels; generated items store 2000 + N",
             static_cast<unsigned>(kStatItemSites), static_cast<unsigned>(kStatPartnerSites));
    return true;
}

// ----------------------------------------------------------------------------------------------------------- worn gear

// spawn_equipment (a __thiscall with the Spawn and a flag on the stack, `ret 8`) fills a Spawn's worn items: the nine slots below,
// each an ItemData (type byte at +0, level word at +0x10) whose level is the Spawn's +0x34, a mod level. The creature set-up then
// re-rolls the words downward (item_level_reroll) and the creature's stat getters, and the items it drops, read them. Left alone the
// words are vanilla levels: a level-55 creature would wear power-73 gear and drop items of power 68 to 73. The hook lets the original
// run, then writes `2000 + N` over every filled slot whose word is still N, so the re-roll above is the mod's (N-5 to N).
// The zone generator has 20 stores of its own for four kinds of Spawn that it gives a fixed level of 20: left as they are.
void (CW_FASTCALL* g_spawn_equipment_next)(void* self, void* edx, void* spawn, int32_t flag) = nullptr;
constexpr uint32_t kWornItemBases[9] = {0x238, 0x350, 0x468, 0x580, 0x698, 0x7B0, 0x8C8, 0x9E0, 0xAF8};
std::atomic<uint32_t> g_worn_spawns{0};
std::atomic<uint32_t> g_worn_items[101] = {};   // items made mod items, by the creature's level

void CW_FASTCALL spawn_equipment_hook(void* self, void* edx, void* spawn, int32_t flag) {
    g_spawn_equipment_next(self, edx, spawn, flag);
    if (!spawn) return;
    uint8_t* const base = static_cast<uint8_t*>(spawn);
    int16_t spawn_level = 0;
    std::memcpy(&spawn_level, base + 0x34, sizeof spawn_level);
    int converted = 0;
    for (const uint32_t offset : kWornItemBases) {
        uint8_t* const item = base + offset;
        if (item[0] == 0) continue;   // an empty slot
        int16_t level = 0;
        std::memcpy(&level, item + 0x10, sizeof level);
        const int16_t stored = static_cast<int16_t>(ascent::worn_item_stored(level, spawn_level, g_item_scale_installed));
        if (stored == level) continue;
        std::memcpy(item + 0x10, &stored, sizeof stored);
        ++converted;
    }
    if (converted > 0) {
        g_worn_spawns.fetch_add(1);
        g_worn_items[ascent::clamp_level(spawn_level)].fetch_add(static_cast<uint32_t>(converted));
    }
}

// The count of what the hook changed, printed by `levels creatures`. The hook may run on the game's generator threads, so it does
// not log: it only counts.
std::string worn_gear_summary() {
    uint32_t items = 0;
    std::string by_level;
    for (int level = 1; level <= 100; ++level) {
        const uint32_t n = g_worn_items[level].load();
        if (!n) continue;
        items += n;
        by_level += " " + std::to_string(level) + ":" + std::to_string(n);
    }
    char head[96];
    std::snprintf(head, sizeof head, "ascent: worn gear made a mod item: %u item(s) of %u creature(s); level:items", items,
                  static_cast<unsigned>(g_worn_spawns.load()));
    return head + by_level;
}

bool install_worn_gear(kyubu::Mod& mod) {
    const uintptr_t address = mod.symbol("ascent:spawn_equipment");
    if (!address) {
        mod.error("ascent: the symbol of spawn_equipment is unavailable: the gear that creatures wear keeps vanilla levels");
        return false;
    }
    KyubuId id;
    const KyubuResult r = mod.api()->hook_function(mod.handle(), address, reinterpret_cast<void*>(&spawn_equipment_hook), 0,
                                                   reinterpret_cast<void**>(&g_spawn_equipment_next), &id);
    if (r != KY_OK) {
        mod.error("ascent: could not hook spawn_equipment (result %d): the gear that creatures wear keeps vanilla levels", static_cast<int>(r));
        return false;
    }
    mod.info("ascent: the gear a creature wears is made level N, the creature's level (spawn_equipment 0x%08X)", static_cast<unsigned>(address));
    return true;
}

// ----------------------------------------------------------------------------------------------------------- the save marker

// character.created comes once for a new character, before its first save, so a marker added to its per-world map is in the first
// blob written for it. character.saving comes for every write: a character keeps the marker it was loaded with, and one without it
// is never written.
cw_character_world_map_index_fn g_world_map_index = nullptr;
bool g_marker_on = false, g_load_check_on = false;

// Adds the marker entry to the player's map: ECX = the player's style object + 0x1C (the head node and the count), the key on the
// stack, the zeroed value of a new key returned.
void add_save_marker(cube_Creature* player) {
    uint32_t style = 0;
    std::memcpy(&style, reinterpret_cast<const uint8_t*>(player) + 0x1D28, sizeof style);
    if (!style) {
        g_mod->error("ascent: the new character has no style object: its save gets no marker");
        return;
    }
    auto key = ascent::marker_key();
    void* value = g_world_map_index(reinterpret_cast<void*>(static_cast<uintptr_t>(style) + 0x1C), nullptr, key.data());
    if (!value) {
        g_mod->error("ascent: the world map refused the marker: the new character's save gets none");
        return;
    }
    const auto bytes = ascent::marker_value();
    std::memcpy(value, bytes.data(), bytes.size());
    g_mod->info("ascent: save marker added to the new character (seed 0x%08X, name %s)", static_cast<unsigned>(ascent::kMarkerSeed),
                ascent::kMarkerName);
}

// The marker state of a creature's per-world map, read from game memory (the creature's style object + 0x1C).
ascent::MarkerState creature_marker_state(uintptr_t creature) {
    const KyubuApi* api = g_mod->api();
    auto read = [api](uint32_t address, void* out, std::size_t n) { return api->mem_read(address, out, static_cast<uint32_t>(n)) == KY_OK; };
    uint32_t style = 0;
    if (!creature || !read(static_cast<uint32_t>(creature) + 0x1D28, &style, 4) || !style) return ascent::MarkerState::none;
    return ascent::scan_marker(read, style + 0x1C);
}

const char* marker_word(ascent::MarkerState state) {
    return state == ascent::MarkerState::ok ? "ok" : state == ascent::MarkerState::damaged ? "damaged" : "none";
}

// Set when the character list's refusal is installed: from then on a character that is not marked is never written.
std::atomic<bool> g_gate_installed{false};

void character_created(KyubuEvent& ev) {
    const KyubuCharacterData* d = kyubu::Mod::data<KyubuCharacterData>(ev);
    if (g_marker_on && d && d->creature) add_save_marker(reinterpret_cast<cube_Creature*>(d->creature));
}

// A character without the marker is never written: after a refusal the player still holds whatever it held before, and the
// controller's destructor saves the player under the selected slot. The autosave raises this on a worker thread: no game calls.
void character_saving(KyubuEvent& ev) {
    const KyubuCharacterData* d = kyubu::Mod::data<KyubuCharacterData>(ev);
    if (!d || (d->flags & KY_CHARACTER_NEW) || !g_gate_installed.load() || !d->creature) return;
    const auto state = creature_marker_state(d->creature);
    if (state == ascent::MarkerState::ok) return;
    g_mod->warn("ascent: save of slot %d skipped: the character has no save marker (%s)", static_cast<int>(d->slot), marker_word(state));
    g_mod->cancel(ev);
}

// ----------------------------------------------------------------------------------------------------------- the character list

// character.select is the SELECT button on a saved character. A character without the marker is refused by cancelling it: the list
// page stays up, nothing is loaded and nothing is saved. The list's creatures were filled when the controller was built, so the
// marker is read from the selected creature's map. The message is drawn by the overlay for a few seconds.
constexpr long long kRefusalShownMs = 10000;
std::atomic<long long> g_refusal_until_ms{0};   // steady-clock milliseconds; 0 = no message
constexpr char kRefusalMessage[] = "This character was made without the level mod and cannot be played with it. Make a new character.";

long long steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void character_select(KyubuEvent& ev) {
    const KyubuCharacterData* d = kyubu::Mod::data<KyubuCharacterData>(ev);
    if (!g_gate_installed.load() || !d || !d->creature) return;
    const auto state = creature_marker_state(d->creature);
    g_mod->info("ascent: SELECT on character slot %d: marker %s", static_cast<int>(d->slot), marker_word(state));
    if (state == ascent::MarkerState::ok) return;
    g_refusal_until_ms.store(steady_ms() + kRefusalShownMs);
    g_mod->info("ascent: character slot %d refused: it has no save marker (%s); nothing loaded, nothing saved", static_cast<int>(d->slot),
                marker_word(state));
    g_mod->cancel(ev);
}

// The load check. character.loaded also comes for the list's creatures, so only the player's is checked: a marked player's level is
// clamped to 1-100 and its XP to one below xp_to_next (levels.hpp check_loaded), with a log line and an overlay message naming what
// was changed. The HP is cut to the new max HP once the player is in the world (clamp_loaded_hp). A character that is not marked
// never gets here (the list refuses it), and is left alone if it does.
constexpr long long kLoadMessageShownMs = 10000;
std::atomic<long long> g_load_message_until_ms{0};
char g_load_message[200] = "";
std::atomic<bool> g_load_message_ready{false};
bool g_clamp_hp = false;

void character_loaded(KyubuEvent& ev) {
    KyubuCharacterData* d = kyubu::Mod::data<KyubuCharacterData>(ev);
    if (!g_load_check_on || !d || !(d->flags & KY_CHARACTER_PLAYER) || !d->creature) return;
    g_clamp_hp = false;
    if (creature_marker_state(d->creature) != ascent::MarkerState::ok) return;
    const ascent::LoadCheck c = ascent::check_loaded(d->level, d->xp);
    g_mod->info("ascent: character slot %d loaded: level %d, XP %d%s", static_cast<int>(d->slot), static_cast<int>(d->level),
                static_cast<int>(d->xp), c.level_changed || c.xp_changed ? " (out of range)" : "");
    if (!c.level_changed && !c.xp_changed) return;
    char msg[200];
    std::snprintf(msg, sizeof msg, "%s%s%s", c.level_changed ? "The level of this character was clamped to 1-100." : "",
                  c.level_changed && c.xp_changed ? " " : "", c.xp_changed ? "Its XP was lowered to fit its level." : "");
    g_mod->warn("ascent: character slot %d: level %d -> %d, XP %d -> %d: %s", static_cast<int>(d->slot), static_cast<int>(d->level), c.level,
                static_cast<int>(d->xp), c.xp, msg);
    d->level = c.level;
    d->xp = c.xp;
    g_clamp_hp = true;
    g_load_message_ready.store(false);
    std::snprintf(g_load_message, sizeof g_load_message, "ascent: %s", msg);
    g_load_message_ready.store(true);
    g_load_message_until_ms.store(steady_ms() + kLoadMessageShownMs);
}

void clamp_loaded_hp() {
    KyubuCreature player = 0;
    KyubuCreatureInfo info{};
    if (!player_info(player, info)) return;
    g_clamp_hp = false;
    if (!(info.max_hp > 0.0f && info.hp > info.max_hp)) return;
    KyubuCreatureState state{};
    state.size = sizeof state;
    state.fields = KY_STATE_HP;
    state.hp = info.max_hp;
    if (g_mod->api()->creature_state_set(g_mod->handle(), player, &state) != KY_OK)
        g_mod->warn("ascent: the loaded character's HP could not be cut to its max HP");
}

// Drawn from render.overlay: the only place where ui_* draws.
void draw_message(const KyubuApi* api, const char* title, std::atomic<long long>& until_ms, const char* text) {
    const long long until = until_ms.load();
    if (!until) return;
    if (steady_ms() >= until) {
        until_ms.store(0);
        return;
    }
    int open = 1;
    if (api->ui_begin(title, &open)) api->ui_text(text);
    api->ui_end();
    if (!open) until_ms.store(0);
}

void draw_refusal(kyubu::Mod& mod) {
    draw_message(mod.api(), "ascent##refusal", g_refusal_until_ms, kRefusalMessage);
    if (g_load_message_ready.load()) draw_message(mod.api(), "ascent##clamped", g_load_message_until_ms, g_load_message);
}

bool install_save_marker(kyubu::Mod& mod) {
    g_world_map_index = reinterpret_cast<cw_character_world_map_index_fn>(mod.symbol(CW_SYM_character_world_map_index));
    if (!g_world_map_index) {
        mod.error("ascent: character_world_map_index is unavailable: new characters get no save marker");
        return false;
    }
    if (!mod.on("character.created", &character_created) || !mod.on("character.saving", &character_saving)) {
        mod.error("ascent: no character events: new characters get no save marker");
        return false;
    }
    g_marker_on = true;
    mod.info("ascent: a character made with the mod gets the save marker (seed 0x%08X)", static_cast<unsigned>(ascent::kMarkerSeed));
    return true;
}

// The character list: refuse the characters without the marker on the character list, and never save them. Installed only when the marker
// is written (install_save_marker succeeded): otherwise every new character would be refused.
bool install_character_gate(kyubu::Mod& mod) {
    if (!mod.on("character.select", &character_select)) {
        mod.error("ascent: no character.select event: characters without the save marker are not refused");
        return false;
    }
    mod.on("render.overlay", [&mod](KyubuEvent&) { draw_refusal(mod); });
    // The load check of a marked character. Without it the character still plays; only the clamp is missing.
    if (mod.on("character.loaded", &character_loaded)) {
        g_load_check_on = true;
        mod.on("frame.begin", [](KyubuEvent&) {
            if (g_clamp_hp && g_in_world) clamp_loaded_hp();
        });
    } else {
        mod.error("ascent: no character.loaded event: a hand-edited level is not clamped on load");
    }
    g_gate_installed.store(true);
    mod.info("ascent: characters without the save marker are refused on the character list and never saved");
    return true;
}

// net.player_update, the server's level check: a level outside 1 to 100 is clamped in the update's copy, so that the server never
// keeps it, and the player is disconnected. Raised on the connection's thread.
std::atomic<int> g_level_calls{0};
std::atomic<int> g_level_refused{0};

void player_update(KyubuEvent& ev) {
    KyubuPlayerUpdateData* d = kyubu::Mod::data<KyubuPlayerUpdateData>(ev);
    if (!d) return;
    const int32_t level = d->level;
    const int calls = g_level_calls.fetch_add(1) + 1;
    if (calls <= 3 || calls % 5000 == 0)
        g_mod->info("ascent: level check: update %d carries level %d", calls, static_cast<int>(level));
    if (!ascent::player_level_refused(level)) return;
    d->level = ascent::clamp_level(level);
    const KyubuResult r = g_mod->api()->net_disconnect(g_mod->handle(), d->connection);
    if (g_level_refused.fetch_add(1) < 20)
        g_mod->info("ascent: level check: a player sent level %d, outside 1 to 100: %s", static_cast<int>(level),
                    r == KY_OK ? "disconnected" : "NOT disconnected (see the log); the level is clamped");
}

// Reply 17: a refused client of any version gets the client's own "different version" reply, 17 followed by the server's
// version, in place of vanilla's bare 3, which the client shows as "Connection error". The reply is 17 by a patch of the imm32 of
// `mov [ebp-0x198], 3` (symbol protocol_refusal_reply); this hook, at the `lea` before it, raises the send length pushed before it
// (the stack then holds the length 4 and the flags 0) to 8 and writes the server's version into the dword after the reply, [ebp-0x194],
// which nothing reads afterwards. If the stack is not as expected the length stays 4 (the client then waits for the version and sees the
// socket close). The mod's version is what the client prints as the server's.
void KYUBU_CALL refusal_send_site(KyubuCpuContext* ctx, void*) {
    uint32_t* stack = reinterpret_cast<uint32_t*>(ctx->esp);
    if (stack[0] != 4 || stack[1] != 0) return;
    *reinterpret_cast<uint32_t*>(ctx->ebp - 0x194) = ascent::kProtocolVersion;
    stack[0] = 8;
}

bool install_refusal_reply(kyubu::Mod& mod) {
    const uintptr_t send_site = mod.symbol("ascent:protocol_refusal_send");
    const uintptr_t reply_site = mod.symbol("ascent:protocol_refusal_reply");
    KyubuId id = 0;
    if (!send_site || !reply_site || mod.api()->hook_mid(mod.handle(), send_site, &refusal_send_site, nullptr, &id) != KY_OK) {
        mod.warn("ascent: could not hook the refusal's send: a refused client sees \"Connection error\" (vanilla's bare 3)");
        return false;
    }
    const auto bytes = ascent::protocol_version_bytes(ascent::kRefusalReply);
    KyubuId patch = 0;
    if (mod.api()->patch_bytes(mod.handle(), reply_site, bytes.data(), static_cast<uint32_t>(bytes.size()), &patch) != KY_OK) {
        mod.api()->unhook(mod.handle(), id);   // a length of 8 with the reply 3 would only confuse the client
        mod.warn("ascent: could not patch the refusal's reply: a refused client sees \"Connection error\" (vanilla's bare 3)");
        return false;
    }
    mod.info("ascent: a refused client gets reply %u and this server's version, so it shows the game's version text", static_cast<unsigned>(ascent::kRefusalReply));
    return true;
}

bool install_server_compat(kyubu::Mod& mod) {
    install_refusal_reply(mod);
    if (!mod.on("net.player_update", &player_update)) {
        mod.error("ascent: no net.player_update event: a level outside 1 to 100 is not refused");
        return false;
    }
    mod.info("ascent: level check installed (a player update with a level outside 1 to 100 is clamped and the player is disconnected)");
    return true;
}

void print_line(KyubuPrintFn print, void* ctx, const std::string& text) {
    print(ctx, text.c_str());
    g_mod->info("%s", text.c_str());   // the log keeps it too
}

// The creature the player names as its pet (creature_get's pet_id), as a pointer into the World's creature map (a std::map keyed by
// the 8-byte id: node +0x10 the key, +0x18 the cube::Creature*). 0 when there is no pet in the World. The pet is the server's to
// change, so the client's dev command reaches it by address.
uintptr_t pet_creature() {
    const uintptr_t controller = game_controller();
    const KyubuApi* api = g_mod->api();
    KyubuCreature player = 0;
    KyubuCreatureInfo info{};
    uint32_t head = 0;
    if (!controller || !player_info(player, info) || info.pet_id == 0) return 0;
    const int64_t pet_id = info.pet_id;
    if (api->mem_read(controller + offsetof(cube_GameController, world) + offsetof(cube_World, creatures) + offsetof(std_map, head), &head, sizeof head) != KY_OK || !head)
        return 0;
    uint32_t node = 0;
    if (api->mem_read(head + offsetof(std_tree_node, parent), &node, sizeof node) != KY_OK) return 0;   // the root
    for (int depth = 0; node && depth < 64; ++depth) {
        uint8_t nil = 1;
        int64_t key = 0;
        if (api->mem_read(node + offsetof(std_tree_node, isnil), &nil, sizeof nil) != KY_OK || nil) return 0;
        if (api->mem_read(node + 0x10, &key, sizeof key) != KY_OK) return 0;
        if (pet_id == key) {
            uint32_t creature = 0;
            return api->mem_read(node + 0x18, &creature, sizeof creature) == KY_OK ? creature : 0;
        }
        const uint32_t next = pet_id < key ? offsetof(std_tree_node, left) : offsetof(std_tree_node, right);
        if (api->mem_read(node + next, &node, sizeof node) != KY_OK) return 0;
    }
    return 0;
}

void print_award(KyubuPrintFn print, void* ctx, const char* prefix, long long amount, int32_t level_before, int32_t xp_before,
                 int32_t level_after, int32_t xp_after, float hp, float max_hp) {
    print_line(print, ctx, prefix + ascent::award_text(amount, level_before, xp_before, level_after, xp_after, hp, max_hp));
    print_line(print, ctx, prefix + ascent::status_text(level_after, xp_after));
}

// levels xp <amount> (dev_commands on): creature_xp_add gives the player the XP and runs the game's level-up, which is the
// replacement above. The line it logs gives the level and XP at both ends, and the HP beside the max HP of the new level.
void award_player_xp(KyubuPrintFn print, void* ctx, long long amount) {
    KyubuCreature player = 0;
    KyubuCreatureInfo before{}, after{};
    if (!player_info(player, before)) {
        print_line(print, ctx, "ascent: no player yet (enter a world first)");
        return;
    }
    const long long room = static_cast<long long>(INT32_MAX) - before.xp;
    const int32_t given = static_cast<int32_t>(amount > room ? room : amount);
    if (given < 1 || g_mod->api()->creature_xp_add(g_mod->handle(), player, given) != KY_OK || !creature_info(*g_mod, player, after)) {
        print_line(print, ctx, "ascent: could not give the player XP; nothing awarded");
        return;
    }
    print_award(print, ctx, "", amount, before.level, before.xp, after.level, after.xp, after.hp, after.max_hp);
}

// levels petxp <amount>: the XP goes into Creature.data.current_xp of the pet, then the game's own creature_level_up runs, called at
// its game address so that it enters the hook chain exactly as the game's call does. A pet's level and XP are copied back into its
// pet item by the game's next World step, as after a kill.
void award_pet_xp(KyubuPrintFn print, void* ctx, long long amount) {
    const uintptr_t target = pet_creature();
    int32_t level_before = 0, xp_before = 0;
    const KyubuApi* api = g_mod->api();
    const uintptr_t xp_address = target + kDataOffset + offsetof(cube_CreatureData, current_xp);
    if (!target || api->mem_read(target + kDataOffset + offsetof(cube_CreatureData, level), &level_before, sizeof level_before) != KY_OK ||
        api->mem_read(xp_address, &xp_before, sizeof xp_before) != KY_OK) {
        print_line(print, ctx, "ascent: no pet in the world (equip a pet first)");
        return;
    }
    float hp_before = 0;
    if (api->mem_read(target + kDataOffset + offsetof(cube_CreatureData, hp), &hp_before, sizeof hp_before) == KY_OK && !(hp_before > 0.0f)) {
        print_line(print, ctx, "ascent: the pet is down (it comes back in a few seconds): no XP given");
        return;
    }
    const long long total = static_cast<long long>(xp_before) + amount;
    const int32_t xp_now = static_cast<int32_t>(total > INT32_MAX ? INT32_MAX : total);
    if (!g_mod->write(xp_address, xp_now)) {
        print_line(print, ctx, "ascent: could not write the pet's XP; nothing awarded");
        return;
    }
    // The World argument is the one the game's own callers push: GameController.world (the embedded World).
    cube_World* world = reinterpret_cast<cube_World*>(game_controller() + offsetof(cube_GameController, world));
    reinterpret_cast<cw_creature_level_up_fn>(g_level_up_address)(reinterpret_cast<cube_Creature*>(target), nullptr, world);
    int32_t level_after = 0, xp_after = 0;
    float hp = 0;
    api->mem_read(target + kDataOffset + offsetof(cube_CreatureData, level), &level_after, sizeof level_after);
    api->mem_read(xp_address, &xp_after, sizeof xp_after);
    api->mem_read(target + kDataOffset + offsetof(cube_CreatureData, hp), &hp, sizeof hp);
    const float max_hp = g_max_hp(reinterpret_cast<cube_Creature*>(target), nullptr);
    print_award(print, ctx, "pet: ", amount, level_before, xp_before, level_after, xp_after, hp, max_hp);
}

void award_xp(KyubuPrintFn print, void* ctx, long long amount, bool pet = false) {
    if (!g_level_up_installed) {
        print_line(print, ctx, std::string("ascent: ") + (pet ? "levels petxp" : "levels xp") + " is refused: the level-up replacement is not installed (see the log)");
        return;
    }
    if (pet) award_pet_xp(print, ctx, amount);
    else award_player_xp(print, ctx, amount);
}

// levels creatures (dev_commands on): the live creatures of the World, walked in the id order of cube::World.creatures (a std::map: the
// head node's left link is the smallest id, and a node's value, at +0x18, is the cube::Creature*). Reads only; at most 4,000 nodes.
bool read_u32(uintptr_t address, uint32_t* out) { return g_mod->api()->mem_read(address, out, sizeof *out) == KY_OK; }

void survey_creatures(KyubuPrintFn print, void* ctx) {
    const uintptr_t controller = game_controller();
    uint32_t head = 0, node = 0;
    if (!controller || !read_u32(controller + offsetof(cube_GameController, world) + offsetof(cube_World, creatures) + offsetof(std_map, head), &head) || !head ||
        !read_u32(head + offsetof(std_tree_node, left), &node)) {
        print_line(print, ctx, "ascent: no world yet (enter a world first)");
        return;
    }
    ascent::CreatureSurvey survey;
    // max HP per (entity type, level, "+p"): the check that a "+4" monster has twice the max HP of a "+0" one
    struct HpGroup {
        int count = 0;
        float mult_lo = 1e30f, mult_hi = -1e30f, hp_lo = 1e30f, hp_hi = -1e30f;
    };
    std::map<std::tuple<uint32_t, int32_t, int>, HpGroup> hp_groups;
    for (int visited = 0; node != head && visited < 4000; ++visited) {
        uint32_t creature = 0;
        if (!read_u32(node + 0x18, &creature)) break;
        int32_t level = 0;
        uint32_t entity_type = 0;
        uint8_t power_base = 0;
        const KyubuApi* api = g_mod->api();
        if (creature && api->mem_read(creature + kDataOffset + offsetof(cube_CreatureData, level), &level, sizeof level) == KY_OK &&
            api->mem_read(creature + kDataOffset + offsetof(cube_CreatureData, entity_type), &entity_type, sizeof entity_type) == KY_OK &&
            api->mem_read(creature + kDataOffset + offsetof(cube_CreatureData, power_base), &power_base, sizeof power_base) == KY_OK)
        {
            survey.add(entity_type, level, power_base);
            float mult = 0.0f;
            if (g_max_hp && api->mem_read(creature + kDataOffset + offsetof(cube_CreatureData, max_hp_multiplier), &mult, sizeof mult) == KY_OK) {
                const float hp = g_max_hp(reinterpret_cast<cube_Creature*>(creature), nullptr);
                HpGroup& g = hp_groups[{entity_type, level, power_base}];
                ++g.count;
                g.mult_lo = std::min(g.mult_lo, mult);
                g.mult_hi = std::max(g.mult_hi, mult);
                g.hp_lo = std::min(g.hp_lo, hp);
                g.hp_hi = std::max(g.hp_hi, hp);
            }
        }
        // the next node in order: the leftmost of the right subtree, else the first ancestor reached from its left
        uint32_t next = 0;
        if (!read_u32(node + offsetof(std_tree_node, right), &next)) break;
        if (next != head) {
            uint32_t left = 0;
            while (read_u32(next + offsetof(std_tree_node, left), &left) && left != head) next = left;
        } else {
            uint32_t parent = 0, child = node;
            while (read_u32(child + offsetof(std_tree_node, parent), &parent) && parent != head) {
                uint32_t right = 0;
                if (!read_u32(parent + offsetof(std_tree_node, right), &right)) break;
                if (right != child) break;
                child = parent;
            }
            next = parent;
        }
        node = next;
    }
    for (const std::string& line : survey.lines()) print_line(print, ctx, line);
    for (const auto& [key, g] : hp_groups) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "ascent: hp type %u level %d +p %d: %d, max_hp_multiplier %.4f to %.4f, max HP %.2f to %.2f", std::get<0>(key),
                      std::get<1>(key), std::get<2>(key), g.count, g.mult_lo, g.mult_hi, g.hp_lo, g.hp_hi);
        print_line(print, ctx, buf);
    }
    print_line(print, ctx, worn_gear_summary());
}

// levels areas (dev_commands on): the regions the World has built. The pointer grid is at World+0xBC (1024 x 1024 pointers, the slot
// of region_generate's (row, column) is row*1024 + column). A region holds 4096 zone tiles of 16 bytes from +0x18 (kind byte 3 is a
// dungeon: level at tile+8, "+p" at tile+0xC), then 64 missions of 0x68 bytes from +0x14018 (area level +0x24, "+p" +0x28, kind +0x18).
// Prints, per region, the areas with a level above 0 as `level+p`, and the dungeons the same way; then a total.
constexpr uint32_t kRegionGridOffset = 0xBC;
constexpr int kGridSlots = 1024 * 1024;
constexpr uint32_t kRegionTiles = 0x18, kTileSize = 16, kTileCount = 4096, kRegionMissions = 0x14018, kMissionSize = 0x68, kMissionCount = 64;

void survey_areas(KyubuPrintFn print, void* ctx) {
    const uintptr_t controller = game_controller();
    if (!controller) {
        print_line(print, ctx, "ascent: no world yet (enter a world first)");
        return;
    }
    const uintptr_t grid = controller + offsetof(cube_GameController, world) + kRegionGridOffset;
    const KyubuApi* api = g_mod->api();
    int regions = 0, areas = 0, dungeons = 0, above_100 = 0, max_level = 0;
    std::vector<uint32_t> chunk(1024);
    for (int base = 0; base < kGridSlots && regions < 64; base += 1024) {
        if (api->mem_read(grid + static_cast<uintptr_t>(base) * 4, chunk.data(), 1024 * 4) != KY_OK) break;
        for (int k = 0; k < 1024 && regions < 64; ++k) {
            const uint32_t region = chunk[k];
            if (!region) continue;
            ++regions;
            std::vector<uint8_t> missions(kMissionCount * kMissionSize), tiles(kTileCount * kTileSize);
            if (api->mem_read(region + kRegionMissions, missions.data(), static_cast<uint32_t>(missions.size())) != KY_OK ||
                api->mem_read(region + kRegionTiles, tiles.data(), static_cast<uint32_t>(tiles.size())) != KY_OK) {
                print_line(print, ctx, "ascent: could not read a region");
                continue;
            }
            std::vector<std::pair<int, int>> area_list, dungeon_list;   // (level, +p)
            for (uint32_t m = 0; m < kMissionCount; ++m) {
                int32_t level = 0, plus = 0;
                uint32_t kind = 0;
                std::memcpy(&level, &missions[m * kMissionSize + 0x24], 4);
                std::memcpy(&plus, &missions[m * kMissionSize + 0x28], 4);
                std::memcpy(&kind, &missions[m * kMissionSize + 0x18], 4);
                if (level > 0 && kind != 0xE) area_list.emplace_back(level, plus);   // 0xE is a dungeon mission: its +p is in the tile
            }
            for (uint32_t t = 0; t < kTileCount; ++t) {
                const uint8_t* tile = &tiles[t * kTileSize];
                if (tile[0] != 3) continue;
                int32_t level = 0;
                std::memcpy(&level, tile + 8, 4);
                dungeon_list.emplace_back(level, tile[0xC]);
            }
            std::sort(area_list.begin(), area_list.end());
            std::sort(dungeon_list.begin(), dungeon_list.end());
            auto text = [](const std::vector<std::pair<int, int>>& list) {
                std::string out;
                for (const auto& e : list) out += " " + std::to_string(e.first) + "+" + std::to_string(e.second);
                return out;
            };
            for (const auto& e : area_list) { max_level = std::max(max_level, e.first); above_100 += e.first > 100; }
            for (const auto& e : dungeon_list) { max_level = std::max(max_level, e.first); above_100 += e.first > 100; }
            areas += static_cast<int>(area_list.size());
            dungeons += static_cast<int>(dungeon_list.size());
            print_line(print, ctx, "ascent: region " + std::to_string((base + k) / 1024) + "," + std::to_string((base + k) % 1024) + ": " +
                                       std::to_string(area_list.size()) + " areas (level+p):" + text(area_list) + "; " + std::to_string(dungeon_list.size()) +
                                       " dungeons:" + text(dungeon_list));
        }
    }
    print_line(print, ctx, "ascent: areas: " + std::to_string(regions) + " regions, " + std::to_string(areas) + " areas, " + std::to_string(dungeons) +
                               " dungeons, highest level " + std::to_string(max_level) + ", " + std::to_string(above_100) + " above 100");
}

// ascent:levels [xp <amount>]. Kyubu wants the mod's own namespace in a command name, so `levels` is `ascent:levels`.
void KYUBU_CALL cmd_levels(const char* args, KyubuPrintFn print, void* ctx, void*) {
    std::string_view a = args ? args : "";
    while (!a.empty() && a.front() == ' ') a.remove_prefix(1);
    if (a.empty()) {
        KyubuCreature player = 0;
        KyubuCreatureInfo info{};
        if (!player_info(player, info)) {
            print_line(print, ctx, "ascent: no player yet (enter a world first)");
            return;
        }
        print_line(print, ctx, ascent::status_text(info.level, info.xp));
        return;
    }
    if (a.substr(0, 2) == "xp" && (a.size() == 2 || a[2] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, ascent::kXpNeedsOption);
            return;
        }
        if (ascent::parse_xp_amount(a.substr(2)) == 0) {
            print_line(print, ctx, "ascent: usage: levels xp <amount> (a whole number, 1 to 1000000000)");
            return;
        }
        award_xp(print, ctx, ascent::parse_xp_amount(a.substr(2)));
        return;
    }
    if (a.substr(0, 5) == "petxp" && (a.size() == 5 || a[5] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, "ascent: levels petxp is refused: the option dev_commands is off (set it to true in kyubu/config/ascent.toml)");
            return;
        }
        const long long amount = ascent::parse_xp_amount(a.substr(5));
        if (amount == 0) {
            print_line(print, ctx, "ascent: usage: levels petxp <amount> (a whole number, 1 to 1000000000)");
            return;
        }
        award_xp(print, ctx, amount, true);
        return;
    }
    if (a.substr(0, 9) == "creatures" && (a.size() == 9 || a[9] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, "ascent: levels creatures is refused: the option dev_commands is off (set it to true in kyubu/config/ascent.toml)");
            return;
        }
        survey_creatures(print, ctx);
        return;
    }
    if (a.substr(0, 5) == "areas" && (a.size() == 5 || a[5] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, "ascent: levels areas is refused: the option dev_commands is off (set it to true in kyubu/config/ascent.toml)");
            return;
        }
        survey_areas(print, ctx);
        return;
    }
    print_line(print, ctx, "ascent: usage: levels | levels xp <amount> | levels petxp <amount> | levels creatures | levels areas");
}

// ------------------------------------------------------------------------------- consumables

// A consumable (type 1) whose level in the mod is above the character's level cannot be used: the equip gate's rule. The game itself
// compares the item's stored level word with the character's level when it lists the usable consumables (what the quick item and the
// ring menu offer) and again before each of those two uses one (a stored `2000 + N` is always above, so vanilla leaves every mod item
// out), and does not check a click in the bags at all. item_use_rule answers the game's compares with the gate, and item.use, which
// every use goes through, refuses what the click would let through: nothing happens and the item is not consumed.
constexpr uint8_t kConsumableType = 1;
bool g_consumables_on = false;
std::atomic<long long> g_use_refused_until_ms{0};
char g_use_message[96];

int32_t KYUBU_CALL use_rule(const KyubuItemRuleQuery* q, void*) {
    return ascent::equip_level_ok(q->item.level, q->creature_level) ? KY_RULE_YES : KY_RULE_NO;
}

void item_use(KyubuEvent& ev) {
    const KyubuItemUseEventData* d = kyubu::Mod::data<KyubuItemUseEventData>(ev);
    if (!g_consumables_on || !d || d->item.type != kConsumableType) return;
    const int needed = ascent::item_mod_level(d->item.level);
    if (!ascent::equip_level_ok(d->item.level, d->player_level)) {
        g_mod->info("ascent: a consumable of level %d was not used at level %d", needed, static_cast<int>(d->player_level));
        g_use_refused_until_ms.store(0);
        std::snprintf(g_use_message, sizeof g_use_message, "You need level %d to use this.", needed);
        g_use_refused_until_ms.store(steady_ms() + 3000);
        g_mod->cancel(ev);
        return;
    }
    g_mod->info("ascent: a consumable of level %d is used at level %d", needed, static_cast<int>(d->player_level));
}

// Both, or neither.
bool install_consumable_gate(kyubu::Mod& mod) {
    const KyubuResult r = mod.api()->item_use_rule(mod.handle(), &use_rule, nullptr);
    if (r != KY_OK) {
        mod.error("ascent: could not set the use rule (result %d): consumables stay as the game checks them", static_cast<int>(r));
        return false;
    }
    if (!mod.on("item.use", &item_use)) {
        mod.api()->item_use_rule(mod.handle(), nullptr, nullptr);
        mod.error("ascent: no item.use event: consumables stay as the game checks them");
        return false;
    }
    g_consumables_on = true;
    mod.on("render.overlay", [&mod](KyubuEvent&) { draw_message(mod.api(), "ascent##use", g_use_refused_until_ms, g_use_message); });
    mod.info("ascent: a consumable above the character's level cannot be used (bags, quick item, ring menu)");
    return true;
}

// ------------------------------------------------------------------------------------ recipes

// The level-up teaches the recipes and the craft copies a recipe's level into the item, so rewriting the recipe is enough. The whole
// list is read when its length or the character's level has changed, or a world was entered (a new recipe, or a character that
// arrives with recipes not yet rewritten). Otherwise a few recipes are read each frame, in turn: the call that reads one walks the
// list up to it, so reading all of them every frame would grow with the square of its length.
constexpr uint32_t kRecipesPerFrame = 8;
uint32_t g_recipe_count = 0;
uint32_t g_recipe_next = 0;
int32_t g_recipe_level = 0;

void convert_recipes() {
    KyubuCreature player = 0;
    KyubuCreatureInfo info{};
    uint32_t count = 0;
    if (!player_info(player, info)) return;
    const KyubuApi* api = g_mod->api();
    if (api->creature_recipe_count(g_mod->handle(), player, &count) != KY_OK || !count) return;
    const bool changed = count != g_recipe_count || info.level != g_recipe_level;
    const uint32_t look = changed ? count : std::min(count, kRecipesPerFrame);
    uint32_t index = changed || g_recipe_next >= count ? 0 : g_recipe_next;
    int converted = 0;
    for (uint32_t n = 0; n < look; ++n, index = (index + 1) % count) {
        KyubuItem item{};
        item.size = sizeof item;
        if (api->creature_recipe_get(g_mod->handle(), player, index, &item) != KY_OK) return;
        if (!ascent::recipe_needs_mod_level(item.type, item.level, info.level)) continue;
        item.level = static_cast<int32_t>(ascent::item_stored_level(item.level));
        if (api->creature_recipe_set(g_mod->handle(), player, index, &item) != KY_OK) return;
        ++converted;
    }
    g_recipe_count = count;
    g_recipe_level = info.level;
    g_recipe_next = index;
    if (converted) g_mod->info("ascent: %d known recipes now make items of the level they were learnt at", converted);
}

// Only with the item scale: without it the readers take 2000 + N for a vanilla level.
void install_recipe_levels(kyubu::Mod& mod) {
    mod.on("lifecycle.world_enter", [](KyubuEvent&) {
        g_recipe_count = 0;
        g_recipe_level = 0;
    });
    mod.on("frame.begin", [](KyubuEvent&) {
        if (g_in_world) convert_recipes();
    });
    mod.info("ascent: learnt recipes make items of the level they were learnt at");
}

// --------------------------------------------------------------------------------------- world difficulty

// The difficulty of the loaded world and the giants' share of health: the world options `difficulty` and `boss_health`
// (config.toml), which Kyubu stores with the world and imposes on joined players. They are Normal and 1.0 outside a world, and
// change only when a world is loaded or left, or when a server answers, so no creature alive ever changes its multiplier by a
// console command. The zone and server threads read them.
std::atomic<int> g_difficulty{0};
std::atomic<float> g_boss_health{1.0f};
std::string g_world_name;          // the loaded world's name; "remote:<address>" in a joined game; empty outside a world
bool g_told = false;               // a joined game: the server's values arrived and are to be logged

ascent::Difficulty active_difficulty() { return static_cast<ascent::Difficulty>(g_difficulty.load(std::memory_order_relaxed)); }

// The part at the end of the dodge roll that takes hits (ms), read by the roll stubs below.
extern "C" {
__attribute__((used)) int32_t ascent_roll_tail = 0;
}

void set_difficulty(ascent::Difficulty d) {
    g_difficulty.store(static_cast<int>(d));
    ascent_roll_tail = ascent::roll_exposed_tail(d);
}

bool joined_world() { return g_world_name.rfind("remote:", 0) == 0; }

void read_world_options() {
    set_difficulty(ascent::parse_difficulty(g_mod->config_string("difficulty", "normal")));
    g_boss_health.store(ascent::clamp_boss_health(static_cast<float>(g_mod->config_float("boss_health", ascent::kBossHealthDefault))));
}

void difficulty_world_enter(const char* world) {
    g_world_name = world ? world : "";
    g_told = false;
    read_world_options();
    // in a joined game the server's values arrive later (config.changed); the defaults until then
    if (!joined_world())
        g_mod->info("ascent: world %s: difficulty %s, boss health %.2f", g_world_name.c_str(), ascent::difficulty_name(active_difficulty()),
                    static_cast<double>(g_boss_health.load()));
}

void difficulty_world_exit() {
    g_world_name.clear();
    g_told = false;
    g_stuns.clear();
    set_difficulty(ascent::Difficulty::Normal);
    g_boss_health.store(1.0f);
}

void difficulty_option_changed(const KyubuConfigChangedData& changed) {
    if (g_world_name.empty() || (std::strcmp(changed.key, "difficulty") != 0 && std::strcmp(changed.key, "boss_health") != 0)) return;
    read_world_options();
    g_told = joined_world();
}

// A `difficulty` line of the record Save\world_<name>.ascent, as a world option (ascent_record::take_lines).
bool difficulty_record_option(std::string_view name, std::string_view value, ascent_record::Option& out) {
    bool known = false;
    const ascent::Difficulty d = ascent::parse_difficulty(value, &known);
    if (name != "difficulty" || !known) return false;
    out.key = "difficulty";
    out.value = ascent::difficulty_name(d);
    return true;
}

// ---- where the difficulty is applied

// creature_max_hp_rule: the game's max HP times the creature's factor. It runs inside the game's maxHp on any thread.
float KYUBU_CALL max_hp_rule(const KyubuMaxHpQuery* q, float hp, void*) {
    return hp * ascent::creature_health_factor(static_cast<uint8_t>(q->hostile_type), q->entity_type, q->hp_multiplier,
                                               g_boss_health.load(std::memory_order_relaxed), active_difficulty());
}

// combat.hit: a hit the game has computed, before it is listed (the number shown and the HP lost) and applied. A creature's damage on
// a player or pet is multiplied, so the multiplier applies to the damage dealt, not to the damage before armor.
void combat_hit(kyubu::Mod& m, KyubuEvent& ev) {
    KyubuCombatHitData* h = kyubu::Mod::data<KyubuCombatHitData>(ev);
    const ascent::Difficulty d = active_difficulty();
    if (!g_difficulty_on || !h || d == ascent::Difficulty::Normal) return;
    KyubuCreatureInfo target{}, attacker{};
    if (!creature_info(m, h->target, target) || !creature_info(m, h->attacker, attacker)) return;
    if (!ascent::difficulty_scales(target.hostile_type) && ascent::difficulty_scales(attacker.hostile_type) && h->damage > 0.0f)
        h->damage *= ascent::damage_multiplier(d);
}

// The stun a player's hit puts on a creature is shortened where the hit is applied (the server, also for a joined player's hit):
// combat.hit_applied is read-only and comes before the stun is given, so it is noted there and shortened at the next World step.

void combat_hit_applied(kyubu::Mod& m, KyubuEvent& ev) {
    const KyubuCombatHitData* h = kyubu::Mod::data<KyubuCombatHitData>(ev);
    if (!g_difficulty_on || !h || h->stun_ms <= 0 || active_difficulty() == ascent::Difficulty::Normal) return;
    KyubuCreatureInfo target{}, attacker{};
    if (!creature_info(m, h->target, target) || !creature_info(m, h->attacker, attacker)) return;
    if (ascent::difficulty_scales(target.hostile_type) && attacker.hostile_type == ascent::kHostilePlayer)
        g_stuns.push_back({&m, h->target_id, h->stun_ms});
}

void shorten_stuns(kyubu::Mod& m) {
    for (size_t i = 0; i < g_stuns.size();) {
        if (g_stuns[i].owner != &m) {
            ++i;
            continue;
        }
        const StunToShorten stun = g_stuns[i];
        g_stuns.erase(g_stuns.begin() + static_cast<ptrdiff_t>(i));
        KyubuCreature target = 0;
        KyubuCreatureState state{};
        state.size = sizeof state;
        if (m.creature_find(stun.target_id, target) != KY_OK || m.api()->creature_state_get(m.handle(), target, &state) != KY_OK) continue;
        const int32_t left = ascent::shortened_stun_left(stun.full_ms, state.stun_ms, active_difficulty());
        if (left < 0) continue;
        state.fields = KY_STATE_STUN;
        state.stun_ms = left;
        const KyubuResult r = m.api()->creature_state_set(m.handle(), target, &state);
        static bool told = false;
        if (r != KY_OK && !told) {
            told = true;
            m.warn("ascent: could not shorten a stun (result %d)", static_cast<int>(r));
        }
    }
}

// The dodge roll. A hit is voided while the target's roll time (600 ms, counting down) is not 0, tested in five places of
// cube::World::update, not in hitCreature: `cmp dword [target+0x128], 0` and a branch on ZF. The branch cannot take a mid hook, so the
// 7-byte compare is replaced by a call to a stub that leaves the same ZF: set = not rolling. For a player (hostile type 0 at +0x60) the
// roll counts only while more than ascent_roll_tail ms are left (0 except on Treacherous), so the end of the roll takes hits while the
// movement and the animation keep their length. Every other creature keeps vanilla's test. No register or stack value is changed.
#define ASCENT_ROLL_STUB(name, reg)                                                                       \
    __attribute__((naked)) void name() {                                                                  \
        __asm__ __volatile__(                                                                             \
            "cmpl $0, 0x128(" reg ")\n\t"   /* not rolling: ZF set */                                    \
            "je 2f\n\t"                                                                                   \
            "cmpb $0, 0x60(" reg ")\n\t"    /* not a player: ZF clear (rolling) */                       \
            "jne 1f\n\t"                                                                                  \
            "pushl %edx\n\t"                                                                              \
            "movl _ascent_roll_tail, %edx\n\t"                                                            \
            "cmpl %edx, 0x128(" reg ")\n\t"                                                              \
            "popl %edx\n\t"                                                                               \
            "jg 1f\n\t"                                                                                   \
            "cmpl %esp, %esp\n\t"            /* the exposed end of the roll: ZF set */                    \
            "ret\n"                                                                                       \
            "1:\n\t"                                                                                      \
            "testl %esp, %esp\n\t"           /* ZF clear */                                               \
            "2:\n\t"                                                                                      \
            "ret");                                                                                       \
    }
ASCENT_ROLL_STUB(roll_stub_esi, "%esi")
ASCENT_ROLL_STUB(roll_stub_eax, "%eax")
#undef ASCENT_ROLL_STUB

struct RollSite {
    const char* symbol;
    bool target_in_eax;   // else ESI
};
constexpr RollSite kRollSites[] = {
    {"ascent:roll_check_blast", false}, {"ascent:roll_check_melee", false}, {"ascent:roll_check_strike", false},
    {"ascent:roll_check_shot_a", true}, {"ascent:roll_check_shot_b", true},
};

// All five or none: a roll that one kind of attack ignores and another respects would be neither.
bool install_roll(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    constexpr std::size_t kSites = sizeof kRollSites / sizeof kRollSites[0];
    KyubuId ids[kSites];
    for (std::size_t i = 0; i < kSites; ++i) {
        const uintptr_t at = mod.symbol(kRollSites[i].symbol);
        uint8_t bytes[7] = {0xE8, 0, 0, 0, 0, 0x90, 0x90};   // call stub; nop; nop
        const uintptr_t stub = reinterpret_cast<uintptr_t>(kRollSites[i].target_in_eax ? &roll_stub_eax : &roll_stub_esi);
        const uint32_t relative = static_cast<uint32_t>(stub - (at + 5));
        std::memcpy(bytes + 1, &relative, sizeof relative);
        if (!at || api->patch_bytes(mod.handle(), at, bytes, sizeof bytes, &ids[i]) != KY_OK) {
            mod.error("ascent: could not patch %s: the dodge roll keeps its whole length on Treacherous", kRollSites[i].symbol);
            while (i > 0) api->unhook(mod.handle(), ids[--i]);
            return false;
        }
    }
    mod.info("ascent: dodge roll tests patched (%d)", static_cast<int>(kSites));
    return true;
}

// Health, damage and stun, or none: a Hard world with only the health raised would not be the difficulty it names.
bool install_difficulty(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    if (!g_events.hits) {
        mod.error("ascent: no combat.hit event: worlds are Normal whatever is stored");
        return false;
    }
    const KyubuResult r = api->creature_max_hp_rule(mod.handle(), &max_hp_rule, nullptr);
    if (r != KY_OK) {
        mod.error("ascent: could not set the max HP rule (result %d): worlds are Normal whatever is stored", static_cast<int>(r));
        return false;
    }
    g_difficulty_on = true;
    mod.on("lifecycle.world_enter", [](KyubuEvent& ev) {
        const KyubuWorldData* w = kyubu::Mod::data<KyubuWorldData>(ev);
        if (w) difficulty_world_enter(w->world);
    });
    mod.on("lifecycle.world_exit", [](KyubuEvent&) { difficulty_world_exit(); });
    mod.on("config.changed", [](KyubuEvent& ev) {
        const KyubuConfigChangedData* changed = kyubu::Mod::data<KyubuConfigChangedData>(ev);
        if (changed && changed->mod && changed->key && std::strcmp(changed->mod, "ascent") == 0) difficulty_option_changed(*changed);
    });
    // one line for the server's whole answer, not one a value
    if (!g_server_host)
        mod.on("frame.begin", [](KyubuEvent&) {
            if (!g_told) return;
            g_told = false;
            g_mod->info("ascent: the server's world difficulty is %s, boss health %.2f (this game's own worlds are not used here)",
                        ascent::difficulty_name(active_difficulty()), static_cast<double>(g_boss_health.load()));
        });
    mod.info("ascent: world difficulties installed (creature health, damage and stun)");
    install_roll(mod);
    return true;
}

// ------------------------------------------------------------------------------- level in the name tag (option show_creature_level)

// creature_name_tag_rule: the kind line of the creature looked at gets its level after the kind: "Dog" reads "Dog (12)", and the
// game's own "+p" follows it ("Dog (12) +2").
bool g_name_level = true;
int g_name_logged = 0;

int KYUBU_CALL name_level_rule(const KyubuNameTagQuery* q, const char* text, char* out, uint32_t cap, void*) {
    KyubuCreatureInfo info{};
    if (!g_name_level || !text || !text[0] || !creature_info(*g_mod, q->creature, info)) return 0;
    const int written = std::snprintf(out, cap, "%s (%d)", text, static_cast<int>(info.level));
    if (written < 0 || static_cast<uint32_t>(written) >= cap) return 0;
    if (g_name_logged < 5) {
        ++g_name_logged;
        g_mod->info("ascent: name tag \"%s\" (a level-%d creature)", out, static_cast<int>(info.level));
    }
    return 1;
}

bool install_name_level(kyubu::Mod& mod) {
    g_name_level = mod.config_bool("show_creature_level", true);
    const KyubuResult r = mod.api()->creature_name_tag_rule(mod.handle(), &name_level_rule, nullptr);
    if (r != KY_OK) {
        mod.error("ascent: could not set the name tag rule (result %d): creature names stay without their level", static_cast<int>(r));
        return false;
    }
    mod.on("config.changed", [&mod](KyubuEvent& ev) {
        const KyubuConfigChangedData* changed = kyubu::Mod::data<KyubuConfigChangedData>(ev);
        if (!changed || !changed->mod || !changed->key) return;
        if (std::strcmp(changed->mod, "ascent") != 0 || std::strcmp(changed->key, "show_creature_level") != 0) return;
        g_name_level = mod.config_bool("show_creature_level", true);
        mod.info("ascent: the level in creature names is %s", g_name_level ? "on" : "off");
    });
    mod.info("ascent: creature names show the level (option show_creature_level: %s)", g_name_level ? "on" : "off");
    return true;
}

// ---------------------------------------------------------------------------------------------------- the simulation events

// Kill and quest XP, generated items, creature and area levels and hits are each raised once: on the server side where there is
// one, else (a joined game) on the client side, where the taken reward item is raised too. Each instance of the mod subscribes on
// its own side, so an event is handled once and its handles belong to the instance that reads them.
Events subscribe_simulation(kyubu::Mod& mod) {
    Events e;
    e.xp = mod.on("sim.xp_reward", &xp_reward) != 0;
    e.items = mod.on("item.generate", &item_generate) != 0;
    e.creature_levels = mod.on("worldgen.creature_level", &creature_level) != 0;
    e.area_levels = mod.on("worldgen.area_level", &area_level) != 0;
    e.hits = mod.on("combat.hit", [&mod](KyubuEvent& ev) { combat_hit(mod, ev); }) != 0 &&
             mod.on("combat.hit_applied", [&mod](KyubuEvent& ev) { combat_hit_applied(mod, ev); }) != 0 &&
             mod.on("sim.world_step", [&mod](KyubuEvent&) { shorten_stuns(mod); }) != 0;
    return e;
}

}  // namespace

struct Ascent {
    explicit Ascent(kyubu::Mod& m) : mod(m) {
        KyubuHostInfo host{};
        host.size = sizeof host;
        g_server_host = m.api()->host_info(&host) == KY_OK && host.host == KY_HOST_SERVER;
        if (!g_server_host && m.side() != KY_SIDE_CLIENT) {
            subscribe_simulation(m);   // Cube.exe's server side: single-player raises the simulation events there
            return;
        }
        g_mod = &m;
        g_events = subscribe_simulation(m);
        m.on("lifecycle.world_enter", [](KyubuEvent&) { g_in_world = true; });
        m.on("lifecycle.world_exit", [](KyubuEvent&) { g_in_world = false; });
        // before Server.exe loads its world, and before the cards are built
        ascent_record::import_records(m, "ascent", &difficulty_record_option);
        if (g_server_host) {
            // The refusal reply and the level check go in first.
            mod.info("ascent: loaded (Server.exe)");
            install_server_compat(mod);
            g_level_up_installed = install_level_up(mod);
            install_strength(mod);
            install_kill_xp(mod);
            install_quest_bonus(mod);
            install_creature_levels(mod);
            install_area_levels(mod);
            install_ability_ranks(mod);
            if (install_item_levels(mod) && install_item_scale(mod)) install_worn_gear(mod);
            install_difficulty(mod);
            return;
        }
        mod.info("ascent: loaded (Cube.exe)");
        g_level_up_installed = install_level_up(mod);
        install_strength(mod);
        install_kill_xp(mod);
        install_quest_bonus(mod);
        install_creature_levels(mod);
        install_area_levels(mod);
        install_ability_ranks(mod);
        install_pets(mod);
        if (install_item_levels(mod) && install_item_scale(mod)) install_worn_gear(mod);
        if (install_save_marker(mod)) install_character_gate(mod);
        install_name_level(mod);
        install_consumable_gate(mod);
        if (g_item_scale_installed) install_recipe_levels(mod);
        // the menus choose a difficulty, so only where the difficulties work
        if (install_difficulty(mod)) ascent_menu::install(mod);
        if (m.api()->register_command(m.handle(), "ascent:levels", "levels | levels xp <amount> | levels petxp <amount> | levels creatures | levels areas: the local player's level and XP, or the XP of its pet (all but the first need the dev_commands option)", cmd_levels, nullptr) != KY_OK)
            mod.warn("ascent: could not register the levels command");
    }
    kyubu::Mod& mod;
};

KYUBU_MOD("ascent", KY_SIDE_CLIENT | KY_SIDE_SERVER, Ascent)
