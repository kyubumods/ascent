# Ascent

The progression system of Cube World Alpha, reworked to be capped to levels 1 to 100. It also adds three world difficulties.

## Features

- **Levels 1 to 100:** characters, creatures, areas, dungeons and items all share one scale that ends at level 100.
- **Experience:** a new level curve, where kills pay by the creature's level and large creatures pay much more.
- **Equipment:** you can equip only items and pets up to your own level.
- **Consumables:** one above your level cannot be used.
- **Crafting:** a recipe makes items of the level you learnt it at.
- **Adaption:** adapting an item raises it to your level and never lowers it.
- **Creature levels:** a creature's name shows its level, for example Dog (12).
- **Difficulties:** each world is Normal, Hard or Treacherous, picked at world creation and shown on the world list.
- **Hard and Treacherous:** creatures have more health, hit harder and shake off stuns sooner.
- **Dodging on Treacherous:** the dodge roll protects you for a shorter time.
- **Giants:** trolls, yetis, golems, liches and other giants have half their usual health.
- **New characters:** only a character created with Ascent can be played with it.
- **Replaces Level rework:** remove Level rework before you install Ascent; your characters made with it keep working.
- **World list fix:** deleting a world no longer mixes up the list of your other worlds.

## Options

| Option | Default | What it does |
|---|---|---|
| `difficulty` | `normal` | The world's difficulty: `normal`, `hard` or `treacherous` |
| `boss_health` | `0.5` | The health of giants in a world, as a share of the usual (0.1 to 1.0) |
| `show_creature_level` | `true` | Shows a creature's level after its name |
| `dev_commands` | `false` | Turns on extra test commands, such as one that gives you experience |

Set them with `config ascent <option> <value>` in the console (the `` ` `` key); `difficulty` and `boss_health` belong to the loaded world and apply the next time you load it.

## Multiplayer

Client + Server

## Requirements

- [Kyubu](https://github.com/kyubumods/kyubu) 1.1.0 or newer

## Getting it

Players install it in the game: choose **Mods** on the title menu (ModManager, which the Kyubu installer adds)
and pick it from the catalog.

## Building

This repository builds against a checkout of the Kyubu repository, with the toolchain Kyubu's
`docs/building.md` describes (MinGW-w64 i686 or MSVC Win32):

```bash
cmake -S <kyubu checkout> -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DKYUBU_MODS=<this folder>
cmake --build build --target ascent
```

The built mod is in `build/gameplay-mods/ascent/`, ready to copy into the game's `mods/`.

With `-DKYUBU_BUILD_TESTS=ON` the target `ascent_tests` builds its unit tests (`ctest --test-dir build -R ascent`).

## Licence

MIT, in [LICENSE](LICENSE).
