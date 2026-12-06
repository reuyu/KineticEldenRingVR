#include "flver_weapons.h"
#include "game_archive.h"
#include "log.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <mutex>
#include <thread>

namespace kinetic {
namespace {

struct ModelInfo { bool done = false, ok = false; std::vector<FlverWeaponBit> bits; };
std::mutex g_mtx;
std::map<int, ModelInfo> g_models;

template <class T> bool Get(const std::vector<uint8_t>& b, size_t off, T& out) {
    if (off > b.size() || b.size() - off < sizeof(T)) return false;
    std::memcpy(&out, b.data() + off, sizeof(T));
    return true;
}
std::string Str(const std::vector<uint8_t>& b, size_t off, bool wide) {
    std::string s;
    if (wide) {
        for (size_t c = off; c + 1 < b.size() && s.size() < 128; c += 2) {
            const uint16_t ch = (uint16_t)(b[c] | (b[c + 1] << 8));
            if (!ch) break;
            if (ch == 0xFF03) s.push_back('#');                       // full-width number sign
            else if (ch >= 0xFF10 && ch <= 0xFF19) s.push_back((char)('0' + ch - 0xFF10));   // full-width digits
            else s.push_back(ch < 0x80 ? (char)ch : '?');
        }
    } else {
        for (size_t c = off; c < b.size() && b[c] && s.size() < 128; ++c) s.push_back((char)b[c]);
    }
    return s;
}
// "#NN#..." -> NN, else -1.
int GroupOf(const std::string& m) {
    if (m.size() < 3 || m[0] != '#') return -1;
    size_t i = 1; int v = 0;
    while (i < m.size() && m[i] >= '0' && m[i] <= '9' && i < 4) v = v * 10 + (m[i++] - '0');
    return (i > 1 && i < m.size() && m[i] == '#') ? v : -1;
}

// BND4: the first file whose name ends with ".flver".
bool FindFlver(const std::vector<uint8_t>& b, std::vector<uint8_t>& flver, std::string& why) {
    if (b.size() < 0x40 || std::memcmp(b.data(), "BND4", 4) != 0) { why = "not a BND4"; return false; }
    int32_t count = 0; int64_t hsize = 0;
    Get(b, 0x0C, count); Get(b, 0x20, hsize);
    const bool unicode = b[0x30] != 0;
    const uint8_t format = b[0x31];
    LOGI("[flver] bnd4: %d file(s), entry size %lld, unicode %d, format 0x%02x", count, (long long)hsize, (int)unicode, format);
    if (hsize != 36 && hsize != 40 && hsize != 32) { why = "unknown BND4 entry size"; return false; }
    for (int32_t k = 0; k < count && k < 512; ++k) {
        const size_t o = 0x40 + (size_t)k * (size_t)hsize;
        int64_t comp = 0; uint32_t offset = 0, nameAt = 0;
        // 36: flags 8, compressed 8, uncompressed 8, offset 4, id 4, name 4. 40: the same with a long offset.
        // 32: flags 8, compressed 8, uncompressed 8, offset 4, name 4 (no ids).
        if (!Get(b, o + 8, comp)) break;
        if (hsize == 36) { Get(b, o + 24, offset); Get(b, o + 32, nameAt); }
        else if (hsize == 40) { int64_t off64 = 0; Get(b, o + 24, off64); offset = (uint32_t)off64; Get(b, o + 36, nameAt); }
        else { Get(b, o + 24, offset); Get(b, o + 28, nameAt); }
        const std::string name = Str(b, nameAt, unicode);
        if (name.size() < 6 || _stricmp(name.c_str() + name.size() - 6, ".flver") != 0) continue;
        if (comp <= 0 || (size_t)offset + (size_t)comp > b.size()) { why = "flver entry out of range"; return false; }
        flver.assign(b.begin() + offset, b.begin() + offset + (size_t)comp);
        LOGI("[flver] %s: %lld bytes", name.c_str(), (long long)comp);
        return true;
    }
    why = "no .flver in the binder";
    return false;
}

bool ParseFlver(int model, const std::vector<uint8_t>& f, std::vector<FlverWeaponBit>& out, std::string& why) {
    if (f.size() < 0x80 || std::memcmp(f.data(), "FLVER\0", 6) != 0 || f[6] != 'L') { why = "not a little-endian FLVER"; return false; }
    int32_t version = 0, dummies = 0, materials = 0, bones = 0, meshes = 0;
    Get(f, 0x08, version); Get(f, 0x14, dummies); Get(f, 0x18, materials); Get(f, 0x1C, bones); Get(f, 0x20, meshes);
    const bool wide = f[0x49] != 0;
    LOGI("[flver] c%04d: version 0x%x, %d dummies, %d materials, %d bones, %d meshes, unicode %d", model, version, dummies, materials,
         bones, meshes, (int)wide);
    if (dummies < 0 || materials < 0 || bones < 0 || meshes < 0 || dummies > 4096 || materials > 4096 || bones > 4096 || meshes > 4096) {
        why = "implausible counts"; return false;
    }
    const size_t matAt = 0x80 + (size_t)dummies * 0x40, boneAt = matAt + (size_t)materials * 0x20, meshAt = boneAt + (size_t)bones * 0x80;
    if (meshAt + (size_t)meshes * 0x30 > f.size()) { why = "tables run past the file"; return false; }
    std::vector<std::string> mat(materials), bone(bones);
    std::vector<int> parent(bones, -1);
    for (int i = 0; i < materials; ++i) { int32_t n = 0; Get(f, matAt + (size_t)i * 0x20, n); mat[i] = Str(f, (size_t)n, wide); }
    for (int i = 0; i < bones; ++i) {
        int32_t n = 0; int16_t par = -1;
        Get(f, boneAt + (size_t)i * 0x80 + 0x0C, n); bone[i] = Str(f, (size_t)n, wide);
        Get(f, boneAt + (size_t)i * 0x80 + 0x1C, par);   // FLVER2 bone: int16 parent index at +0x1C
        parent[i] = par;
    }
    // Run 10 (c4311, version 0x2001a): weapon meshes have no bone list and their default bone is the mesh's own
    // node ("spear", "Shield", ...), so climb its parents to the first *Weapon* bone (R_Weapon_Spear, ...).
    auto weaponAbove = [&](int bi) -> int {
        for (int hop = 0; hop < 32 && bi >= 0 && bi < bones; ++hop, bi = parent[bi])
            if (bone[bi].find("Weapon") != std::string::npos) return bi;
        return -1;
    };
    // Run 14 (c4311): the weapon mesh nodes are FLVER roots (no parent), so the hierarchy says nothing about which
    // bone carries them. Their names do: material "#04#_Spear" / node "spear" and bone "R_Weapon_Spear". Match the
    // part after "Weapon_" case-insensitively to the material's name after "#NN#_", or to the node name (a trailing
    // "_2" dropped). Ctrl_* and sheath bones are not carriers.
    auto lower = [](std::string x) { for (char& ch : x) ch = (char)std::tolower((unsigned char)ch); return x; };
    std::map<std::string, int> carrier;   // "spear" -> index of R_Weapon_Spear
    for (int i = 0; i < bones; ++i) {
        const std::string b = lower(bone[i]);
        const size_t w = b.find("weapon_");
        if (w == std::string::npos || b.rfind("ctrl_", 0) == 0 || b.find("sheath") != std::string::npos || b.find("steath") != std::string::npos) continue;
        carrier.emplace(b.substr(w + 7), i);
    }
    auto byName = [&](const std::string& material, int node) -> int {
        std::string key = material;
        const size_t h = key.find('#', 1);
        key = h != std::string::npos ? key.substr(h + 1) : std::string();
        if (!key.empty() && key[0] == '_') key.erase(0, 1);
        auto it = carrier.find(lower(key));
        if (!key.empty() && it != carrier.end()) return it->second;
        if (node >= 0 && node < bones) {
            std::string n = lower(bone[node]);
            const size_t u = n.find_last_of('_');
            it = carrier.find(n);
            if (it != carrier.end()) return it->second;
            if (u != std::string::npos && u + 1 < n.size() && std::isdigit((unsigned char)n[u + 1])) {
                it = carrier.find(n.substr(0, u));
                if (it != carrier.end()) return it->second;
            }
        }
        return -1;
    };
    std::set<std::pair<std::string, int>> found;
    std::set<int> meshNodes;   // default bones of weapon meshes that reached no *Weapon* bone
    for (int i = 0; i < meshes; ++i) {
        const size_t o = meshAt + (size_t)i * 0x30;
        uint8_t dynamic = 0; int32_t mi = -1, def = -1, nb = 0, boneOff = 0;
        Get(f, o, dynamic); Get(f, o + 4, mi); Get(f, o + 0x10, def); Get(f, o + 0x14, nb); Get(f, o + 0x1C, boneOff);
        const std::string m = (mi >= 0 && mi < materials) ? mat[mi] : "?";
        // The bones this mesh hangs off: its default bone, and its own bone list when it has one.
        std::string names;
        std::vector<int> idx;
        if (def >= 0 && def < bones) idx.push_back(def);
        for (int j = 0; j < nb && j < 64; ++j) { int32_t bi = -1; if (Get(f, (size_t)boneOff + 4 * (size_t)j, bi) && bi >= 0 && bi < bones) idx.push_back(bi); }
        std::set<int> weap;
        for (int bi : idx) {
            if (!names.empty()) names += ",";
            names += bone[bi];
            const int w = weaponAbove(bi);
            if (w >= 0) weap.insert(w);
        }
        const int g = GroupOf(m);
        bool named = false;
        if (weap.empty() && g >= 0) {
            const int w = byName(m, def);
            if (w >= 0) { weap.insert(w); named = true; }
        }
        std::string under;
        for (int w : weap) { under += under.empty() ? (named ? " carried by (by name) " : " under ") : ","; under += bone[w]; }
        if (i < 160) LOGI("[flver] c%04d mesh %d: material \"%s\" (group %d), dynamic %d, default bone %d, %d bone(s): %s%s", model, i,
                          m.c_str(), g, (int)dynamic, def, nb, names.c_str(), under.c_str());
        if (g < 0) continue;
        for (int w : weap) found.emplace(bone[w], g);
        // Run 12: no weapon mesh climbed to a *Weapon* bone. Show where each chain goes (index:name up to the root).
        if (weap.empty() && def >= 0 && def < bones) {
            std::string chain;
            int bi = def;
            for (int hop = 0; hop < 12 && bi >= 0 && bi < bones; ++hop, bi = parent[bi]) {
                char b[96]; std::snprintf(b, sizeof(b), "%s%d:%s", chain.empty() ? "" : " <- ", bi, bone[bi].c_str()); chain += b;
            }
            if (bi >= bones) chain += " <- (out of range)";
            LOGI("[flver] c%04d mesh %d (group %d) bone chain: %s", model, i, g, chain.c_str());
            meshNodes.insert(def);
        }
    }
    {
        std::string wb;
        for (int i = 0; i < bones; ++i)
            if (bone[i].find("Weapon") != std::string::npos || bone[i].find("weapon") != std::string::npos) {
                char b[96]; std::snprintf(b, sizeof(b), " %d:%s(parent %d)", i, bone[i].c_str(), parent[i]); wb += b;
            }
        LOGI("[flver] c%04d bones named *Weapon*:%s", model, wb.empty() ? " none" : wb.c_str());
        // Dummies (0x40 each from 0x80): int16 parent bone at +0x1E, int16 attach bone at +0x2C. Those on the weapon
        // mesh nodes may name the bone each weapon is carried on.
        int shown = 0;
        for (int d = 0; d < dummies && shown < 40; ++d) {
            const size_t o = 0x80 + (size_t)d * 0x40;
            int16_t ref = -1, par = -1, att = -1;
            Get(f, o + 0x1C, ref); Get(f, o + 0x1E, par); Get(f, o + 0x2C, att);
            if (!meshNodes.count(par) && !meshNodes.count(att)) continue;
            ++shown;
            LOGI("[flver] c%04d dummy %d ref %d: parent %d:%s, attach %d:%s", model, d, ref, par,
                 par >= 0 && par < bones ? bone[par].c_str() : "-", att, att >= 0 && att < bones ? bone[att].c_str() : "-");
        }
    }
    for (const auto& kv : found) out.push_back(FlverWeaponBit{kv.first, kv.second});
    std::string list;
    for (const auto& w : out) { char buf[96]; std::snprintf(buf, sizeof(buf), " %s=bit %d", w.bone.c_str(), w.bit); list += buf; }
    LOGI("[flver] c%04d weapon bones by draw-mask bit:%s", model, list.empty() ? " none found" : list.c_str());
    return true;
}

void ReadModel(int model) {
    char path[64];
    std::snprintf(path, sizeof(path), "/chr/c%04d.chrbnd.dcx", model);
    std::vector<uint8_t> bnd, flver;
    std::vector<FlverWeaponBit> bits;
    std::string why;
    bool ok = ervr::ArchiveReadFile(path, bnd, &why) && FindFlver(bnd, flver, why) && ParseFlver(model, flver, bits, why);
    if (!ok) LOGW("[flver] c%04d: %s (%s)", model, why.c_str(), path);
    std::lock_guard<std::mutex> g(g_mtx);
    ModelInfo& mi = g_models[model];
    mi.done = true; mi.ok = ok; mi.bits = std::move(bits);
}

}  // namespace

void FlverWeaponsRequest(int model) {
    if (model <= 0 || model > 9999) return;
    {
        std::lock_guard<std::mutex> g(g_mtx);
        if (g_models.count(model)) return;
        g_models[model] = ModelInfo{};
    }
    std::thread([model] { ReadModel(model); }).detach();
}

bool FlverWeaponBits(int model, std::vector<FlverWeaponBit>& out) {
    std::lock_guard<std::mutex> g(g_mtx);
    auto it = g_models.find(model);
    if (it == g_models.end() || !it->second.done || !it->second.ok) return false;
    out = it->second.bits;
    return true;
}

}  // namespace kinetic
