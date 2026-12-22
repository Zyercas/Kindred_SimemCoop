#include "rules.h"

#include <algorithm>

namespace kindred::rules {

namespace {

template <typename S>
S Lower(S s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<typename S::value_type>(c - 'A' + 'a');
    return s;
}

std::string Trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\"");
    const size_t b = s.find_last_not_of(" \t\r\"");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

}  // namespace

bool RewriteSavePath(const std::wstring& in, const std::wstring& fromExt, const std::wstring& toExt,
                     std::wstring& out) {
    if (in.empty() || fromExt.empty()) return false;

    size_t nameStart = in.find_last_of(L"\\/");
    nameStart = (nameStart == std::wstring::npos) ? 0 : nameStart + 1;

    const std::wstring name = Lower(in.substr(nameStart));
    const std::wstring ext = Lower(fromExt);

    size_t pos = name.rfind(ext);
    while (pos != std::wstring::npos) {
        const size_t end = pos + ext.size();
        // Must be a whole extension: followed by end of name or another extension (".bak", ".tmp").
        if (pos > 0 && (end == name.size() || name[end] == L'.')) {
            out = in.substr(0, nameStart + pos) + toExt + in.substr(nameStart + end);
            return true;
        }
        if (pos == 0) break;
        pos = name.rfind(ext, pos - 1);
    }
    return false;
}

bool HostIsUnder(const std::string& host, const std::string& domain) {
    std::string h = Lower(host);
    while (!h.empty() && h.back() == '.') h.pop_back();
    const std::string d = Lower(domain);
    if (h.empty() || d.empty()) return false;
    if (h == d) return true;
    return h.size() > d.size() && h[h.size() - d.size() - 1] == '.' &&
           h.compare(h.size() - d.size(), d.size(), d) == 0;
}

int KeyFromName(const std::string& name) {
    const std::string n = Lower(name);
    if (n.size() < 2 || n.size() > 3 || n[0] != 'f') return 0;
    int k = 0;
    for (size_t i = 1; i < n.size(); ++i) {
        if (n[i] < '0' || n[i] > '9') return 0;
        k = k * 10 + (n[i] - '0');
    }
    return k >= 1 && k <= 12 ? 0x6F + k : 0;
}

bool IsValidSaveExtension(const std::wstring& ext) {
    if (ext.size() < 2 || ext.size() > 8) return false;
    for (wchar_t c : ext)
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9'))) return false;
    const std::wstring l = Lower(ext);
    return l != L"sl2" && l != L"co2";
}

int ClampGuests(int guests) {
    return guests < 1 ? 1 : guests > 5 ? 5 : guests;
}

void RemoveDeparted(std::set<uint64_t>& guests, const std::set<uint64_t>& members) {
    for (auto it = guests.begin(); it != guests.end();) {
        if (members.count(*it)) ++it;
        else it = guests.erase(it);
    }
}

uint64_t NextGuest(const std::set<uint64_t>& members, const std::set<uint64_t>& accepted, uint64_t previous) {
    uint64_t first = 0;
    for (uint64_t member : members) {
        if (accepted.count(member)) continue;
        if (member > previous) return member;
        if (!first) first = member;
    }
    return first;
}

bool SessionActivity::Ended(bool active, uint64_t now) {
    if (active) {
        seenActive = true;
        idleDeadline = 0;
    } else if (seenActive && !idleDeadline) {
        idleDeadline = now + 3000;  // allow brief idle gaps during startup and controller changes
    }
    return idleDeadline && now >= idleDeadline;
}

bool PartyTogether(const protocol::Player& host, const std::vector<protocol::Player>& guests) {
    auto known = [](const protocol::Player& p) { return p.settled && p.area != 0 && p.area != 0xFFFFFFFF; };
    auto has = [](const protocol::Player& p, uint32_t area) {
        return std::find(std::begin(p.active), std::end(p.active), area) != std::end(p.active);
    };
    if (!known(host)) return true;
    std::set<uint32_t> areas{host.area};
    for (const protocol::Player& g : guests) {
        if (!known(g)) continue;
        areas.insert(g.area);
        if (!has(host, g.area) || !has(g, host.area)) return false;
    }
    return areas.size() <= 2;
}

unsigned long long ParseConnectLobby(const std::wstring& commandLine) {
    const std::wstring key = L"+connect_lobby";
    const size_t at = Lower(commandLine).find(key);
    if (at == std::wstring::npos) return 0;
    size_t i = at + key.size();
    while (i < commandLine.size() && commandLine[i] == L' ') ++i;
    unsigned long long id = 0;
    size_t digits = 0;
    for (; i < commandLine.size() && commandLine[i] >= L'0' && commandLine[i] <= L'9'; ++i, ++digits) {
        if (digits == 20) return 0;
        const unsigned d = static_cast<unsigned>(commandLine[i] - L'0');
        if (id > (~0ull - d) / 10) return 0;
        id = id * 10 + d;
    }
    return ((id >> 52) & 0xF) == 8 ? id : 0;  // account type 8 = chat/lobby
}

ModEngine ParseModEngine(const std::string& iniText) {
    ModEngine me;
    bool useOverride = true;
    std::string dir;
    size_t pos = 0;
    while (pos < iniText.size()) {
        size_t end = iniText.find('\n', pos);
        if (end == std::string::npos) end = iniText.size();
        const std::string line = Trim(iniText.substr(pos, end - pos));
        pos = end + 1;
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[' || eq == std::string::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, eq)));
        std::string value = Trim(line.substr(eq + 1));
        const size_t comment = value.find(';');
        if (comment != std::string::npos) value = Trim(value.substr(0, comment));
        const bool on = value == "1" || Lower(value) == "true";
        if (key == "usemodoverridedirectory") useOverride = on;
        else if (key == "modoverridedirectory") dir = value;
        else if (key == "blocknetworkaccess") me.blockNetwork = on;
        else if (key == "loadlooseparams") me.looseParams = on;
    }
    while (!dir.empty() && (dir[0] == '\\' || dir[0] == '/') && !(dir.size() > 1 && (dir[1] == '\\' || dir[1] == '/')))
        dir.erase(0, 1);  // "\SeekerOfFire" is relative to the Game folder
    if (useOverride) me.overrideDir.assign(dir.begin(), dir.end());
    return me;
}

}  // namespace kindred::rules
