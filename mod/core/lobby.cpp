#include "core/lobby.h"

namespace kindred::core::lobby {

std::string PasswordTag(const std::string& password) {
    const std::string seed(std::string("kindred-lobby-v1\0", 17) + password);
    const Digest d = Sha256::Of(seed);
    return ToHex(d.data(), 16);
}

static int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool IsHex(const std::string& s, size_t exactLen) {
    if (s.empty()) return false;
    if (exactLen ? s.size() != exactLen : (s.size() & 1)) return false;
    for (char c : s)
        if (HexVal(c) < 0) return false;
    return true;
}

bool HexDecode(const std::string& hex, std::vector<uint8_t>& out) {
    if (!IsHex(hex)) return false;
    std::vector<uint8_t> r(hex.size() / 2);
    for (size_t i = 0; i < r.size(); ++i) r[i] = static_cast<uint8_t>(HexVal(hex[2 * i]) * 16 + HexVal(hex[2 * i + 1]));
    out = std::move(r);
    return true;
}

bool ParseProtocol(const std::string& s, uint32_t& out) {
    if (s.empty() || s.size() > 10) return false;
    uint64_t n = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + static_cast<uint64_t>(c - '0');
    }
    if (n > 0xFFFFFFFFull) return false;
    out = static_cast<uint32_t>(n);
    return true;
}

bool ParseDigestHex(const std::string& s, Digest& out) {
    std::vector<uint8_t> v;
    if (!IsHex(s, 64) || !HexDecode(s, v)) return false;
    for (size_t i = 0; i < 32; ++i) out[i] = v[i];
    return true;
}

std::string SanitizeSummary(const std::string& s) {
    std::string r;
    for (char c : s) {
        if (r.size() >= kMaxModSummary) break;
        const unsigned char u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u <= 0x7E) r += c;
    }
    return r;
}

std::vector<std::pair<std::string, std::string>> FormatLobbyData(const LobbyInfo& i) {
    return {
        {kKeyProto, std::to_string(i.protocol)},
        {kKeyTag, i.tag},
        {kKeyFingerprint, ToHex(i.fingerprint)},
        {kKeySessionInfo, ToHex(i.sessionInfo.data(), i.sessionInfo.size())},
        {kKeyMod, SanitizeSummary(i.modSummary)},
    };
}

bool ParseLobbyData(const std::map<std::string, std::string>& data, LobbyInfo& out, std::string* error) {
    auto fail = [&](const char* m) { if (error) *error = m; return false; };
    auto get = [&](const char* k) -> const std::string* {
        auto it = data.find(k);
        return it == data.end() ? nullptr : &it->second;
    };
    LobbyInfo r;
    const std::string* p = get(kKeyProto);
    if (!p || !ParseProtocol(*p, r.protocol)) return fail("lobby: bad or missing protocol");
    p = get(kKeyTag);
    if (!p || !IsHex(*p, kTagHexLen)) return fail("lobby: bad or missing password tag");
    for (char c : *p) r.tag += (c >= 'A' && c <= 'F') ? static_cast<char>(c - 'A' + 'a') : c;
    p = get(kKeyFingerprint);
    if (!p || !ParseDigestHex(*p, r.fingerprint)) return fail("lobby: bad or missing fingerprint");
    p = get(kKeySessionInfo);
    if (!p || p->size() > kMaxSessionInfoBytes * 2 || !HexDecode(*p, r.sessionInfo))
        return fail("lobby: bad or missing session info");
    p = get(kKeyMod);
    if (p) r.modSummary = SanitizeSummary(*p);
    out = std::move(r);
    return true;
}

}  // namespace kindred::core::lobby
