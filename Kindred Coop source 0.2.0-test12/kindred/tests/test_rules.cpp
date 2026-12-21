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

int main() {
    TestSavePaths();
    TestHosts();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
