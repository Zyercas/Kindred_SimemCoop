#include "check.h"
#include "core/lobby.h"

using namespace kindred::core;
using namespace kindred::core::lobby;

TEST(lobby_password_tag) {
    const std::string a = PasswordTag("secret");
    CHECK_EQ(a.size(), kTagHexLen);
    CHECK(IsHex(a, kTagHexLen));
    CHECK_EQ(a, PasswordTag("secret"));
    CHECK(a != PasswordTag("Secret"));
    CHECK(a != PasswordTag("secret "));
    CHECK(PasswordTag("") != a);
    CHECK_EQ(PasswordTag("").size(), kTagHexLen);
    // vector: first 16 bytes of SHA-256("kindred-lobby-v1\0" + pw)
    CHECK_EQ(PasswordTag("x"), ToHex(Sha256::Of(std::string("kindred-lobby-v1\0x", 18)).data(), 16));
}

TEST(lobby_hex_helpers) {
    std::vector<uint8_t> v;
    CHECK(HexDecode("00ffAb", v));
    CHECK((v == std::vector<uint8_t>{0, 255, 0xAB}));
    CHECK(!HexDecode("", v));
    CHECK(!HexDecode("abc", v));
    CHECK(!HexDecode("zz", v));
    CHECK(!IsHex("ab", 4));
    uint32_t p;
    CHECK(ParseProtocol("4294967295", p)); CHECK_EQ(p, 4294967295u);
    CHECK(!ParseProtocol("4294967296", p));
    CHECK(!ParseProtocol("", p));
    CHECK(!ParseProtocol("-1", p));
    CHECK(!ParseProtocol("12345678901", p));
    CHECK(!ParseProtocol("1a", p));
    CHECK_EQ(SanitizeSummary("ok\x01\xff\n!"), std::string("ok!"));
    CHECK_EQ(SanitizeSummary(std::string(500, 'a')).size(), kMaxModSummary);
}

TEST(lobby_roundtrip_and_garbage) {
    LobbyInfo i;
    i.tag = PasswordTag("p");
    i.fingerprint = Sha256::Of("x");
    i.sessionInfo = {1, 2, 3};
    i.modSummary = "SoF 3 files";
    std::map<std::string, std::string> m;
    for (auto& kv : FormatLobbyData(i)) m[kv.first] = kv.second;
    LobbyInfo o;
    std::string err;
    CHECK(ParseLobbyData(m, o, &err));
    CHECK_EQ(o.protocol, kProtocolVersion);
    CHECK_EQ(o.tag, i.tag);
    CHECK(o.fingerprint == i.fingerprint);
    CHECK(o.sessionInfo == i.sessionInfo);
    CHECK_EQ(o.modSummary, i.modSummary);

    const char* keys[] = {kKeyProto, kKeyTag, kKeyFingerprint, kKeySessionInfo};
    for (const char* k : keys) {
        auto bad = m; bad.erase(k);
        CHECK(!ParseLobbyData(bad, o, &err));
        bad = m; bad[k] = "garbage!";
        CHECK(!ParseLobbyData(bad, o, &err));
        bad = m; bad[k] = "";
        CHECK(!ParseLobbyData(bad, o));
    }
    auto bad = m; bad[kKeySessionInfo] = std::string((kMaxSessionInfoBytes + 1) * 2, 'a');
    CHECK(!ParseLobbyData(bad, o));
    bad = m; bad.erase(kKeyMod);
    CHECK(ParseLobbyData(bad, o));
    bad = m; bad[kKeyTag] = std::string(32, 'A');
    CHECK(ParseLobbyData(bad, o));
    CHECK_EQ(o.tag, std::string(32, 'a'));
    CHECK(!ParseLobbyData({}, o));
}
