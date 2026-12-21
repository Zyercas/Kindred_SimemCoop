// Runs every TEST registered by the tests/test_*.cpp files. Optional argument: substring filter on test names.
#include <cstring>

#include "check.h"

int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int ran = 0;
    for (const auto& t : kt::Registry()) {
        if (filter && !std::strstr(t.name, filter)) continue;
        const int before = kt::Failures();
        t.fn();
        ++ran;
        if (kt::Failures() != before) std::printf("  in test %s\n", t.name);
    }
    std::printf("%d tests, %d checks, %d failed\n", ran, kt::Checks(), kt::Failures());
    return kt::Failures() == 0 ? 0 : 1;
}
