// Minimal self-registering test harness. Pure C++17, runs on any OS.
//
//   #include "check.h"
//   TEST(SomethingWorks) { CHECK(1 + 1 == 2); CHECK_EQ(a, b); }
//
// All tests/test_*.cpp files are linked into one runner (test_main.cpp). Run with a name
// filter to run a subset: kindred_tests protocol
#pragma once
#include <cstdio>
#include <functional>
#include <sstream>
#include <type_traits>
#include <string>
#include <vector>

namespace kt {

struct Test {
    const char* name;
    void (*fn)();
};

inline std::vector<Test>& Registry() {
    static std::vector<Test> tests;
    return tests;
}

inline int& Checks() { static int n = 0; return n; }
inline int& Failures() { static int n = 0; return n; }

struct Registrar {
    Registrar(const char* name, void (*fn)()) { Registry().push_back({name, fn}); }
};

inline void Fail(const char* file, int line, const std::string& what) {
    ++Failures();
    std::printf("FAIL %s:%d  %s\n", file, line, what.c_str());
}

template <typename T>
std::string Show(const T& v) {
    if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, const char*>) {
        return std::string("\"") + v + "\"";
    } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
        std::ostringstream s;
        if constexpr (std::is_enum_v<T>) s << static_cast<long long>(v);
        else if constexpr (sizeof(T) == 1) s << static_cast<int>(v);
        else s << v;
        return s.str();
    } else {
        return "<value>";
    }
}

}  // namespace kt

#define KT_CAT2(a, b) a##b
#define KT_CAT(a, b) KT_CAT2(a, b)

#define TEST(name)                                                       \
    static void KT_CAT(kt_test_, name)();                                \
    static ::kt::Registrar KT_CAT(kt_reg_, name)(#name, &KT_CAT(kt_test_, name)); \
    static void KT_CAT(kt_test_, name)()

#define CHECK(cond)                                                         \
    do {                                                                    \
        ++::kt::Checks();                                                   \
        if (!(cond)) ::kt::Fail(__FILE__, __LINE__, #cond);                 \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        ++::kt::Checks();                                                                  \
        const auto& kt_a = (a);                                                            \
        const auto& kt_b = (b);                                                            \
        if (!(kt_a == kt_b))                                                               \
            ::kt::Fail(__FILE__, __LINE__,                                                 \
                       std::string(#a " == " #b "  (") + ::kt::Show(kt_a) + " vs " + ::kt::Show(kt_b) + ")"); \
    } while (0)
