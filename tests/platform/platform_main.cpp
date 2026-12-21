// kindred_platform_tests: runs every TEST in tests/platform/*.cpp against the real OS (Windows only).
//
//   kindred_platform_tests [filter]           run tests whose name contains `filter`
//   kindred_platform_tests --child <mode> <dir>   helper process used by the tests (crashes on purpose)
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "platform_test_util.h"
#include "platform/log.h"

int main(int argc, char** argv) {
    if (argc >= 4 && !strcmp(argv[1], "--child")) return ktp::RunChild(argv[2], argv[3]);

    const std::wstring dir = ktp::ScratchDir();
    kindred::log::Init(dir + L"\\kindred_platform_tests.log");
    kindred::log::SetLevel(kindred::log::Level::Debug);

    const char* filter = argc > 1 ? argv[1] : nullptr;
    int ran = 0;
    for (const auto& t : kt::Registry()) {
        if (filter && !std::strstr(t.name, filter)) continue;
        const int before = kt::Failures();
        std::printf("- %s\n", t.name);
        std::fflush(stdout);
        t.fn();
        ++ran;
        if (kt::Failures() != before) std::printf("  in test %s\n", t.name);
    }
    std::printf("%d tests, %d checks, %d failed\n", ran, kt::Checks(), kt::Failures());
    return kt::Failures() == 0 ? 0 : 1;
}
