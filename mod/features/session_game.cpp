#include "features/session_game.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "game/layout.h"
#include "game/symbols.h"
#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"

namespace kindred::session::gamecalls {

namespace {

namespace L = game::layout;
using game::Fn;
using game::Sym;

// --- Game functions (DarkSoulsII.exe 1.03, docs/re-map.md). Signatures as used since 0.2.0-test2..4.
// CCallResult::Run(void* param[, bool ioFailure, SteamAPICall_t call]); both overloads take param in the same register.
using ResultRun_t = void (*)(void* self, void* param, uint8_t ioFailure, uint64_t call);
using CreateHostSession_t = char (*)(void* netSessionManager, uintptr_t unused);
using SearchResultCtor_t = void* (*)(void* self);
using SearchResultDtor_t = void (*)(void* self);
using GetSessionKey_t = void (*)(void* session, void* out, uint8_t flag);  // SteamSessionLight method 4
using SerializeKey_t = char (*)(void* info, void* stream);
using ReadSessionInfo_t = char (*)(void* info, const uint8_t* const* range, uint32_t offset);
using StreamCtor_t = void* (*)(void* stream, void* buffer, size_t size);
using StreamWrite_t = size_t (*)(void* stream, const void* src, size_t n);
using GuestValues_t = void* (*)(void* out, uint32_t signType, uint32_t flag1, uint8_t flag2);
using GuestFactory_t = int (*)(void* mgr, void* sessionInfo, void* guestValues, uint32_t extra);
using HostFactory_t = char (*)(void* mgr, const char* guestId, void* summon, void* position);
// Leave session (exe+0x5205D0): takes the NetSessionManager, as its LeaveSession-job caller passes [holder+0]
// (re-map "Sessions"). VERIFY IN GAME: first real call (signature/argument inferred from the call site).
using LeaveSession_t = void (*)(void* netSessionManager);

template <typename T>
T Peek(const void* p, size_t offset) {
    T v{};
    guard::Read(p, offset, v);
    return v;
}

void* Holder() {
    const uintptr_t g = game::Resolve(Sym::NetHolder);
    return g ? Peek<void*>(reinterpret_cast<const void*>(g), 0) : nullptr;
}

// The NetSessionManager, type-checked when its vtable symbol verified (it is RTTI-checked, so it normally does).
void* NetSessionManager() {
    void* h = Holder();
    void* nsm = h ? Peek<void*>(h, L::kHolderNetSessionManager) : nullptr;
    if (!nsm) return nullptr;
    if (game::Resolve(Sym::VtNetSessionManager) && !game::IsA(nsm, Sym::VtNetSessionManager)) return nullptr;
    return nsm;
}
void* MultiplayManager() {
    void* h = Holder();
    return h ? Peek<void*>(h, L::kHolderMultiplayManager) : nullptr;
}

// Runs fn fault- and exception-contained (no C++ exception may cross the game's frames). False on either.
template <typename F>
bool Contained(const char* what, F&& fn) {
    bool threw = false;
    const bool ok = guard::Invoke(what, [&] {
        try {
            fn();
        } catch (...) {
            threw = true;
        }
    });
    if (threw) KLOG_ERROR("session: %s threw", what);
    return ok && !threw;
}

// Same steps as the game's own writer for summon requests: the two values, then the session key.
// Runs inside the caller's guard.
size_t WriteSessionInfo(void* info, uint8_t* out, size_t cap) {
    const auto ctor = Fn<StreamCtor_t>(Sym::StreamCtor);
    const auto write = Fn<StreamWrite_t>(Sym::StreamWrite);
    const auto serialize = Fn<SerializeKey_t>(Sym::SerializeKey);
    if (!ctor || !write || !serialize) return 0;
    alignas(16) uint8_t stream[L::kStreamScratch] = {};
    ctor(stream, out, cap);
    if (write(stream, static_cast<uint8_t*>(info) + L::kSessionInfoValues, 16) != 16) return 0;
    if (!serialize(info, stream)) return 0;
    const size_t written = Peek<size_t>(stream, L::kStreamBytesWritten);
    return written <= cap ? written : 0;
}

// ---- call-result hooks ----
ResultRun_t oCreated[2];
ResultRun_t oEnter[2];
std::atomic<bool> g_hookFault{false};

SRWLOCK g_lock = SRWLOCK_INIT;
constexpr size_t kQueue = 32;
LobbyResult g_queue[kQueue];
size_t g_head = 0, g_count = 0;

void Push(const LobbyResult& r) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_count < kQueue) {
        g_queue[(g_head + g_count) % kQueue] = r;
        ++g_count;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// Slot 0 is Run(param, ioFailure, call): the game only uses it when `call` is the one it is waiting for.
bool Awaited(const void* self, uint64_t call) { return self && Peek<uint64_t>(self, L::kCallResultApiCall) == call; }

void OnCreated(void* self, void* param, uint8_t ioFailure) {
    if (!game::IsA(self, Sym::VtLobbyCreated) || !param) return;
    LobbyResult r;
    r.created = true;
    r.result = Peek<int32_t>(param, L::kLobbyCreatedResult);
    r.lobby = Peek<uint64_t>(param, L::kLobbyCreatedLobbyId);
    r.ioFailure = ioFailure != 0;
    Push(r);
}

void OnEnter(void* self, void* param, uint8_t ioFailure) {
    if (!game::IsA(self, Sym::VtLobbyEnter) || !param) return;
    LobbyResult r;
    r.created = false;
    r.lobby = Peek<uint64_t>(param, L::kLobbyEnterLobbyId);
    r.response = Peek<uint32_t>(param, L::kLobbyEnterResponse);
    r.ioFailure = ioFailure != 0;
    Push(r);
}

// Our part of a detour runs fault- and exception-contained; the original is always called afterwards.
template <typename F>
void Observe(const char* what, F&& fn) {
    if (!Contained(what, fn)) g_hookFault.store(true);
}

void hkCreated0(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby created", [&] { if (Awaited(s, c)) OnCreated(s, p, f); });
    oCreated[0](s, p, f, c);
}
void hkCreated1(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby created", [&] { OnCreated(s, p, 0); });
    oCreated[1](s, p, f, c);
}
void hkEnter0(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby entered", [&] { if (Awaited(s, c)) OnEnter(s, p, f); });
    oEnter[0](s, p, f, c);
}
void hkEnter1(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby entered", [&] { OnEnter(s, p, 0); });
    oEnter[1](s, p, f, c);
}

}  // namespace

State Read() {
    State s;
    void* nsm = NetSessionManager();
    if (nsm) {
        s.managerExists = true;
        s.systemState = Peek<uint32_t>(nsm, L::kNsmSystemState);
        s.hostJoin = Peek<uint32_t>(nsm, L::kNsmHostJoinState);
    }
    void* mgr = MultiplayManager();
    s.controller = mgr ? Peek<void*>(mgr, L::kMpmActiveController) : nullptr;
    if (!s.controller) {
        s.kind = State::Kind::None;
    } else if (game::IsA(s.controller, Sym::VtJoinCtrl)) {
        s.kind = State::Kind::Guest;
        s.hasGuestState = guard::Read(s.controller, L::kJoinCtrlState, s.guestState);
    } else if (game::IsA(s.controller, Sym::VtAcceptCtrl)) {
        s.kind = State::Kind::Host;
    } else {
        s.kind = State::Kind::Unknown;
    }
    return s;
}

bool HostSymbols() {
    return game::ResolveAll("session", {Sym::NetHolder, Sym::CreateHostSession, Sym::SearchResultCtor,
                                        Sym::SearchResultDtor, Sym::SerializeKey, Sym::StreamCtor, Sym::StreamWrite,
                                        Sym::VtSteamSessionLight, Sym::HostFactory});
}

bool GuestSymbols() {
    return game::ResolveAll("session", {Sym::NetHolder, Sym::SearchResultCtor, Sym::SearchResultDtor,
                                        Sym::ReadSessionInfo, Sym::GuestValues, Sym::GuestFactory});
}

bool LeaveSymbol() { return game::Resolve(Sym::LeaveSession) != 0; }

bool CreateHostSession(bool& accepted) {
    accepted = false;
    void* nsm = NetSessionManager();
    const auto create = Fn<CreateHostSession_t>(Sym::CreateHostSession);
    if (!nsm || !create) return true;
    return Contained("create host session", [&] { accepted = create(nsm, 0) != 0; });
}

bool BuildSessionInfo(std::vector<uint8_t>& out, std::string& why) {
    out.clear();
    void* nsm = NetSessionManager();
    void* session = nsm ? Peek<void*>(nsm, L::kNsmSessionHandle) : nullptr;
    const auto ctor = Fn<SearchResultCtor_t>(Sym::SearchResultCtor);
    const auto dtor = Fn<SearchResultDtor_t>(Sym::SearchResultDtor);
    const auto getKey =
        reinterpret_cast<GetSessionKey_t>(game::VtableSlot(Sym::VtSteamSessionLight, L::kSslGetSessionKeySlot));
    if (!ctor || !dtor || !getKey) {
        why = "session-key functions unavailable this run";
        return true;
    }
    if (!game::IsA(session, Sym::VtSteamSessionLight)) {
        why = "no Steam session object at NetSessionManager+0x10";
        return true;
    }
    uint8_t bytes[256] = {};
    size_t len = 0;
    const bool ok = Contained("write session info", [&] {
        alignas(16) uint8_t info[L::kSessionInfoScratch] = {};
        ctor(info);
        // The two 64-bit values stay 0: what the game puts there is unknown (test4 joined with 0 - verify in game).
        getKey(session, info, 0);
        len = WriteSessionInfo(info, bytes, L::kSessionInfoMaxBytes);
        dtor(info);
    });
    if (!ok) return false;
    if (!len) {
        why = "the game's writer produced no bytes";
        return true;
    }
    out.assign(bytes, bytes + len);
    return true;
}

bool FeedGuestFactory(const std::vector<uint8_t>& bytes, bool& created, std::string& why) {
    created = false;
    void* mgr = MultiplayManager();
    const auto ctor = Fn<SearchResultCtor_t>(Sym::SearchResultCtor);
    const auto dtor = Fn<SearchResultDtor_t>(Sym::SearchResultDtor);
    const auto readInfo = Fn<ReadSessionInfo_t>(Sym::ReadSessionInfo);
    const auto values7 = Fn<GuestValues_t>(Sym::GuestValues);
    const auto factory = Fn<GuestFactory_t>(Sym::GuestFactory);
    if (!mgr || !ctor || !dtor || !readInfo || !values7 || !factory) {
        why = mgr ? "join functions unavailable this run" : "no multiplay manager (load a character)";
        return true;
    }
    if (bytes.size() < 16 || bytes.size() > L::kSessionInfoMaxBytes) {
        why = "session info size " + std::to_string(bytes.size()) + " out of range";
        return true;
    }
    if (Peek<void*>(mgr, L::kMpmActiveController)) {
        why = "another multiplayer controller is already active";
        return true;
    }
    bool readOk = false;
    const bool ok = Contained("guest factory", [&] {
        alignas(16) uint8_t info[L::kSessionInfoScratch] = {};
        ctor(info);
        const uint8_t* range[2] = {bytes.data(), bytes.data() + bytes.size()};
        readOk = readInfo(info, range, 0) != 0;
        if (readOk) {
            alignas(16) uint8_t values[L::kGuestValuesScratch] = {};
            // Sign type: white sign best guess (layout.h, verify in game); same flags the game's push handler uses.
            values7(values, L::kSignTypeWhite, 1, 0);
            factory(mgr, info, values, 0);
        }
        dtor(info);  // the factory keeps its own copy (confirmed test4)
    });
    if (!ok) return false;
    if (!readOk) {
        why = "the game could not read the session info";
        return true;
    }
    void* ctrl = Peek<void*>(mgr, L::kMpmActiveController);
    created = ctrl != nullptr;
    if (!created) why = "the factory created no controller";
    else if (!game::IsA(ctrl, Sym::VtJoinCtrl)) KLOG_WARN("session: active controller %p after the guest factory isn't a join controller", ctrl);
    return true;
}

bool CreateHostController(uint64_t guest, bool& created) {
    created = false;
    void* mgr = MultiplayManager();
    const auto factory = Fn<HostFactory_t>(Sym::HostFactory);
    if (!mgr || !factory) return true;
    char id[L::kGuestIdChars + 1];
    snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(guest));  // the network library's player-ID form
    L::HostSummon summon = {static_cast<uint8_t>(L::kSignTypeWhite), {}, 0, 0, 1};
    const bool ok = Contained("host factory", [&] { created = factory(mgr, id, &summon, nullptr) != 0; });
    if (ok) KLOG_INFO("session: host controller for %s %s", id, created ? "created" : "refused by the game");
    return ok;
}

bool LeaveSession(bool& called) {
    called = false;
    void* nsm = NetSessionManager();
    const auto leave = Fn<LeaveSession_t>(Sym::LeaveSession);
    if (!nsm || !leave) return true;
    called = true;
    return Contained("leave session", [&] { leave(nsm); });
}

bool InstallHooks(const char* owner) {
    if (!game::ResolveAll(owner, {Sym::VtLobbyCreated, Sym::VtLobbyEnter})) return false;
    void* created[2] = {reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyCreated, L::kCallResultRunWithCallSlot)),
                        reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyCreated, L::kCallResultRunSlot))};
    void* enter[2] = {reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyEnter, L::kCallResultRunWithCallSlot)),
                      reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyEnter, L::kCallResultRunSlot))};
    bool ok = hooks::HookAddressT(created[0], &hkCreated0, &oCreated[0], "LobbyCreated 0", owner);
    ok = hooks::HookAddressT(created[1], &hkCreated1, &oCreated[1], "LobbyCreated 1", owner) && ok;
    ok = hooks::HookAddressT(enter[0], &hkEnter0, &oEnter[0], "LobbyEnter 0", owner) && ok;
    ok = hooks::HookAddressT(enter[1], &hkEnter1, &oEnter[1], "LobbyEnter 1", owner) && ok;
    return ok;
}

bool PopLobbyResult(LobbyResult& out) {
    AcquireSRWLockExclusive(&g_lock);
    const bool any = g_count > 0;
    if (any) {
        out = g_queue[g_head];
        g_head = (g_head + 1) % kQueue;
        --g_count;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return any;
}

bool HookFaulted() { return g_hookFault.load(); }

}  // namespace kindred::session::gamecalls
