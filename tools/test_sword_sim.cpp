// Kinetic: the B&S-style sword (src/phys/sword_rig.cpp) run offline, without the game or a headset.
//
// The rig is stepped exactly as the game steps it (SwordRigStep, 90 Hz), with scripted controller motion and
// scripted enemy parts handed in through the same calls the game uses (ContactParts). The game-side functions the
// rig calls are stubbed below: the tracking frame is the world (scale 1), STR 16, no stamina, no shield.
//
// Each scenario checks behaviour a test in the headset found broken, and prints the numbers it judged by, so a
// failing CI run says what went wrong. Exit code 0 = all passed.
#include "sword_rig.h"
#include "config.h"
#include "enemy_contact.h"
#include "log.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using ervr::Quat;
using ervr::Vec3;

// ---- stubs for the game side ---------------------------------------------------------------------------------
namespace ervr {
static bool g_verbose = false;
void Log(LogLevel lvl, const char* fmt, ...) {
    if (!g_verbose && lvl < LogLevel::Warn) return;
    va_list a; va_start(a, fmt); std::printf("    log: "); std::vprintf(fmt, a); std::printf("\n"); va_end(a);
}
int CombatPlayerStamina(int* maxOut) { if (maxOut) *maxOut = -1; return -1; }
bool CombatSetPlayerStamina(int) { return false; }
bool CombatLeftIsShield() { return false; }
int GameERPlayerStrength() { return 16; }
bool GameERBladeWorld(int, Vec3*, Vec3*) { return false; }
bool GameERPlayToWorld(int, Vec3* origin, Quat* rot, float* scale) { *origin = Vec3{0, 0, 0}; *rot = Quat{}; *scale = 1.f; return true; }
}  // namespace ervr

namespace kinetic {
bool PhysEnabled() { return true; }
static std::vector<ContactPart> g_parts;
static Vec3 g_impulseSum{0, 0, 0};
int ContactParts(ContactPart* out, int max) {
    int n = 0;
    for (const ContactPart& p : g_parts) { if (n >= max) break; out[n++] = p; }
    return n;
}
void ContactImpulse(uint32_t, const Vec3&, const Vec3& j) { g_impulseSum = g_impulseSum + j; }
void ContactWeaponSim(uint32_t, const Vec3&, const Vec3&, float) {}
void ContactDrag(uint32_t, const Vec3&) {}
bool ContactDragging(uint8_t*) { return false; }
}  // namespace kinetic

// ---- helpers ---------------------------------------------------------------------------------------------------
namespace {

constexpr float kDt = 1.f / 90.f;
constexpr int kHand = 1;   // right
const Vec3 kShaft{0, 1, 0};   // the blade along the controller's up axis
// Controller turned so the blade points forward (+z): +90 deg about x takes +y to +z.
const Quat kForward = Quat::AxisAngle(Vec3{1, 0, 0}, 1.5707963f);
constexpr float kWeight = 9.f, kReach = 1.0f, kCom = 0.4f;

float Len(Vec3 v) { return v.Length(); }

kinetic::ContactPart Torso(uint32_t key, Vec3 centre) {
    kinetic::ContactPart p{};
    p.key = key; p.kind = 3; p.side = 0;
    p.a = centre + Vec3{0, -0.3f, 0}; p.b = centre + Vec3{0, 0.3f, 0};
    p.da = p.a; p.db = p.b;
    p.radius = 0.18f;
    p.worldSpeed = 0.f; p.worldVel = Vec3{0, 0, 0}; p.weaponSpeed = -1.f;
    p.boneQ = Quat{};
    return p;
}

struct Frame { Vec3 grip, tip; kinetic::SwordRigProbe probe; Vec3 handPos; Quat handQ, bladeQ; };

// One game frame: the controller at (pos, q).
Frame Step(Vec3 pos, Quat q) {
    Vec3 p = pos; Quat r = q;
    kinetic::SwordRigStep(kHand, p, r, kDt, kWeight, kReach, kCom, 1.f, kShaft);
    Frame f;
    f.probe = kinetic::SwordRigProbeGet(kHand);
    f.grip = p; f.tip = p + r.Rotate(kShaft) * kReach; f.handPos = pos; f.handQ = q; f.bladeQ = r;
    return f;
}

float AngleDeg(Quat a, Quat b) {
    const Quat d = (a.Normalized().Conj() * b.Normalized()).Normalized();
    return 2.f * std::acos(std::fmin(std::fabs(d.w), 1.f)) * 57.2958f;
}

void Fresh() {
    auto& c = ervr::Cfg();
    c.physicsEnabled = true; c.physicsSword = true; c.physicsContact = true;
    c.physicsSwordLog = false; c.physicsContactLog = false; c.physicsSwingStamina = false;
    c.physicsHitJudge = false;
    c.physicsBodyStickAll = false;
    { const ervr::Config d{}; c.physicsBodyCutResistance = d.physicsBodyCutResistance; c.physicsBodyCutDamping = d.physicsBodyCutDamping; }
    kinetic::g_parts.clear();
    kinetic::g_impulseSum = Vec3{0, 0, 0};
    kinetic::SwordRigReset();
}

int g_failures = 0;
void Check(bool ok, const char* scenario, const std::string& what) {
    std::printf("  [%s] %s: %s\n", ok ? "PASS" : "FAIL", scenario, what.c_str());
    if (!ok) ++g_failures;
}
std::string Fmt(const char* f, ...) {
    char b[512]; va_list a; va_start(a, f); std::vsnprintf(b, sizeof(b), f, a); va_end(a); return b;
}

// Thrust the blade into a torso at speed m/s; returns the frames. The torso's front is at z = 0.62.
std::vector<Frame> ThrustIn(float speed, Vec3 torso = Vec3{0, 1.2f, 0.8f}) {
    std::vector<Frame> fs;
    kinetic::g_parts = {Torso(101, torso)};
    // The tip starts 0.82 m short of the torso: room for the arm (force-limited) to bring the blade up to speed.
    Vec3 hand{0, 1.2f, -1.2f};
    for (int i = 0; i < 30; ++i) fs.push_back(Step(hand, kForward));   // settle
    for (int i = 0; i < 90 && hand.z < 0.0f; ++i) { hand.z += speed * kDt; fs.push_back(Step(hand, kForward)); }
    for (int i = 0; i < 9; ++i) fs.push_back(Step(hand, kForward));
    return fs;
}

// ---- scenarios -------------------------------------------------------------------------------------------------

void StuckBladeHolds() {
    const char* S = "stuck blade holds";
    Fresh();
    ervr::Cfg().physicsBodyStickAll = true;
    auto fs = ThrustIn(3.f);
    const Frame in = fs.back();
    Check(in.probe.embedded, S, Fmt("blade stuck after a 3 m/s thrust (sticks %d)", in.probe.sticks));
    if (!in.probe.embedded) return;
    // Hold still 1 s, then move the hand 0.3 m sideways over 0.5 s: it stays in, and nothing flings.
    Vec3 hand = in.handPos;
    float vMax = 0.f, wMax = 0.f; bool held = true; double since = in.probe.simTime;
    for (int i = 0; i < 90; ++i) { Frame f = Step(hand, kForward); held &= f.probe.embedded; vMax = std::fmax(vMax, Len(f.probe.bodyLinVel)); wMax = std::fmax(wMax, Len(f.probe.bodyAngVel)); }
    for (int i = 0; i < 45; ++i) { hand.x += 0.3f / 45.f; Frame f = Step(hand, kForward); held &= f.probe.embedded; vMax = std::fmax(vMax, Len(f.probe.bodyLinVel)); wMax = std::fmax(wMax, Len(f.probe.bodyAngVel)); }
    const Frame last = Step(hand, kForward);
    Check(held && last.probe.embedded, S, Fmt("still in after 1 s still + 0.3 m sideways (%.2f s in)", last.probe.simTime - since));
    Check(vMax < 3.f && wMax < 20.f, S, Fmt("no fling while stuck: body speed max %.2f m/s, spin max %.1f rad/s", vMax, wMax));
    const float tipToTorso = Len(Vec3{last.tip.x, 0, last.tip.z} - Vec3{0, 0, 0.8f});
    Check(tipToTorso < 0.4f, S, Fmt("tip stays in the torso: %.2f m from its axis", tipToTorso));
}

void StuckBladePullsOut() {
    const char* S = "stuck blade pulls out";
    Fresh();
    ervr::Cfg().physicsBodyStickAll = true;
    auto fs = ThrustIn(3.f);
    if (!fs.back().probe.embedded) { Check(false, S, "blade did not stick"); return; }
    Vec3 hand = fs.back().handPos;
    int framesToFree = -1;
    float vMax = 0.f;
    for (int i = 0; i < 90 * 5; ++i) {
        hand.z -= 0.15f * kDt;   // a slow pull back along the way in
        Frame f = Step(hand, kForward);
        vMax = std::fmax(vMax, Len(f.probe.bodyLinVel));
        if (!f.probe.embedded) { framesToFree = i; break; }
    }
    Check(framesToFree >= 0, S, Fmt("comes out when pulled back slowly (after %.2f s)", framesToFree * kDt));
    Check(framesToFree < 0 || framesToFree * kDt > 0.2f, S, Fmt("does not slip out at once (%.2f s)", framesToFree * kDt));
    Check(vMax < 3.f, S, Fmt("no fling while pulling: body speed max %.2f m/s", vMax));
}

void PartSwapReleases() {
    const char* S = "part swapped while stuck";
    Fresh();
    ervr::Cfg().physicsBodyStickAll = true;
    auto fs = ThrustIn(3.f);
    if (!fs.back().probe.embedded) { Check(false, S, "blade did not stick"); return; }
    // The game hands a different part (new key) in the stuck one's place, 1 m away (a slot reused).
    kinetic::g_parts = {Torso(202, Vec3{1.0f, 1.2f, 0.8f})};
    float vMax = 0.f; bool released = false; Frame f{};
    for (int i = 0; i < 45; ++i) { f = Step(fs.back().handPos, kForward); vMax = std::fmax(vMax, Len(f.probe.bodyLinVel)); released |= !f.probe.embedded; }
    Check(released, S, "the blade lets go of a part that left");
    // Let go, the arm brings the blade back to the hand (a few m/s); a fling was 95 m/s in game (2a7e6a9).
    Check(vMax < 10.f, S, Fmt("not yanked after it: body speed max %.2f m/s (arm return, not a fling)", vMax));
    Check(Len(f.grip - f.handPos) < 0.1f, S, Fmt("back in the hand 0.5 s later: grip %.2f m off", Len(f.grip - f.handPos)));
}

void PartTeleportReleases() {
    const char* S = "stuck part teleports";
    Fresh();
    ervr::Cfg().physicsBodyStickAll = true;
    auto fs = ThrustIn(3.f);
    if (!fs.back().probe.embedded) { Check(false, S, "blade did not stick"); return; }
    kinetic::g_parts = {Torso(101, Vec3{0, 1.2f, 2.0f})};   // same part, 1.2 m further in one frame
    float vMax = 0.f; bool released = false; Frame f{};
    for (int i = 0; i < 45; ++i) { f = Step(fs.back().handPos, kForward); vMax = std::fmax(vMax, Len(f.probe.bodyLinVel)); released |= !f.probe.embedded; }
    Check(released, S, "the blade lets go when its part jumps");
    Check(vMax < 10.f, S, Fmt("no fling: body speed max %.2f m/s (arm return, not a fling)", vMax));
    Check(Len(f.grip - f.handPos) < 0.1f, S, Fmt("back in the hand 0.5 s later: grip %.2f m off", Len(f.grip - f.handPos)));
}

void ThrustPierces() {
    const char* S = "hard thrust pierces";
    Fresh();
    // The impact lines say why it did or did not pierce (speed, effective mass, energy).
    ervr::Cfg().physicsContactLog = true; ervr::g_verbose = true;
    auto fs = ThrustIn(8.f);
    ervr::g_verbose = false;
    float vMax = 0.f; for (const Frame& f : fs) vMax = std::fmax(vMax, Len(f.probe.bodyLinVel));
    std::printf("    blade body speed max %.2f m/s; cuts %d glances %d sticks %d\n", vMax, fs.back().probe.cuts, fs.back().probe.glances, fs.back().probe.sticks);
    Check(fs.back().probe.pierces > 0 || fs.back().probe.embedded, S, Fmt("an 8 m/s thrust pierces (pierces %d, embedded %d)", fs.back().probe.pierces, (int)fs.back().probe.embedded));
}

void FreeSwingStaysNearHand() {
    const char* S = "free swing";
    Fresh();
    Vec3 hand{0, 1.2f, 0};
    for (int i = 0; i < 30; ++i) Step(hand, kForward);
    float angMax = 0.f, lagMax = 0.f;
    // A fast swing: 180 degrees about y in 0.25 s, then hold.
    for (int i = 0; i <= 45; ++i) {
        const float t = std::fmin(i * kDt / 0.25f, 1.f);
        const Quat q = (Quat::AxisAngle(Vec3{0, 1, 0}, 3.14159f * t) * kForward).Normalized();
        Frame f = Step(hand, q);
        angMax = std::fmax(angMax, AngleDeg(f.handQ, f.bladeQ));
        lagMax = std::fmax(lagMax, Len(f.grip - hand));
    }
    const float cap = ervr::Cfg().physicsSwordMaxAngleDeg;
    Check(angMax <= cap + 5.f, S, Fmt("blade within the overshoot cap of the hand: max %.1f deg (cap %.0f)", angMax, cap));
    Check(lagMax < 0.3f, S, Fmt("grip follows the hand: lag max %.2f m", lagMax));
    // Held still afterwards it settles back on the hand (the "bent sword" stays bent otherwise).
    Frame f{};
    const Quat end = (Quat::AxisAngle(Vec3{0, 1, 0}, 3.14159f) * kForward).Normalized();
    for (int i = 0; i < 90; ++i) f = Step(hand, end);
    Check(AngleDeg(f.handQ, f.bladeQ) < 8.f, S, Fmt("1 s after the swing the blade is back on the hand: %.1f deg off", AngleDeg(f.handQ, f.bladeQ)));
}

void SlashThroughTorso() {
    const char* S = "slash after release";
    Fresh();
    // A sideways slash across a torso with the default (resistance) model: whatever it decides, the blade must not
    // end up flung or bent off the hand.
    kinetic::g_parts = {Torso(303, Vec3{0, 1.2f, 0.75f})};
    Vec3 hand{-0.8f, 1.2f, 0};
    for (int i = 0; i < 30; ++i) Step(hand, kForward);
    float vMax = 0.f;
    for (int i = 0; i < 40; ++i) { hand.x += 4.f * kDt; Frame f = Step(hand, kForward); vMax = std::fmax(vMax, Len(f.probe.bodyLinVel)); }
    Frame f{};
    for (int i = 0; i < 90; ++i) f = Step(hand, kForward);
    std::printf("    resistance %.0f N, damping %.0f N*s/m: cuts %d sticks %d glances %d, embedded %d\n",
                ervr::Cfg().physicsBodyCutResistance, ervr::Cfg().physicsBodyCutDamping, f.probe.cuts, f.probe.sticks,
                f.probe.glances, (int)f.probe.embedded);
    Check(vMax < 15.f, S, Fmt("blade speed stays sane: max %.1f m/s", vMax));
    if (f.probe.embedded) Check(true, S, "it stuck (the hand stayed by it): no bend check");
    else Check(AngleDeg(f.handQ, f.bladeQ) < 8.f, S, Fmt("blade back on the hand 1 s later: %.1f deg off", AngleDeg(f.handQ, f.bladeQ)));
}

// Slashes across a torso at two hand speeds with today's model (fixed 1300 N) and Blade & Sorcery's sword slash
// (no fixed resistance, damper 100 N*s/m): informational - the [phys] blow lines say in / cut through / stuck inside
// and how deep. Only sanity is checked.
void SlashModels() {
    const char* S = "slash models";
    struct M { float res, damp; };
    for (const M m : {M{1300.f, 0.f}, M{0.f, 100.f}}) {
        for (const float speed : {4.f, 10.f}) {
            Fresh();
            ervr::Cfg().physicsBodyCutResistance = m.res;
            ervr::Cfg().physicsBodyCutDamping = m.damp;
            ervr::Cfg().physicsContactLog = true; ervr::g_verbose = true;
            kinetic::g_parts = {Torso(310, Vec3{0, 1.2f, 0.75f})};
            Vec3 hand{-0.9f, 1.2f, 0};
            for (int i = 0; i < 30; ++i) Step(hand, kForward);
            std::printf("    -- resistance %.0f N, damping %.0f N*s/m, hand %.0f m/s sideways\n", m.res, m.damp, speed);
            float vMax = 0.f;
            const int n = (int)(1.8f / (speed * kDt));
            for (int i = 0; i < n; ++i) { hand.x += speed * kDt; Frame f = Step(hand, kForward); vMax = std::fmax(vMax, Len(f.probe.bodyLinVel)); }
            Frame f{};
            for (int i = 0; i < 90; ++i) f = Step(hand, kForward);
            ervr::g_verbose = false;
            std::printf("    blade speed max %.1f m/s, embedded at the end %d\n", vMax, (int)f.probe.embedded);
            Check(vMax < 25.f, S, Fmt("blade speed stays sane: max %.1f m/s", vMax));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) if (!std::strcmp(argv[i], "-v")) ervr::g_verbose = true;
    std::printf("Kinetic sword simulation tests (offline, no game)\n");
    if (!kinetic::SwordRigActive()) { std::printf("  rig not active (no PhysX?)\n"); return 1; }
    const std::vector<std::pair<const char*, std::function<void()>>> all = {
        {"StuckBladeHolds", StuckBladeHolds},
        {"StuckBladePullsOut", StuckBladePullsOut},
        {"PartSwapReleases", PartSwapReleases},
        {"PartTeleportReleases", PartTeleportReleases},
        {"ThrustPierces", ThrustPierces},
        {"FreeSwingStaysNearHand", FreeSwingStaysNearHand},
        {"SlashThroughTorso", SlashThroughTorso},
        {"SlashModels", SlashModels},
    };
    for (auto& [name, fn] : all) { std::printf("%s\n", name); fn(); }
    std::printf("%s: %d check(s) failed\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
