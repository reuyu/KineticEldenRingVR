#pragma once
// Unattended test runs: keeps the nearest live enemy standing in front of the player while a
// hand script runs ([Experimental] TestEnemyPull = distance in m, 0 = off), so a scripted thrust
// or slash has something to hit wherever the save happens to load. Moves a real NPC, so it is
// never on by default.
#include <cstdint>

namespace kinetic {
void TestArenaFrame(uint8_t* player);
}
