// level_rework: levels 1 to 100 (change add-level-rework). So far it loads, offers the `levels` console command, patches the
// client's protocol version (D7), replaces the level-up and the XP bar's divisor (D3), gives every creature strength
// site the level factor of the mod level (D2), pays the new kill XP, converts the creature levels by kind (5.1) and
// puts the areas on the ladder (5.2), gates the pets (4.5) and gives the items one level and one stat tier per mod level (6.6). On
// Server.exe it runs the same hooks that have a twin there: the level-up (the killer's pet), the strength sites, the kill XP, the
// quest bonus quantity, the creature levels, the areas, the ability rank, the item levels and the item scale. The server has no HUD, no
// equip gate, no pet box, no adaption and no save marker, so those stay on the client; the server's half of the protocol (8.3) is not here yet.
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

#include "kyubu.hpp"
#include "levels.hpp"
#include "marker.hpp"
#include "marker_scan.hpp"

namespace {

kyubu::Mod* g_mod = nullptr;
bool g_server_host = false;   // running in Server.exe: the HUD, gate, box, adaption and save hooks do not exist there

// The local player's creature. KyubuCreatureInfo has no XP, so XP and HP are read from the game: cube::game_controller (a global:
// resolve_symbol gives the address of the pointer) -> GameController.player -> Creature.data. All three fields are verified entries
// (probe:game-access-client, probe:creature-collection, probe:creature-fields).
uintptr_t game_controller() {
    uintptr_t global = g_mod->symbol("cube::game_controller");
    uint32_t controller = 0;
    if (!global || g_mod->api()->mem_read(global, &controller, sizeof controller) != KY_OK) return 0;
    return controller;
}

uintptr_t player_creature() {
    const uintptr_t controller = game_controller();
    uint32_t player = 0;
    if (!controller || g_mod->api()->mem_read(controller + offsetof(cube_GameController, player), &player, sizeof player) != KY_OK) return 0;
    return player;
}

constexpr uint32_t kDataOffset = offsetof(cube_Creature, data);

bool read_player_xp(int32_t* xp) {
    uintptr_t player = player_creature();
    return player && g_mod->api()->mem_read(player + kDataOffset + offsetof(cube_CreatureData, current_xp), xp, sizeof *xp) == KY_OK;
}

// ------------------------------------------------------------------------------------------------ the level-up (design D3)

// creature_level_up (0x448150) is replaced outright: the new table, the cap of 100 and XP 0 at the cap (levels.hpp apply_level_up).
// The game calls it for the player and its pet (kill_record_apply 0x59F5E7 and 0x59F636, and the type-13 item XP of
// GameController::update); one replacement serves them all. It is a __thiscall with ONE stack argument, the World, which
// the callee pops (`ret 4` at 0x44826D) and never reads: a handler that takes no argument leaves the caller's stack 4 bytes off and
// the game freezes at the first kill (probe level-up-replacement). creature_xp_to_next (0x445360) is the XP bar's own copy
// of the formula: its six callers are in the HUD, and it takes no stack argument (`ret`). Neither handler calls the original. The
// next slot of a replaced function is never used.
cw_cube_Creature_maxHp_fn g_max_hp = nullptr;
cw_creature_level_up_fn g_level_up_next = nullptr;
cw_creature_xp_to_next_fn g_xp_to_next_next = nullptr;
uintptr_t g_level_up_address = 0;   // the game's address: a call there enters the hook chain, as the game's own callers do

void CW_FASTCALL level_up_hook(cube_Creature* creature, void* /*edx*/, cube_World* /*world*/) {
    if (!creature) return;
    cube_CreatureData& d = creature->data;
    const level_rework::LevelUp r = level_rework::apply_level_up(d.level, d.current_xp);
    d.level = r.level;
    d.current_xp = r.xp;
    // Vanilla sets the HP to the max HP of the new level on every level gained, and only then; at the cap nothing is restored,
    // so a level-100 character does not heal on every kill. maxHp reads the level written just above.
    if (r.gained > 0) d.hp = g_max_hp(creature, nullptr);
}

int32_t CW_FASTCALL xp_to_next_hook(cube_Creature* creature) {
    return level_rework::hud_xp_to_next(creature ? creature->data.level : 1);
}

// Installs both hooks, or none: a level-up that did not restore the HP, or a bar that disagrees with the level-up, would be worse
// than vanilla's. Returns whether the replacement is in place.
bool install_level_up(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    g_max_hp = reinterpret_cast<cw_cube_Creature_maxHp_fn>(mod.symbol(CW_SYM_cube_Creature_maxHp));
    g_level_up_address = mod.symbol(CW_SYM_creature_level_up);
    if (!g_max_hp || !g_level_up_address || (!g_server_host && !mod.symbol(CW_SYM_creature_xp_to_next))) {
        mod.error("level_rework: the level-up symbols are unavailable: levels stay vanilla (no cap, vanilla XP table)");
        return false;
    }
    KyubuId level_up_id = 0, xp_bar_id = 0;
    KyubuResult r = api->hook_symbol(mod.handle(), CW_SYM_creature_level_up, reinterpret_cast<void*>(&level_up_hook), 0,
                                     reinterpret_cast<void**>(&g_level_up_next), &level_up_id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook creature_level_up (result %d): levels stay vanilla", static_cast<int>(r));
        return false;
    }
    // The XP bar is the HUD's: Server.exe has no copy of creature_xp_to_next. There creature_level_up is reached for the killer's pet only
    // (kill_record_apply 0x4D5FD1): the joined player levels up on its own client, from the kill record the server sends (see the kill XP).
    if (g_server_host) {
        mod.info("level_rework: level-up replaced (cap %d, xp_to_next(1) = %d); no XP bar on the server", level_rework::kMaxLevel, level_rework::xp_to_next(1));
        return true;
    }
    r = api->hook_symbol(mod.handle(), CW_SYM_creature_xp_to_next, reinterpret_cast<void*>(&xp_to_next_hook), 0,
                         reinterpret_cast<void**>(&g_xp_to_next_next), &xp_bar_id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook creature_xp_to_next (result %d): the level-up is vanilla again", static_cast<int>(r));
        api->unhook(mod.handle(), level_up_id);
        return false;
    }
    mod.info("level_rework: level-up and XP bar replaced (cap %d, xp_to_next(1) = %d)", level_rework::kMaxLevel, level_rework::xp_to_next(1));
    return true;
}

bool g_level_up_installed = false;

// ----------------------------------------------------------------------------------------------- strength (design D2, D2a)

// Every level term of a creature's strength is the curve inlined in SSE: `movd xmm,[reg+0x190]; cvtdq2ps xmm,xmm`, then f. A site is
// the instruction after the cvtdq2ps, where the register holds the level as a float; the handler writes old_float(N) there
// (levels.hpp strength_level) and the function goes on as vanilla. The register is 2 at the creature stat functions and 0 at the two
// hitCreature sites (a level_curve call's argument is about to be stored from XMM0). The respec price sites (0x4DEAF3, 0x4DEB72) are
// not hooked: respecs keep the vanilla price.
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
    level = level_rework::strength_level(level);
}

// creature_power (0x446510) is replaced by the level itself (D2a): it truncates 100*f + 1, which float rounding would turn into N-1.
// A __fastcall with the creature in ECX and no stack argument (verified, probe:rank-and-equip-gate).
cw_creature_power_fn g_power_next = nullptr;

int32_t CW_FASTCALL creature_power_hook(cube_Creature* creature) {
    return level_rework::creature_power_of(creature ? creature->data.level : 1);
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
            mod.error("level_rework: the strength site %s is unavailable: strength stays vanilla (levels are on the old scale)", kStrengthSites[i].symbol);
            return false;
        }
    }
    // creature_power has two callers on Cube.exe (the equip gate's and the pet box's) and no twin on Server.exe: nothing there reads it.
    if (!g_server_host && !mod.symbol(CW_SYM_creature_power)) {
        mod.error("level_rework: creature_power is unavailable: strength stays vanilla (levels are on the old scale)");
        return false;
    }
    KyubuId ids[kSites + 1];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    for (std::size_t i = 0; i < kSites; ++i) {
        const KyubuResult r = api->hook_mid(mod.handle(), address[i], &strength_site, reinterpret_cast<void*>(static_cast<uintptr_t>(kStrengthSites[i].reg)), &ids[done]);
        if (r != KY_OK) {
            mod.error("level_rework: could not hook %s (result %d): strength stays vanilla", kStrengthSites[i].symbol, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    if (g_server_host) {
        mod.info("level_rework: strength sites hooked (%d level terms; no creature_power on the server)", static_cast<int>(kSites));
        return true;
    }
    const KyubuResult r = api->hook_symbol(mod.handle(), CW_SYM_creature_power, reinterpret_cast<void*>(&creature_power_hook), 0,
                                           reinterpret_cast<void**>(&g_power_next), &ids[done]);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook creature_power (result %d): strength stays vanilla", static_cast<int>(r));
        undo();
        return false;
    }
    ++done;
    mod.info("level_rework: strength sites hooked (%d level terms, creature_power replaced)", static_cast<int>(kSites));
    return true;
}

// ------------------------------------------------------------------------------------------------------------------ kill XP

// cube::World::killXpSite (0x594BDD, applyHit's death branch) runs once per death, right after vanilla stored its XP as a float at
// [EBP-0x2F8] (20*f(level + power_base), min 1, x20 for a large kind, x10 for flag 0x200, 0 for flag 0x800). EBX is the victim. The
// handler overwrites that float with the level_rework amount (levels.hpp kill_xp_of_victim); applyHit then truncates it into the kill
// record of every player in the threat map (0x5950E4), so each of them gets the full amount, and kill_record_apply runs the level-up.
// The large-kind test is the game's own is_giant_creature (0x444BC0, __fastcall, the creature in ECX), the call vanilla makes at
// 0x594B8D. The type-13 item XP of GameController::update (0x48FB04) is the quest bonus below.
// On Server.exe the same block is at 0x4CF31D (killXpSite) and is_giant_creature at 0x40EFE0, and the XP goes into the same kill record
// (killRecordXpSite 0x4CF824), which the server sends to the joined client. A joined client applies the records it receives in the loop of
// cube::GameController::update (0x48FD25 calls kill_record_apply with them), so its own creature_level_up hook levels it with this XP: the
// client's killXpSite never runs in a joined world (applyHit is skipped there). On the server kill_record_apply has no local player.
cw_is_giant_creature_fn g_is_giant = nullptr;
std::atomic<int> g_kill_logged{0};

void KYUBU_CALL kill_xp_site(KyubuCpuContext* ctx, void*) {
    const cube_Creature* victim = reinterpret_cast<const cube_Creature*>(ctx->ebx);
    if (!victim) return;
    const cube_CreatureData& d = victim->data;
    const bool giant = g_is_giant(const_cast<cube_Creature*>(victim));
    const int xp = level_rework::kill_xp_of_victim(d.level, d.power_base, d.appearance.flags, giant);
    *reinterpret_cast<float*>(ctx->ebp - 0x2F8) = static_cast<float>(xp);
    if (g_server_host && g_kill_logged.fetch_add(1) < 20)
        g_mod->info("level_rework: kill XP at level %d (+%d, flags 0x%X, giant %d): %d XP", static_cast<int>(d.level), static_cast<int>(d.power_base),
                    static_cast<unsigned>(d.appearance.flags), giant ? 1 : 0, xp);
}

bool install_kill_xp(kyubu::Mod& mod) {
    const uintptr_t site = mod.symbol(CW_SYM_cube_World_killXpSite);
    g_is_giant = reinterpret_cast<cw_is_giant_creature_fn>(mod.symbol(CW_SYM_is_giant_creature));
    if (!site || !g_is_giant) {
        mod.error("level_rework: the kill XP symbols are unavailable: kill XP stays vanilla (vanilla XP against the new level table)");
        return false;
    }
    KyubuId id = 0;
    const KyubuResult r = mod.api()->hook_mid(mod.handle(), site, &kill_xp_site, nullptr, &id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook the kill XP site (result %d): kill XP stays vanilla", static_cast<int>(r));
        return false;
    }
    mod.info("level_rework: kill XP replaced (X(L) = round((8 + 2L)/10), x20 large kinds, x10 flag 0x200, 2^(p/4) for +p, at least 1 more)");
    return true;
}

// --------------------------------------------------------------------------------------------------------- quest bonus

// A zone-completion kill (the "Defeat X" quest) makes a type-13 item whose quantity vanilla sets at 0x5951AE: ESI = int(50*f(level + p) + 1),
// where the level is the mission zone's, copied from the zone record (+0x2C block) to [EBP-0x2D0], and its +p byte is at [EBP-0x2CC]. The
// quantity is stored in the item's level word (ItemData+0x10). cube::GameController::update then adds 10 XP per unit to the local player
// (0x48FB04: EAX = 10 * quantity, added to current_xp). The mod makes the quantity the XP itself (a tenth of the XP that a character of
// the zone's level needs for the next level, levels.hpp quest_bonus_xp) and the unit 1 XP, so the player gets exactly that amount.
// "+p" does not change the bonus. The unit hook divides every type-13 item's XP by 10, so the two hooks only work together: the unit
// site goes in first, the quantity site second, and the unit site is removed again if the second fails. The bonus is at most 419 and
// the word holds up to 32,767. On Server.exe only the quantity site exists (0x4CF8F2, the twin of 0x5951AE): the unit is the joined client's,
// whose own hook divides by 10 (a modded server only takes modded clients), so the server hooks the quantity alone.
void KYUBU_CALL quest_quantity_site(KyubuCpuContext* ctx, void*) {
    const int32_t level = *reinterpret_cast<const int32_t*>(ctx->ebp - 0x2D0);
    const int32_t vanilla_units = static_cast<int32_t>(ctx->esi);
    ctx->esi = static_cast<uint32_t>(level_rework::quest_bonus_xp(level));
    g_mod->info("level_rework: quest bonus at zone level %d (+p %d): %d XP (vanilla: %d units of 10 XP)", static_cast<int>(level),
                static_cast<int>(*reinterpret_cast<const uint8_t*>(ctx->ebp - 0x2CC)), static_cast<int>(ctx->esi), static_cast<int>(vanilla_units));
}

void KYUBU_CALL quest_unit_site(KyubuCpuContext* ctx, void*) {
    ctx->eax = static_cast<uint32_t>(static_cast<int32_t>(ctx->eax) / 10);
}

bool install_quest_bonus(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    const uintptr_t quantity_site = mod.symbol("level_rework:quest_quantity_site");
    const uintptr_t unit_site = g_server_host ? 0 : mod.symbol(CW_SYM_cube_GameController_itemXpSite);
    if (!quantity_site || (!g_server_host && !unit_site)) {
        mod.error("level_rework: the quest bonus sites are unavailable: the bonus stays vanilla (10 XP per unit, far too much against the new table)");
        return false;
    }
    KyubuId unit_id = 0, quantity_id = 0;
    KyubuResult r = KY_OK;
    if (!g_server_host) {
        r = api->hook_mid(mod.handle(), unit_site, &quest_unit_site, nullptr, &unit_id);
        if (r != KY_OK) {
            mod.error("level_rework: could not hook the quest bonus unit (result %d): the bonus stays vanilla", static_cast<int>(r));
            return false;
        }
    }
    r = api->hook_mid(mod.handle(), quantity_site, &quest_quantity_site, nullptr, &quantity_id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook the quest bonus quantity (result %d): the bonus stays vanilla", static_cast<int>(r));
        if (!g_server_host) api->unhook(mod.handle(), unit_id);
        return false;
    }
    mod.info("level_rework: quest bonus replaced (a tenth of xp_to_next at the zone's level, 1 XP per unit)");
    return true;
}

// ----------------------------------------------------------------------------------------------- creature levels (design D4)

// creature_level_range (0x444610) gives each entity type its vanilla level range (a 68-entry table, 1 to 19,981); its three callers
// (0x5B9072, 0x5EA1E2, 0x5EA53B, all in the zone generators) roll `rand() % (max - min + 1) + min` from it into Spawn.level. The hook
// lets the game fill the range and converts both ends with power(): a vanilla [31, 47] becomes [61, 70], so a creature has the mod
// level whose strength is the vanilla creature's (the strength sites of 4.2 then give it that strength). The world is built on a
// worker thread, so the log line that shows the first conversion of each entity type uses an atomic flag per type.
cw_creature_level_range_fn g_level_range_next = nullptr;
std::atomic<uint8_t> g_range_logged[256];

void CW_CDECL creature_level_range_hook(uint32_t entity_type, int32_t* min_level, int32_t* max_level) {
    g_level_range_next(entity_type, min_level, max_level);
    const int vanilla_lo = *min_level, vanilla_hi = *max_level;
    const level_rework::LevelRange r = level_rework::convert_range(vanilla_lo, vanilla_hi);
    *min_level = r.lo;
    *max_level = r.hi;
    if (entity_type < 256 && g_range_logged[entity_type].exchange(1) == 0)
        g_mod->info("level_rework: creature level range of type %u: vanilla [%d, %d] -> [%d, %d]", static_cast<unsigned>(entity_type),
                    vanilla_lo, vanilla_hi, r.lo, r.hi);
}

bool install_creature_levels(kyubu::Mod& mod) {
    if (!mod.symbol(CW_SYM_creature_level_range)) {
        mod.error("level_rework: creature_level_range is unavailable: creature levels stay vanilla (a creature is weaker than its vanilla self)");
        return false;
    }
    KyubuId id = 0;
    const KyubuResult r = mod.api()->hook_symbol(mod.handle(), CW_SYM_creature_level_range, reinterpret_cast<void*>(&creature_level_range_hook), 0,
                                                 reinterpret_cast<void**>(&g_level_range_next), &id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook creature_level_range (result %d): creature levels stay vanilla", static_cast<int>(r));
        return false;
    }
    mod.info("level_rework: creature levels converted by kind (vanilla [lo, hi] -> [power(lo), power(hi)])");
    return true;
}

// ---------------------------------------------------------------------------------------------------------- ability ranks (M4)

// A creature that is not the player and has skill level 0 for an ability's track gets rank = level/2 + power_base + 1 in ability_power
// (0x43F600, site 0x43F643) and in creature_attack_speed (0x447D50, site 0x447EB5). At both sites EAX holds the level and ECX the power_base,
// and the eight displaced bytes (cdq, sub, sar, inc, add) halve the level and add power_base + 1. The handler writes the vanilla level of a
// level-N creature into EAX (levels.hpp ability_site_level), so the rank is the one of a vanilla creature of the same power. Both sites or none.
void KYUBU_CALL ability_rank_site(KyubuCpuContext* ctx, void*) {
    ctx->eax = static_cast<uint32_t>(level_rework::ability_site_level(static_cast<int>(ctx->eax)));
}

bool install_ability_ranks(kyubu::Mod& mod) {
    static const char* const kSymbols[2] = {CW_SYM_ability_power_rank_site, CW_SYM_creature_attack_speed_rank_site};
    const KyubuApi* api = mod.api();
    uintptr_t address[2];
    for (int i = 0; i < 2; ++i) {
        address[i] = mod.symbol(kSymbols[i]);
        if (!address[i]) {
            mod.error("level_rework: the rank site %s is unavailable: monster ability ranks stay vanilla (a monster's abilities follow its level on the new scale)", kSymbols[i]);
            return false;
        }
    }
    KyubuId ids[2];
    for (int i = 0; i < 2; ++i) {
        const KyubuResult r = api->hook_mid(mod.handle(), address[i], &ability_rank_site, nullptr, &ids[i]);
        if (r != KY_OK) {
            mod.error("level_rework: could not hook %s (result %d): monster ability ranks stay vanilla", kSymbols[i], static_cast<int>(r));
            if (i > 0) api->unhook(mod.handle(), ids[0]);
            return false;
        }
    }
    mod.info("level_rework: monster ability ranks computed from the vanilla level floor(old(N)) (level 51 -> rank of vanilla level 21)");
    return true;
}

// ---------------------------------------------------------------------------------------------------------- area levels (design D4)

// region_generate (0x5D8CD0) sorts the region's missions and runs a counter i from 0 to 63; only an even i gives the front mission an
// area level, int((1/(1 - i/64) - 1)*20 + 1) (1 to 621), stored into mission+0x24 at cube::World::regionAreaLevelSite (0x5D9701; EAX is
// the level, ESI is i). Dungeons (i >> 1 odd) and plain missions then roll their "+p" by comparing that stored level with 5, 10, 15 and
// 19, in two copies of four compares. The tiles and the spawns read mission+0x24 afterwards.
// The mod writes the ladder's level into EAX (levels.hpp area_level), so everything downstream sees the mod level, and patches the eight
// compares to the mod levels where vanilla's thresholds fall (levels.hpp kPlusThresholds): the "+p" split is then vanilla's. D4's
// preferred plan, a rewrite after the call, was dropped: a dungeon tile has no link to its mission, and the mission's rank is not kept.
std::atomic<int> g_area_logged{0};
std::atomic<int> g_area_unexpected{0};

void KYUBU_CALL area_level_site(KyubuCpuContext* ctx, void*) {
    const int counter = static_cast<int>(ctx->esi);
    const int vanilla = static_cast<int>(ctx->eax);
    if (counter < 0 || counter > level_rework::kAreaLastCounter || (counter & 1) != 0) {
        if (g_area_unexpected.exchange(1) == 0)
            g_mod->warn("level_rework: area level site reached with counter %d (expected an even number 0 to 62): the level stays vanilla", counter);
        return;
    }
    const int level = level_rework::area_level(counter);
    ctx->eax = static_cast<uint32_t>(level);
    if (g_area_logged.fetch_add(1) < 64)
        g_mod->info("level_rework: area counter %d (%s): vanilla level %d -> level %d", counter, ((counter >> 1) & 1) ? "dungeon" : "area", vanilla, level);
}

// The eight `cmp eax, imm8` of the "+p" roll: four for a dungeon, four for a plain mission, in the order 5, 10, 15, 19.
// Each mod symbol (symbols/level_rework.toml) is the opcode of `cmp eax, imm8; jge`, signed with the original immediate.
constexpr const char* kPlusCompareSymbols[8] = {
    "level_rework:plus_cmp_dungeon_5",  "level_rework:plus_cmp_dungeon_10",  "level_rework:plus_cmp_dungeon_15",  "level_rework:plus_cmp_dungeon_19",
    "level_rework:plus_cmp_mission_5",  "level_rework:plus_cmp_mission_10",  "level_rework:plus_cmp_mission_15",  "level_rework:plus_cmp_mission_19",
};

// All or nothing: the thresholds first (a mod level against vanilla's thresholds would roll too many "+p"), then the level.
bool install_area_levels(kyubu::Mod& mod) {
    const uintptr_t site = mod.symbol(CW_SYM_cube_World_regionAreaLevelSite);
    if (!site) {
        mod.error("level_rework: the area level site is unavailable: area levels stay vanilla (a dungeon is off the mod scale)");
        return false;
    }
    const KyubuApi* api = mod.api();
    KyubuId ids[9];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    for (std::size_t i = 0; i < 8; ++i) {
        const uintptr_t at = mod.symbol(kPlusCompareSymbols[i]);
        if (!at) {
            mod.error("level_rework: the +p compare %s is unavailable: area levels stay vanilla", kPlusCompareSymbols[i]);
            undo();
            return false;
        }
        const uint8_t bytes[3] = {0x83, 0xF8, static_cast<uint8_t>(level_rework::kPlusThresholds[i % 4])};   // cmp eax, imm8
        const KyubuResult r = api->patch_bytes(mod.handle(), at, bytes, sizeof bytes, &ids[done]);
        if (r != KY_OK) {
            mod.error("level_rework: could not patch %s (result %d): area levels stay vanilla", kPlusCompareSymbols[i], static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    const KyubuResult r = api->hook_mid(mod.handle(), site, &area_level_site, nullptr, &ids[done]);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook the area level site (result %d): area levels stay vanilla", static_cast<int>(r));
        undo();
        return false;
    }
    mod.info("level_rework: area levels on the ladder (counter i -> floor(1 + 99*(i/2)/31), 1 to 100); +p thresholds %d, %d, %d, %d in place of 5, 10, 15, 19",
             level_rework::kPlusThresholds[0], level_rework::kPlusThresholds[1], level_rework::kPlusThresholds[2], level_rework::kPlusThresholds[3]);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------- pets (M13)

// The pet is a whole ItemData in its owner's Creature at +0x1020 (type 0x13, level at +0x1030, XP at +0x1024).
// - Summon: cube::World::update copies the item's level into the pet creature (0x60CFA1 for an existing pet, 0x60D1FE for a new one), and
//   then the companion setup (0x5ED1D0, called from both blocks) caps it at the owner's level (`cmp [pet+0x190], [owner+0x190]`, 0x5ED3E1).
//   The owner is level 100 at most, so a pet from a vanilla world (level 600) is at most level 100 without a hook: the mod adds none.
//   The pet's HP is not a problem either: the strength sites clamp the level to 100.
// - can_equip_item: a pet item is gated on its own level (levels.hpp pet_equip_level_ok), every other item on its power against the
//   character's level (equip_level_ok; vanilla compares power with power); the class rule stays vanilla's.
// - item_tooltip: the pet branch prints the stored level (clamped here), and the red tint compares item_power with the player's power,
//   which is the player's level now: for a pet item the compare gets the pet's level.
// All three are installed or none (a pet that is gated by power but shown by level, or the reverse, would disagree with itself).
cw_can_equip_item_fn g_can_equip_next = nullptr;
cw_item_usable_by_class_fn g_usable_by_class = nullptr;

bool CW_FASTCALL can_equip_item_hook(cube_Creature* creature, void* edx, cube_ItemData* item) {
    if (!creature || !item) return g_can_equip_next(creature, edx, item);
    const bool level_ok = item->type == level_rework::kPetItemType ? level_rework::pet_equip_level_ok(item->level, creature->data.level)
                                                                   : level_rework::equip_level_ok(item->level, creature->data.level);
    if (!level_ok) return false;
    return g_usable_by_class(item, nullptr, creature->data.class_type);
}

void KYUBU_CALL pet_box_level_site(KyubuCpuContext* ctx, void*) {
    ctx->eax = static_cast<uint32_t>(level_rework::pet_item_mod_level(static_cast<int>(ctx->eax)));
}

void KYUBU_CALL pet_box_compare_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->ebx);
    if (item && item->type == level_rework::kPetItemType) ctx->eax = static_cast<uint32_t>(level_rework::pet_item_mod_level(item->level));
}

bool install_pets(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    struct Site {
        const char* symbol;
        KyubuMidHookFn fn;
    };
    const Site sites[] = {
        {"level_rework:pet_box_level_site", &pet_box_level_site},
        {"level_rework:pet_box_compare_site", &pet_box_compare_site},
    };
    constexpr std::size_t kSites = sizeof sites / sizeof sites[0];
    uintptr_t address[kSites];
    g_usable_by_class = reinterpret_cast<cw_item_usable_by_class_fn>(mod.symbol(CW_SYM_item_usable_by_class));
    for (std::size_t i = 0; i < kSites; ++i) {
        address[i] = mod.symbol(sites[i].symbol);
        if (!address[i] || !g_usable_by_class || !mod.symbol(CW_SYM_can_equip_item)) {
            mod.error("level_rework: a pet symbol is unavailable (%s): pets stay vanilla (the gate and the box use power)", sites[i].symbol);
            return false;
        }
    }
    KyubuId ids[kSites + 1];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    for (std::size_t i = 0; i < kSites; ++i) {
        const KyubuResult r = api->hook_mid(mod.handle(), address[i], sites[i].fn, nullptr, &ids[done]);
        if (r != KY_OK) {
            mod.error("level_rework: could not hook %s (result %d): pets stay vanilla", sites[i].symbol, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    const KyubuResult r = api->hook_symbol(mod.handle(), CW_SYM_can_equip_item, reinterpret_cast<void*>(&can_equip_item_hook), 0,
                                           reinterpret_cast<void**>(&g_can_equip_next), &ids[done]);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook can_equip_item (result %d): pets stay vanilla", static_cast<int>(r));
        undo();
        return false;
    }
    mod.info("level_rework: equip gate on the character's level (an item's power, a pet's level); the pet box uses the pet's level (the summon is capped by the owner's level, as in vanilla)");
    return true;
}

// ----------------------------------------------------------------------------------------------------------- item levels (M8)

// A generator called with a creature's, a dungeon's or an area's level N (a mod level) makes an item of level item_level(N), the highest
// vanilla level whose power is at most N. The generators are reached from many places, so the level is converted only when the generator
// returns to one of the callers below (mod symbols of the creature-level sites; the store, a stored level, the zone-completion bonus
// and the elite item are not among them). item_generate_any calls item_generate or its twin from 0x5F57F5 and 0x5F57FC: those
// returns are not on the list, so a level is never converted twice. 0x5F63F0, called for 1 kill drop in 5, ignores its level argument
// and makes a level-1 item: no hook.
#if defined(_MSC_VER)
#include <intrin.h>
#define LEVEL_REWORK_RETURN_ADDRESS() (reinterpret_cast<uintptr_t>(_ReturnAddress()))
#else
#define LEVEL_REWORK_RETURN_ADDRESS() (reinterpret_cast<uintptr_t>(__builtin_return_address(0)))
#endif

cw_item_generate_fn g_item_generate_next = nullptr;
cw_item_generate_alt_fn g_item_generate_alt_next = nullptr;
cw_item_generate_any_fn g_item_generate_any_next = nullptr;
uintptr_t g_item_sites[6] = {};       // returns of item_generate and item_generate_alt: kill drop (2), spawn loot (2), quest bonus (2)
uintptr_t g_item_any_sites[3] = {};   // returns of item_generate_any: kill drop, zone builder (2)

bool listed(const uintptr_t* list, std::size_t n, uintptr_t address) {
    for (std::size_t i = 0; i < n; ++i)
        if (list[i] == address) return true;
    return false;
}

// Set by install_item_scale once every reader of the stored level is hooked: only then do the generators store `2000 + N`.
// Until then, and if any of those hooks fails, they keep making vanilla `item_level(N)` items, which the unhooked readers understand.
bool g_item_scale_installed = false;

int16_t converted_item_level(int16_t level, uintptr_t caller) {
    const int16_t result = static_cast<int16_t>(g_item_scale_installed ? level_rework::item_stored_level(level) : level_rework::item_level(level));
    g_mod->info("level_rework: item level %d -> %d (caller 0x%08X)", static_cast<int>(level), static_cast<int>(result), static_cast<unsigned>(caller));
    return result;
}

cube_ItemData* CW_FASTCALL item_generate_hook(void* self, void* edx, cube_ItemData* out, int16_t level, uint8_t rarity, int32_t category) {
    const uintptr_t caller = LEVEL_REWORK_RETURN_ADDRESS();
    if (listed(g_item_sites, 6, caller)) level = converted_item_level(level, caller);
    return g_item_generate_next(self, edx, out, level, rarity, category);
}

cube_ItemData* CW_FASTCALL item_generate_alt_hook(void* self, void* edx, cube_ItemData* out, int16_t level, uint8_t rarity, int32_t category) {
    const uintptr_t caller = LEVEL_REWORK_RETURN_ADDRESS();
    if (listed(g_item_sites, 6, caller)) level = converted_item_level(level, caller);
    return g_item_generate_alt_next(self, edx, out, level, rarity, category);
}

cube_ItemData* CW_FASTCALL item_generate_any_hook(void* self, void* edx, cube_ItemData* out, int16_t level, uint8_t rarity) {
    const uintptr_t caller = LEVEL_REWORK_RETURN_ADDRESS();
    if (listed(g_item_any_sites, 3, caller)) level = converted_item_level(level, caller);
    return g_item_generate_any_next(self, edx, out, level, rarity);
}

bool install_item_levels(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    static const char* const kSites[6] = {"level_rework:item_site_kill_drop_a", "level_rework:item_site_kill_drop_b",
                                          "level_rework:item_site_spawn_loot_a", "level_rework:item_site_spawn_loot_b",
                                          "level_rework:item_site_quest_bonus_a", "level_rework:item_site_quest_bonus_b"};
    static const char* const kAnySites[3] = {"level_rework:item_any_site_kill_drop", "level_rework:item_any_site_zone_a",
                                             "level_rework:item_any_site_zone_b"};
    uintptr_t sites[6], any_sites[3];
    for (int i = 0; i < 6; ++i) {
        sites[i] = mod.symbol(kSites[i]);
        if (!sites[i]) {
            mod.error("level_rework: an item-level site is unavailable (%s): generated items keep vanilla levels", kSites[i]);
            return false;
        }
    }
    for (int i = 0; i < 3; ++i) {
        any_sites[i] = mod.symbol(kAnySites[i]);
        if (!any_sites[i]) {
            mod.error("level_rework: an item-level site is unavailable (%s): generated items keep vanilla levels", kAnySites[i]);
            return false;
        }
    }
    std::memcpy(g_item_sites, sites, sizeof sites);
    std::memcpy(g_item_any_sites, any_sites, sizeof any_sites);
    KyubuId ids[3];
    std::size_t done = 0;
    auto undo = [&] { while (done > 0) api->unhook(mod.handle(), ids[--done]); };
    struct Hook {
        const char* symbol;
        void* handler;
        void** next;
    };
    const Hook hooks[3] = {
        {CW_SYM_item_generate, reinterpret_cast<void*>(&item_generate_hook), reinterpret_cast<void**>(&g_item_generate_next)},
        {CW_SYM_item_generate_alt, reinterpret_cast<void*>(&item_generate_alt_hook), reinterpret_cast<void**>(&g_item_generate_alt_next)},
        {CW_SYM_item_generate_any, reinterpret_cast<void*>(&item_generate_any_hook), reinterpret_cast<void**>(&g_item_generate_any_next)},
    };
    for (const Hook& h : hooks) {
        const KyubuResult r = api->hook_symbol(mod.handle(), h.symbol, h.handler, 0, h.next, &ids[done]);
        if (r != KY_OK) {
            mod.error("level_rework: could not hook %s (result %d): generated items keep vanilla levels", h.symbol, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    mod.info("level_rework: generated items of creature, dungeon and area levels use item_level(N) (the highest vanilla level with power at most N) until the item scale is installed");
    return true;
}

// ----------------------------------------------------------------------------------------------------- the item scale (D5, decision 6)

// An item the mod makes stores `2000 + N`. Every reader of that word is hooked here, as the 6.5 list of notes.md says:
// - item_power returns the mod level (the "+N" of names, the info box's Power line, the received message, the gate's callers).
// - stat_scale and stat_scale_eighth give an item's callers the mod tiers, found by return address. The 6 creature partners of the sheet's item
//   ratings get the same tier for the creature's level (creature_stat_scale); the 3 other creature callers keep the original.
// - item_level_reroll re-rolls a mod item between whole mod levels, with the game's own rand; a vanilla item goes to the original.
// - the adaption: two mid hooks hand the game's price loop (price and draw) the item's mod level, and the store keeps a level at or above the
//   player's; a price of 0 (the level is at or above the player's) is made unpayable at the coin check, so the click does nothing, flag included.
// All of it is installed or none, and the generators store `2000 + N` only when it is (g_item_scale_installed).
// On Server.exe the same item scale applies to the stat getters the server has: stat_scale has 12 callers there, 11 of them the item
// sites 07 to 11 and 15 to 20 of the Cube.exe list (level_rework_server.toml), and stat_scale_eighth has two (sites 1 and 3). There is no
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

// The first use of each routed site is logged once, so that a replay shows which of the 29 sites the game reached.
void note_stat_site(std::size_t slot, const char* kind, uintptr_t caller) {
    if (g_stat_site_seen[slot]) return;
    g_stat_site_seen[slot] = true;
    g_mod->info("level_rework: stat scale reached by %s site 0x%08X", kind, static_cast<unsigned>(caller));
}

float CW_CDECL stat_scale_hook(float level, int32_t rarity) {
    const uintptr_t caller = LEVEL_REWORK_RETURN_ADDRESS();
    int i = site_index(g_stat_item_sites, kStatItemSites, caller);
    if (i >= 0) {
        note_stat_site(static_cast<std::size_t>(i), "item", caller);
        return static_cast<float>(level_rework::item_stat_scale(level, rarity));
    }
    i = site_index(g_stat_partner_sites, kStatPartnerSites, caller);
    if (i >= 0) {
        note_stat_site(kStatItemSites + static_cast<std::size_t>(i), "sheet partner", caller);
        return static_cast<float>(level_rework::creature_stat_scale(level, rarity));
    }
    return g_stat_scale_next(level, rarity);
}

float CW_CDECL stat_scale_eighth_hook(float level, int32_t rarity) {
    const uintptr_t caller = LEVEL_REWORK_RETURN_ADDRESS();
    const int i = site_index(g_stat_eighth_sites, kStatEighthSites, caller);
    if (i < 0) return g_stat_scale_eighth_next(level, rarity);
    note_stat_site(kStatItemSites + kStatPartnerSites + static_cast<std::size_t>(i), "item/8", caller);
    return static_cast<float>(level_rework::item_stat_scale(level, rarity) / 8.0);
}

// A pet item's level is its stored level (clamped); a mod item's is N; every other stored level (at most 2000) goes to the original, which
// is the power of the level exactly as the game computes it.
int32_t CW_FASTCALL item_power_hook(cube_ItemData* item) {
    if (item && item->type == level_rework::kPetItemType) return level_rework::pet_item_mod_level(item->level);
    if (item && item->level > level_rework::kModItemBase) return level_rework::item_mod_level(item->level);
    return g_item_power_next(item);
}

void CW_FASTCALL item_level_reroll_hook(cube_ItemData* self, void* edx, float window, bool upper) {
    if (!self || self->level <= level_rework::kModItemBase) return g_item_reroll_next(self, edx, window, upper);
    const level_rework::LevelRange range = level_rework::item_reroll_range(level_rework::item_mod_level(self->level), window, upper);
    const int span = range.hi - range.lo + 1;
    const int16_t before = self->level;
    self->level = static_cast<int16_t>(level_rework::item_stored_level(range.lo + g_game_rand() % span));
    static int logged = 0;   // the first few only: a replay reads them, the log stays short
    if (logged < 10) {
        ++logged;
        g_mod->info("level_rework: item level reroll %d -> %d (range %d to %d)", static_cast<int>(before), static_cast<int>(self->level), range.lo, range.hi);
    }
}

void KYUBU_CALL adaption_price_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->edx);
    if (item) ctx->ebx = static_cast<uint32_t>(level_rework::item_mod_level(item->level));
}

void KYUBU_CALL adaption_draw_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->ecx);
    if (item) ctx->esi = static_cast<uint32_t>(level_rework::item_mod_level(item->level));
}

// The click handler asks the price once for the coin check (the return at 0x47CCC5) and jumps past the payment, the store, the adapted flag and the
// effect when the player has fewer coins than that. A price of 0 means the level is at or above the player's (the smallest step is 2 coins), so
// the hook turns it into a price no player can pay: nothing happens, as the spec says ("the item SHALL NOT change"). The draw does not call
// adaption_price, so the screen still shows 0. The store hook below stays as a backstop.
void KYUBU_CALL adaption_free_site(KyubuCpuContext* ctx, void*) {
    if (ctx->eax == 0) ctx->eax = 0x7FFFFFFF;
}

// The adaption screen's preview ("after" box, draw 0x40FAE0) copies the slot item and writes the player's level N over the copy's level word
// (`mov [ebp-0x378], ax` at 0x40FE65, AX = N, ESI = the slot item), then prints it. Without this hook the preview shows a vanilla item of
// stored level N (POWER 40 at N = 14, in red), while the store writes 2000 + N. The hook gives the copy the word that the store will write.
void KYUBU_CALL adaption_preview_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->esi);
    if (!item) return;
    const long long stored = level_rework::item_adaption_stored(item->level, static_cast<int16_t>(ctx->eax & 0xFFFF));
    ctx->eax = (ctx->eax & 0xFFFF0000u) | (static_cast<uint32_t>(stored) & 0xFFFFu);
}

void KYUBU_CALL adaption_store_site(KyubuCpuContext* ctx, void*) {
    const cube_ItemData* item = reinterpret_cast<const cube_ItemData*>(ctx->eax);
    if (item) ctx->esi = static_cast<uint32_t>(level_rework::item_adaption_stored(item->level, static_cast<int32_t>(ctx->esi))) & 0xFFFF;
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
            mod.error("level_rework: a symbol of the item scale is unavailable (%s): items keep vanilla levels and stats", name);
            missing = true;
        }
    };
    for (std::size_t i = 0; i < kStatItemSites; ++i) find("level_rework:stat_item_site_%02u", i + 1, &g_stat_item_sites[i], &found_item);
    for (std::size_t i = 0; i < kStatEighthSites; ++i) find("level_rework:stat_eighth_site_%u", i + 1, &g_stat_eighth_sites[i], &found_eighth);
    if (!g_server_host)
        for (std::size_t i = 0; i < kStatPartnerSites; ++i) find("level_rework:stat_sheet_partner_%u", i + 1, &g_stat_partner_sites[i], nullptr);
    if (g_server_host && (found_item != kServerStatItemSites || found_eighth != kServerStatEighthSites)) {
        mod.error("level_rework: the server's item scale sites are incomplete (%u of %u item, %u of %u eighth): items keep vanilla levels and stats",
                  static_cast<unsigned>(found_item), static_cast<unsigned>(kServerStatItemSites), static_cast<unsigned>(found_eighth),
                  static_cast<unsigned>(kServerStatEighthSites));
        return false;
    }
    if (missing) return false;
    const uintptr_t rand_slot = mod.symbol("level_rework:crt_rand_import");
    uintptr_t price_site = 0, draw_site = 0, store_site = 0, free_site = 0, preview_site = 0;
    if (!g_server_host) {
        price_site = mod.symbol("level_rework:adaption_price_site");
        draw_site = mod.symbol("level_rework:adaption_draw_site");
        store_site = mod.symbol(CW_SYM_adaption_commit_level_site);
        free_site = mod.symbol("level_rework:adaption_free_site");
        preview_site = mod.symbol("level_rework:adaption_preview_site");
    }
    if (!rand_slot || (!g_server_host && (!price_site || !draw_site || !store_site || !free_site || !preview_site))) {
        mod.error("level_rework: an adaption or rand symbol is unavailable: items keep vanilla levels and stats");
        return false;
    }
    g_game_rand = *reinterpret_cast<int (CW_CDECL**)()>(rand_slot);
    if (!g_game_rand) {
        mod.error("level_rework: the game's rand import is empty: items keep vanilla levels and stats");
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
            mod.error("level_rework: could not hook %s (result %d): items keep vanilla levels and stats", h.symbol, static_cast<int>(r));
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
            mod.error("level_rework: could not hook %s (result %d): items keep vanilla levels and stats", s.what, static_cast<int>(r));
            undo();
            return false;
        }
        ++done;
    }
    g_item_scale_installed = true;
    if (g_server_host) {
        mod.info("level_rework: item scale installed: stat_scale (%u item sites), stat_scale_eighth (%u sites) and item_level_reroll use mod levels; generated items store 2000 + N",
                 static_cast<unsigned>(found_item), static_cast<unsigned>(found_eighth));
        return true;
    }
    mod.info("level_rework: item scale installed: item_power, stat_scale (%u item, %u sheet partner sites), stat_scale_eighth, item_level_reroll and the adaption use mod levels; generated items store 2000 + N",
             static_cast<unsigned>(kStatItemSites), static_cast<unsigned>(kStatPartnerSites));
    return true;
}

// ----------------------------------------------------------------------------------------------------------- worn gear (D5)

// spawn_equipment (Cube.exe 0x5C6170, Server.exe 0x4FB220; a __thiscall with the Spawn and a flag on the stack, `ret 8`) fills a Spawn's worn
// items: the nine slots below, each an ItemData (type byte at +0, level word at +0x10) whose level is the Spawn's +0x34, a mod level. The creature
// set-up then re-rolls the words downward (item_level_reroll) and the creature's stat getters, and the items it drops, read them. Left alone the
// words are vanilla levels: a level-55 creature wore power-73 gear and dropped power 68 to 73 items (seen in a save, stored 49 and 53). The hook
// lets the original run, then writes `2000 + N` over every filled slot whose word is still N, so the re-roll above is the mod's (N-5 to N).
// The zone generator (0x5EF6F0) has 20 stores of its own for four kinds of Spawn that it gives a fixed level of 20: left as they are.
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
        const int16_t stored = static_cast<int16_t>(level_rework::worn_item_stored(level, spawn_level, g_item_scale_installed));
        if (stored == level) continue;
        std::memcpy(item + 0x10, &stored, sizeof stored);
        ++converted;
    }
    if (converted > 0) {
        g_worn_spawns.fetch_add(1);
        g_worn_items[level_rework::clamp_level(spawn_level)].fetch_add(static_cast<uint32_t>(converted));
    }
}

// The count of what the hook changed, printed by `levels creatures`. The hook may run on the game's generator threads, so it does not log, it only
// counts (three replays of `worn-gear` that logged a line per level ended before their last step; whether the logging was the cause is not known).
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
    std::snprintf(head, sizeof head, "level_rework: worn gear made a mod item: %u item(s) of %u creature(s); level:items", items,
                  static_cast<unsigned>(g_worn_spawns.load()));
    return head + by_level;
}

bool install_worn_gear(kyubu::Mod& mod) {
    const uintptr_t address = mod.symbol("level_rework:spawn_equipment");
    if (!address) {
        mod.error("level_rework: the symbol of spawn_equipment is unavailable: the gear that creatures wear keeps vanilla levels");
        return false;
    }
    KyubuId id;
    const KyubuResult r = mod.api()->hook_function(mod.handle(), address, reinterpret_cast<void*>(&spawn_equipment_hook), 0,
                                                   reinterpret_cast<void**>(&g_spawn_equipment_next), &id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook spawn_equipment (result %d): the gear that creatures wear keeps vanilla levels", static_cast<int>(r));
        return false;
    }
    mod.info("level_rework: the gear a creature wears is made level N, the creature's level (spawn_equipment 0x%08X)", static_cast<unsigned>(address));
    return true;
}

// ----------------------------------------------------------------------------------------------------------- the save marker (D6)

// create_character (0x482670, a __fastcall with the controller in ECX and no stack argument) builds the new character in the
// controller's player and calls save_character (0x487770) once, before it copies the player into the list. The creation hook only
// raises a flag; the save_character hook, when the flag is up, adds the marker to the player's per-world map and lowers it, so the
// first blob written for the character already holds the marker. Any other call of save_character (the autosave, the return to the
// menu) is passed on untouched: a character keeps the marker it was loaded with, and a vanilla one never gets one.
void (CW_FASTCALL* g_create_character_next)(void* controller) = nullptr;
cw_save_character_fn g_save_character_next = nullptr;
cw_character_world_map_index_fn g_world_map_index = nullptr;
std::atomic<bool> g_creating_character{false};

// Adds the marker entry to the player's map: ECX = the player's style object + 0x1C (the head node and the count), the key on the
// stack, the zeroed value of a new key returned.
void add_save_marker(cube_Creature* player) {
    uint32_t style = 0;
    std::memcpy(&style, reinterpret_cast<const uint8_t*>(player) + 0x1D28, sizeof style);
    if (!style) {
        g_mod->error("level_rework: the new character has no style object: its save gets no marker");
        return;
    }
    auto key = level_rework::marker_key();
    void* value = g_world_map_index(reinterpret_cast<void*>(static_cast<uintptr_t>(style) + 0x1C), nullptr, key.data());
    if (!value) {
        g_mod->error("level_rework: the world map refused the marker: the new character's save gets none");
        return;
    }
    const auto bytes = level_rework::marker_value();
    std::memcpy(value, bytes.data(), bytes.size());
    g_mod->info("level_rework: save marker added to the new character (seed 0x%08X, name %s)", static_cast<unsigned>(level_rework::kMarkerSeed),
                level_rework::kMarkerName);
}

void CW_FASTCALL create_character_hook(void* controller) {
    g_creating_character.store(true);
    g_create_character_next(controller);
    g_creating_character.store(false);
}

// The marker state of a creature's per-world map, read from game memory (the creature's style object + 0x1C).
level_rework::MarkerState creature_marker_state(uintptr_t creature) {
    const KyubuApi* api = g_mod->api();
    auto read = [api](uint32_t address, void* out, std::size_t n) { return api->mem_read(address, out, static_cast<uint32_t>(n)) == KY_OK; };
    uint32_t style = 0;
    if (!creature || !read(static_cast<uint32_t>(creature) + 0x1D28, &style, 4) || !style) return level_rework::MarkerState::none;
    return level_rework::scan_marker(read, style + 0x1C);
}

const char* marker_word(level_rework::MarkerState state) {
    return state == level_rework::MarkerState::ok ? "ok" : state == level_rework::MarkerState::damaged ? "damaged" : "none";
}

// Set when the character list's refusal is installed: from then on a character that is not marked is never written.
std::atomic<bool> g_gate_installed{false};

void CW_FASTCALL save_character_hook(cube_GameController* self, void* edx, int32_t slot, cube_Creature* player) {
    const bool creating = player && g_creating_character.exchange(false);
    if (creating) add_save_marker(player);
    // "The mod SHALL NOT write the save of a character without the marker" (level-compat): after a refusal the player still holds
    // whatever it held before, and the controller's destructor saves the player under the selected slot.
    if (!creating && g_gate_installed.load() && player) {
        const auto state = creature_marker_state(reinterpret_cast<uintptr_t>(player));
        if (state != level_rework::MarkerState::ok) {
            g_mod->warn("level_rework: save of slot %d skipped: the character has no save marker (%s)", static_cast<int>(slot), marker_word(state));
            return;
        }
    }
    g_save_character_next(self, edx, slot, player);
}

// ----------------------------------------------------------------------------------------------------------- the character list (D6)

// character_select_click (0x484340, a __thiscall without stack arguments) is the SELECT/CREATE button. It starts by hiding the list
// page, then loads the selected slot into the player and shows the next page; with no slot in range it starts the creation page.
// A slot in range whose character has no marker is refused by not calling the original at all: the list page stays up, nothing is
// loaded and nothing is saved. The list's creatures were filled when the controller was built, so the marker is read from the
// selected creature's map (design D6). The message is drawn by the overlay for a few seconds.
constexpr uint32_t kListBegin = 0x800984, kListEnd = 0x800988, kListSelected = 0x800A0C;
constexpr long long kRefusalShownMs = 10000;
cw_character_select_click_fn g_select_click_next = nullptr;
std::atomic<long long> g_refusal_until_ms{0};   // steady-clock milliseconds; 0 = no message
constexpr char kRefusalMessage[] = "This character was made without the level mod and cannot be played with it. Make a new character.";

long long steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The creature of the selected slot, or 0 when the selection is not a slot of the list (the creation case).
uintptr_t selected_list_creature(uintptr_t controller, int32_t* slot) {
    const KyubuApi* api = g_mod->api();
    int32_t sel = -1;
    uint32_t begin = 0, end = 0;
    if (api->mem_read(controller + kListSelected, &sel, 4) != KY_OK || api->mem_read(controller + kListBegin, &begin, 4) != KY_OK ||
        api->mem_read(controller + kListEnd, &end, 4) != KY_OK)
        return 0;
    *slot = sel;
    if (sel < 0 || !begin || end < begin || static_cast<uint32_t>(sel) >= (end - begin) / 4) return 0;
    uint32_t creature = 0;
    return api->mem_read(begin + 4u * static_cast<uint32_t>(sel), &creature, 4) == KY_OK ? creature : 0;
}

void CW_FASTCALL select_click_hook(cube_GameController* self, void* edx) {
    int32_t slot = -1;
    const uintptr_t creature = selected_list_creature(reinterpret_cast<uintptr_t>(self), &slot);
    if (creature) {
        const auto state = creature_marker_state(creature);
        g_mod->info("level_rework: SELECT on character slot %d: marker %s", static_cast<int>(slot), marker_word(state));
        if (state != level_rework::MarkerState::ok) {
            g_refusal_until_ms.store(steady_ms() + kRefusalShownMs);
            g_mod->info("level_rework: character slot %d refused: it has no save marker (%s); nothing loaded, nothing saved", static_cast<int>(slot),
                        marker_word(state));
            return;
        }
    }
    g_select_click_next(self, edx);
}

// The load check. load_character (0x480B80, a __thiscall: slot, creature; `ret 8`) fills a creature from characters.db. The controller's
// constructor and the list also call it for the list's creatures, so only the call that fills the controller's player is checked:
// after the original, a marked player's level is clamped to 1-100 and its XP to one below xp_to_next (levels.hpp check_loaded), the
// HP to the new max HP, with a log line and an overlay message naming what was changed. A character that is not marked never gets
// here (the list refuses it), and is left alone if it does.
constexpr long long kLoadMessageShownMs = 10000;
cw_load_character_fn g_load_character_next = nullptr;
std::atomic<long long> g_load_message_until_ms{0};
char g_load_message[200] = "";
std::atomic<bool> g_load_message_ready{false};

void CW_FASTCALL load_character_hook(cube_GameController* self, void* edx, int32_t slot, cube_Creature* creature) {
    g_load_character_next(self, edx, slot, creature);
    if (!creature || reinterpret_cast<uintptr_t>(creature) != player_creature()) return;
    if (creature_marker_state(reinterpret_cast<uintptr_t>(creature)) != level_rework::MarkerState::ok) return;
    cube_CreatureData& d = creature->data;
    const level_rework::LoadCheck c = level_rework::check_loaded(d.level, d.current_xp);
    g_mod->info("level_rework: character slot %d loaded: level %d, XP %d%s", static_cast<int>(slot), static_cast<int>(d.level),
                static_cast<int>(d.current_xp), c.level_changed || c.xp_changed ? " (out of range)" : "");
    if (!c.level_changed && !c.xp_changed) return;
    char msg[200];
    std::snprintf(msg, sizeof msg, "%s%s%s", c.level_changed ? "The level of this character was clamped to 1-100." : "",
                  c.level_changed && c.xp_changed ? " " : "", c.xp_changed ? "Its XP was lowered to fit its level." : "");
    g_mod->warn("level_rework: character slot %d: level %d -> %d, XP %d -> %d: %s", static_cast<int>(slot), static_cast<int>(d.level), c.level,
                static_cast<int>(d.current_xp), c.xp, msg);
    d.level = c.level;
    d.current_xp = c.xp;
    if (g_max_hp) {
        const float max_hp = g_max_hp(creature, nullptr);
        if (max_hp > 0.0f && d.hp > max_hp) d.hp = max_hp;
    }
    g_load_message_ready.store(false);
    std::snprintf(g_load_message, sizeof g_load_message, "level_rework: %s", msg);
    g_load_message_ready.store(true);
    g_load_message_until_ms.store(steady_ms() + kLoadMessageShownMs);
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
    draw_message(mod.api(), "level_rework##refusal", g_refusal_until_ms, kRefusalMessage);
    if (g_load_message_ready.load()) draw_message(mod.api(), "level_rework##clamped", g_load_message_until_ms, g_load_message);
}

bool install_save_marker(kyubu::Mod& mod) {
    const KyubuApi* api = mod.api();
    g_world_map_index = reinterpret_cast<cw_character_world_map_index_fn>(mod.symbol(CW_SYM_character_world_map_index));
    if (!g_world_map_index) {
        mod.error("level_rework: character_world_map_index is unavailable: new characters get no save marker");
        return false;
    }
    KyubuId create_id = 0, save_id = 0;
    KyubuResult r = api->hook_symbol(mod.handle(), CW_SYM_create_character, reinterpret_cast<void*>(&create_character_hook), 0,
                                     reinterpret_cast<void**>(&g_create_character_next), &create_id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook create_character (result %d): new characters get no save marker", static_cast<int>(r));
        return false;
    }
    r = api->hook_symbol(mod.handle(), CW_SYM_save_character, reinterpret_cast<void*>(&save_character_hook), 0,
                         reinterpret_cast<void**>(&g_save_character_next), &save_id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook save_character (result %d): new characters get no save marker", static_cast<int>(r));
        api->unhook(mod.handle(), create_id);
        return false;
    }
    mod.info("level_rework: a character made with the mod gets the save marker (seed 0x%08X)", static_cast<unsigned>(level_rework::kMarkerSeed));
    return true;
}

// The character list: refuse the characters without the marker on the character list, and never save them. Installed only when the marker
// is written (install_save_marker succeeded): otherwise every new character would be refused.
bool install_character_gate(kyubu::Mod& mod) {
    KyubuId id = 0;
    const KyubuResult r = mod.api()->hook_symbol(mod.handle(), CW_SYM_character_select_click, reinterpret_cast<void*>(&select_click_hook), 0,
                                                 reinterpret_cast<void**>(&g_select_click_next), &id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook character_select_click (result %d): characters without the save marker are not refused", static_cast<int>(r));
        return false;
    }
    mod.on("render.overlay", [&mod](KyubuEvent&) { draw_refusal(mod); });
    // The load check of a marked character. Without it the character still plays; only the clamp is missing.
    KyubuId load_id = 0;
    if (mod.api()->hook_symbol(mod.handle(), CW_SYM_load_character, reinterpret_cast<void*>(&load_character_hook), 0,
                               reinterpret_cast<void**>(&g_load_character_next), &load_id) != KY_OK)
        mod.error("level_rework: could not hook load_character: a hand-edited level is not clamped on load");
    g_gate_installed.store(true);
    mod.info("level_rework: characters without the save marker are refused on the character list and never saved");
    return true;
}

// The socket of the connection the receive loop serves. The loop's `this` (EDI there) is the callee's saved EDI, [callee ebp - 0x10] (the
// callee pushes ESI, then EDI, after `sub esp, 8`). The loop reads the socket as ((this+4) -> *) [this+8]*4 -> connection, connection+8:
// `mov eax,[edi+4]; mov ecx,[edi+8]; mov eax,[eax]; mov eax,[eax+ecx*4]; mov eax,[eax+8]` (0x425E57 to 0x425E83). shutdown(SD_BOTH) rather
// than closesocket: the game closes the socket itself, and the client's own receive then ends at once. Returns shutdown's result, -1 when
// the chain could not be read.
int shutdown_player_socket(uint32_t loop_this) {
    const KyubuApi* api = g_mod->api();
    uint32_t slots = 0, table = 0, index = 0, connection = 0, sock = 0;
    if (!loop_this || api->mem_read(loop_this + 4, &slots, 4) != KY_OK || !slots || api->mem_read(slots, &table, 4) != KY_OK || !table ||
        api->mem_read(loop_this + 8, &index, 4) != KY_OK || index > 4096 || api->mem_read(table + index * 4, &connection, 4) != KY_OK || !connection ||
        api->mem_read(connection + 8, &sock, 4) != KY_OK)
        return -1;
    HMODULE ws2 = GetModuleHandleA("ws2_32.dll");
    using shutdown_fn = int(WINAPI*)(uintptr_t, int);
    shutdown_fn fn = ws2 ? reinterpret_cast<shutdown_fn>(GetProcAddress(ws2, "shutdown")) : nullptr;
    return fn ? fn(sock, 2) : -1;
}

// The server's level check (S8, spec "Server checks a player's level"). creature_update_read (0x415810, one caller: connection_receive_loop
// at 0x426027) reads the fields of packet 0 into a copy of the player's cube::CreatureData, ESI (the copy is a CreatureData, not a
// Creature: the level is at ESI+0x180). The site 0x415B05 follows the call that reads the level and runs for every update, whether or not
// the mask carries the level. A level outside 1 to 100 is clamped in the copy, so that the write-back at 0x426048 never puts it into
// the World, and the player is disconnected the way the loop does it on a receive error: the flag byte [loop ebp - 0x13A5] is set, the loop
// leaves its `while` at the next test, and the connection ends. The loop's EBP is the callee's saved EBP, [ctx->ebp], and the copy sits at
// loop EBP - 0x13A4 (the `lea eax, [ebp-0x13A4]` at 0x426019), which the hook checks before it writes the flag.
std::atomic<int> g_level_calls{0};
std::atomic<int> g_level_refused{0};

void KYUBU_CALL update_level_site(KyubuCpuContext* ctx, void*) {
    cube_CreatureData* copy = reinterpret_cast<cube_CreatureData*>(ctx->esi);
    if (!copy) return;
    const int32_t level = copy->level;
    const int calls = g_level_calls.fetch_add(1) + 1;
    if (calls <= 3 || calls % 5000 == 0)
        g_mod->info("level_rework: level check: update %d carries level %d", calls, static_cast<int>(level));
    if (!level_rework::player_level_refused(level)) return;
    copy->level = level_rework::clamp_level(level);
    const uintptr_t loop_ebp = *reinterpret_cast<const uintptr_t*>(ctx->ebp);
    const bool frame_ok = ctx->esi == loop_ebp - 0x13A4;
    int shut = -1;
    if (frame_ok) {
        *reinterpret_cast<uint8_t*>(loop_ebp - 0x13A5) = 1;
        shut = shutdown_player_socket(*reinterpret_cast<const uint32_t*>(ctx->ebp - 0x10));
    }
    if (g_level_refused.fetch_add(1) < 20)
        g_mod->info("level_rework: level check: a player sent level %d, outside 1 to 100: %s", static_cast<int>(level),
                    !frame_ok ? "NOT disconnected (the receive loop's frame was not found); the level is clamped"
                    : shut == 0 ? "disconnected (the receive loop ends, the socket is shut down)"
                                : "the receive loop ends, but the socket was not shut down (see the log); the level is clamped");
}

// Reply 17 (D7's open point): a refused client of any version gets the client's own "different version" reply, 17 followed by the server's
// version, in place of vanilla's bare 3, which the client shows as "Connection error". The reply is 17 by a patch of the imm32 of
// `mov [ebp-0x198], 3` (symbol protocol_refusal_reply); this hook, at the `lea` before it, raises the send length that 0x4254FC pushed
// (the stack then holds the length 4 and the flags 0) to 8 and writes the server's version into the dword after the reply, [ebp-0x194],
// which nothing reads afterwards. If the stack is not as expected the length stays 4 (the client then waits for the version and sees the
// socket close). The mod's version is what the client prints as the server's.
void KYUBU_CALL refusal_send_site(KyubuCpuContext* ctx, void*) {
    uint32_t* stack = reinterpret_cast<uint32_t*>(ctx->esp);
    if (stack[0] != 4 || stack[1] != 0) return;
    *reinterpret_cast<uint32_t*>(ctx->ebp - 0x194) = level_rework::kProtocolVersion;
    stack[0] = 8;
}

bool install_refusal_reply(kyubu::Mod& mod) {
    const uintptr_t send_site = mod.symbol("level_rework:protocol_refusal_send");
    const uintptr_t reply_site = mod.symbol("level_rework:protocol_refusal_reply");
    KyubuId id = 0;
    if (!send_site || !reply_site || mod.api()->hook_mid(mod.handle(), send_site, &refusal_send_site, nullptr, &id) != KY_OK) {
        mod.warn("level_rework: could not hook the refusal's send: a refused client sees \"Connection error\" (vanilla's bare 3)");
        return false;
    }
    const auto bytes = level_rework::protocol_version_bytes(level_rework::kRefusalReply);
    KyubuId patch = 0;
    if (mod.api()->patch_bytes(mod.handle(), reply_site, bytes.data(), static_cast<uint32_t>(bytes.size()), &patch) != KY_OK) {
        mod.api()->unhook(mod.handle(), id);   // a length of 8 with the reply 3 would only confuse the client
        mod.warn("level_rework: could not patch the refusal's reply: a refused client sees \"Connection error\" (vanilla's bare 3)");
        return false;
    }
    mod.info("level_rework: a refused client gets reply %u and this server's version, so it shows the game's version text", static_cast<unsigned>(level_rework::kRefusalReply));
    return true;
}

bool install_server_compat(kyubu::Mod& mod) {
    bool all = true;
    KyubuId id = 0;
    install_refusal_reply(mod);
    const uintptr_t level_site = mod.symbol(CW_SYM_creature_update_level_site);
    if (!level_site || mod.api()->hook_mid(mod.handle(), level_site, &update_level_site, nullptr, &id) != KY_OK) {
        mod.error("level_rework: could not hook the server's level check: a level outside 1 to 100 is not refused");
        all = false;
    } else {
        mod.info("level_rework: level check installed (a player update with a level outside 1 to 100 is clamped and the player is disconnected)");
    }
    return all;
}

void print_line(KyubuPrintFn print, void* ctx, const std::string& text) {
    print(ctx, text.c_str());
    g_mod->info("%s", text.c_str());   // the log keeps it too: replays read the log
}

// levels xp <amount> (dev_commands on): the XP goes into Creature.data.current_xp, then the game's own creature_level_up runs, called
// at its game address so that it enters the hook chain exactly as kill_record_apply's call does. The line it logs gives the level
// and XP at both ends, and the HP beside the game's own max HP of the new level.
void award_xp(KyubuPrintFn print, void* ctx, long long amount) {
    if (!g_level_up_installed) {
        print_line(print, ctx, "level_rework: levels xp is refused: the level-up replacement is not installed (see the log)");
        return;
    }
    const uintptr_t player = player_creature();
    int32_t level_before = 0, xp_before = 0;
    const KyubuApi* api = g_mod->api();
    if (!player || api->mem_read(player + kDataOffset + offsetof(cube_CreatureData, level), &level_before, sizeof level_before) != KY_OK ||
        !read_player_xp(&xp_before)) {
        print_line(print, ctx, "level_rework: no player yet (enter a world first)");
        return;
    }
    const long long total = static_cast<long long>(xp_before) + amount;
    const int32_t xp_now = static_cast<int32_t>(total > INT32_MAX ? INT32_MAX : total);
    if (!g_mod->write(player + kDataOffset + offsetof(cube_CreatureData, current_xp), xp_now)) {
        print_line(print, ctx, "level_rework: could not write the player's XP; nothing awarded");
        return;
    }
    // The World argument is the one the game's own callers push: GameController.world (+0x2DC, the embedded World).
    cube_World* world = reinterpret_cast<cube_World*>(game_controller() + offsetof(cube_GameController, world));
    reinterpret_cast<cw_creature_level_up_fn>(g_level_up_address)(reinterpret_cast<cube_Creature*>(player), nullptr, world);
    int32_t level_after = 0, xp_after = 0;
    float hp = 0;
    api->mem_read(player + kDataOffset + offsetof(cube_CreatureData, level), &level_after, sizeof level_after);
    api->mem_read(player + kDataOffset + offsetof(cube_CreatureData, current_xp), &xp_after, sizeof xp_after);
    api->mem_read(player + kDataOffset + offsetof(cube_CreatureData, hp), &hp, sizeof hp);
    const float max_hp = g_max_hp(reinterpret_cast<cube_Creature*>(player), nullptr);
    print_line(print, ctx, level_rework::award_text(amount, level_before, xp_before, level_after, xp_after, hp, max_hp));
    print_line(print, ctx, level_rework::status_text(level_after, xp_after));
}

// levels creatures (dev_commands on): the live creatures of the World, walked in the id order of cube::World.creatures (a std::map: the
// head node's left link is the smallest id, and a node's value, at +0x18, is the cube::Creature*). Reads only; at most 4,000 nodes.
bool read_u32(uintptr_t address, uint32_t* out) { return g_mod->api()->mem_read(address, out, sizeof *out) == KY_OK; }

void survey_creatures(KyubuPrintFn print, void* ctx) {
    const uintptr_t controller = game_controller();
    uint32_t head = 0, node = 0;
    if (!controller || !read_u32(controller + offsetof(cube_GameController, world) + offsetof(cube_World, creatures) + offsetof(std_map, head), &head) || !head ||
        !read_u32(head + offsetof(std_tree_node, left), &node)) {
        print_line(print, ctx, "level_rework: no world yet (enter a world first)");
        return;
    }
    level_rework::CreatureSurvey survey;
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
        std::snprintf(buf, sizeof buf, "level_rework: hp type %u level %d +p %d: %d, max_hp_multiplier %.4f to %.4f, max HP %.2f to %.2f", std::get<0>(key),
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
        print_line(print, ctx, "level_rework: no world yet (enter a world first)");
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
                print_line(print, ctx, "level_rework: could not read a region");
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
            print_line(print, ctx, "level_rework: region " + std::to_string((base + k) / 1024) + "," + std::to_string((base + k) % 1024) + ": " +
                                       std::to_string(area_list.size()) + " areas (level+p):" + text(area_list) + "; " + std::to_string(dungeon_list.size()) +
                                       " dungeons:" + text(dungeon_list));
        }
    }
    print_line(print, ctx, "level_rework: areas: " + std::to_string(regions) + " regions, " + std::to_string(areas) + " areas, " + std::to_string(dungeons) +
                               " dungeons, highest level " + std::to_string(max_level) + ", " + std::to_string(above_100) + " above 100");
}

// level_rework:levels [xp <amount>]. Kyubu wants the mod's own namespace in a command name, so the spec's `levels` is
// `level_rework:levels`.
void KYUBU_CALL cmd_levels(const char* args, KyubuPrintFn print, void* ctx, void*) {
    std::string_view a = args ? args : "";
    while (!a.empty() && a.front() == ' ') a.remove_prefix(1);
    if (a.empty()) {
        KyubuCreature player{};
        KyubuCreatureInfo info{};
        info.size = sizeof info;
        int32_t xp = 0;
        const KyubuApi* api = g_mod->api();
        if (api->creature_player(g_mod->handle(), &player) != KY_OK || api->creature_get(g_mod->handle(), player, &info) != KY_OK ||
            !read_player_xp(&xp)) {
            print_line(print, ctx, "level_rework: no player yet (enter a world first)");
            return;
        }
        print_line(print, ctx, level_rework::status_text(info.level, xp));
        return;
    }
    if (a.substr(0, 2) == "xp" && (a.size() == 2 || a[2] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, level_rework::kXpNeedsOption);
            return;
        }
        if (level_rework::parse_xp_amount(a.substr(2)) == 0) {
            print_line(print, ctx, "level_rework: usage: levels xp <amount> (a whole number, 1 to 1000000000)");
            return;
        }
        award_xp(print, ctx, level_rework::parse_xp_amount(a.substr(2)));
        return;
    }
    if (a.substr(0, 9) == "creatures" && (a.size() == 9 || a[9] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, "level_rework: levels creatures is refused: the option dev_commands is off (set it to true in kyubu/config/level_rework.toml)");
            return;
        }
        survey_creatures(print, ctx);
        return;
    }
    if (a.substr(0, 5) == "areas" && (a.size() == 5 || a[5] == ' ')) {
        if (!g_mod->config_bool("dev_commands", false)) {
            print_line(print, ctx, "level_rework: levels areas is refused: the option dev_commands is off (set it to true in kyubu/config/level_rework.toml)");
            return;
        }
        survey_areas(print, ctx);
        return;
    }
    print_line(print, ctx, "level_rework: usage: levels | levels xp <amount> | levels creatures | levels areas");
}

// ------------------------------------------------------------------- level in the name tag (option show_creature_level)

// cube::GameController::update writes a creature's name tag in two lines: the personal name, if it has one, and the kind ("Dog"), to
// which it appends " +p". At lookAtNameSite (0x49B016) both arguments of the call that writes the kind are on the stack: the stream at
// [ESP] and the kind's std::wstring at [ESP+4]. The tag's creature is `*[ESP+0x38]`: the slot the code reads as [ESP+0x30] for the "+p"
// once the call has returned (the two calls before the site remove 8 and 0x20 bytes). The hook passes a string of its own,
// "<kind> (<level>)", in place of the game's: the game frees its temporaries by their stack address, never through this argument, and
// update runs on the main thread, so one static string is enough. A "+p" creature reads "Dog (12) +2".
bool g_name_level = true;
std_wstring g_name_string{};
wchar_t g_name_text[96];
int g_name_logged = 0;

void KYUBU_CALL name_level_site(KyubuCpuContext* ctx, void*) {
    if (!g_name_level) return;
    const std_wstring** argument = reinterpret_cast<const std_wstring**>(ctx->esp + 4);
    const std_wstring* kind = *argument;
    const cube_Creature* const* holder = *reinterpret_cast<const cube_Creature* const**>(ctx->esp + 0x38);
    if (!kind || !holder || !*holder) return;
    constexpr uint32_t kRoom = sizeof g_name_text / sizeof g_name_text[0];
    char suffix[16];
    const int level = static_cast<int>((*holder)->data.level);
    const int added = std::snprintf(suffix, sizeof suffix, " (%d)", level);
    const uint32_t length = kind->size;
    if (added <= 0 || length == 0 || length + static_cast<uint32_t>(added) >= kRoom) return;
    // VC110's std::wstring keeps up to 7 characters in the object itself (capacity 7) and the longer ones behind a pointer.
    std::memcpy(g_name_text, kind->capacity < 8 ? kind->bx.buf : kind->bx.ptr, length * sizeof(wchar_t));
    for (int i = 0; i <= added; ++i) g_name_text[length + i] = static_cast<wchar_t>(suffix[i]);
    g_name_string.bx.ptr = g_name_text;
    g_name_string.size = length + static_cast<uint32_t>(added);
    g_name_string.capacity = kRoom - 1;
    *argument = &g_name_string;
    if (g_name_logged < 5) {
        ++g_name_logged;
        char shown[sizeof g_name_text / sizeof g_name_text[0]];
        for (uint32_t i = 0; i <= g_name_string.size; ++i) shown[i] = g_name_text[i] < 0x80 ? static_cast<char>(g_name_text[i]) : '?';
        g_mod->info("level_rework: name tag \"%s\" (a level-%d creature)", shown, level);
    }
}

bool install_name_level(kyubu::Mod& mod) {
    const uintptr_t site = mod.symbol(CW_SYM_cube_GameController_lookAtNameSite);
    if (!site) {
        mod.error("level_rework: the name tag site is unavailable: creature names stay without their level");
        return false;
    }
    g_name_level = mod.config_bool("show_creature_level", true);
    KyubuId id = 0;
    const KyubuResult r = mod.api()->hook_mid(mod.handle(), site, &name_level_site, nullptr, &id);
    if (r != KY_OK) {
        mod.error("level_rework: could not hook the name tag site (result %d): creature names stay without their level", static_cast<int>(r));
        return false;
    }
    mod.on("config.changed", [&mod](KyubuEvent& ev) {
        const KyubuConfigChangedData* changed = kyubu::Mod::data<KyubuConfigChangedData>(ev);
        if (!changed || !changed->mod || !changed->key) return;
        if (std::strcmp(changed->mod, "level_rework") != 0 || std::strcmp(changed->key, "show_creature_level") != 0) return;
        g_name_level = mod.config_bool("show_creature_level", true);
        mod.info("level_rework: the level in creature names is %s", g_name_level ? "on" : "off");
    });
    mod.info("level_rework: creature names show the level (option show_creature_level: %s)", g_name_level ? "on" : "off");
    return true;
}

}  // namespace

struct LevelRework {
    explicit LevelRework(kyubu::Mod& m) : mod(m) {
        KyubuHostInfo host{};
        host.size = sizeof host;
        g_server_host = m.api()->host_info(&host) == KY_OK && host.host == KY_HOST_SERVER;
        if (!g_server_host && m.side() != KY_SIDE_CLIENT) return;
        g_mod = &m;
        if (g_server_host) {
            // The version compare goes in first, so that no stage has a modded server that takes a vanilla client.
            mod.info("level_rework: loaded (Server.exe)");
            install_server_compat(mod);
            g_level_up_installed = install_level_up(mod);
            install_strength(mod);
            install_kill_xp(mod);
            install_quest_bonus(mod);
            install_creature_levels(mod);
            install_area_levels(mod);
            install_ability_ranks(mod);
            if (install_item_levels(mod) && install_item_scale(mod)) install_worn_gear(mod);
            return;
        }
        mod.info("level_rework: loaded (Cube.exe)");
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
        if (m.api()->register_command(m.handle(), "level_rework:levels", "levels | levels xp <amount> | levels creatures | levels areas: the local player's level and XP (the others need the dev_commands option)", cmd_levels, nullptr) != KY_OK)
            mod.warn("level_rework: could not register the levels command");
    }
    kyubu::Mod& mod;
};

KYUBU_MOD("level_rework", KY_SIDE_CLIENT | KY_SIDE_SERVER, LevelRework)
