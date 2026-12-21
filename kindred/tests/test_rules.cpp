// Unit tests for the save path rule and the server match. Runs on any OS.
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

int main() {
    TestSavePaths();
    TestSmallParsers();
    TestHosts();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
