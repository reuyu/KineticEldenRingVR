#include "hand_script.h"
#include "config.h"
#include "game_er.h"
#include "log.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace ervr {
namespace {

struct Key { double t; Vec3 pos; Quat rot; float grip, trigger; };

struct Script {
    bool loaded = false, failed = false, finished = false;
    std::vector<Key> keys[3];   // right, left, head (H)
    double length = 0, loopPeriod = 0;
    int repeat = 1;
    double t0 = -1;          // runtime seconds at start
    double readyAt = -1;     // when the player was first seen in the world
    Vec3 origin; float yaw = 0;
    int pass = -1;
    Pose prev[2];
    double prevT = 0;
};
Script g_s;
std::atomic<bool> g_running{false};

std::wstring ScriptPath(const std::string& name) {
    std::wstring n(name.begin(), name.end());
    if (n.size() > 1 && (n[1] == L':' || n[0] == L'\\' || n[0] == L'/')) return n;
    std::wstring dir = Cfg().iniPath;
    size_t s = dir.find_last_of(L"\\/");
    dir = s == std::wstring::npos ? L"" : dir.substr(0, s + 1);
    return dir + n;
}

bool Load() {
    const std::string& name = Cfg().handScript;
    std::ifstream f(ScriptPath(name));
    if (!f) { LOGW("[handscript] cannot open %s", name.c_str()); return false; }
    std::string line;
    int n = 0, lineNo = 0;
    bool repeatGiven = false;
    while (std::getline(f, line)) {
        ++lineNo;
        size_t c = line.find('#');
        if (c != std::string::npos) line.resize(c);
        std::istringstream ss(line);
        std::string first;
        if (!(ss >> first)) continue;
        if (first == "loop") { ss >> g_s.loopPeriod; continue; }
        if (first == "repeat") { ss >> g_s.repeat; repeatGiven = true; continue; }
        Key k{};
        char hand = 0;
        float yaw = 0, pitch = 0, roll = 0;
        k.t = std::atof(first.c_str());
        if (!(ss >> hand >> k.pos.x >> k.pos.y >> k.pos.z >> yaw >> pitch >> roll >> k.grip >> k.trigger)) {
            LOGW("[handscript] %s line %d unreadable: %s", name.c_str(), lineNo, line.c_str());
            continue;
        }
        k.pos.z = -k.pos.z;   // file: z forward; ervr: -Z forward
        k.rot = Quat::FromEulerYXZ(Deg2Rad(yaw), Deg2Rad(pitch), Deg2Rad(roll));
        // H: the head (the camera), so a run can look at the contact from the side. Same frame as the hands.
        const int h = (hand == 'H' || hand == 'h') ? 2 : (hand == 'L' || hand == 'l') ? HandLeft : HandRight;
        auto& v = g_s.keys[h];
        if (!v.empty() && k.t < v.back().t) { LOGW("[handscript] line %d goes back in time; skipped", lineNo); continue; }
        v.push_back(k);
        if (k.t > g_s.length) g_s.length = k.t;
        ++n;
    }
    if (g_s.loopPeriod > 0 && !repeatGiven) g_s.repeat = 0;   // forever
    if (g_s.loopPeriod > 0 && g_s.loopPeriod < g_s.length) g_s.loopPeriod = g_s.length;
    LOGI("[handscript] %s: %d keyframes (R %zu, L %zu, head %zu), %.2f s, loop %.2f s, passes %d",
         name.c_str(), n, g_s.keys[HandRight].size(), g_s.keys[HandLeft].size(), g_s.keys[2].size(), g_s.length, g_s.loopPeriod,
         g_s.repeat);
    return n > 0;
}

Key Sample(const std::vector<Key>& v, double t) {
    if (t <= v.front().t) return v.front();
    if (t >= v.back().t) return v.back();
    size_t i = 1;
    while (i < v.size() && v[i].t < t) ++i;
    const Key& a = v[i - 1]; const Key& b = v[i];
    const float u = b.t > a.t ? (float)((t - a.t) / (b.t - a.t)) : 1.f;
    Key k;
    k.t = t;
    k.pos = a.pos + (b.pos - a.pos) * u;
    Quat qb = b.rot;
    if (a.rot.x * qb.x + a.rot.y * qb.y + a.rot.z * qb.z + a.rot.w * qb.w < 0) qb = {-qb.x, -qb.y, -qb.z, -qb.w};
    k.rot = Quat{a.rot.x + (qb.x - a.rot.x) * u, a.rot.y + (qb.y - a.rot.y) * u,
                 a.rot.z + (qb.z - a.rot.z) * u, a.rot.w + (qb.w - a.rot.w) * u}.Normalized();
    k.grip = a.grip + (b.grip - a.grip) * u;
    k.trigger = a.trigger + (b.trigger - a.trigger) * u;
    return k;
}

} // namespace

std::atomic<bool> g_frameSet{false};
Vec3 g_frameOrigin; float g_frameYaw = 0.f;
bool HandScriptFrame(Vec3* origin, float* yaw) {
    if (!g_frameSet.load()) return false;
    if (origin) *origin = g_frameOrigin;
    if (yaw) *yaw = g_frameYaw;
    return true;
}

bool HandScriptRunning() { return g_running.load(std::memory_order_relaxed); }
bool HandScriptMovesHead() { return g_running.load(std::memory_order_relaxed) && !g_s.keys[2].empty(); }

void HandScriptPollFailed() {
    if (Cfg().handScript.empty() || g_s.failed || g_s.finished) return;
    static double s_last = -100;
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    const double now = (double)c.QuadPart / (double)f.QuadPart;
    if (now - s_last < 5.0) return;
    s_last = now;
    LOGW("[handscript] waiting: the VR runtime returns no input (XR session not focused?)%s",
         g_s.t0 >= 0 ? " - mid-script, hands frozen" : "");
}

bool HandScriptActive() {
    return !Cfg().handScript.empty() && !g_s.failed && !g_s.finished;
}

void HandScriptApply(VRTracking& tr, VRInputState& in) {
    const Config& c = Cfg();
    if (c.handScript.empty() || g_s.failed || g_s.finished) return;
    if (!g_s.loaded) {
        g_s.loaded = true;
        if (!Load()) { g_s.failed = true; return; }
    }
    if (!GameERPlayerActive()) return;
    if (g_s.readyAt < 0) {
        g_s.readyAt = tr.time;
        LOGI("[handscript] player in the world; starting in %.1f s", c.handScriptDelay);
    }
    if (tr.time - g_s.readyAt < c.handScriptDelay) return;
    if (g_s.t0 < 0) {
        g_s.t0 = tr.time;
        g_s.origin = tr.head.valid ? tr.head.pos : Vec3{0, 1.6f, 0};
        g_s.yaw = tr.head.valid ? tr.head.rot.Yaw() : 0.f;
        g_frameOrigin = g_s.origin; g_frameYaw = g_s.yaw; g_frameSet.store(true);
        LOGI("[handscript] start: head (%.2f %.2f %.2f) yaw %.0f deg, head valid %d",
             g_s.origin.x, g_s.origin.y, g_s.origin.z, Rad2Deg(g_s.yaw), (int)tr.head.valid);
    }
    double t = tr.time - g_s.t0;
    int pass = 0;
    if (g_s.loopPeriod > 0) { pass = (int)(t / g_s.loopPeriod); t = std::fmod(t, g_s.loopPeriod); }
    if ((g_s.repeat > 0 && pass >= g_s.repeat) || (g_s.loopPeriod <= 0 && t > g_s.length + 0.5)) {
        g_s.finished = true;
        g_running.store(false);
        LOGI("[handscript] finished after %d pass(es); live controllers back", pass > 0 ? pass : 1);
        return;
    }
    g_running.store(true, std::memory_order_relaxed);
    if (pass != g_s.pass) { g_s.pass = pass; LOGI("[handscript] pass %d", pass + 1); }

    const Quat frame = Quat::YawQ(g_s.yaw);
    const double dt = tr.time - g_s.prevT;
    for (int h = 0; h < 2; ++h) {
        if (g_s.keys[h].empty()) continue;
        const Key k = Sample(g_s.keys[h], t);
        Pose p;
        p.pos = g_s.origin + frame.Rotate(k.pos);
        p.rot = (frame * k.rot).Normalized();
        p.valid = true;
        if (g_s.prev[h].valid && dt > 1e-4 && dt < 0.1) {
            p.linVel = (p.pos - g_s.prev[h].pos) * (float)(1.0 / dt);
            Quat d = (p.rot * g_s.prev[h].rot.Conj()).Normalized();
            if (d.w < 0) d = {-d.x, -d.y, -d.z, -d.w};
            const float s = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            const float ang = 2.f * std::atan2(s, d.w);
            p.angVel = s > 1e-6f ? Vec3{d.x, d.y, d.z} * (ang / s / (float)dt) : Vec3{};
        }
        g_s.prev[h] = p;
        tr.hand[h] = p;
        in.handTrigger[h] = k.grip;
        in.indexTrigger[h] = k.trigger;
        in.controllerConnected[h] = true;
    }
    // The head, when the script moves it: placed in the script's frame (the start head is its origin), so the
    // hands stay where they are and only the view moves.
    if (!g_s.keys[2].empty()) {
        const Key k = Sample(g_s.keys[2], t);
        tr.head.pos = g_s.origin + frame.Rotate(k.pos);
        tr.head.rot = (frame * k.rot).Normalized();
        tr.head.linVel = Vec3{}; tr.head.angVel = Vec3{};
        tr.head.valid = true;
    }
    g_s.prevT = tr.time;
}
}
