#include "test_arena.h"
#include "chr_tracker.h"
#include "enemy_contact.h"
#include "config.h"
#include "game_er.h"
#include "hand_script.h"
#include "vr_backend.h"
#include "log.h"
#include "vrmath.h"
#include <windows.h>
#include <algorithm>
#include <cmath>

namespace kinetic {
namespace {
uint8_t* g_target = nullptr;
bool g_pinned = false;          // player and spot fixed when the hold started
ervr::Vec3 g_playerPin, g_spot;
ervr::Quat g_playerRot, g_face;
int g_lastHp = -1;
int g_playerLastHp = -1, g_playerTaken = 0, g_playerRefills = 0;
double g_playerLog = 0, g_playerDropAt = 0;
double g_runSince = 0;   // when the hand script was first seen running
double g_lastLog = 0, g_lastSearch = 0;
double g_offSince = 0;   // the target has been far from its spot since (0: it is not)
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
        g_pinned = false;
        g_runSince = 0;
        return;
    }
    const double now = NowSec();
    ervr::Vec3 me; ervr::Quat myRot;
    if (!ervr::GameERChrRoot(player, &me, &myRot)) return;

    // Keep the player alive too (soak run: the held soldier's own attacks killed the player 84 s in, and the
    // rest of the script ran on the death screen). Every drop is logged so it can be checked against the
    // hit judge's lines.
    {
        const int hp = TrackerHp(player), maxHp = TrackerMaxHp(player);
        if (hp > 0 && maxHp > 0) {
            if (g_playerLastHp > 0 && hp < g_playerLastHp) {
                g_playerTaken += g_playerLastHp - hp;
                g_playerDropAt = now;
                LOGI("[arena] player hp %d -> %d of %d", g_playerLastHp, hp, maxHp);
            }
            // Given back by the hit judge (it runs after this, so the rise shows next frame): not taken after all.
            if (g_playerLastHp > 0 && hp > g_playerLastHp) g_playerTaken = std::max(0, g_playerTaken - (hp - g_playerLastHp));
            g_playerLastHp = hp;
            // Refilled 1 s after the drop, not at once (soak run 14: refilled in the same frame, before the hit judge
            // ran, so the judge saw none of 36 hits); at once only when it is low.
            if (c.testPlayerKeepAlive && hp < maxHp && (now - g_playerDropAt > 1.0 || hp < maxHp * 3 / 10)) {
                TrackerSetHp(player, maxHp);
                g_playerLastHp = maxHp;
                ++g_playerRefills;
            }
            if (now - g_playerLog > 5.0 && g_playerRefills) {
                g_playerLog = now;
                LOGI("[arena] player hp refilled %d times, %d hp taken so far (TestPlayerKeepAlive)", g_playerRefills,
                     g_playerTaken);
                g_playerRefills = 0;
            }
        } else if (hp <= 0 && g_playerLastHp > 0) {
            LOGW("[arena] player hp %d -> %d: dead", g_playerLastHp, hp);
            g_playerLastHp = hp;
        }
    }

    // Drop a target that died or vanished; look for another at most once a second.
    if (g_target) {
        const int hp = TrackerHp(g_target);
        if (hp != g_lastHp) {
            LOGI("[arena] target hp %d -> %d", g_lastHp, hp);   // line up with the [phys]/[combat] lines at this time
            g_lastHp = hp;
        }
        // Keep it alive for the whole script (run 4: the first soldier died after 3 of 5 passes and the next
        // pick was a sitting or a short one): refill once it is below a third.
        // Refilled on every drop (run 5: single blows took 168 -> 0, so "below a third" was too late).
        const int maxHp = TrackerMaxHp(g_target);
        if (c.testEnemyKeepAlive && hp > 0 && maxHp > 0 && hp < maxHp) {
            TrackerSetHp(g_target, maxHp);
            LOGI("[arena] target hp refilled %d -> %d (TestEnemyKeepAlive)", hp, maxHp);
            g_lastHp = maxHp;
        }
        if (hp <= 0) { LOGI("[arena] target dead or gone; looking for another"); g_target = nullptr; }
    }
    if (!g_target && now - g_lastSearch > 1.0) {
        g_lastSearch = now;
        int id = 0, hp = 0; float d = 0;
        g_target = TrackerNearestAlive(player, c.testEnemyPullRadius, &id, &d, &hp);
        if (g_target) {
            g_reportedNone = false;
            g_lastHp = hp;
            LOGI("[arena] pulling npc %d (hp %d) from %.1f m to %.2f m in front of the player", id, hp, d, c.testEnemyPull);
            // Run 23: from behind, the game's own backstab took 219 -> 0 in one blow (three soldiers in 2 s) - no refill
            // after a drop can undo that. Give the held enemy a deep pool instead; the drops are still logged.
            if (c.testEnemyKeepAlive && hp > 0 && hp < 9999) {
                TrackerSetMaxHp(g_target, 9999); TrackerSetHp(g_target, 9999); g_lastHp = 9999;
                LOGI("[arena] npc %d hp set to 9999 for the test (TestEnemyKeepAlive)", id);
            }
        } else if (!g_reportedNone) {
            g_reportedNone = true;
            LOGW("[arena] no live character within %.0f m to pull", c.testEnemyPullRadius);
        }
    }
    if (!g_target) return;

    // Pin both: the player where it stood when the hold began (run 3: the held enemy's body and the stuck blade
    // shoved the player 4.3 m back, so the hand kept leaving the stuck blade), the enemy at a fixed spot in
    // front at the player's height, turned TestEnemyYaw degrees from facing the player (90: its right side
    // towards you, so the shield on its left arm is on the far side).
    if (g_runSince == 0) g_runSince = now;
    if (!g_pinned && now - g_runSince < 0.8) return;   // let the blade settle at the script's rest pose first
    if (!g_pinned) {
        // In front of where the right blade points at the script's rest pose (flattened), from the head: the
        // blade's own world direction needs no frame bookkeeping. Run 6: the character's facing was 100 deg off
        // the thrust; 6b: the tracking forward mapped through the play-to-world rotation came out 180 deg off
        // (the play frame is not the raw tracking frame). Measured 0.8 s into the script, at its rest pose.
        ervr::Vec3 grip, tip;
        if (!ervr::GameERBladeWorld(ervr::HandRight, &grip, &tip)) return;
        ervr::Vec3 fwd = tip - grip; fwd.y = 0.f;
        if (fwd.Length() < 1e-3f) return;
        fwd = fwd.Normalized();
        ervr::Vec3 head{me.x, me.y, me.z};
        ervr::GameEREyeWorld(&head);
        g_playerPin = me; g_playerRot = myRot;
        // On the blade's own line, not the head's (run 22/23: the thrust line ran ~0.2 m beside the torso centre,
        // about its radius, so straight thrusts grazed or missed): the grip's offset across fwd is added.
        ervr::Vec3 side{grip.x - head.x, 0.f, grip.z - head.z};
        const float along = side.x * fwd.x + side.z * fwd.z;
        side = {side.x - fwd.x * along, 0.f, side.z - fwd.z * along};
        g_spot = {head.x + fwd.x * c.testEnemyPull + side.x, me.y, head.z + fwd.z * c.testEnemyPull + side.z};
        LOGI("[arena] blade line %.2f m beside the head line; spot moved onto it", side.Length());
        LOGI("[arena] right blade forward in the world (%.2f %.2f), head (%.2f %.2f %.2f), character facing (%.2f %.2f)",
             fwd.x, fwd.z, head.x, head.y, head.z, myRot.Forward().x, myRot.Forward().z);
        const ervr::Vec3 toMe = (ervr::Vec3{me.x - g_spot.x, 0.f, me.z - g_spot.z}).Normalized();
        g_face = ervr::Quat::YawQ(std::atan2(-toMe.x, -toMe.z) + ervr::Deg2Rad(c.testEnemyYaw));
        g_pinned = true;
        LOGI("[arena] pinned player at (%.2f %.2f %.2f), enemy spot (%.2f %.2f %.2f), enemy turned %.0f deg",
             me.x, me.y, me.z, g_spot.x, g_spot.y, g_spot.z, c.testEnemyYaw);
    }
    ervr::GameERChrSetRoot(player, ervr::Vec3{g_playerPin.x, me.y, g_playerPin.z}, g_playerRot);
    if (!ervr::GameERChrRoot(g_target, nullptr, nullptr)) { g_target = nullptr; return; }
    // While a stuck blade drags it, the drag owns its position; once it lets go, back to the spot (run 5: a dragged
    // enemy stayed 1 m aside and every later thrust missed it).
    // Walked back at up to 1 m/s, not teleported: a re-seat under SwordSnapDistance read as the enemy's body and
    // weapon sweeping into the blade at 25-94 m/s (run 8).
    if (!ContactDragging(g_target)) {
        ervr::Vec3 at;
        if (ervr::GameERChrRoot(g_target, &at, nullptr)) {
            ervr::Vec3 d{g_spot.x - at.x, 0.f, g_spot.z - at.z};
            const float len = d.Length(), maxStep = 1.0f / 90.f;
            // Soak run 11: after a 5 m drag the walk back never closed a 1.4 m gap (the enemy's own movement
            // outpaced it): more than 0.8 m off for 2 s, put it back in one jump. Over SwordSnapDistance, so the
            // contact shapes are placed there, not swept through the blade.
            if (len > 0.8f) { if (g_offSince == 0) g_offSince = now; } else g_offSince = 0;
            const bool stuckAway = g_offSince != 0 && now - g_offSince > 2.0;
            if (stuckAway) { LOGI("[arena] target %.2f m off its spot for 2 s: put back", len); g_offSince = 0; }
            if (len > 3.f || stuckAway) at = g_spot;                      // far off (first placement): put it there
            else if (len > maxStep) at = at + d * (maxStep / len);
            else at = g_spot;
            at.y = g_spot.y;
            ervr::GameERChrSetRoot(g_target, at, g_face);
        }
    }
    const ervr::Vec3 spot = g_spot;
    const ervr::Vec3 fwd = g_playerRot.Forward();
    if (now - g_lastLog > 2.0) {
        g_lastLog = now;
        // Where it really is, not only the spot (soak run 11: after a long drag the body stood 1.4 m aside for two
        // minutes while this line kept printing the spot): the physics root the arena writes, and the model root
        // the drawn body and the contact shapes follow.
        ervr::Vec3 root{}, model{}; ervr::Quat rq, mq;
        const bool haveRoot = ervr::GameERChrRoot(g_target, &root, &rq);
        const bool haveModel = ervr::GameERChrModelRoot(g_target, &model, &mq);
        LOGI("[arena] spot (%.2f %.2f %.2f); target root %s(%.2f %.2f %.2f), model %s(%.2f %.2f %.2f), %.2f m from the spot, %s; "
             "player (%.2f %.2f %.2f) facing (%.2f %.2f)", spot.x, spot.y, spot.z, haveRoot ? "" : "unread ", root.x, root.y, root.z,
             haveModel ? "" : "unread ", model.x, model.y, model.z,
             (ervr::Vec3{model.x - spot.x, 0.f, model.z - spot.z}).Length(), ContactDragging(g_target) ? "dragged" : "walked back",
             me.x, me.y, me.z, fwd.x, fwd.z);
    }
}

}  // namespace kinetic
