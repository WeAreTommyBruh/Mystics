#pragma once

// Settings > Debug and cheats (GAME_PATCHES.md G11): Legaia 2's own debug features, made usable from the settings menu. Teleport to any
// area and map with the game's own area loader (the one its leftover MAP CHANGE debug menu uses), change a character's HP, MP and
// stats, set the money, and give any item, weapon or piece of equipment with the game's own routine. Everything here is Legaia 2's
// (SLUS-20414) EE RAM: host/window.cpp shows the page only for that game.

#include <string>
#include <vector>

namespace cheats {

// Is this game's debug page (standalone.ini serial SLUS_204.14, or SLES_508.91 for PAL)
bool available(const std::string &serial);

struct Row {
    std::string name, value;
    std::string section;  // a heading over this line (the first line of a group), else empty
};

// The player walks about on the field (not on the title, in a battle, a menu or a scene): the only time the menu opens
bool on_field();
// A battle or a story scene is running: the field is not walking about, or it takes no buttons, and no field menu or title is up
// (Skip Arts, window.cpp update_skip)
bool scene_playing();
// What Skip Arts would skip now, 0 nothing: another number once that part is over (a fighter's turn in a battle, a story scene)
int skip_part();
// A battle is running (field state 0xA / 0xB) and the game is not waiting for the player's command or target (0x4A3C98 = 1 then)
bool battle_action();

// The page's lines as they are now (read from the game's RAM while the menu holds it), and the help line of the highlighted one.
std::vector<Row> rows();
std::string help(int row);
// Zero means the row has no numeric editor.
unsigned number_limit(int row);
std::string set_number(int row, unsigned value);
// Left and right (step -1 or 1) on a line: go through its values. Enter: do what the line does. Both say what they did in a short
// note (empty for nothing to say). close is set when the menu should give the game back at once (a teleport shows straight away).
std::string side(int row, int step);
std::string choose(int row, bool &close);
// tests (window.cpp PS2_BOSS_FIGHT): the boss fight of the Debug & cheats page against that monster number; "" when it started
std::string fight_monster(int id);

}  // namespace cheats
