// Unit tests for the platform-independent rules.
#include <cstdio>
#include <string>

#include "rules.h"

using namespace kindred;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

static std::wstring Rewrite(const std::wstring& in, const std::wstring& from = L".sl2", const std::wstring& to = L".kc2") {
    std::wstring out;
    return rules::RewriteSavePath(in, from, to, out) ? out : L"<unchanged>";
}

static void TestSavePaths() {
    const std::wstring dir = L"C:\\Users\\me\\AppData\\Roaming\\DarkSoulsII\\0110000100000000\\";
    CHECK(Rewrite(dir + L"DS2SOFS0000.sl2") == dir + L"DS2SOFS0000.kc2");
    CHECK(Rewrite(dir + L"DS2SOFS0000.SL2") == dir + L"DS2SOFS0000.kc2");         // case-insensitive
    CHECK(Rewrite(dir + L"DS2SOFS0000.sl2.bak") == dir + L"DS2SOFS0000.kc2.bak");  // backups follow
    CHECK(Rewrite(dir + L"DS2SOFS0000.sl2.tmp") == dir + L"DS2SOFS0000.kc2.tmp");
    CHECK(Rewrite(L"D:/saves/DS2SOFS0000.sl2") == L"D:/saves/DS2SOFS0000.kc2");    // forward slashes
    CHECK(Rewrite(L"\\\\?\\C:\\x\\DS2SOFS0000.sl2") == L"\\\\?\\C:\\x\\DS2SOFS0000.kc2");

    // Must NOT touch these.
    CHECK(Rewrite(dir + L"DS2SOFS0000.co2") == L"<unchanged>");               // Seamless Co-op save
    CHECK(Rewrite(dir + L"DS2SOFS0000.kc2") == L"<unchanged>");               // already ours
    CHECK(Rewrite(dir + L"DS2SOFS0000.sl2x") == L"<unchanged>");              // different extension
    CHECK(Rewrite(L"C:\\game\\file.sl2folder\\data.bin") == L"<unchanged>");  // only the file name counts
    CHECK(Rewrite(L"C:\\game\\.sl2") == L"<unchanged>");                      // no base name
    CHECK(Rewrite(L"C:\\Game\\Param\\enemyparam.param") == L"<unchanged>");
    CHECK(Rewrite(L"") == L"<unchanged>");
}

static void TestHosts() {
    const std::string d = "fromsoftware-game.net";
    CHECK(rules::HostIsUnder("fromsoftware-game.net", d));
    CHECK(rules::HostIsUnder("login.fromsoftware-game.net", d));
    CHECK(rules::HostIsUnder("A.B.FromSoftware-Game.NET.", d));      // case + trailing dot
    CHECK(!rules::HostIsUnder("notfromsoftware-game.net", d));       // not a subdomain
    CHECK(!rules::HostIsUnder("fromsoftware-game.net.evil.com", d));
    CHECK(!rules::HostIsUnder("api.steampowered.com", d));           // Steam must keep working
    CHECK(!rules::HostIsUnder("", d));
}

static void TestSmallParsers() {
    CHECK(rules::KeyFromName("F9") == 0x78);
    CHECK(rules::KeyFromName("f10") == 0x79);
    CHECK(rules::KeyFromName("F7") == 0x76);
    CHECK(rules::KeyFromName("F12") == 0x7B);
    CHECK(rules::KeyFromName("F13") == 0);
    CHECK(rules::KeyFromName("F0") == 0);
    CHECK(rules::KeyFromName("Insert") == 0);
    CHECK(rules::KeyFromName("") == 0);

    CHECK(rules::IsValidSaveExtension(L"kc2"));
    CHECK(rules::IsValidSaveExtension(L"kc2sof"));
    CHECK(!rules::IsValidSaveExtension(L"sl2"));
    CHECK(!rules::IsValidSaveExtension(L"CO2"));
    CHECK(!rules::IsValidSaveExtension(L"k"));
    CHECK(!rules::IsValidSaveExtension(L"kc2.bak"));
    CHECK(!rules::IsValidSaveExtension(L"toolongext"));

    CHECK(rules::ParseConnectLobby(L"DarkSoulsII.exe +connect_lobby 109775243946604144") == 109775243946604144ull);
    CHECK(rules::ParseConnectLobby(L"x +connect_lobby  109775243946604144 -foo") == 109775243946604144ull);
    CHECK(rules::ParseConnectLobby(L"DarkSoulsII.exe") == 0);
    CHECK(rules::ParseConnectLobby(L"+connect_lobby 76561197960287930") == 0);  // a user id, not a lobby
    CHECK(rules::ParseConnectLobby(L"+connect_lobby 99999999999999999999999") == 0);

    const auto me = rules::ParseModEngine(
        "[files]\r\nuseModOverrideDirectory=1\r\nmodOverrideDirectory=\"\\SeekerOfFire_Seamless\"\r\n"
        "loadLooseParams=1 ; comment\r\n[online]\r\nblockNetworkAccess=0\r\n");
    CHECK(me.overrideDir == L"SeekerOfFire_Seamless");
    CHECK(me.looseParams);
    CHECK(!me.blockNetwork);
    CHECK(rules::ParseModEngine("blockNetworkAccess=1\nuseModOverrideDirectory=0\nmodOverrideDirectory=\\mods\n").blockNetwork);
    CHECK(rules::ParseModEngine("useModOverrideDirectory=0\nmodOverrideDirectory=\\mods\n").overrideDir.empty());
    CHECK(rules::ParseModEngine("modOverrideDirectory=D:\\Mods\\SoF\n").overrideDir == L"D:\\Mods\\SoF");
    CHECK(rules::ParseModEngine("").overrideDir.empty());
}

static void TestSessions() {
    CHECK(rules::ClampGuests(-1) == 1);
    CHECK(rules::ClampGuests(0) == 1);
    CHECK(rules::ClampGuests(1) == 1);
    CHECK(rules::ClampGuests(3) == 3);
    CHECK(rules::ClampGuests(5) == 5);
    CHECK(rules::ClampGuests(6) == 5);

    const std::set<uint64_t> members{10, 20, 30};
    CHECK(rules::NextGuest({}, {}, 0) == 0);
    CHECK(rules::NextGuest(members, {}, 0) == 10);
    CHECK(rules::NextGuest(members, {20}, 10) == 30);  // refusal doesn't block later guests
    CHECK(rules::NextGuest(members, {20, 30}, 30) == 10);  // retry
    CHECK(rules::NextGuest(members, {20, 30}, 10) == 10);
    CHECK(rules::NextGuest(members, members, 30) == 0);

    auto accepted = members;
    rules::RemoveDeparted(accepted, {10, 30});
    CHECK(accepted.size() == 2);
    CHECK(rules::NextGuest(members, accepted, 30) == 20);  // rejoining guest
    rules::RemoveDeparted(accepted, {});
    CHECK(accepted.empty());

    rules::SessionActivity session;
    CHECK(!session.Ended(false, 0));
    CHECK(!session.Ended(false, 60000));  // a new lobby can be idle
    CHECK(!session.Ended(true, 61000));
    CHECK(!session.Ended(false, 62000));
    CHECK(!session.Ended(false, 64999));
    CHECK(!session.Ended(true, 65000));  // activity restarts the grace period
    CHECK(!session.Ended(false, 66000));
    CHECK(!session.Ended(false, 68999));
    CHECK(session.Ended(false, 69000));
    session = {};
    CHECK(!session.Ended(false, 80000));
}

static void TestParty() {
    const uint32_t a = 0x0A040000, b = 0x0A0A0000, c = 0x0A100000, none = 0xFFFFFFFF;
    auto at = [](uint32_t area, uint32_t x, uint32_t y, uint32_t z) { return protocol::Player{1, area, {x, y, z}, true}; };
    CHECK(rules::PartyTogether(at(a, a, none, none), {}));
    CHECK(rules::PartyTogether(at(a, a, none, none), {at(a, a, b, none)}));
    CHECK(rules::PartyTogether(at(a, a, b, none), {at(b, b, a, none)}));   // neighbours, both loaded
    CHECK(!rules::PartyTogether(at(a, a, none, none), {at(b, b, a, none)}));  // host doesn't have b loaded
    CHECK(!rules::PartyTogether(at(a, a, b, none), {at(b, b, c, none)}));     // guest doesn't have a loaded
    CHECK(!rules::PartyTogether(at(a, a, b, c), {at(b, a, b, c), at(c, a, b, c)}));  // three areas
    CHECK(rules::PartyTogether(at(a, a, b, c), {at(b, a, b, c), at(b, a, b, c), at(a, a, b, c)}));
    CHECK(rules::PartyTogether(at(none, none, none, none), {at(b, b, none, none)}));  // unknown: no warning
    CHECK(rules::PartyTogether(at(a, a, none, none), {at(0, none, none, none)}));
    protocol::Player loading = at(b, b, none, none);
    loading.settled = false;
    CHECK(rules::PartyTogether(at(a, a, none, none), {loading}));
    CHECK(rules::PartyTogether(loading, {at(a, a, none, none)}));
}

int main() {
    TestParty();
    TestSessions();
    TestSavePaths();
    TestSmallParsers();
    TestHosts();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
