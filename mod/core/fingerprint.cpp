#include "core/fingerprint.h"

#include <algorithm>
#include <map>

#include "core/config.h"

namespace kindred::core {

std::string NormalizePath(const std::string& path) {
    std::string out, seg;
    auto flush = [&]() {
        if (!seg.empty() && seg != ".") {
            if (!out.empty()) out += '/';
            out += seg;
        }
        seg.clear();
    };
    for (char c : path) {
        if (c == '\\' || c == '/') flush();
        else seg += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    flush();
    return out;
}

namespace {
void PutU32(Sha256& h, uint32_t v) {
    const uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    h.Update(b, 4);
}
void PutU64(Sha256& h, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = uint8_t(v >> (8 * i));
    h.Update(b, 8);
}
std::vector<Entry> Normalized(const std::vector<Entry>& in) {
    std::vector<Entry> v = in;
    for (Entry& e : v) e.path = NormalizePath(e.path);
    std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) {
        if (a.path != b.path) return a.path < b.path;
        if (a.size != b.size) return a.size < b.size;
        return a.digest < b.digest;
    });
    return v;
}
}  // namespace

Digest Fingerprint(const std::vector<Entry>& entries, const std::string& salt) {
    const std::vector<Entry> v = Normalized(entries);
    Sha256 h;
    h.Update(std::string("kindred-content-v1\0", 19));
    PutU32(h, static_cast<uint32_t>(salt.size()));
    h.Update(salt);
    PutU32(h, static_cast<uint32_t>(v.size()));
    for (const Entry& e : v) {
        PutU32(h, static_cast<uint32_t>(e.path.size()));
        h.Update(e.path);
        PutU64(h, e.size);
        h.Update(e.digest.data(), e.digest.size());
    }
    return h.Final();
}

DiffResult Diff(const std::vector<Entry>& local, const std::vector<Entry>& remote, size_t maxLines) {
    std::map<std::string, Entry> a, b;
    for (const Entry& e : Normalized(local)) a.emplace(e.path, e);
    for (const Entry& e : Normalized(remote)) b.emplace(e.path, e);
    DiffResult r;
    auto add = [&](const std::string& s) {
        ++r.total;
        if (r.lines.size() < maxLines) r.lines.push_back(s);
    };
    auto ia = a.begin();
    auto ib = b.begin();
    while (ia != a.end() || ib != b.end()) {
        if (ib == b.end() || (ia != a.end() && ia->first < ib->first)) {
            add("only on your side: " + ia->first);
            ++ia;
        } else if (ia == a.end() || ib->first < ia->first) {
            add("missing on your side: " + ib->first);
            ++ib;
        } else {
            const Entry& x = ia->second;
            const Entry& y = ib->second;
            if (x.size != y.size)
                add("different: " + ia->first + " (size " + std::to_string(x.size) + " vs " + std::to_string(y.size) + ")");
            else if (x.digest != y.digest)
                add("different: " + ia->first + " (contents)");
            ++ia;
            ++ib;
        }
    }
    return r;
}

std::vector<Range> SamplingRanges(uint64_t size) {
    constexpr uint64_t MiB = 1ull << 20, K256 = 256ull << 10;
    std::vector<Range> r;
    if (size == 0) return r;
    if (size <= kFullHashLimit) {
        r.push_back({0, size});
        return r;
    }
    r.push_back({0, MiB});
    const uint64_t span = size - 2 * MiB - K256;  // sample starts lie in [1 MiB, 1 MiB + span]
    for (uint64_t i = 1; i <= 6; ++i) r.push_back({MiB + span / 7 * i + (span % 7) * i / 7, K256});
    r.push_back({size - MiB, MiB});
    return r;
}

// ---- modengine.ini ----
namespace {
bool Contains(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }
}  // namespace

ModEngineInfo ParseModEngineIni(const std::string& text) {
    ModEngineInfo info;
    const IniResult ini = ParseIni(text);
    std::optional<std::string> raw;
    int rawRank = 0;  // 3 exact key, 2 override+dir, 1 any directory key in [files]
    for (const IniEntry& e : ini.entries) {
        bool b;
        if (e.key == "usemodoverridedirectory") {
            if (ParseBool(e.value, b)) info.useOverride = b;
        } else if (e.key == "loadlooseparams") {
            if (ParseBool(e.value, b)) info.loadLooseParams = b;
        } else if (e.key == "blocknetworkaccess") {
            if (ParseBool(e.value, b)) info.blockNetworkAccess = b;
        } else if (e.key == "modoverridedirectory") {
            raw = e.value; rawRank = 3;
        } else if (rawRank < 3 && Contains(e.key, "override") && Contains(e.key, "dir") &&
                   e.key.rfind("use", 0) != 0) {
            raw = e.value; rawRank = 2;
        } else if (rawRank < 2 && e.section == "files" && Contains(e.key, "directory") && !Contains(e.key, "chain") &&
                   e.key.rfind("use", 0) != 0) {
            raw = e.value; rawRank = 1;
        }
    }
    if (!info.useOverride) { info.reason = "useModOverrideDirectory=0: no override"; return info; }
    if (!raw || Trim(*raw).empty()) { info.reason = "no override directory configured"; return info; }
    const std::string v = Trim(*raw);
    const bool drive = v.size() >= 2 && v[1] == ':';
    const bool unc = v.size() >= 2 && (v[0] == '\\' || v[0] == '/') && (v[1] == '\\' || v[1] == '/');
    if (drive || unc) {
        info.absolute = true;
        info.overrideDir = v;
    } else {
        // "\SeekerOfFire" means relative to the Game folder (leading separator is not a drive root here).
        std::string n = NormalizePath(v);
        if (n.empty()) { info.reason = "override directory is the game folder itself, ignored"; return info; }
        info.overrideDir = n;
    }
    info.reason = "override directory from modengine.ini";
    return info;
}

std::string ModEngineFingerprintSalt(const ModEngineInfo& info) {
    if (!info.overrideDir && !info.loadLooseParams) return std::string();
    std::string name;
    if (info.overrideDir) {
        std::string n = NormalizePath(*info.overrideDir);
        if (info.absolute) {
            const size_t s = n.rfind('/');
            if (s != std::string::npos) n = n.substr(s + 1);
        }
        name = n;
    }
    return "modengine;override=" + name + ";loose=" + (info.loadLooseParams ? "1" : "0");
}

}  // namespace kindred::core
