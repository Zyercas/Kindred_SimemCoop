// Symbol table for DarkSoulsII.exe 1.03 and its lazy, per-symbol verification. See symbols.h.
//
// Sources: docs/re-map.md (RVAs, signatures, RTTI class names) and the former game/game.h constants.
// Nothing is touched until a feature calls Resolve() for that symbol; every read goes through guard::.
#include "game/symbols.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"
#include "platform/sigscan.h"

namespace kindred::game {

namespace {

// --- Signatures (docs/re-map.md "Signatures"; each unique in .text of 1.03)
constexpr char kSigLeaveSession[] =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 79 08 48 8B D9 83 CA FF 48 8B 07 48 8B CF FF 50 10 48 8D 4B 10 E8 ?? ?? ?? ?? "
    "48 8B 07 48 8B CF 48 8B 5C 24 30 48 83 C4 20 5F 48 FF 60 20 90";
constexpr char kSigGuestEndRequest[] =
    "48 89 5C 24 18 48 89 7C 24 20 55 48 8D 6C 24 A9 48 81 EC F0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 47 83 B9 20";
// leave_session_job: bytes 6..12 are `mov rax, [rip+disp32]` loading the net manager holder.
constexpr char kSigLeaveSessionJob[] = "40 53 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 48 8B D9 48 85 C0 74 15 48 8B 08";

// GameManagerImp global (public DS2S-META / Bob Edition table for 1.0.3): `mov rax, [rip+disp32]` (disp at +3,
// next instruction at +7), documented as *(exe+0x16148F0). Cross-checked against that rva by VerifyRipGlobal.
constexpr char kSigGameManager[] = "48 8B 05 ?? ?? ?? ?? 48 8B 58 38 48 85 DB 74 ?? F6";

// Second, independent pattern for the same global (public DS2S-META table for SotFS 1.0.3):
// `mov rcx, [rip+disp32]` (disp at +3, next instruction at +7), documented as *(exe+0x1616CF8).
struct RipAlt {
    Sym id;
    const char* pattern;
    int dispOffset;
    int insnEnd;
};
constexpr RipAlt kRipAlternates[] = {
    {Sym::NetHolder, "48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? 48 8B 49 18 E8", 3, 7},
};

// Where the primary RipGlobal pattern is expected (tried before a scan). The LeaveSession job's code
// (re-map: caller exe+0x2B4380); if it isn't there, the .text scan finds it.
struct RipHint {
    Sym id;
    uintptr_t codeRva;
};
constexpr RipHint kRipHints[] = {
    {Sym::NetHolder, 0x2B4380},
};

// clang-format off
constexpr SymbolDef kDefs[] = {
    // Sessions and co-op controllers
    {Sym::NetHolder,         "NetHolder",         0x1616CF8, Check::RipGlobal,     kSigLeaveSessionJob, 9, 13},
    {Sym::CreateHostSession, "CreateHostSession", 0x51F340,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::LeaveSession,      "LeaveSession",      0x5205D0,  Check::Signature,     kSigLeaveSession, 0, 0},
    {Sym::GuestEndRequest,   "GuestEndRequest",   0x2C2820,  Check::Signature,     kSigGuestEndRequest, 0, 0},
    {Sym::GuestValues,       "GuestValues",       0x2AAA60,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::GuestFactory,      "GuestFactory",      0x2C6330,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::HostFactory,       "HostFactory",       0x2C5F30,  Check::FunctionStart, nullptr, 0, 0},
    // Session key (NRSessionSearchResult) and its serialization
    {Sym::SearchResultCtor,  "SearchResultCtor",  0xA3EFC0,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::SearchResultDtor,  "SearchResultDtor",  0xA3F0B0,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::SerializeKey,      "SerializeKey",      0xA3FC20,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::ReadSessionInfo,   "ReadSessionInfo",   0x2511B0,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::StreamCtor,        "StreamCtor",        0x84AE30,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::StreamWrite,       "StreamWrite",       0x84AF50,  Check::FunctionStart, nullptr, 0, 0},
    // Vtables. RTTI names follow the class names in docs/re-map.md (found by name with re-tools/classes.py).
    {Sym::VtNetSessionManager, "VtNetSessionManager", 0x10FB878, Check::Vtable, ".?AVNetSessionManager@@", 0, 0},
    {Sym::VtSteamSessionLight, "VtSteamSessionLight", 0x11B1058, Check::Vtable, ".?AVSteamSessionLight@DLNRD@@", 0, 0},
    // CCallResult<DLNRD::SteamSessionLight, LobbyCreated_t / LobbyEnter_t>: long template RTTI names, probably
    // ".?AV?$CCallResult@VSteamSessionLight@DLNRD@@ULobbyCreated_t@@@@" -- structural check until verified in game
    // (the log prints the real name).
    {Sym::VtLobbyCreated,    "VtLobbyCreated",    0x11B0F70, Check::Vtable,        nullptr, 0, 0},
    {Sym::VtLobbyEnter,      "VtLobbyEnter",      0x11B0F90, Check::Vtable,        nullptr, 0, 0},
    {Sym::VtJoinCtrl,        "VtJoinCtrl",        0x10D7BD8, Check::Vtable,        ".?AVNetSummonJoinMultiplayCtrl@@", 0, 0},
    {Sym::VtAcceptCtrl,      "VtAcceptCtrl",      0x10D7998, Check::Vtable,        ".?AVNetSummonAcceptMultiplayCtrl@@", 0, 0},
    // World state (public RE, not yet verified on this build). The AOB only exists for the GameManager global;
    // the functions are checked as .pdata function starts only -> verify in game (observer logs their callers).
    {Sym::GameManager,       "GameManager",       0x16148F0, Check::RipGlobal,     kSigGameManager, 3, 7},
    {Sym::EventFlagSet,      "EventFlagSet",      0x4750B0,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::EventFlagGet,      "EventFlagGet",      0x474230,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::SendEveryoneHome,  "SendEveryoneHome",  0x2C9220,  Check::FunctionStart, nullptr, 0, 0},
    {Sym::PhantomReturnAfterBoss, "PhantomReturnAfterBoss", 0x191BB0, Check::FunctionStart, nullptr, 0, 0},
    {Sym::WorldResetOnRest,  "WorldResetOnRest",  0x17FD70,  Check::FunctionStart, nullptr, 0, 0},
};
// clang-format on

constexpr size_t kCount = static_cast<size_t>(Sym::Count);
static_assert(sizeof(kDefs) / sizeof(kDefs[0]) == kCount, "every Sym needs exactly one SymbolDef");

constexpr bool TableInOrder() {
    for (size_t i = 0; i < kCount; ++i)
        if (static_cast<size_t>(kDefs[i].id) != i) return false;
    return true;
}
static_assert(TableInOrder(), "kDefs must be in Sym order");

// --- Resolution state
enum State : int { kUnresolved = 0, kResolved = 1, kFailed = 2 };
std::atomic<int> g_state[kCount];
uintptr_t g_value[kCount];  // written under g_lock before g_state is published (release)
SRWLOCK g_lock = SRWLOCK_INIT;
std::atomic<int> g_build{-1};  // -1 unknown, 0 unsupported, 1 supported

void Say(char* why, size_t cap, const char* fmt, ...)
#if defined(__MINGW32__)
    __attribute__((format(gnu_printf, 3, 4)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
void Say(char* why, size_t cap, const char* fmt, ...) {
    if (!why || !cap) return;
    va_list a;
    va_start(a, fmt);
    vsnprintf(why, cap, fmt, a);
    va_end(a);
}

unsigned long long Rva(uintptr_t addr, uintptr_t base) { return static_cast<unsigned long long>(addr - base); }

// Leading-jump check, for a clearer reason when a function was patched by another mod.
bool StartsWithJump(uintptr_t at) {
    uint8_t b[2] = {};
    if (!guard::ReadBytes(reinterpret_cast<const void*>(at), b, 2)) return false;
    return b[0] == 0xE9 || b[0] == 0xEB || (b[0] == 0xFF && b[1] == 0x25);
}

uintptr_t VerifySignature(const SymbolDef& d, uintptr_t base, char* why, size_t cap) {
    sigscan::Pattern pat;
    if (!d.pattern || !pat.Parse(d.pattern)) {
        Say(why, cap, "FAILED: bad signature in the table");
        return 0;
    }
    const uintptr_t expected = base + d.rva;
    if (sigscan::MatchAt(expected, pat)) {
        Say(why, cap, "verified (signature at rva 0x%llx)", static_cast<unsigned long long>(d.rva));
        return expected;
    }
    sigscan::Range text;
    if (!sigscan::CodeRange(base, text)) {
        Say(why, cap, "FAILED: no code section");
        return 0;
    }
    uintptr_t hit = 0;
    const size_t n = sigscan::Scan(text, pat, &hit, 1, 2);
    if (n == 1) {
        Say(why, cap, "found by scan at rva 0x%llx (expected 0x%llx)", Rva(hit, base),
            static_cast<unsigned long long>(d.rva));
        return hit;
    }
    if (n == 0)
        Say(why, cap, "FAILED: signature not found%s", StartsWithJump(expected)
                                                           ? " (the expected address starts with a jump: patched by another mod?)"
                                                           : "");
    else
        Say(why, cap, "FAILED: signature is ambiguous (%zu+ matches)", n);
    return 0;
}

uintptr_t VerifyFunctionStart(const SymbolDef& d, uintptr_t base, char* why, size_t cap) {
    const uintptr_t addr = base + d.rva;
    sigscan::Section sec;
    if (!sigscan::SectionOf(base, addr, sec) || !sec.Executable()) {
        Say(why, cap, "FAILED: rva 0x%llx is not in a code section", static_cast<unsigned long long>(d.rva));
        return 0;
    }
    DWORD64 imageBase = 0;
    const RUNTIME_FUNCTION* fn = RtlLookupFunctionEntry(static_cast<DWORD64>(addr), &imageBase, nullptr);
    if (!fn || imageBase != base) {
        Say(why, cap, "FAILED: no .pdata entry covers rva 0x%llx", static_cast<unsigned long long>(d.rva));
        return 0;
    }
    if (fn->BeginAddress != d.rva) {
        Say(why, cap, "FAILED: rva 0x%llx is inside the function at 0x%lx, not its start",
            static_cast<unsigned long long>(d.rva), static_cast<unsigned long>(fn->BeginAddress));
        return 0;
    }
    Say(why, cap, "verified (function start at rva 0x%llx)", static_cast<unsigned long long>(d.rva));
    return addr;
}

// x64 MSVC RTTI: vtable[-1] = RTTICompleteObjectLocator*.
struct CompleteObjectLocator {
    uint32_t signature;     // 1 on x64 (image-relative RVAs)
    uint32_t offset;
    uint32_t cdOffset;
    uint32_t typeDescriptor;   // RVA of TypeDescriptor
    uint32_t classDescriptor;  // RVA of RTTIClassHierarchyDescriptor
    uint32_t self;             // RVA of this locator
};
constexpr size_t kTypeDescriptorName = 0x10;  // after pVFTable and spare

// Reads a NUL-terminated name of at most cap-1 chars, page-safely (small guarded reads).
bool ReadName(uintptr_t at, char* out, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char chunk[32];
        const size_t want = 32 - ((at + n) & 31);  // never crosses a 32-byte (hence page) boundary
        if (!guard::ReadBytes(reinterpret_cast<const void*>(at + n), chunk, want)) return false;
        for (size_t i = 0; i < want && n + 1 < cap; ++i) {
            out[n] = chunk[i];
            if (!chunk[i]) return true;
            ++n;
        }
    }
    out[n] = '\0';
    return false;  // too long: not a name we know
}

uintptr_t VerifyVtable(const SymbolDef& d, uintptr_t base, char* why, size_t cap) {
    const uintptr_t vt = base + d.rva;
    sigscan::Range image;
    if (!sigscan::ImageRange(base, image) || !image.Contains(vt - 8, 16)) {
        Say(why, cap, "FAILED: rva 0x%llx is outside the image", static_cast<unsigned long long>(d.rva));
        return 0;
    }
    sigscan::Section sec;
    if (!sigscan::SectionOf(base, vt, sec) || sec.Executable() || sec.Writable()) {
        Say(why, cap, "FAILED: rva 0x%llx is not in a read-only data section", static_cast<unsigned long long>(d.rva));
        return 0;
    }
    uintptr_t colAddr = 0;
    CompleteObjectLocator col = {};
    if (!guard::Read(reinterpret_cast<const void*>(vt - 8), 0, colAddr) || !image.Contains(colAddr, sizeof(col)) ||
        !guard::ReadBytes(reinterpret_cast<const void*>(colAddr), &col, sizeof(col))) {
        Say(why, cap, "FAILED: no RTTI locator before the vtable");
        return 0;
    }
    if (col.signature != 1 || col.self != colAddr - base || !image.Contains(base + col.typeDescriptor, 0x11)) {
        Say(why, cap, "FAILED: invalid RTTI locator (signature %u)", col.signature);
        return 0;
    }
    char name[256];
    if (!ReadName(base + col.typeDescriptor + kTypeDescriptorName, name, sizeof(name)) || name[0] != '.') {
        Say(why, cap, "FAILED: unreadable RTTI type name");
        return 0;
    }
    if (d.pattern && strcmp(name, d.pattern) != 0) {
        Say(why, cap, "FAILED: RTTI name is %s, expected %s", name, d.pattern);
        return 0;
    }
    // The first two slots must point into code.
    for (int i = 0; i < 2; ++i) {
        uintptr_t slot = 0;
        sigscan::Section s;
        if (!guard::Read(reinterpret_cast<const void*>(vt), static_cast<size_t>(i) * 8, slot) ||
            !sigscan::SectionOf(base, slot, s) || !s.Executable()) {
            Say(why, cap, "FAILED: vtable slot %d doesn't point into code", i);
            return 0;
        }
    }
    if (d.pattern)
        Say(why, cap, "verified (vtable %s at rva 0x%llx)", name, static_cast<unsigned long long>(d.rva));
    else  // TODO verify in game: pin the exact RTTI name once a log shows it.
        Say(why, cap, "verified (vtable structure at rva 0x%llx; RTTI name %s)", static_cast<unsigned long long>(d.rva),
            name);
    return vt;
}

// One RIP-relative pattern: every match must load the same global. 0 matches -> 0 (neutral).
// Returns the global's address, or ~0 if matches disagree.
uintptr_t RipTarget(const char* pattern, int dispOffset, int insnEnd, uintptr_t hint, uintptr_t base, size_t& matches) {
    matches = 0;
    sigscan::Pattern pat;
    if (!pattern || !pat.Parse(pattern) || dispOffset < 0 || insnEnd < dispOffset + 4 ||
        static_cast<size_t>(insnEnd) > pat.Size())
        return 0;
    constexpr size_t kMax = 8;
    uintptr_t hits[kMax] = {};
    if (hint && sigscan::MatchAt(hint, pat)) {
        hits[0] = hint;
        matches = 1;
    } else {
        sigscan::Range text;
        if (!sigscan::CodeRange(base, text)) return 0;
        matches = sigscan::Scan(text, pat, hits, kMax, kMax);
    }
    uintptr_t target = 0;
    for (size_t i = 0; i < matches && i < kMax; ++i) {
        int32_t disp = 0;
        if (!guard::Read(reinterpret_cast<const void*>(hits[i]), static_cast<size_t>(dispOffset), disp)) return ~uintptr_t{0};
        const uintptr_t t = hits[i] + static_cast<uintptr_t>(insnEnd) + static_cast<uintptr_t>(static_cast<intptr_t>(disp));
        if (target && t != target) return ~uintptr_t{0};
        target = t;
    }
    return target;
}

uintptr_t VerifyRipGlobal(const SymbolDef& d, uintptr_t base, char* why, size_t cap) {
    const uintptr_t expected = base + d.rva;
    uintptr_t hint = 0;
    for (const auto& h : kRipHints)
        if (h.id == d.id) hint = base + h.codeRva;

    int confirmed = 0;
    char detail[160] = "";
    auto check = [&](const char* label, const char* pattern, int dispOff, int end, uintptr_t hintAddr) -> bool {
        size_t matches = 0;
        const uintptr_t t = RipTarget(pattern, dispOff, end, hintAddr, base, matches);
        if (matches == 0 || t == 0) return true;  // not found: neutral
        if (t == ~uintptr_t{0}) {
            Say(why, cap, "FAILED: %s pattern loads different globals", label);
            return false;
        }
        if (t != expected) {
            Say(why, cap, "FAILED: %s pattern loads rva 0x%llx, expected 0x%llx", label, Rva(t, base),
                static_cast<unsigned long long>(d.rva));
            return false;
        }
        ++confirmed;
        const size_t len = strlen(detail);
        snprintf(detail + len, sizeof(detail) - len, "%s%s", len ? " + " : "", label);
        return true;
    };
    if (!check("primary", d.pattern, d.dispOffset, d.insnEnd, hint)) return 0;
    for (const auto& alt : kRipAlternates)
        if (alt.id == d.id && !check("alternate", alt.pattern, alt.dispOffset, alt.insnEnd, 0)) return 0;
    if (!confirmed) {
        Say(why, cap, "FAILED: no code loading the global was found");
        return 0;
    }
    sigscan::Section sec;
    if (!sigscan::SectionOf(base, expected, sec) || sec.Executable()) {
        Say(why, cap, "FAILED: rva 0x%llx is not in a data section", static_cast<unsigned long long>(d.rva));
        return 0;
    }
    Say(why, cap, "verified (global at rva 0x%llx, loaded by %s code)", static_cast<unsigned long long>(d.rva), detail);
    return expected;
}

}  // namespace

namespace detail {
uintptr_t Verify(const SymbolDef& def, uintptr_t moduleBase, char* why, size_t whyCap) {
    if (whyCap) why[0] = '\0';
    if (!moduleBase) {
        Say(why, whyCap, "FAILED: no module");
        return 0;
    }
    switch (def.check) {
        case Check::Signature: return VerifySignature(def, moduleBase, why, whyCap);
        case Check::FunctionStart: return VerifyFunctionStart(def, moduleBase, why, whyCap);
        case Check::Vtable: return VerifyVtable(def, moduleBase, why, whyCap);
        case Check::RipGlobal: return VerifyRipGlobal(def, moduleBase, why, whyCap);
    }
    Say(why, whyCap, "FAILED: unknown check");
    return 0;
}
}  // namespace detail

uintptr_t Base() { return sigscan::MainModule(); }

bool IsSupportedBuild() {
    int b = g_build.load(std::memory_order_acquire);
    if (b >= 0) return b == 1;
    const uintptr_t base = Base();
    const uint32_t stamp = sigscan::TimeDateStamp(base);
    const uint32_t size = sigscan::SizeOfImage(base);
    b = stamp == kBuildTimestamp ? 1 : 0;
    int expected = -1;
    if (g_build.compare_exchange_strong(expected, b)) {
        if (b) {
            KLOG_INFO("game: DarkSoulsII.exe 1.03 (timestamp 0x%08X, image size 0x%X)", stamp, size);
            if (size != kSizeOfImage)
                KLOG_WARN("game: image size 0x%X differs from 1.03's 0x%X (unpacked or modified exe?); every symbol is "
                          "still verified before use", size, kSizeOfImage);
        } else {
            KLOG_WARN("game: DarkSoulsII.exe timestamp 0x%08X (image size 0x%X) is not 1.03 (0x%08X): game symbols are "
                      "off this run", stamp, size, kBuildTimestamp);
        }
    }
    return g_build.load(std::memory_order_acquire) == 1;
}

const SymbolDef& Def(Sym s) {
    const size_t i = static_cast<size_t>(s);
    return kDefs[i < kCount ? i : 0];
}

uintptr_t Resolve(Sym s) {
    const size_t i = static_cast<size_t>(s);
    if (i >= kCount) return 0;
    const int st = g_state[i].load(std::memory_order_acquire);
    if (st == kResolved) return g_value[i];
    if (st == kFailed) return 0;
    if (!IsSupportedBuild()) return 0;  // logged once by IsSupportedBuild

    AcquireSRWLockExclusive(&g_lock);
    uintptr_t value = 0;
    if (g_state[i].load(std::memory_order_relaxed) == kUnresolved) {
        char why[256];
        value = detail::Verify(kDefs[i], Base(), why, sizeof(why));
        g_value[i] = value;
        g_state[i].store(value ? kResolved : kFailed, std::memory_order_release);
        if (value) KLOG_INFO("symbol %s: %s", kDefs[i].name, why);
        else KLOG_ERROR("symbol %s: %s", kDefs[i].name, why);
    } else {
        value = g_state[i].load(std::memory_order_relaxed) == kResolved ? g_value[i] : 0;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return value;
}

bool ResolveAll(const char* feature, std::initializer_list<Sym> syms) {
    bool ok = true;
    for (Sym s : syms) {
        if (Resolve(s)) continue;
        ok = false;
        KLOG_WARN("%s: needs %s, which is unavailable this run", feature ? feature : "?", Def(s).name);
    }
    return ok;
}

bool IsA(const void* object, Sym vt) {
    const uintptr_t want = Resolve(vt);
    if (!want || !object) return false;
    uintptr_t have = 0;
    return guard::Read(object, 0, have) && have == want;
}

uintptr_t VtableSlot(Sym vt, int index) {
    const uintptr_t table = Resolve(vt);
    if (!table || index < 0 || index > 512) return 0;
    uintptr_t slot = 0;
    if (!guard::Read(reinterpret_cast<const void*>(table), static_cast<size_t>(index) * sizeof(uintptr_t), slot)) return 0;
    return slot;
}

}  // namespace kindred::game

// Declared in platform/hooks.h; lives here so platform/ doesn't depend on game/.
namespace kindred::hooks {
bool HookVerified(game::Sym sym, void* detour, void** original, const char* owner) {
    const uintptr_t target = game::Resolve(sym);
    const char* name = game::Def(sym).name;
    if (!target) {
        KLOG_ERROR("hooks: not hooking %s for %s: the symbol didn't verify", name, owner ? owner : "?");
        return false;
    }
    return HookAddress(reinterpret_cast<void*>(target), detour, original, name, owner);
}
}  // namespace kindred::hooks
