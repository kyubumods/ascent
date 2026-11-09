# Level rework

`level_rework` is a gameplay mod (`level_rework`) that changes the level system of Cube World Alpha. Levels run from 1 to 100, and a level-N character has the strength of a vanilla character of power N. Every creature, item and area is converted to the same scale. It is a native mod for both sides (`sides = ["client", "server"]`) and works in single-player (`Cube.exe`) and on a dedicated server (`Server.exe`).

This page lists the tables, the compatibility rules and the options. The formulas are in `level_rework/src/levels.hpp` and are checked by `tests/test_levels.cpp`.

The mod is still work in progress. [Status and limits](#status-and-limits) lists what has been checked in the game.

## For players

- **Install:** copy the mod folder, with its `bin` and `symbols` folders, to `mods\level_rework` in the folder of `Cube.exe` (and in the folder of `Server.exe` for a server). The mod needs the symbol maps that match its build in `kyubu\symbols`. See install.md (Kyubu's `docs/install.md`).
- **Characters:** only characters made with the mod can be played with it. A new character is marked in its save. If you choose a character without the mark on the character list, the game stays on the list and shows "This character was made without the level mod and cannot be played with it. Make a new character." The save is not written. Deleting such a character works as in vanilla. Vanilla characters are not converted.
- **Multiplayer:** a modded client joins only a modded server, and a vanilla client joins only a vanilla server. Client and server must run the same version of the mod. A vanilla client that joins a modded server sees the game's text "Server has different version". A modded client that joins a vanilla server sees "Connection error".
- **Hand-edited saves:** a marked character whose level is outside 1 to 100 plays at the nearest level in the range, and its XP is lowered to fit. A message names what was changed.
- **Level display:** the level shown on a creature, an item and the character sheet is the mod level, 1 to 100. Power on an item box is the item's level, and `+N` is its level too.

### Options and commands

| Option | Type | Default | Effect |
|---|---|---|---|
| `dev_commands` | bool | `false` | Turns on `levels xp`, `levels creatures` and `levels areas`. Set it in `kyubu\config\level_rework.toml` (see config.md (Kyubu's `docs/config.md`)). |

| Console command | Needs `dev_commands` | Logs |
|---|---|---|
| `level_rework:levels` | no | The local player's level, XP, `xp_to_next` and level factor. |
| `level_rework:levels xp <amount>` | yes | Awards 1 to 1,000,000,000 XP through the game's own level-up path. |
| `level_rework:levels creatures` | yes | The live creatures: count, level range, and per kind the levels and "+p". |
| `level_rework:levels areas` | yes | The areas the world has built, with their levels. |

Kyubu takes a command only under its mod's id, so `levels` is `level_rework:levels`. With the option off, the three dev commands are refused with a message that names `dev_commands`.

## The scale

Notation:

- `f(L) = (L-1)/(L+19)` is vanilla's level curve, and `power(L) = floor(100*f(L) + 1)` is the power of a vanilla level L. Power 100 is reached at vanilla level 1981.
- `old(N) = 1 + 20*(N-1)/(101-N)` is the vanilla level whose curve value is `(N-1)/100`. `old(51) = 21` and `old(100) = 1981`.
- A mod level N is always between 1 and 100. Every formula clamps its input level to that range.

The strength terms of the game (max HP, armor, resistance, damage) use the level factor `(N-1)/100` in place of `f(level)`, for players, pets and monsters, on both executables. Class, hostile type, "+p" and equipment factors stay as vanilla computes them. The game computes in float32, so the mod hands it `old_float(N)`, the real level whose power fraction is `N + 0.001`. The strength then equals the exact value to within 0.01% (the bias is at most 0.0021%). A creature's power, wherever the game shows or compares it, is its level.

| Mod level N | `old(N)`, the vanilla level with the same strength | Item stat scale `2^(3(N-1)/100)` |
|---|---|---|
| 1 | 1 | 1.00 |
| 25 | 7.32 | 1.65 |
| 50 | 20.22 | 2.77 |
| 51 | 21 | 2.83 |
| 75 | 57.92 | 4.66 |
| 100 | 1981 | 7.84 |

The whole part of `old(N)`, `floor(old(N))`, is the vanilla level that monster abilities are computed from (see [Creatures](#creatures)).

## Experience

`xp_to_next(N) = round(K(N) * X(N))` for N from 1 to 99, where `K(N) = 26 * 2^(3(N-1)/100)` is the number of at-level kills from level N to N+1, and `X(L) = round((8 + 2L)/10)` is the base kill XP of a level-L monster (1 for levels 1 to 3, 9 at level 40, 21 at level 100). Level 100 is the cap: it has no next level, and XP awarded to a level-100 character is discarded (its XP stays 0). A level-up restores HP to the new maximum, as in vanilla, and carries the remainder of the XP.

XP needed to leave each level (the table is stored as whole numbers, so every machine agrees):

| Levels | XP to the next level, in order |
|---|---|
| 1 to 10 | 26, 27, 27, 55, 57, 58, 59, 60, 92, 94 |
| 11 to 20 | 96, 98, 100, 136, 139, 142, 145, 148, 189, 193 |
| 21 to 30 | 197, 201, 205, 252, 257, 262, 268, 274, 326, 333 |
| 31 to 40 | 340, 347, 354, 413, 422, 431, 440, 449, 516, 527 |
| 41 to 50 | 538, 549, 560, 636, 649, 663, 677, 691, 776, 792 |
| 51 to 60 | 809, 826, 843, 939, 959, 979, 1000, 1021, 1129, 1153 |
| 61 to 70 | 1177, 1202, 1227, 1349, 1377, 1406, 1436, 1466, 1604, 1638 |
| 71 to 80 | 1672, 1707, 1743, 1898, 1938, 1979, 2020, 2063, 2238, 2285 |
| 81 to 90 | 2333, 2382, 2432, 2629, 2684, 2741, 2798, 2857, 3079, 3144 |
| 91 to 99 | 3210, 3277, 3346, 3596, 3672, 3749, 3828, 3908, 4190 |

The whole climb takes 118,224 XP. A player who only kills normal monsters of its own level needs about `K(N)` kills per level: 26 at level 1, 72 at level 50 and 200 at level 99, and about 8,458 kills in all.

**Kill XP.** A monster pays the same to every player in its threat list. A level-L monster pays `X(L)`, multiplied by 20 for the ten large kinds (a troll is one), by 10 for a creature with vanilla's x10 flag (appearance flag 0x200), and by `2^(p/4)` for a "+p" monster, rounded to a whole number. A "+p" monster (p above 0) pays at least one XP more than the same monster without it. A creature with appearance flag 0x800 pays nothing, as in vanilla. Kill XP is computed where vanilla computes it: by `Cube.exe` in single-player, by `Server.exe` in multiplayer.

| Kill | XP |
|---|---|
| Level-1 monster, plain | 1 |
| Level-1 "+1" monster | 2 |
| Level-40 monster, plain | 9 |
| Level-40 "+4" monster | 18 |
| Level-40 troll, plain | 180 |

**Quest bonus.** The bonus of a zone-completion kill (the "Defeat X" quest) is a tenth of the XP that a character of the zone's level needs for the next level: `round(xp_to_next(Z) / 10)`, half up, whatever the level of the player and the "+p" of the zone. A zone of level 100 pays like level 99.

| Zone level | Bonus XP |
|---|---|
| 1 | 3 |
| 55 | 96 |
| 60 | 115 |
| 70 | 164 |
| 99 and 100 | 419 |

**Skill points** by level, and one point per four mana cubes, are as in vanilla. **Pets** level with the same table and the same cap, and a summoned pet's level is at most its owner's, so a pet item from a vanilla world never plays above level 100.

## Creatures

**By kind.** Where vanilla rolls a creature's level from a range fixed by its kind, the mod rolls a whole number, evenly distributed, from the converted range `[power(lo), power(hi)]`. `Cube.exe` and `Server.exe` have the same table.

| Vanilla range | Mod range |
|---|---|
| 2-4 (every kind not listed below) | 5-14 |
| 3-6 | 10-21 |
| 6-9 | 21-29 |
| 9-14 | 29-40 |
| 14-21 | 40-51 |
| 21-31 | 51-61 |
| 31-47 | 61-70 |
| 47-81 | 70-81 |
| 81-180 | 81-90 |
| 180-19,981 | 90-100 |

**By area.** A region has at most 32 areas that get a level. The region generator runs a counter `i` from 0 to 63 and gives an area a level only at an even `i`. A mission whose `i / 2` is odd (`i` = 2, 6, 10, ...) becomes a dungeon, so every second area is a dungeon. The mod gives the area at counter `i` the level `floor(1 + 99*(i/2)/31)`, so the levels climb from 1 to 100 in steps of 3 or 4 (vanilla runs from 1 to 621 over the same areas).

| Area | Levels |
|---|---|
| Areas, in counter order | 1, 4, 7, 10, 13, 16, 20, 23, 26, 29, 32, 36, 39, 42, 45, 48, 52, 55, 58, 61, 64, 68, 71, 74, 77, 80, 84, 87, 90, 93, 96, 100 |
| Dungeons (every second area) | 4, 10, 16, 23, 29, 36, 42, 48, 55, 61, 68, 74, 80, 87, 93, 100 |

A dungeon takes its area's level, and every monster in it has that level. Creatures that copy a level (summons, pack members) copy the mod level. No creature has a level above 100 or below 1, and the mission information that a server sends is in mod levels.

**The "+p" roll** still splits the areas as vanilla does, on the vanilla area level of the same counter, so the same share of areas get each "+p" as in vanilla. The game compares the stored area level with 5, 10, 15 and 19, and the mod patches those four compares to 20, 32, 45 and 52:

| Mod area level | "+p" |
|---|---|
| below 20 | 0 |
| 20 to 31 | 0 or 1 |
| 32 to 44 | 0 to 2 |
| 45 to 51 | 1 to 3 |
| 52 and above | 1 to 4 |

A "+p" creature keeps vanilla's effects, which do not depend on the level: max HP times `2^(p/4)`, faster speed, shorter timer. Only its kill XP changes.

**Ability ranks.** Where vanilla gives a monster an ability rank from its level (`level/2 + power_base + 1` for a rank of 0), the mod computes it from the vanilla level `floor(old(N))`. A level-51 "+0" monster has the abilities of a vanilla level-21 one.

## Items

- **Stored level.** An item that the mod makes stores `2000 + N` (N from 1 to 100), so its level is N. Any other stored level (an item from a vanilla world, or an item made before the mod) has the level `power(stored level)`: a stored 500 is level 97, and a stored 1981 is level 100. The mod never rewrites the stored level of an item that it only reads. A pet item stores its pet's level, which is a mod level.
- **Stats.** An item of level N has the stats of the vanilla item of power N: the stat scale `2^(3(M-1)/100) * 2^(rarity/4)`, where M is the level plus 0.1 for each upgrade. A vanilla item counts its power as a whole number. Prices follow the same scale. The respec cost and the creature set-up are not item stats and stay as they are.
- **Items the game makes** (drops, chest loot) from a creature, dungeon or area of level N are items of level N. A re-rolled level moves between whole mod levels, 5 either side for vanilla's window of 0.05.
- **Gear that a creature wears** is made level N, the creature's level, and is re-rolled downward (N-5 to N), so what it drops is level N or a little less. A creature's armor and damage count that gear at its own level's tier: a level-55 creature is weaker than it was when its gear counted as vanilla power 73. The fixed level-20 Spawns of the zone generator keep their vanilla gear.
- **Equip gate.** A character of level N can use an item only if the item's level is at most N and vanilla's class rule allows it. Vanilla compares the *power* of the character's level, which would let a level-50 character use power-72 items. A pet item is gated by the pet's level.
- **Item box.** The information box shows "+N" and "POWER N" with N from 1 to 100, never a stored level such as 1981.
- **Adaption.** The adaption screen treats the item's level as M and the player's level as N. When M is below N, the price is the sum of N - M steps of `2 * 2^((rarity - 1 + M) / 4)` platinum coins (at most the largest 32-bit integer), and paying it stores `2000 + N` as the item's level. When M is N or more, the price is 0 and the item does not change. No adaption lowers an item's level.

## Compatibility rules

These rules keep modded and vanilla games apart. They guard stability, not against cheating: a player who edits a save does so at their own discretion.

| Rule | What the mod does |
|---|---|
| Protocol version | `Cube.exe` sends the version `0x4B4C0001` ("KL" and the marker's format number) after it connects, in place of vanilla's 3. `Server.exe` expects the same value: a mid hook rewrites the received version just before the game's compare, so the mod's version becomes the 3 the game wants and a vanilla 3 becomes 0. The game's own check refuses any other version. |
| Refusal text | A modded server answers a refused client of any version with the client's own "different version" reply (17, then the server's version `0x4B4C0001`), so a vanilla client shows "Server has different version" followed by the two versions (the client prints them as floats). A vanilla server answers with a bare 3, so a modded client shows "Connection error". |
| `requires_server` | Not declared. Kyubu has no handshake for it yet, so it would block every server, modded ones too. The protocol version does the work. |
| Save marker | A character made with the mod carries an extra entry in its per-world position map: world seed `0x4B4C5631`, world name `kyubu-levels`, and 24 bytes `KLV1` + the format number (u32, 1) + 16 zero bytes. Every later save keeps it. Entering a world looks up the exact seed and name, so only a world made with that seed and name could read the entry. |
| Characters without the marker | Refused on the character list, never loaded into a world and never saved by the mod (the autosave and the return to the menu skip a refused slot). Deleting works as in vanilla. |
| Load check | After a marked character is loaded, a level outside 1 to 100 is clamped into the range, XP at or above `xp_to_next` is lowered to one less (a level-100 character's XP to 0), and a message names what changed. |
| Server level check | `Server.exe` reads the level in a player's creature update. A level outside 1 to 100 is clamped in the server's copy, the player is disconnected and the log names the player and the level. A correctly modded client never sends one, because of the load check. |
| Same experience | The server computes kill XP with the same rules and tables as single-player, and the client applies it. Every player in a monster's threat list gets the full amount. |

Both hosts need the mod with the same version. On `Server.exe`, put the mod in the server's own `mods` folder.

## Status and limits

The change `add-level-rework` has its single-player play (milestone A), saves (B) and `Server.exe` support (C) built and replayed in the game under Wine. Its checks are the formula test (57 cases) and gamepilot replays with probe records (probes.md (Kyubu's `docs/probes.md`)); the evidence is kept with the change. Not done or not seen yet:

- Manual checks not run yet: two modded clients on one modded server ("everyone who fought"), a real "Defeat X" quest, a chest in a level-61 dungeon, the adaption at a real station, and real level-2 and level-3 drops.
- Sites that are mapped and hooked but that no replay reached: a few item generators and loot returns, the quest bonus site, a dungeon chest, three strength sites on the server, and missions that keep a fixed level 10 or 15.
- No client has sent a level above 100 to the server. The server's check is tested by writing the level into the server's copy of the player.

## Mapping

The game functions and types that the mod relies on are in the reference (game/README.md (Kyubu's `docs/game/README.md`)) and the atlas pages in `mapping/atlas/` (`creatures.md`, `items.md`, `network.md` and others), each with a status and its probe records. The mod's own symbols are in `level_rework/symbols/` (`level_rework.toml` for `Cube.exe`, `level_rework_server.toml` for `Server.exe`). How a mod hooks them is in hooks.md (Kyubu's `docs/hooks.md`).

## Getting it

Players install it in the game: choose **Mods** on the title menu (ModManager, which comes with Kyubu) and pick it
from the catalog.

## Building

This repository builds against a checkout of the Kyubu repository, with the toolchain Kyubu's
`docs/building.md` describes (MinGW-w64 i686 or MSVC Win32):

```bash
cmake -S <kyubu checkout> -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DKYUBU_MODS=<this folder>
cmake --build build --target level_rework
```

The staged mod is in `build/gameplay-mods/level_rework/`, ready to copy into the game's `mods/`.

With `-DKYUBU_BUILD_TESTS=ON` the target `level_rework_tests` builds its unit tests (`ctest --test-dir build -R level_rework`).

## Licence

MIT, in [LICENSE](LICENSE).
