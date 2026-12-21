#include "features/session.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "features/feature.h"
#include "game/layout.h"
#include "game/symbols.h"
#include "platform/game_thread.h"
#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"
#include "steam/steam.h"

namespace kindred::session {

namespace {

// Test-stage code (0.2.0-test4), kept as it was apart from the framework migration: symbols come from
// game::Resolve, game memory is read through guard::, offsets come from game/layout.h, and the per-frame work
// runs in Tick() (called from the framework's SteamAPI_RunCallbacks hook via game_thread::Pump, fault-contained).
// It will be rewritten.
namespace L = game::layout;
using game::Sym;

constexpr char kName[] = "session";
features::Feature* g_feature = nullptr;  // for disabling from the Steam call-result detours

// --- Game functions (DarkSoulsII.exe 1.03, see docs/re-map.md)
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

// Session info = session key (0xA8 bytes) + two 64-bit values; serialized form is at most 163 bytes.
constexpr size_t kInfoValues = L::kSessionInfoValues;
constexpr size_t kInfoMaxBytes = L::kSessionInfoMaxBytes;
// Guesses until the two-player test confirms them (docs/re-map.md).
constexpr uint32_t kWhiteSign = L::kSignTypeWhite;

ResultRun_t oCreated[2];
ResultRun_t oEnter[2];

std::wstring g_ini;            // kindred\kindred.ini
uint64_t g_publishAt = 0;      // tick count at which to log the host's session info
uint64_t g_hostLobby = 0;      // our hosted lobby, 0 = not hosting
uint64_t g_nextPoll = 0;
std::set<uint64_t> g_accepted; // guests the host controller was created for

// Guarded read: 0 / nullptr if the memory isn't readable.
template <typename T>
T Read(const void* p, size_t offset) {
    T v{};
    guard::Read(p, offset, v);
    return v;
}

// Every game function is resolved (verified) on first use (game::Fn). Callers check for null before calling.
using game::Fn;

bool IsVtable(const void* self, Sym vt) { return game::IsA(self, vt); }

void* Holder() {
    const uintptr_t g = game::Resolve(Sym::NetHolder);
    return g ? Read<void*>(reinterpret_cast<const void*>(g), 0) : nullptr;
}
void* NetSessionManager() { void* h = Holder(); return h ? Read<void*>(h, L::kHolderNetSessionManager) : nullptr; }
void* MultiplayManager() { void* h = Holder(); return h ? Read<void*>(h, L::kHolderMultiplayManager) : nullptr; }

std::string Hex(const uint8_t* p, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) { out += digits[p[i] >> 4]; out += digits[p[i] & 15]; }
    return out;
}

std::vector<uint8_t> Unhex(const std::string& s) {
    std::vector<uint8_t> out;
    int hi = -1;
    for (char c : s) {
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else { out.push_back(static_cast<uint8_t>(hi * 16 + v)); hi = -1; }
    }
    return out;
}

// Same steps as the game's own writer for summon requests: the two values, then the session key.
size_t WriteSessionInfo(void* info, uint8_t* out, size_t cap) {
    const auto ctor = Fn<StreamCtor_t>(Sym::StreamCtor);
    const auto write = Fn<StreamWrite_t>(Sym::StreamWrite);
    const auto serialize = Fn<SerializeKey_t>(Sym::SerializeKey);
    if (!ctor || !write || !serialize) return 0;
    alignas(16) uint8_t stream[L::kStreamScratch] = {};
    ctor(stream, out, cap);
    if (write(stream, static_cast<uint8_t*>(info) + kInfoValues, 16) != 16) return 0;
    if (!serialize(info, stream)) return 0;
    return Read<size_t>(stream, L::kStreamBytesWritten);  // bytes written
}

// --- Host

void HostCreate() {
    KLOG_INFO("F9: host (thread %lu)", GetCurrentThreadId());
    void* nsm = NetSessionManager();
    if (!nsm) {
        KLOG_INFO("F9: the game's session manager doesn't exist yet; load a character first");
        MessageBeep(MB_ICONHAND);
        return;
    }
    const auto create = Fn<CreateHostSession_t>(Sym::CreateHostSession);
    if (!create) {
        KLOG_INFO("F9: create host session is unavailable this run (see the symbol lines above)");
        MessageBeep(MB_ICONHAND);
        return;
    }
    const bool started = create(nsm, 0) != 0;
    KLOG_INFO("F9: create host session -> %s", started ? "started" : "refused by the game");
    if (!started) MessageBeep(MB_ICONHAND);
}

// Logs the host's session info as a line the guest pastes into kindred.ini.
void PublishSessionInfo() {
    void* nsm = NetSessionManager();
    void* session = nsm ? Read<void*>(nsm, L::kNsmSessionHandle) : nullptr;
    const auto ctor = Fn<SearchResultCtor_t>(Sym::SearchResultCtor);
    const auto dtor = Fn<SearchResultDtor_t>(Sym::SearchResultDtor);
    const auto getKey = reinterpret_cast<GetSessionKey_t>(game::VtableSlot(Sym::VtSteamSessionLight, L::kSslGetSessionKeySlot));
    if (!ctor || !dtor || !getKey) {
        KLOG_INFO("host: session-key functions unavailable this run");
        MessageBeep(MB_ICONHAND);
        return;
    }
    if (!IsVtable(session, Sym::VtSteamSessionLight)) {
        KLOG_INFO("host: no Steam session object at NetSessionManager+0x10");
        MessageBeep(MB_ICONHAND);
        return;
    }
    alignas(16) uint8_t info[L::kSessionInfoScratch] = {};
    ctor(info);
    // The two 64-bit values stay 0: what the game puts there is unknown (test 4 checks whether 0 works).
    getKey(session, info, 0);
    uint8_t bytes[256] = {};
    const size_t len = WriteSessionInfo(info, bytes, kInfoMaxBytes);
    dtor(info);
    if (!len) {
        KLOG_INFO("host: could not write the session info");
        MessageBeep(MB_ICONHAND);
        return;
    }
    KLOG_INFO("HOST: send your guest this line for the [session] section of kindred.ini:");
    KLOG_INFO("join = %s", Hex(bytes, len).c_str());
    MessageBeep(MB_OK);
}

// Creates the host controller for a guest who entered our lobby (what the server's summon reply normally does).
void AcceptGuest(uint64_t guest) {
    void* mgr = MultiplayManager();
    const auto factory = Fn<HostFactory_t>(Sym::HostFactory);
    if (!mgr || !factory) return;
    char id[L::kGuestIdChars + 1];
    snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(guest));  // the network library's player-ID form
    L::HostSummon summon = {static_cast<uint8_t>(kWhiteSign), {}, 0, 0, 1};
    const bool ok = factory(mgr, id, &summon, nullptr) != 0;
    KLOG_INFO("host: guest %s entered the lobby -> host controller %s", id, ok ? "created" : "refused");
    MessageBeep(ok ? MB_OK : MB_ICONHAND);
}

void PollLobby() {
    if (!g_hostLobby) return;
    const uint64_t owner = steam::LobbyOwner(g_hostLobby);
    const int members = steam::LobbyMemberCount(g_hostLobby);
    for (int i = 0; i < members; ++i) {
        const uint64_t m = steam::LobbyMember(g_hostLobby, i);
        if (m && m != owner && g_accepted.insert(m).second) AcceptGuest(m);
    }
}

// --- Guest

void Join() {
    KLOG_INFO("F10: join (thread %lu)", GetCurrentThreadId());
    char buf[1024] = {};
    GetPrivateProfileStringA("session", "join", "", buf, sizeof(buf), log::Utf8(g_ini).c_str());
    const std::vector<uint8_t> bytes = Unhex(buf);
    void* mgr = MultiplayManager();
    if (bytes.size() < 16 || bytes.size() > kInfoMaxBytes || !mgr) {
        KLOG_INFO("F10: no usable 'join =' line in kindred.ini (%zu bytes)%s", bytes.size(), mgr ? "" : ", or no session manager yet");
        MessageBeep(MB_ICONHAND);
        return;
    }
    const auto ctor = Fn<SearchResultCtor_t>(Sym::SearchResultCtor);
    const auto dtor = Fn<SearchResultDtor_t>(Sym::SearchResultDtor);
    const auto readInfo = Fn<ReadSessionInfo_t>(Sym::ReadSessionInfo);
    const auto values7 = Fn<GuestValues_t>(Sym::GuestValues);
    const auto factory = Fn<GuestFactory_t>(Sym::GuestFactory);
    if (!ctor || !dtor || !readInfo || !values7 || !factory) {
        KLOG_INFO("F10: join functions unavailable this run (see the symbol lines above)");
        MessageBeep(MB_ICONHAND);
        return;
    }
    alignas(16) uint8_t info[L::kSessionInfoScratch] = {};
    ctor(info);
    const uint8_t* range[2] = {bytes.data(), bytes.data() + bytes.size()};
    bool ok = readInfo(info, range, 0) != 0;
    KLOG_INFO("F10: session info read %s (%zu bytes)", ok ? "ok" : "FAILED", bytes.size());
    if (ok) {
        alignas(16) uint8_t values[L::kGuestValuesScratch] = {};
        values7(values, kWhiteSign, 1, 0);  // same flags the game's push handler uses
        factory(mgr, info, values, 0);
        ok = Read<void*>(mgr, L::kMpmActiveController) != nullptr;
        KLOG_INFO("F10: guest controller %s", ok ? "created" : "NOT created (another one is active?)");
    }
    dtor(info);  // the factory keeps its own copy
    MessageBeep(ok ? MB_OK : MB_ICONHAND);
}

// --- Both: log every change of the session state and the active controller

void LogChanges() {
    static uint32_t lastSys = ~0u, lastHj = ~0u, lastState = ~0u;
    static void* lastCtrl = reinterpret_cast<void*>(1);
    if (void* nsm = NetSessionManager()) {
        const uint32_t sys = Read<uint32_t>(nsm, L::kNsmSystemState), hj = Read<uint32_t>(nsm, L::kNsmHostJoinState);
        if (sys != lastSys || hj != lastHj) {
            KLOG_INFO("state: session system %u, host/join %u", sys, hj);
            lastSys = sys; lastHj = hj;
        }
    }
    void* mgr = MultiplayManager();
    void* ctrl = mgr ? Read<void*>(mgr, L::kMpmActiveController) : nullptr;
    if (ctrl != lastCtrl) {
        KLOG_INFO("state: active controller %p%s", ctrl,
                  IsVtable(ctrl, Sym::VtJoinCtrl) ? " (guest)" : IsVtable(ctrl, Sym::VtAcceptCtrl) ? " (host)" : "");
        lastCtrl = ctrl;
        lastState = ~0u;
    }
    if (IsVtable(ctrl, Sym::VtJoinCtrl)) {
        const uint32_t st = Read<uint32_t>(ctrl, L::kJoinCtrlState);
        if (st != lastState) {
            KLOG_INFO("state: guest controller state %u", st);
            lastState = st;
        }
    }
}

// --- Per-frame work, right after the game's own Steam update

bool OwnsForeground() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

bool Pressed(int vk, bool& wasDown) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge && OwnsForeground();
}

void Tick() {
    static bool announced = false, f9 = false, f10 = false;
    if (!announced) {
        announced = true;
        KLOG_INFO("session: Steam update running (thread %lu); F9 = host, F10 = join", GetCurrentThreadId());
    }
    if (Pressed(VK_F9, f9)) HostCreate();
    if (Pressed(VK_F10, f10)) Join();
    const uint64_t now = GetTickCount64();
    if (g_publishAt && now >= g_publishAt) {
        g_publishAt = 0;
        PublishSessionInfo();
    }
    if (now >= g_nextPoll) {
        g_nextPoll = now + 1000;
        PollLobby();
        LogChanges();
    }
}

// --- Steam's answers to the game's own lobby calls

void OnLobbyCreated(void* self, void* param, uint8_t ioFailure) {
    if (!IsVtable(self, Sym::VtLobbyCreated) || !param) return;
    const int32_t result = Read<int32_t>(param, L::kLobbyCreatedResult);
    const uint64_t lobby = Read<uint64_t>(param, L::kLobbyCreatedLobbyId);
    KLOG_INFO("steam: lobby created, result %d%s, lobby %llu", result, ioFailure ? " (IO failure)" : "",
              static_cast<unsigned long long>(lobby));
    if (result == L::kEResultOK) {
        g_hostLobby = lobby;
        g_accepted.clear();
        g_publishAt = GetTickCount64() + 1500;  // let the game finish handling the new lobby first
    } else {
        MessageBeep(MB_ICONHAND);
    }
}

void OnLobbyEnter(void* self, void* param, uint8_t ioFailure) {
    if (!IsVtable(self, Sym::VtLobbyEnter) || !param) return;
    const uint64_t lobby = Read<uint64_t>(param, L::kLobbyEnterLobbyId);
    const uint32_t response = Read<uint32_t>(param, L::kLobbyEnterResponse);
    KLOG_INFO("steam: lobby entered %llu, response %u%s, members %d", static_cast<unsigned long long>(lobby), response,
              ioFailure ? " (IO failure)" : "", steam::LobbyMemberCount(lobby));
}

// Slot 0 is Run(param, ioFailure, call): the game only uses it when `call` is the one it is waiting for.
// Slot 1 is Run(param): no IO-failure flag.
bool Awaited(const void* self, uint64_t call) { return self && Read<uint64_t>(self, L::kCallResultApiCall) == call; }

// Our part of a detour runs fault- and exception-contained; on failure the session feature is switched off
// from the game thread's next Pump (not from inside the detour). The original is always called.
template <typename F>
void Observe(const char* what, F&& fn) {
    bool threw = false;
    const bool ok = guard::Invoke(what, [&] {
        try {
            fn();
        } catch (...) {
            threw = true;
        }
    });
    if (ok && !threw) return;
    game_thread::Post([] {
        if (g_feature) features::Disable(g_feature, "fault in a Steam call-result detour");
    });
}

void hkCreated0(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby created", [&] { if (Awaited(s, c)) OnLobbyCreated(s, p, f); });
    oCreated[0](s, p, f, c);
}
void hkCreated1(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby created", [&] { OnLobbyCreated(s, p, 0); });
    oCreated[1](s, p, f, c);
}
void hkEnter0(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby entered", [&] { if (Awaited(s, c)) OnLobbyEnter(s, p, f); });
    oEnter[0](s, p, f, c);
}
void hkEnter1(void* s, void* p, uint8_t f, uint64_t c) {
    Observe("session: lobby entered", [&] { OnLobbyEnter(s, p, 0); });
    oEnter[1](s, p, f, c);
}

bool Install(const std::wstring& modDir) {
    if (!game::IsSupportedBuild()) {
        KLOG_INFO("session: DarkSoulsII.exe isn't version 1.03, co-op sessions are off");
        return false;
    }
    g_ini = modDir + L"\\kindred.ini";
    // Only the call-result vtables are needed up front (to hook them); everything else resolves on F9/F10.
    if (!game::ResolveAll(kName, {Sym::VtLobbyCreated, Sym::VtLobbyEnter})) return false;
    void* created[2] = {reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyCreated, L::kCallResultRunWithCallSlot)),
                        reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyCreated, L::kCallResultRunSlot))};
    void* enter[2] = {reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyEnter, L::kCallResultRunWithCallSlot)),
                      reinterpret_cast<void*>(game::VtableSlot(Sym::VtLobbyEnter, L::kCallResultRunSlot))};
    bool ok = hooks::HookAddressT(created[0], &hkCreated0, &oCreated[0], "LobbyCreated 0", kName);
    ok = hooks::HookAddressT(created[1], &hkCreated1, &oCreated[1], "LobbyCreated 1", kName) && ok;
    ok = hooks::HookAddressT(enter[0], &hkEnter0, &oEnter[0], "LobbyEnter 0", kName) && ok;
    ok = hooks::HookAddressT(enter[1], &hkEnter1, &oEnter[1], "LobbyEnter 1", kName) && ok;
    return ok;
}

class Session final : public features::Feature {
public:
    explicit Session(std::wstring modDir) : modDir_(std::move(modDir)) {}
    ~Session() override { if (g_feature == this) g_feature = nullptr; }
    const char* Name() const override { return kName; }
    bool Install() override {
        g_feature = this;
        return session::Install(modDir_);
    }
    void Tick(uint64_t) override { session::Tick(); }

private:
    std::wstring modDir_;
};

}  // namespace

std::unique_ptr<features::Feature> MakeSession(const std::wstring& modDir) { return std::make_unique<Session>(modDir); }

}  // namespace kindred::session
