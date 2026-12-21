// Every address Kindred uses in DarkSoulsII.exe, with how it is verified before first use.
//
// "Be conservative with the map": nothing is scanned or touched up front. A symbol is resolved the first
// time a feature asks for it, verified, cached, and only symbols of features that are switched on are
// ever looked at. A symbol that fails verification resolves to 0 and the feature that needs it stays off.
#pragma once
#include <cstdint>
#include <initializer_list>

namespace kindred::game {

constexpr uint32_t kBuildTimestamp = 0x6322EF1D;  // PE timestamp of DarkSoulsII.exe 1.03
// SizeOfImage of 1.03 as loaded (DS2S-META; 1.02 is 0x20B6000). Logged when it differs, not required:
// unpacked exes (Steamless) change it, and every symbol is verified individually anyway.
constexpr uint32_t kSizeOfImage = 0x1D76000;

enum class Check : uint8_t {
    Signature,      // `pattern` (AOB, "??" wildcards) must match at rva; if not, a unique match in .text is used
    FunctionStart,  // rva must be the start of a function in the exe's .pdata (weak; until a signature exists)
    Vtable,         // rva must be a vtable whose RTTI type name equals `pattern` (e.g. ".?AVNetSessionManager@@");
                    // pattern == nullptr: structural check only (valid RTTI locator, read-only section, slots in code)
    RipGlobal,      // `pattern` matches code that loads the global; disp32 at match+`dispOffset`, next insn at match+`insnEnd`
};

enum class Sym : uint16_t {
    // Sessions and co-op controllers (docs/re-map.md)
    NetHolder,
    CreateHostSession,
    LeaveSession,
    GuestEndRequest,
    GuestValues,
    GuestFactory,
    HostFactory,
    // Session key (NRSessionSearchResult) and its serialization
    SearchResultCtor,
    SearchResultDtor,
    SerializeKey,
    ReadSessionInfo,
    StreamCtor,
    StreamWrite,
    // Vtables, used to check what an object is before reading it
    VtNetSessionManager,
    VtSteamSessionLight,
    VtLobbyCreated,
    VtLobbyEnter,
    VtJoinCtrl,
    VtAcceptCtrl,
    // World state and co-op rules (public RE for 1.0.3, docs/re-map.md "Public RE"; verify in game)
    GameManager,          // global: GameManagerImp* (exe+0x16148F0)
    EventFlagSet,         // (mgr, id, value) no MP checks (exe+0x4750B0)
    EventFlagGet,         // (mgr, id) (exe+0x474230)
    SendEveryoneHome,     // (mgr, reason): guest "everyone go home" (exe+0x2C9220)
    PhantomReturnAfterBoss,  // (exe+0x191BB0)
    WorldResetOnRest,     // (exe+0x17FD70)
    Count
};

struct SymbolDef {
    Sym id;
    const char* name;
    uintptr_t rva;        // 1.03
    Check check;
    const char* pattern;  // AOB for Signature/RipGlobal, RTTI name for Vtable, nullptr for FunctionStart
    int dispOffset;       // RipGlobal only
    int insnEnd;          // RipGlobal only
};

// True if the running exe is 1.03 (PE timestamp). Without it every Resolve() returns 0.
bool IsSupportedBuild();
uintptr_t Base();

const SymbolDef& Def(Sym s);

// Verifies on first call, then returns the cached absolute address. 0 = not usable this run (logged once).
// Thread-safe. Never faults: verification reads go through guard::.
uintptr_t Resolve(Sym s);

// Resolves all of `syms`; logs each failure under `feature`. True only if every one resolved.
bool ResolveAll(const char* feature, std::initializer_list<Sym> syms);

template <typename F>
F Fn(Sym s) { return reinterpret_cast<F>(Resolve(s)); }

// True if `object`'s first field is the vtable `vt` (read through guard::, so any pointer is safe to pass).
bool IsA(const void* object, Sym vt);

// Reads slot `index` of the vtable `vt` (0 if unresolved/unreadable). For hooking virtual methods.
uintptr_t VtableSlot(Sym vt, int index);

namespace detail {
// Verifies one definition against a loaded module, without the build check or caching (tests run it against
// their own exe). Returns the verified absolute address or 0; `how`/`why` describe the outcome.
uintptr_t Verify(const SymbolDef& def, uintptr_t moduleBase, char* why, size_t whyCap);
}  // namespace detail

}  // namespace kindred::game
