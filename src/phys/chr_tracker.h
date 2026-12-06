#pragma once
// The characters near the player that the physics layer looks at (M1.1 / M1.2).
#include <cstdint>
#include <string>
#include <vector>

namespace kinetic {

struct TrackedChr {
    uint8_t* chr = nullptr;      // ChrIns
    uint8_t* hkb = nullptr;      // its hkbCharacter (null: no skeleton reachable)
    int npcId = 0;               // NpcParam row, for the log
    float distance = 0.f;        // m, from the player's model position
    int hp = -1, maxHp = -1;
    int boneCount = 0;
    bool sameRigAsPlayer = false;   // bone names identical to the player's (the c0000 humanoid rig)
};

// Refreshes the list from WorldChrMan's by-distance list. radius in m. Game thread.
void TrackerUpdate(uint8_t* player, float radius);
const std::vector<TrackedChr>& TrackerList();   // nearest first
void TrackerReset();
// Nearest character with hp > 0 within radius (m), scanning the whole by-distance list. Test runs only.
// Current hp of a character, -1 if unreadable.
int TrackerHp(uint8_t* chr);
// Max hp, -1 if unreadable; set hp (test runs only: the arena keeps its target alive).
int TrackerMaxHp(uint8_t* chr);
bool TrackerSetHp(uint8_t* chr, int hp);
bool TrackerSetMaxHp(uint8_t* chr, int maxHp);   // test arena only
uint8_t* TrackerNearestAlive(uint8_t* player, float radius, int* npcId, float* dist, int* hp);

// Index of a bone by name in a character's skeleton (cached per hkbCharacter), -1 if absent.
int TrackerBoneIndex(uint8_t* hkb, const std::string& name);
// Parent index per bone (-1 for roots), null if the skeleton is unreadable.
const std::vector<int16_t>* TrackerBoneParents(uint8_t* hkb);

}  // namespace kinetic
