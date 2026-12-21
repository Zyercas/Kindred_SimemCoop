#include "core/config.h"

#include <set>

namespace kindred::core {

std::string ToLowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; };
    while (b < e && ws(s[b])) ++b;
    while (e > b && ws(s[e - 1])) --e;
    return s.substr(b, e - b);
}

bool ParseBool(const std::string& s, bool& out) {
    const std::string v = ToLowerAscii(Trim(s));
    if (v == "1" || v == "true" || v == "yes" || v == "on") { out = true; return true; }
    if (v == "0" || v == "false" || v == "no" || v == "off") { out = false; return true; }
    return false;
}

bool ParseInt(const std::string& s, long long& out) {
    const std::string v = Trim(s);
    size_t i = 0;
    bool neg = false;
    if (i < v.size() && (v[i] == '+' || v[i] == '-')) neg = v[i++] == '-';
    if (i >= v.size()) return false;
    long long n = 0;
    for (; i < v.size(); ++i) {
        if (v[i] < '0' || v[i] > '9') return false;
        n = n * 10 + (v[i] - '0');
        if (n > 1000000000000LL) return false;
    }
    out = neg ? -n : n;
    return true;
}

IniResult ParseIni(const std::string& text) {
    IniResult r;
    size_t pos = 0;
    if (text.size() >= 3 && static_cast<uint8_t>(text[0]) == 0xEF && static_cast<uint8_t>(text[1]) == 0xBB &&
        static_cast<uint8_t>(text[2]) == 0xBF)
        pos = 3;
    std::string section;
    int lineNo = 0;
    while (pos <= text.size()) {
        size_t end = pos;
        while (end < text.size() && text[end] != '\n' && text[end] != '\r') ++end;
        const std::string raw = text.substr(pos, end - pos);
        // CRLF counts as one line break
        if (end < text.size() && text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n') ++end;
        pos = end + 1;
        ++lineNo;
        const std::string line = Trim(raw);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            const size_t close = line.find(']');
            if (close == std::string::npos) {
                r.warnings.push_back("line " + std::to_string(lineNo) + ": malformed section header, ignored");
                section = "?";  // swallow keys of the broken section
                continue;
            }
            section = ToLowerAscii(Trim(line.substr(1, close - 1)));
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            r.warnings.push_back("line " + std::to_string(lineNo) + ": expected key = value, ignored");
            continue;
        }
        IniEntry e;
        e.section = section;
        e.key = ToLowerAscii(Trim(line.substr(0, eq)));
        e.line = lineNo;
        std::string v = Trim(line.substr(eq + 1));
        if (!v.empty() && v[0] == '"') {
            const size_t q = v.find('"', 1);
            if (q == std::string::npos) {
                r.warnings.push_back("line " + std::to_string(lineNo) + ": unterminated quote");
                v = Trim(v.substr(1));
            } else {
                v = v.substr(1, q - 1);
            }
        } else {
            for (size_t i = 1; i < v.size(); ++i) {
                if ((v[i] == ';' || v[i] == '#') && (v[i - 1] == ' ' || v[i - 1] == '\t')) {
                    v = Trim(v.substr(0, i));
                    break;
                }
            }
        }
        e.value = v;
        if (e.key.empty()) {
            r.warnings.push_back("line " + std::to_string(lineNo) + ": empty key, ignored");
            continue;
        }
        r.entries.push_back(std::move(e));
    }
    return r;
}

bool IsValidSaveExtension(const std::string& ext) {
    if (ext.size() < 2 || ext.size() > 8) return false;
    for (char c : ext) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!ok) return false;
    }
    const std::string l = ToLowerAscii(ext);
    return l != "sl2" && l != "co2";
}

namespace {
struct KeyDef { const char* name; int vk; };
const KeyDef kKeys[] = {
    {"F1", 0x70}, {"F2", 0x71}, {"F3", 0x72}, {"F4", 0x73}, {"F5", 0x74}, {"F6", 0x75},
    {"F7", 0x76}, {"F8", 0x77}, {"F9", 0x78}, {"F10", 0x79}, {"F11", 0x7A}, {"F12", 0x7B},
    {"Insert", 0x2D}, {"Home", 0x24}, {"PageUp", 0x21}, {"Delete", 0x2E}, {"End", 0x23}, {"PageDown", 0x22},
    {"Numpad0", 0x60}, {"Numpad1", 0x61}, {"Numpad2", 0x62}, {"Numpad3", 0x63}, {"Numpad4", 0x64},
    {"Numpad5", 0x65}, {"Numpad6", 0x66}, {"Numpad7", 0x67}, {"Numpad8", 0x68}, {"Numpad9", 0x69},
};
const KeyDef* FindKey(const std::string& name) {
    const std::string n = ToLowerAscii(Trim(name));
    for (const KeyDef& k : kKeys)
        if (ToLowerAscii(k.name) == n) return &k;
    return nullptr;
}
}  // namespace

int VirtualKeyFromName(const std::string& name) {
    const KeyDef* k = FindKey(name);
    return k ? k->vk : 0;
}
std::string CanonicalKeyName(const std::string& name) {
    const KeyDef* k = FindKey(name);
    return k ? k->name : "";
}

namespace {

class Applier {
public:
    ConfigResult res;
    std::set<std::string> seen;

    void Warn(int line, const std::string& msg) { res.warnings.push_back("line " + std::to_string(line) + ": " + msg); }

    void Boolean(const IniEntry& e, bool& dst, bool def) {
        bool b;
        if (ParseBool(e.value, b)) dst = b;
        else { dst = def; Warn(e.line, "'" + e.key + "' expects true/false, got '" + e.value + "'; using default"); }
    }

    void Apply(const IniEntry& e) {
        Config& c = res.config;
        const std::string id = e.section + "." + e.key;
        const bool dup = !seen.insert(id).second;
        if (dup) Warn(e.line, "duplicate '" + id + "', last one wins");
        auto B = [&](bool& dst, bool def) { Boolean(e, dst, def); };
        if (e.section == "session") {
            if (e.key == "password") {
                std::string p = e.value;
                if (p.size() > 64) { p.resize(64); Warn(e.line, "password longer than 64 characters, truncated"); }
                c.session.password = p;
            } else if (e.key == "max_guests") {
                long long n;
                if (!ParseInt(e.value, n)) { c.session.maxGuests = 3; Warn(e.line, "max_guests is not a number; using 3"); }
                else if (n < 1 || n > 3) { c.session.maxGuests = n < 1 ? 1 : 3; Warn(e.line, "max_guests must be 1..3; clamped"); }
                else c.session.maxGuests = static_cast<int>(n);
            } else if (e.key == "host_key" || e.key == "join_key" || e.key == "leave_key") {
                std::string& dst = e.key == "host_key" ? c.session.hostKey : e.key == "join_key" ? c.session.joinKey : c.session.leaveKey;
                const std::string canon = CanonicalKeyName(e.value);
                if (canon.empty()) {
                    dst = e.key == "host_key" ? "F9" : e.key == "join_key" ? "F10" : "F11";
                    Warn(e.line, "unknown key name '" + e.value + "' for " + e.key + "; using " + dst);
                } else dst = canon;
            } else Unknown(e);
        } else if (e.section == "rules") {
            if (e.key == "sync_world_progress") B(c.rules.syncWorldProgress, true);
            else if (e.key == "send_home_on_boss_kill") B(c.rules.sendHomeOnBossKill, false);
            else if (e.key == "send_home_on_host_death") B(c.rules.sendHomeOnHostDeath, false);
            else if (e.key == "phantom_respawn_at_bonfire") B(c.rules.phantomRespawnAtBonfire, true);
            else if (e.key == "allow_invasions") B(c.rules.allowInvasions, false);
            else Unknown(e);
        } else if (e.section == "compat") {
            if (e.key == "require_same_content") B(c.compat.requireSameContent, true);
            else if (e.key == "extra_content_paths") ExtraPaths(e);
            else Unknown(e);
        } else if (e.section == "save") {
            if (e.key == "extension") {
                std::string v = Trim(e.value);
                if (!v.empty() && v[0] == '.') v.erase(0, 1);  // tolerate ".kc2"
                if (IsValidSaveExtension(v)) c.save.extension = ToLowerAscii(v);
                else {
                    c.save.extension = "kc2";
                    Warn(e.line, "save extension '" + e.value + "' is invalid (2-8 letters/digits, not sl2 or co2); using kc2");
                }
            } else Unknown(e);
        } else if (e.section == "log") {
            if (e.key == "level") {
                const std::string v = ToLowerAscii(e.value);
                if (v == "debug") c.log.level = LogLevel::Debug;
                else if (v == "info") c.log.level = LogLevel::Info;
                else if (v == "warn" || v == "warning") c.log.level = LogLevel::Warn;
                else if (v == "error") c.log.level = LogLevel::Error;
                else { c.log.level = LogLevel::Info; Warn(e.line, "log level must be debug/info/warn/error; using info"); }
            } else Unknown(e);
        } else if (e.section == "debug") {
            if (e.key == "observers") B(c.debug.observers, true);
            else Unknown(e);
        } else if (e.section == "?") {
            // inside a malformed section header: already warned
        } else {
            Warn(e.line, e.section.empty() ? "'" + e.key + "' is outside any [section], ignored"
                                           : "unknown section [" + e.section + "], ignored");
        }
    }

private:
    void Unknown(const IniEntry& e) { Warn(e.line, "unknown key '" + e.key + "' in [" + e.section + "], ignored"); }

    void ExtraPaths(const IniEntry& e) {
        std::vector<std::string> out;
        size_t i = 0;
        const std::string& v = e.value;
        while (i <= v.size()) {
            size_t j = v.find(',', i);
            if (j == std::string::npos) j = v.size();
            std::string p = Trim(v.substr(i, j - i));
            i = j + 1;
            if (p.empty()) continue;
            if (p.size() > 260) { Warn(e.line, "extra content path too long, ignored"); continue; }
            if (p[0] == '/' || p[0] == '\\' || p.find(':') != std::string::npos) {
                Warn(e.line, "extra content path '" + p + "' must be relative to the Game folder, ignored");
                continue;
            }
            bool bad = false;
            std::string seg;
            for (size_t k = 0; k <= p.size(); ++k) {
                if (k == p.size() || p[k] == '/' || p[k] == '\\') { if (seg == "..") bad = true; seg.clear(); }
                else seg += p[k];
            }
            if (bad) { Warn(e.line, "extra content path '" + p + "' may not contain '..', ignored"); continue; }
            if (out.size() >= 32) { Warn(e.line, "at most 32 extra content paths, rest ignored"); break; }
            out.push_back(p);
        }
        res.config.compat.extraContentPaths = out;  // last duplicate wins
    }
};

}  // namespace

ConfigResult ParseConfig(const std::string& text) {
    Applier a;
    IniResult ini = ParseIni(text);
    a.res.warnings = ini.warnings;
    for (const IniEntry& e : ini.entries) a.Apply(e);
    return a.res;
}

std::vector<uint8_t> EncodeRules(const Config::Rules& r) {
    uint32_t f = 0;
    if (r.syncWorldProgress) f |= 1u << 0;
    if (r.sendHomeOnBossKill) f |= 1u << 1;
    if (r.sendHomeOnHostDeath) f |= 1u << 2;
    if (r.phantomRespawnAtBonfire) f |= 1u << 3;
    if (r.allowInvasions) f |= 1u << 4;
    return {1, 4, 0, static_cast<uint8_t>(f), static_cast<uint8_t>(f >> 8), static_cast<uint8_t>(f >> 16),
            static_cast<uint8_t>(f >> 24)};
}

bool DecodeRules(const uint8_t* d, size_t n, Config::Rules& out, std::string* error) {
    auto fail = [&](const char* m) { if (error) *error = m; return false; };
    if (!d || n < 3) return fail("rules: too short");
    if (n > kMaxRulesBytes) return fail("rules: too long");
    if (d[0] != 1) return fail("rules: unsupported version");
    const size_t body = static_cast<size_t>(d[1]) | (static_cast<size_t>(d[2]) << 8);
    if (3 + body != n) return fail("rules: length mismatch");
    if (body < 4) return fail("rules: body too short");
    const uint32_t f = d[3] | (uint32_t(d[4]) << 8) | (uint32_t(d[5]) << 16) | (uint32_t(d[6]) << 24);
    Config::Rules r;
    r.syncWorldProgress = f & (1u << 0);
    r.sendHomeOnBossKill = f & (1u << 1);
    r.sendHomeOnHostDeath = f & (1u << 2);
    r.phantomRespawnAtBonfire = f & (1u << 3);
    r.allowInvasions = f & (1u << 4);
    out = r;
    return true;
}

}  // namespace kindred::core
