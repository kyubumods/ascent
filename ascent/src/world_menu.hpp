// Ascent on the title menu (client): the world list's difficulty cards, and the world-creation screen's Difficulty row. A
// world's difficulty is the mod's world option `difficulty`: the cards read it by the world's name, and the row stores it
// for the world being created.
#pragma once

#include "kyubu.hpp"

namespace ascent_menu {

// Sets up the menus; what cannot be set up stays vanilla and is logged.
void install(kyubu::Mod& mod);
// There is no uninstall: the loader hides a mod's widgets and copies, and at kyubu_mod_shutdown (the ExitProcess hook) the
// game has already destroyed the menus, so nothing of theirs may be touched there.

}  // namespace ascent_menu
