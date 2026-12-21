// Platform tests against the real OS: guard containment of real faults, memory checks, signature scan,
// symbol verification against this exe, game thread queue, feature registry + hook ownership, crash dumps, log.
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "features/feature.h"
#include "game/symbols.h"
#include "platform/crash.h"
#include "platform/game_thread.h"
#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"
#include "platform/sigscan.h"
#include "platform_test_util.h"

using namespace kindred;

// ---------------------------------------------------------------------------------------------------------
// Deterministic code for the scanner and the symbol checks (assembly, so the bytes are known exactly).
//   ktp_rip_loader:  48 8B 05 <disp32>   mov rax, [rip + ktp_rip_global]
//                    48 05 67 45 23 01   add rax, 0x01234567
//                    C3                  ret
extern "C" int64_t ktp_rip_global;
extern "C" int64_t ktp_rip_loader();
__asm__(
    "\t.data\n"
    "\t.p2align 3\n"
    "\t.globl ktp_rip_global\n"
    "ktp_rip_global:\n"
    "\t.quad 0x1111\n"
    "\t.text\n"
    "\t.p2align 4\n"
    "\t.globl ktp_rip_loader\n"
    "\t.def ktp_rip_loader; .scl 2; .type 32; .endef\n"
    "ktp_rip_loader:\n"
    "\tmovq ktp_rip_global(%rip), %rax\n"
    "\taddq $0x1234567, %rax\n"
    "\tret\n");

// A C++ function with distinctive constants (has a .pdata entry, as every GCC x64 function does).
extern "C" __attribute__((noinline)) uint32_t ktp_marker(uint32_t x) {
    __asm__ volatile("");
    return (x * 0x9E3779B1u) ^ 0x7F4A7C15u ^ (x >> 7) * 0x85EBCA6Bu;
}

// Hook target for the ownership test.
extern "C" __attribute__((noinline)) int ktp_hook_target(int x) {
    __asm__ volatile("");
    return x * 3 + 1;
}
int (*volatile g_hookTarget)(int) = &ktp_hook_target;
int (*g_hookOriginal)(int) = nullptr;
int HookDetour(int x) { return g_hookOriginal(x) + 1000; }

namespace {

int Recurse(int n) {
    volatile char buf[256];
    buf[0] = static_cast<char>(n);
    buf[255] = buf[0];
    if (n == -1) return 0;  // never true; keeps GCC from proving infinite recursion
    return Recurse(n + 1) + buf[255];
}

uintptr_t Base() { return sigscan::MainModule(); }

std::string HexBytes(const void* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) {
        snprintf(b, sizeof(b), "%02X ", static_cast<const uint8_t*>(p)[i]);
        s += b;
    }
    return s;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------
// ktp helpers

namespace ktp {

std::wstring ScratchDir() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring d = std::wstring(tmp) + L"kindred_platform_tests";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::string ReadFileUtf8(const std::wstring& path) {
    std::string out;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
    CloseHandle(h);
    return out;
}

DWORD RunSelfChild(const char* mode, const std::wstring& dir, DWORD timeoutMs) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --child ";
    for (const char* p = mode; *p; ++p) cmd += static_cast<wchar_t>(*p);
    cmd += L" \"" + dir + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // The child inherits our error mode (set below by the child itself too): no WER dialog.
    if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return ~0u;
    DWORD code = ~0u;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 0xDEAD);  // our own child, by handle
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

int RunChild(const char* mode, const char* dir8) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    wchar_t dirw[MAX_PATH * 2];
    MultiByteToWideChar(CP_ACP, 0, dir8, -1, dirw, MAX_PATH * 2);
    const std::wstring dir = dirw;
    log::Init(dir + L"\\child.log");
    crash::Install(dir);
    if (!strcmp(mode, "unguarded-av")) {
        *static_cast<volatile int*>(nullptr) = 1;  // outside any guard: must reach the crash filter and kill us
        return 0;
    }
    if (!strcmp(mode, "guarded-custom")) {
        // A custom exception code inside a guard is not contained: it must propagate and kill the process.
        guard::Invoke("custom", [] { RaiseException(0xE0001234, 0, 0, nullptr); });
        return 0;
    }
    if (!strcmp(mode, "guarded-breakpoint")) {
        guard::Invoke("breakpoint", [] { DebugBreak(); });
        return 0;
    }
    return 2;
}

}  // namespace ktp

// ---------------------------------------------------------------------------------------------------------
// guard::Call

TEST(Guard_NullWriteContained1000Times) {
    int caught = 0;
    for (int i = 0; i < 1000; ++i)
        if (!guard::Invoke("test null write", [] { *static_cast<volatile int*>(nullptr) = 1; })) ++caught;
    CHECK_EQ(caught, 1000);
    // Still fully functional afterwards: a normal call returns true and runs.
    int ran = 0;
    CHECK(guard::Invoke("test normal", [&] { ran = 1; }));
    CHECK_EQ(ran, 1);
}

TEST(Guard_NoAccessPageContained1000Times) {
    void* page = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
    CHECK(page != nullptr);
    int caught = 0;
    volatile int sink = 0;
    for (int i = 0; i < 1000; ++i)
        if (!guard::Invoke("test noaccess read", [&] { sink = *static_cast<volatile int*>(page); })) ++caught;
    CHECK_EQ(caught, 1000);
    (void)sink;
    VirtualFree(page, 0, MEM_RELEASE);
}

TEST(Guard_FaultDetails) {
    guard::Fault f;
    const uint64_t before = guard::FaultCount();
    CHECK(!guard::CallEx("test details", [](void*) {
        static volatile uintptr_t where = 0x40;
        *reinterpret_cast<volatile int*>(where) = 7;
    }, nullptr, &f));
    CHECK_EQ(f.code, static_cast<uint32_t>(EXCEPTION_ACCESS_VIOLATION));
    CHECK_EQ(f.access, 1u);  // write
    CHECK_EQ(f.dataAddress, uintptr_t{0x40});
    CHECK(f.address != 0);
    CHECK_EQ(guard::FaultCount(), before + 1);
    CHECK(!guard::Call("null fn", nullptr, nullptr));
}

TEST(Guard_IllegalPrivilegedDivide) {
    guard::Fault f;
    CHECK(!guard::CallEx("test ud2", [](void*) { __asm__ volatile("ud2"); }, nullptr, &f));
    CHECK_EQ(f.code, static_cast<uint32_t>(EXCEPTION_ILLEGAL_INSTRUCTION));
    CHECK(!guard::CallEx("test hlt", [](void*) { __asm__ volatile("hlt"); }, nullptr, &f));
    CHECK_EQ(f.code, static_cast<uint32_t>(EXCEPTION_PRIV_INSTRUCTION));
    static volatile int zero = 0;
    CHECK(!guard::CallEx("test div0", [](void*) { volatile int x = 10 / zero; (void)x; }, nullptr, &f));
    CHECK_EQ(f.code, static_cast<uint32_t>(EXCEPTION_INT_DIVIDE_BY_ZERO));
}

TEST(Guard_StackOverflowContainedRepeatedly) {
    // Three times: proves the guard page is re-armed after each one (otherwise the 2nd would kill the process).
    for (int i = 0; i < 3; ++i) {
        guard::Fault f;
        CHECK(!guard::CallEx("test stack overflow", [](void*) { Recurse(0); }, nullptr, &f));
        CHECK_EQ(f.code, static_cast<uint32_t>(EXCEPTION_STACK_OVERFLOW));
    }
}

TEST(Guard_NestedInnermostCatches) {
    bool innerCaught = false, afterInner = false;
    const bool outer = guard::Invoke("test outer", [&] {
        innerCaught = !guard::Invoke("test inner", [] { *static_cast<volatile int*>(nullptr) = 1; });
        afterInner = true;  // the outer call keeps running after the inner fault
    });
    CHECK(outer);
    CHECK(innerCaught);
    CHECK(afterInner);
    // A fault in the outer body after a successful inner call is caught by the outer one.
    const bool outer2 = guard::Invoke("test outer 2", [&] {
        guard::Invoke("test inner ok", [] {});
        *static_cast<volatile int*>(nullptr) = 2;
    });
    CHECK(!outer2);
}

TEST(Guard_InnerSehHandlersStillWork) {
    // OutputDebugString raises DBG_PRINTEXCEPTION_C and handles it with its own __except inside kernelbase.
    // A vectored-handler design would see it first; ours must not interfere.
    bool ran = false;
    CHECK(guard::Invoke("test ods", [&] {
        OutputDebugStringA("kindred platform test\n");
        ran = true;
    }));
    CHECK(ran);
}

TEST(Guard_CxxExceptionsPassThrough) {
    int caught = 0;
    try {
        guard::Invoke("test throw", [] { throw 42; });
    } catch (int v) {
        caught = v;
    }
    CHECK_EQ(caught, 42);
    // And guard is still fine after an exception unwound through its frame.
    CHECK(!guard::Invoke("test after throw", [] { *static_cast<volatile int*>(nullptr) = 1; }));
}

TEST(Guard_InvokeWithNamedAndConstCallables) {
    int n = 0;
    auto inc = [&] { ++n; };
    const auto cinc = [&] { ++n; };
    CHECK(guard::Invoke("named", inc));
    CHECK(guard::Invoke("const", cinc));
    CHECK_EQ(n, 2);
}

TEST(Guard_FaultOutsideGuardReachesCrashFilter) {
    const std::wstring dir = ktp::ScratchDir() + L"\\child_av";
    CreateDirectoryW(dir.c_str(), nullptr);
    DeleteFileW((dir + L"\\child.log").c_str());
    const DWORD code = ktp::RunSelfChild("unguarded-av", dir);
    CHECK_EQ(code, static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION));
    const std::string log = ktp::ReadFileUtf8(dir + L"\\child.log");
    CHECK(log.find("crash: access violation") != std::string::npos);
    CHECK(log.find("INSIDE") != std::string::npos);  // the fault is in the module that holds Kindred's code
    CHECK(log.find("minidump written") != std::string::npos);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\crash-*.dmp").c_str(), &fd);
    CHECK(f != INVALID_HANDLE_VALUE);
    if (f != INVALID_HANDLE_VALUE) {
        CHECK(fd.nFileSizeLow > 0 || fd.nFileSizeHigh > 0);
        do DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        while (FindNextFileW(f, &fd));
        FindClose(f);
    }
}

TEST(Guard_UncontainedCodesPropagate) {
    const std::wstring dir = ktp::ScratchDir() + L"\\child_custom";
    CreateDirectoryW(dir.c_str(), nullptr);
    CHECK_EQ(ktp::RunSelfChild("guarded-custom", dir), static_cast<DWORD>(0xE0001234));
    CHECK_EQ(ktp::RunSelfChild("guarded-breakpoint", dir), static_cast<DWORD>(EXCEPTION_BREAKPOINT));
}

// ---------------------------------------------------------------------------------------------------------
// guard memory checks

TEST(Guard_IsReadableAndWritable) {
    const size_t page = 4096;
    auto* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, page * 4, MEM_RESERVE, PAGE_NOACCESS));
    CHECK(p != nullptr);
    // Reserved only.
    CHECK(!guard::IsReadable(p, 1));
    VirtualAlloc(p, page * 3, MEM_COMMIT, PAGE_READWRITE);
    DWORD old = 0;
    VirtualProtect(p + page, page, PAGE_READONLY, &old);
    VirtualProtect(p + 2 * page, page, PAGE_READWRITE | PAGE_GUARD, &old);
    CHECK(guard::IsReadable(p, page));
    CHECK(guard::IsWritable(p, page));
    CHECK(guard::IsReadable(p + page, page));
    CHECK(!guard::IsWritable(p + page, page));
    CHECK(guard::IsReadable(p + page - 8, 16));      // spans RW + RO: both readable
    CHECK(!guard::IsWritable(p + page - 8, 16));     // but not both writable
    CHECK(!guard::IsReadable(p + 2 * page, 4));      // guard page
    CHECK(!guard::IsReadable(p + 2 * page - 4, 8));  // spans into the guard page
    CHECK(!guard::IsReadable(p + 3 * page, 4));      // reserved, not committed
    CHECK(!guard::IsReadable(nullptr, 1));
    CHECK(!guard::IsReadable(reinterpret_cast<void*>(~uintptr_t{0} - 4), 16));  // wraps
    CHECK(guard::IsReadable(p, 0));
    // The guard page is still armed: IsReadable never touched it.
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(p + 2 * page, &mbi, sizeof(mbi));
    CHECK((mbi.Protect & PAGE_GUARD) != 0);
    // A read through guard of the guard page is refused without touching it.
    int v = 0;
    CHECK(!guard::Read(p + 2 * page, 0, v));
    VirtualQuery(p + 2 * page, &mbi, sizeof(mbi));
    CHECK((mbi.Protect & PAGE_GUARD) != 0);
    VirtualFree(p, 0, MEM_RELEASE);
    CHECK(!guard::IsReadable(p, 1));  // freed
}

TEST(Guard_ReadWriteBytes) {
    const size_t page = 4096;
    auto* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, page * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CHECK(p != nullptr);
    for (size_t i = 0; i < page * 4; ++i) p[i] = static_cast<uint8_t>(i * 7);
    std::vector<uint8_t> big(page * 3);
    CHECK(guard::ReadBytes(p + 5, big.data(), big.size()));  // larger than the stack scratch
    CHECK_EQ(big[0], static_cast<uint8_t>(5 * 7));
    CHECK_EQ(big[page * 3 - 1], static_cast<uint8_t>((page * 3 + 4) * 7));
    uint32_t v = 0xAAAAAAAA;
    CHECK(guard::WriteBytes(p, &v, 4));
    CHECK_EQ(*reinterpret_cast<uint32_t*>(p), 0xAAAAAAAAu);
    DWORD old = 0;
    VirtualProtect(p, page, PAGE_READONLY, &old);
    uint32_t w = 0x12345678;
    CHECK(!guard::WriteBytes(p, &w, 4));
    CHECK_EQ(*reinterpret_cast<uint32_t*>(p), 0xAAAAAAAAu);
    VirtualProtect(p + 3 * page, page, PAGE_NOACCESS, &old);
    uint8_t out[16];
    memset(out, 0x5C, sizeof(out));
    CHECK(!guard::ReadBytes(p + 4 * page - 8, out, 16));  // last 8 bytes of RW page + NOACCESS
    CHECK(!guard::ReadBytes(p + 3 * page - 8, out, 16));  // RW + NOACCESS
    CHECK_EQ(out[0], 0x5C);                               // untouched
    CHECK(!guard::ReadBytes(nullptr, out, 4));
    VirtualFree(p, 0, MEM_RELEASE);
    CHECK(!guard::ReadBytes(p, out, 4));
    CHECK_EQ(out[0], 0x5C);
}

TEST(Guard_Chase) {
    struct C { uint64_t pad; int value; };
    struct B { uint64_t pad[2]; C* c; };
    struct A { B* b; };
    C c{0, 77};
    B b{{0, 0}, &c};
    A a{&b};
    void* got = guard::Chase(&a, {0, 0x10});
    CHECK(got == &c);
    int value = 0;
    CHECK(guard::Read(got, 8, value));
    CHECK_EQ(value, 77);
    b.c = nullptr;
    CHECK(guard::Chase(&a, {0, 0x10, 0}) == nullptr);  // null link
    B bad{{0, 0}, reinterpret_cast<C*>(uintptr_t{0x10})};
    A a2{&bad};
    CHECK(guard::Chase(&a2, {0, 0x10, 0}) == nullptr);  // unreadable link
    CHECK(guard::Chase(nullptr, {0}) == nullptr);
}

// ---------------------------------------------------------------------------------------------------------
// sigscan

TEST(Sigscan_Parse) {
    sigscan::Pattern p;
    CHECK(p.Parse("48 8B ?? 05"));
    CHECK_EQ(p.Size(), size_t{4});
    CHECK(p.Parse("48 8b ? 05"));
    CHECK(p.Parse("  ?? 4C\t8b  "));
    CHECK_EQ(p.Size(), size_t{3});
    CHECK(!p.Parse(""));
    CHECK(!p.Parse("?? ??"));  // only wildcards
    CHECK(!p.Parse("4"));
    CHECK(!p.Parse("4G"));
    CHECK(!p.Parse("123"));
    CHECK(!p.Parse("48 ???"));
    CHECK(!p.Parse(nullptr));
    std::string longer;
    for (int i = 0; i < 257; ++i) longer += "90 ";
    CHECK(!p.Parse(longer.c_str()));
    const uint8_t bytes[] = {0x48, 0x8B, 0x77, 0x05};
    CHECK(p.Parse("48 8B ?? 05"));
    CHECK(p.MatchRaw(bytes));
    CHECK(p.Parse("48 8B ?? 06"));
    CHECK(!p.MatchRaw(bytes));
}

TEST(Sigscan_SyntheticBuffer) {
    std::vector<uint8_t> buf(200 * 1024);
    uint32_t x = 12345;
    for (auto& b : buf) {
        x = x * 1103515245u + 12345u;
        b = static_cast<uint8_t>((x >> 16) & 0x7F);  // never >= 0x80, so 0xC3/0xE8 below can't occur by chance
    }
    const uint8_t sig[] = {0xC3, 0xE8, 0x11, 0x22, 0xC3, 0x99};
    sigscan::Pattern p;
    CHECK(p.Parse("C3 E8 ?? ?? C3 99"));
    sigscan::Range r{reinterpret_cast<uintptr_t>(buf.data()), reinterpret_cast<uintptr_t>(buf.data() + buf.size())};
    uintptr_t hits[4] = {};
    CHECK_EQ(sigscan::Scan(r, p, hits, 4, 2), size_t{0});  // none
    // Unique, planted across the 64 KB chunk boundary.
    const size_t at = 64 * 1024 - 3;
    memcpy(&buf[at], sig, sizeof(sig));
    CHECK_EQ(sigscan::Scan(r, p, hits, 4, 2), size_t{1});
    CHECK_EQ(hits[0], r.begin + at);
    CHECK(sigscan::MatchAt(r.begin + at, p));
    CHECK(!sigscan::MatchAt(r.begin + at + 1, p));
    // Ambiguous: a second copy (at the very end of the range).
    memcpy(&buf[buf.size() - sizeof(sig)], sig, sizeof(sig));
    CHECK_EQ(sigscan::Scan(r, p, hits, 4, 2), size_t{2});
    CHECK_EQ(hits[1], r.end - sizeof(sig));
    CHECK_EQ(sigscan::Scan(r, p, hits, 4, 1), size_t{1});  // limit respected
    // A leading wildcard.
    CHECK(p.Parse("?? E8 ?? ?? C3 99"));
    CHECK_EQ(sigscan::Scan(r, p, hits, 4, 8), size_t{2});
    // Range smaller than the pattern, empty range.
    sigscan::Range tiny{r.begin, r.begin + 3};
    CHECK_EQ(sigscan::Scan(tiny, p, hits, 4, 2), size_t{0});
    CHECK_EQ(sigscan::Scan(sigscan::Range{}, p, hits, 4, 2), size_t{0});
}

TEST(Sigscan_UnreadableRangeIsSkipped) {
    auto* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 3 * 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CHECK(p != nullptr);
    memset(p, 0, 3 * 65536);
    const uint8_t sig[] = {0xDE, 0xAD, 0xBE, 0xEF, 0x42};
    memcpy(p + 2 * 65536 + 100, sig, sizeof(sig));
    DWORD old = 0;
    VirtualProtect(p, 65536, PAGE_NOACCESS, &old);
    sigscan::Pattern pat;
    CHECK(pat.Parse("DE AD BE EF 42"));
    uintptr_t hit = 0;
    const sigscan::Range r{reinterpret_cast<uintptr_t>(p), reinterpret_cast<uintptr_t>(p) + 3 * 65536};
    CHECK_EQ(sigscan::Scan(r, pat, &hit, 1, 2), size_t{1});
    CHECK_EQ(hit, reinterpret_cast<uintptr_t>(p) + 2 * 65536 + 100);
    VirtualFree(p, 0, MEM_RELEASE);
}

TEST(Sigscan_OwnExeSections) {
    const uintptr_t base = Base();
    sigscan::Range text, image;
    CHECK(sigscan::CodeRange(base, text));
    CHECK(sigscan::ImageRange(base, image));
    const auto marker = reinterpret_cast<uintptr_t>(&ktp_marker);
    CHECK(text.Contains(marker, 16));
    CHECK(image.Contains(text.begin, text.Size()));
    sigscan::Section s;
    CHECK(sigscan::SectionOf(base, marker, s));
    CHECK(s.Executable());
    CHECK(sigscan::FindSection(base, ".rdata", s));
    CHECK(!s.Executable());
    CHECK(!s.Writable());
    CHECK(sigscan::SectionOf(base, reinterpret_cast<uintptr_t>(&ktp_rip_global), s));
    CHECK(s.Writable());
    CHECK(sigscan::TimeDateStamp(base) != game::kBuildTimestamp);
    CHECK(sigscan::SizeOfImage(base) == image.Size());
    CHECK(!sigscan::FindSection(base, ".nothere", s));
    CHECK(!sigscan::CodeRange(0, text));

    // The asm loader is unique in .text.
    sigscan::Pattern p;
    CHECK(p.Parse("48 8B 05 ?? ?? ?? ?? 48 05 67 45 23 01 C3"));
    uintptr_t hit = 0;
    CHECK(sigscan::CodeRange(base, text));
    CHECK_EQ(sigscan::Scan(text, p, &hit, 1, 2), size_t{1});
    CHECK_EQ(hit, reinterpret_cast<uintptr_t>(&ktp_rip_loader));
    CHECK_EQ(ktp_rip_loader(), int64_t{0x1111 + 0x1234567});
}

// ---------------------------------------------------------------------------------------------------------
// game symbols (verification logic against this exe; the build check itself makes Resolve return 0 here)

TEST(Symbols_UnsupportedBuildResolvesNothing) {
    CHECK(!game::IsSupportedBuild());
    for (size_t i = 0; i < static_cast<size_t>(game::Sym::Count); ++i) {
        const auto s = static_cast<game::Sym>(i);
        CHECK(game::Def(s).id == s);
        CHECK(game::Def(s).name != nullptr);
        CHECK_EQ(game::Resolve(s), uintptr_t{0});
    }
    int obj = 0;
    CHECK(!game::IsA(&obj, game::Sym::VtJoinCtrl));
    CHECK_EQ(game::VtableSlot(game::Sym::VtLobbyCreated, 0), uintptr_t{0});
    void* orig = nullptr;
    CHECK(!hooks::HookVerified(game::Sym::LeaveSession, reinterpret_cast<void*>(&HookDetour), &orig, "symtest"));
    CHECK(!game::ResolveAll("symtest", {game::Sym::NetHolder}));
}

TEST(Symbols_TableSignaturesAreWellFormed) {
    // Every table AOB parses; RipGlobal displacement/next-instruction offsets fit inside it (a typo here would
    // make the symbol fail only in game). The GameManager global is the public 1.0.3 AOB, rva 0x16148F0.
    for (size_t i = 0; i < static_cast<size_t>(game::Sym::Count); ++i) {
        const game::SymbolDef& d = game::Def(static_cast<game::Sym>(i));
        if (d.check != game::Check::Signature && d.check != game::Check::RipGlobal) continue;
        sigscan::Pattern pat;
        CHECK(d.pattern != nullptr && pat.Parse(d.pattern));
        if (d.check == game::Check::RipGlobal) {
            CHECK(d.dispOffset >= 0 && d.insnEnd >= d.dispOffset + 4);
            CHECK(static_cast<size_t>(d.insnEnd) <= pat.Size());
        }
    }
    const game::SymbolDef& gm = game::Def(game::Sym::GameManager);
    CHECK(gm.check == game::Check::RipGlobal && gm.rva == 0x16148F0 && gm.dispOffset == 3 && gm.insnEnd == 7);
    CHECK(game::Def(game::Sym::EventFlagSet).rva == 0x4750B0 && game::Def(game::Sym::EventFlagGet).rva == 0x474230);
}

TEST(Symbols_FunctionStartCheck) {
    const uintptr_t base = Base();
    char why[256];
    const uintptr_t rva = reinterpret_cast<uintptr_t>(&ktp_marker) - base;
    game::SymbolDef d{game::Sym::CreateHostSession, "marker", rva, game::Check::FunctionStart, nullptr, 0, 0};
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), base + rva);
    CHECK(strstr(why, "verified") != nullptr);
    d.rva = rva + 1;
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), uintptr_t{0});
    CHECK(strstr(why, "not its start") != nullptr);
    d.rva = reinterpret_cast<uintptr_t>(&ktp_rip_global) - base;  // data
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), uintptr_t{0});
}

TEST(Symbols_SignatureCheck) {
    const uintptr_t base = Base();
    char why[256];
    const uintptr_t loader = reinterpret_cast<uintptr_t>(&ktp_rip_loader);
    const char* sig = "48 8B 05 ?? ?? ?? ?? 48 05 67 45 23 01 C3";
    game::SymbolDef d{game::Sym::LeaveSession, "loader", loader - base, game::Check::Signature, sig, 0, 0};
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), loader);
    CHECK(strstr(why, "signature at rva") != nullptr);
    d.rva = reinterpret_cast<uintptr_t>(&ktp_marker) - base;  // wrong place: found by the .text scan instead
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), loader);
    CHECK(strstr(why, "found by scan") != nullptr);
    d.pattern = "C3 E8 11 22 C3 99 C3 E8 11 22 C3 99 13 37";  // nowhere
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), uintptr_t{0});
    CHECK(strstr(why, "not found") != nullptr);
    d.pattern = "zz";
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), uintptr_t{0});
}

TEST(Symbols_RipGlobalCheck) {
    const uintptr_t base = Base();
    char why[256];
    const uintptr_t global = reinterpret_cast<uintptr_t>(&ktp_rip_global);
    game::SymbolDef d{game::Sym::GuestValues, "global", global - base, game::Check::RipGlobal,
                      "48 8B 05 ?? ?? ?? ?? 48 05 67 45 23 01 C3", 3, 7};
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), global);
    CHECK(strstr(why, "verified") != nullptr);
    d.rva += 8;  // the code loads a different global than the table says
    CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), uintptr_t{0});
    CHECK(strstr(why, "expected") != nullptr);
}

TEST(Symbols_VtableCheckRejectsNonVtables) {
    const uintptr_t base = Base();
    char why[256];
    // GCC uses Itanium RTTI, so nothing in this exe is an MSVC vtable: every candidate must be refused safely,
    // including addresses whose "locator" pointer is garbage or outside the image.
    const uintptr_t candidates[] = {reinterpret_cast<uintptr_t>(&ktp_rip_global) - base,
                                    reinterpret_cast<uintptr_t>(&ktp_marker) - base, 0x10, 0x7FFFFFF0};
    for (uintptr_t rva : candidates) {
        game::SymbolDef d{game::Sym::VtJoinCtrl, "vt", rva, game::Check::Vtable, nullptr, 0, 0};
        CHECK_EQ(game::detail::Verify(d, base, why, sizeof(why)), uintptr_t{0});
        CHECK(strstr(why, "FAILED") != nullptr);
    }
}

// ---------------------------------------------------------------------------------------------------------
// game thread

TEST(GameThread_OrderFaultsAndBounds) {
    game_thread::Pump();  // this thread becomes the game thread; drains anything left over
    std::vector<int> order;
    bool currentInside = false;
    CHECK(!game_thread::IsCurrent());
    CHECK(game_thread::Post([&] { order.push_back(1); currentInside = game_thread::IsCurrent(); }));
    CHECK(game_thread::Post([&] { order.push_back(2); }));
    CHECK(game_thread::Post([] { *static_cast<volatile int*>(nullptr) = 1; }));  // faults: dropped
    CHECK(game_thread::Post([&] { order.push_back(3); }));
    CHECK(game_thread::Post([] { throw 1; }));  // throws: dropped
    CHECK(game_thread::Post([&] {
        order.push_back(4);
        game_thread::Pump();  // nested: must return immediately
    }));
    CHECK(game_thread::Post([&] { CHECK(game_thread::Post([&] { order.push_back(6); })); order.push_back(5); }));
    CHECK(!game_thread::Post(std::function<void()>()));
    game_thread::Pump();
    CHECK_EQ(order.size(), size_t{5});
    if (order.size() == 5) {
        CHECK_EQ(order[0], 1);
        CHECK_EQ(order[3], 4);
        CHECK_EQ(order[4], 5);
    }
    CHECK(currentInside);
    CHECK(!game_thread::IsCurrent());
    game_thread::Pump();  // the task posted from a task runs on the next frame
    CHECK_EQ(order.size(), size_t{6});

    // Posting from other threads.
    std::atomic<int> count{0};
    std::thread t([&] {
        for (int i = 0; i < 100; ++i) game_thread::Post([&] { ++count; });
        game_thread::Pump();  // not the game thread: ignored
    });
    t.join();
    CHECK_EQ(count.load(), 0);
    game_thread::Pump();
    CHECK_EQ(count.load(), 100);

    // Bounded queue.
    const uint64_t droppedBefore = game_thread::DroppedCount();
    int accepted = 0;
    for (size_t i = 0; i < game_thread::kMaxQueued + 100; ++i) accepted += game_thread::Post([] {}) ? 1 : 0;
    CHECK_EQ(accepted, static_cast<int>(game_thread::kMaxQueued));
    CHECK_EQ(game_thread::DroppedCount(), droppedBefore + 100);
    CHECK_EQ(game_thread::QueuedCount(), game_thread::kMaxQueued);
    game_thread::Pump();
    CHECK_EQ(game_thread::QueuedCount(), size_t{0});

    const uint64_t a = game_thread::NowMs();
    Sleep(20);
    CHECK(game_thread::NowMs() >= a + 15);
}

// ---------------------------------------------------------------------------------------------------------
// feature registry + hook ownership

namespace {

std::vector<std::string> g_events;

struct TestFeature : features::Feature {
    const char* name;
    bool critical = false;
    int installMode = 0;  // 0 ok, 1 return false, 2 fault, 3 throw
    int tickFaultAt = -1, tickThrowAt = -1;
    int ticks = 0, shutdowns = 0;
    bool hook = false;

    explicit TestFeature(const char* n) : name(n) {}
    const char* Name() const override { return name; }
    bool Critical() const override { return critical; }
    bool Install() override {
        if (installMode == 2) *static_cast<volatile int*>(nullptr) = 1;
        if (installMode == 3) throw 5;
        if (hook && !hooks::HookAddressT(reinterpret_cast<void*>(&ktp_hook_target), &HookDetour, &g_hookOriginal,
                                         "ktp_hook_target", name))
            return false;
        return installMode == 0;
    }
    void Tick(uint64_t) override {
        ++ticks;
        if (ticks == tickFaultAt) *static_cast<volatile int*>(nullptr) = 1;
        if (ticks == tickThrowAt) throw 9;
    }
    void Shutdown() override {
        ++shutdowns;
        g_events.push_back(std::string("shutdown ") + name);
        features::Disable(this, "self-disable from Shutdown (must be a no-op)");
    }
};

}  // namespace

TEST(Features_RegistryLifecycleAndHookOwnership) {
    CHECK(hooks::Init());
    auto make = [](const char* n) { return new TestFeature(n); };
    TestFeature* crit = make("t_critical");
    crit->critical = true;
    crit->tickFaultAt = 1;  // a critical feature that faults stays active
    TestFeature* hooker = make("t_hooker");
    hooker->hook = true;
    TestFeature* failing = make("t_failing");
    failing->installMode = 1;
    TestFeature* faulting = make("t_faulting");
    faulting->installMode = 2;
    TestFeature* throwing = make("t_throwing");
    throwing->installMode = 3;
    TestFeature* ticker = make("t_ticker");
    ticker->tickFaultAt = 3;
    TestFeature* thrower = make("t_thrower");
    thrower->tickThrowAt = 2;
    for (TestFeature* f : {crit, hooker, failing, faulting, throwing, ticker, thrower})
        features::Register(std::unique_ptr<features::Feature>(f));

    CHECK_EQ(g_hookTarget(1), 4);  // not hooked yet
    CHECK(features::InstallAll());
    features::Register(std::unique_ptr<features::Feature>(make("t_late")));  // ignored after InstallAll
    CHECK(features::Find("t_late") == nullptr);

    CHECK(features::IsEnabled("t_critical"));
    CHECK(features::IsEnabled("t_hooker"));
    CHECK(!features::IsEnabled("t_failing"));
    CHECK(!features::IsEnabled("t_faulting"));
    CHECK(!features::IsEnabled("t_throwing"));
    CHECK_EQ(failing->shutdowns, 1);  // a failed install still gets its Shutdown
    CHECK_EQ(faulting->shutdowns, 1);
    CHECK(features::Find("t_ticker") == ticker);
    CHECK(features::Find("nope") == nullptr);
    CHECK_EQ(g_hookTarget(1), 1004);  // hook enabled with its owner
    CHECK_EQ(hooks::CountHooks("t_hooker", true), 1);

    for (int i = 0; i < 5; ++i) features::TickAll(static_cast<uint64_t>(i));
    CHECK_EQ(ticker->ticks, 3);  // faulted on the 3rd, then never ticked again
    CHECK(!features::IsEnabled("t_ticker"));
    CHECK_EQ(ticker->shutdowns, 1);
    CHECK_EQ(thrower->ticks, 2);
    CHECK(!features::IsEnabled("t_thrower"));
    CHECK(features::IsEnabled("t_critical"));  // critical: never disabled
    CHECK_EQ(crit->ticks, 5);

    features::Disable(hooker, "test");
    features::Disable(hooker, "test again");  // idempotent
    CHECK_EQ(hooker->shutdowns, 1);
    CHECK(!features::IsEnabled("t_hooker"));
    CHECK_EQ(g_hookTarget(1), 4);  // its hook passes straight through now
    CHECK(hooks::IsOwnerDisabled("t_hooker"));
    CHECK(!hooks::EnableOwner("t_hooker"));  // and stays off
    CHECK_EQ(g_hookTarget(1), 4);

    features::Disable(crit, "test");  // critical: refused
    CHECK(features::IsEnabled("t_critical"));

    g_events.clear();
    features::ShutdownAll();
    CHECK_EQ(g_events.size(), size_t{1});  // only still-enabled features get a Shutdown
    if (!g_events.empty()) CHECK_EQ(g_events[0], std::string("shutdown t_critical"));
    CHECK(!features::IsEnabled("t_critical"));
}

// ---------------------------------------------------------------------------------------------------------
// crash + log

TEST(Crash_DumpWritesFile) {
    const std::wstring path = ktp::ScratchDir() + L"\\manual.dmp";
    DeleteFileW(path.c_str());
    CHECK(crash::WriteDumpForTest(path));
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    CHECK(GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa));
    CHECK(fa.nFileSizeLow > 1000);
    DeleteFileW(path.c_str());
}

TEST(Log_LevelsFormatAndRotation) {
    log::Level l = log::Level::Info;
    CHECK(log::ParseLevel(" Debug ", l) && l == log::Level::Debug);
    CHECK(log::ParseLevel("WARNING", l) && l == log::Level::Warn);
    CHECK(log::ParseLevel("error", l) && l == log::Level::Error);
    CHECK(!log::ParseLevel("loud", l));
    CHECK(!log::ParseLevel(nullptr, l));

    log::SetLevel(log::Level::Warn);
    const size_t before = log::BytesWritten();
    KLOG_INFO("this line must not appear");
    KLOG_DEBUG("nor this one");
    CHECK_EQ(log::BytesWritten(), before);
    KLOG_WARN("size=%zu big=%llu name=%s", size_t{42}, 18446744073709551615ull, log::Utf8(L"\u0416\u00e9").c_str());
    CHECK(log::BytesWritten() > before);
    log::SetLevel(log::Level::Debug);

    char where[256];
    log::DescribeAddress(reinterpret_cast<const void*>(&ktp_marker), where, sizeof(where));
    CHECK(strstr(where, "kindred_platform_tests.exe+0x") != nullptr);
    log::DescribeAddress(reinterpret_cast<const void*>(uintptr_t{0x10}), where, sizeof(where));
    CHECK_EQ(std::string(where), std::string("0x10"));

    const std::wstring path = ktp::ScratchDir() + L"\\kindred_platform_tests.log";
    log::Shutdown();
    const std::string text = ktp::ReadFileUtf8(path);
    CHECK(text.find("size=42 big=18446744073709551615 name=\xD0\x96\xC3\xA9") != std::string::npos);
    CHECK(text.find("must not appear") == std::string::npos);
    log::Init(path);  // rotates
    KLOG_INFO("after rotation");
    const std::string prev = ktp::ReadFileUtf8(ktp::ScratchDir() + L"\\kindred_platform_tests.prev.log");
    CHECK(prev.find("size=42") != std::string::npos);
    CHECK(ktp::ReadFileUtf8(path).find("size=42") == std::string::npos);
    (void)HexBytes;
}
