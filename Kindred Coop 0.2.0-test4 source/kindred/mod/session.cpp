#include "session.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "game.h"
#include "hooks.h"
#include "log.h"
#include "steam.h"

namespace kindred::session {

namespace {

// --- Game functions (DarkSoulsII.exe 1.03, see docs/re-map.md)
using RunCallbacks_t = void (*)();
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
constexpr size_t kInfoValues = 0xA8;
constexpr size_t kInfoMaxBytes = 163;
// Guesses until the two-player test confirms them (docs/re-map.md).
constexpr uint32_t kWhiteSign = 1;

RunCallbacks_t oRunCallbacks;
ResultRun_t oCreated[2];
ResultRun_t oEnter[2];

std::wstring g_ini;            // kindred\kindred.ini
uint64_t g_publishAt = 0;      // tick count at which to log the host's session info
uint64_t g_hostLobby = 0;      // our hosted lobby, 0 = not hosting
uint64_t g_nextPoll = 0;
std::set<uint64_t> g_accepted; // guests the host controller was created for

template <typename T>
T Read(const void* p, size_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const char*>(p) + offset);
}

template <typename F>
F Fn(uintptr_t rva) { return reinterpret_cast<F>(game::Addr(rva)); }

bool IsVtable(const void* self, uintptr_t vtableRva) {
    return self && *static_cast<void* const*>(self) == reinterpret_cast<void*>(game::Addr(vtableRva));
}

void* Holder() { return *reinterpret_cast<void**>(game::Addr(game::kNetHolder)); }
void* NetSessionManager() { void* h = Holder(); return h ? Read<void*>(h, 0x00) : nullptr; }
void* MultiplayManager() { void* h = Holder(); return h ? Read<void*>(h, 0x18) : nullptr; }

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
    alignas(16) uint8_t stream[0x100] = {};
    Fn<StreamCtor_t>(game::kStreamCtor)(stream, out, cap);
    if (Fn<StreamWrite_t>(game::kStreamWrite)(stream, static_cast<uint8_t*>(info) + kInfoValues, 16) != 16) return 0;
    if (!Fn<SerializeKey_t>(game::kSerializeKey)(info, stream)) return 0;
    return Read<size_t>(stream, 0x30);  // bytes written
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
    const auto create = Fn<CreateHostSession_t>(game::kCreateHostSession);
    const bool started = create(nsm, 0) != 0;
    KLOG_INFO("F9: create host session -> %s", started ? "started" : "refused by the game");
    if (!started) MessageBeep(MB_ICONHAND);
}

// Logs the host's session info as a line the guest pastes into kindred.ini.
void PublishSessionInfo() {
    void* nsm = NetSessionManager();
    void* session = nsm ? Read<void*>(nsm, 0x10) : nullptr;
    if (!IsVtable(session, game::kVtSteamSessionLight)) {
        KLOG_INFO("host: no Steam session object at NetSessionManager+0x10");
        MessageBeep(MB_ICONHAND);
        return;
    }
    alignas(16) uint8_t info[0x100] = {};
    Fn<SearchResultCtor_t>(game::kSearchResultCtor)(info);
    // The two 64-bit values stay 0: what the game puts there is unknown (test 4 checks whether 0 works).
    reinterpret_cast<GetSessionKey_t>((*static_cast<void***>(session))[4])(session, info, 0);
    uint8_t bytes[256] = {};
    const size_t len = WriteSessionInfo(info, bytes, kInfoMaxBytes);
    Fn<SearchResultDtor_t>(game::kSearchResultDtor)(info);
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
    if (!mgr) return;
    char id[17];
    snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(guest));  // the network library's player-ID form
    struct Summon {
        uint8_t signType;
        uint8_t pad[3];
        uint32_t slot8;   // summon slot +0x08: unknown, 0 for now
        uint32_t slot10;  // summon slot +0x10: unknown, 0 for now
        uint32_t flag;    // always 1 in the game
    } summon = {static_cast<uint8_t>(kWhiteSign), {}, 0, 0, 1};
    const bool ok = Fn<HostFactory_t>(game::kHostFactory)(mgr, id, &summon, nullptr) != 0;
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
    alignas(16) uint8_t info[0x100] = {};
    Fn<SearchResultCtor_t>(game::kSearchResultCtor)(info);
    const uint8_t* range[2] = {bytes.data(), bytes.data() + bytes.size()};
    bool ok = Fn<ReadSessionInfo_t>(game::kReadSessionInfo)(info, range, 0) != 0;
    KLOG_INFO("F10: session info read %s (%zu bytes)", ok ? "ok" : "FAILED", bytes.size());
    if (ok) {
        alignas(16) uint8_t values[0x40] = {};
        Fn<GuestValues_t>(game::kGuestValues)(values, kWhiteSign, 1, 0);  // same flags the game's push handler uses
        Fn<GuestFactory_t>(game::kGuestFactory)(mgr, info, values, 0);
        ok = Read<void*>(mgr, 0x40) != nullptr;
        KLOG_INFO("F10: guest controller %s", ok ? "created" : "NOT created (another one is active?)");
    }
    Fn<SearchResultDtor_t>(game::kSearchResultDtor)(info);  // the factory keeps its own copy
    MessageBeep(ok ? MB_OK : MB_ICONHAND);
}

// --- Both: log every change of the session state and the active controller

void LogChanges() {
    static uint32_t lastSys = ~0u, lastHj = ~0u, lastState = ~0u;
    static void* lastCtrl = reinterpret_cast<void*>(1);
    if (void* nsm = NetSessionManager()) {
        const uint32_t sys = Read<uint32_t>(nsm, 0xA0), hj = Read<uint32_t>(nsm, 0xA4);
        if (sys != lastSys || hj != lastHj) {
            KLOG_INFO("state: session system %u, host/join %u", sys, hj);
            lastSys = sys; lastHj = hj;
        }
    }
    void* mgr = MultiplayManager();
    void* ctrl = mgr ? Read<void*>(mgr, 0x40) : nullptr;
    if (ctrl != lastCtrl) {
        KLOG_INFO("state: active controller %p%s", ctrl,
                  IsVtable(ctrl, game::kVtJoinCtrl) ? " (guest)" : IsVtable(ctrl, game::kVtAcceptCtrl) ? " (host)" : "");
        lastCtrl = ctrl;
        lastState = ~0u;
    }
    if (IsVtable(ctrl, game::kVtJoinCtrl)) {
        const uint32_t st = Read<uint32_t>(ctrl, 0xF8);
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

void hkRunCallbacks() {
    oRunCallbacks();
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
    if (!IsVtable(self, game::kVtLobbyCreated) || !param) return;
    const int32_t result = Read<int32_t>(param, 0);   // LobbyCreated_t::m_eResult (1 = OK)
    const uint64_t lobby = Read<uint64_t>(param, 8);  // LobbyCreated_t::m_ulSteamIDLobby
    KLOG_INFO("steam: lobby created, result %d%s, lobby %llu", result, ioFailure ? " (IO failure)" : "",
              static_cast<unsigned long long>(lobby));
    if (result == 1) {
        g_hostLobby = lobby;
        g_accepted.clear();
        g_publishAt = GetTickCount64() + 1500;  // let the game finish handling the new lobby first
    } else {
        MessageBeep(MB_ICONHAND);
    }
}

void OnLobbyEnter(void* self, void* param, uint8_t ioFailure) {
    if (!IsVtable(self, game::kVtLobbyEnter) || !param) return;
    const uint64_t lobby = Read<uint64_t>(param, 0);     // LobbyEnter_t::m_ulSteamIDLobby
    const uint32_t response = Read<uint32_t>(param, 16); // LobbyEnter_t::m_EChatRoomEnterResponse (1 = OK)
    KLOG_INFO("steam: lobby entered %llu, response %u%s, members %d", static_cast<unsigned long long>(lobby), response,
              ioFailure ? " (IO failure)" : "", steam::LobbyMemberCount(lobby));
}

// Slot 0 is Run(param, ioFailure, call): the game only uses it when `call` is the one it is waiting for.
// Slot 1 is Run(param): no IO-failure flag.
bool Awaited(const void* self, uint64_t call) { return self && Read<uint64_t>(self, 0x10) == call; }
void hkCreated0(void* s, void* p, uint8_t f, uint64_t c) { if (Awaited(s, c)) OnLobbyCreated(s, p, f); oCreated[0](s, p, f, c); }
void hkCreated1(void* s, void* p, uint8_t f, uint64_t c) { OnLobbyCreated(s, p, 0); oCreated[1](s, p, f, c); }
void hkEnter0(void* s, void* p, uint8_t f, uint64_t c) { if (Awaited(s, c)) OnLobbyEnter(s, p, f); oEnter[0](s, p, f, c); }
void hkEnter1(void* s, void* p, uint8_t f, uint64_t c) { OnLobbyEnter(s, p, 0); oEnter[1](s, p, f, c); }

}  // namespace

bool Install(const std::wstring& modDir) {
    if (!game::IsSupportedBuild()) {
        KLOG_INFO("session: DarkSoulsII.exe isn't version 1.03, co-op sessions are off");
        return false;
    }
    g_ini = modDir + L"\\kindred.ini";
    auto** created = reinterpret_cast<void**>(game::Addr(game::kVtLobbyCreated));
    auto** enter = reinterpret_cast<void**>(game::Addr(game::kVtLobbyEnter));
    bool ok = hooks::HookExportT({L"steam_api64.dll"}, "SteamAPI_RunCallbacks", &hkRunCallbacks, &oRunCallbacks);
    ok = hooks::HookAddress(created[0], reinterpret_cast<void*>(&hkCreated0), reinterpret_cast<void**>(&oCreated[0]), "LobbyCreated 0") && ok;
    ok = hooks::HookAddress(created[1], reinterpret_cast<void*>(&hkCreated1), reinterpret_cast<void**>(&oCreated[1]), "LobbyCreated 1") && ok;
    ok = hooks::HookAddress(enter[0], reinterpret_cast<void*>(&hkEnter0), reinterpret_cast<void**>(&oEnter[0]), "LobbyEnter 0") && ok;
    ok = hooks::HookAddress(enter[1], reinterpret_cast<void*>(&hkEnter1), reinterpret_cast<void**>(&oEnter[1]), "LobbyEnter 1") && ok;
    return ok;
}

}  // namespace kindred::session
