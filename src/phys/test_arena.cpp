#include "test_arena.h"
#include "chr_tracker.h"
#include "config.h"
#include "game_er.h"
#include "hand_script.h"
#include "log.h"
#include "vrmath.h"
#include <windows.h>
#include <cmath>

namespace kinetic {
namespace {
uint8_t* g_target = nullptr;
double g_lastLog = 0, g_lastSearch = 0;
bool g_reportedNone = false;

double NowSec() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
}  // namespace

void TestArenaFrame(uint8_t* player) {
    const ervr::Config& c = ervr::Cfg();
    if (c.testEnemyPull <= 0.f || !player) return;
    if (!ervr::HandScriptRunning()) {
        if (g_target) { LOGI("[arena] hand script not running; enemy released"); g_target = nullptr; }
        return;
    }
    const double now = NowSec();
    ervr::Vec3 me; ervr::Quat myRot;
    if (!ervr::GameERChrRoot(player, &me, &myRot)) return;

    // Drop a target that died or vanished; look for another at most once a second.
    if (g_target && TrackerHp(g_target) <= 0) { LOGI("[arena] target dead or gone; looking for another"); g_target = nullptr; }
    if (!g_target && now - g_lastSearch > 1.0) {
        g_lastSearch = now;
        int id = 0, hp = 0; float d = 0;
        g_target = TrackerNearestAlive(player, c.testEnemyPullRadius, &id, &d, &hp);
        if (g_target) {
            g_reportedNone = false;
            LOGI("[arena] pulling npc %d (hp %d) from %.1f m to %.2f m in front of the player", id, hp, d, c.testEnemyPull);
        } else if (!g_reportedNone) {
            g_reportedNone = true;
            LOGW("[arena] no live character within %.0f m to pull", c.testEnemyPullRadius);
        }
    }
    if (!g_target) return;

    ervr::Vec3 fwd = myRot.Forward(); fwd.y = 0.f;
    if (fwd.Length() < 1e-3f) return;
    fwd = fwd.Normalized();
    ervr::Vec3 cur;
    ervr::Quat curRot;
    if (!ervr::GameERChrRoot(g_target, &cur, &curRot)) { g_target = nullptr; return; }
    // At the player's height, held every frame: the enemy's own height was wherever it stood (run 2: a lower
    // level 3 m down, which put it inside the terrain and it fell out of the world). Face the player.
    const ervr::Vec3 spot{me.x + fwd.x * c.testEnemyPull, me.y, me.z + fwd.z * c.testEnemyPull};
    const ervr::Vec3 toMe = (ervr::Vec3{me.x - spot.x, 0.f, me.z - spot.z}).Normalized();
    const ervr::Quat face = ervr::Quat::YawQ(std::atan2(-toMe.x, -toMe.z));
    ervr::GameERChrSetRoot(g_target, spot, face);
    if (now - g_lastLog > 2.0) {
        g_lastLog = now;
        LOGI("[arena] target at (%.2f %.2f %.2f), player (%.2f %.2f %.2f) facing (%.2f %.2f)", spot.x, spot.y, spot.z,
             me.x, me.y, me.z, fwd.x, fwd.z);
    }
}

}  // namespace kinetic
