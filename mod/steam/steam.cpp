#include "steam/steam.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstring>

#include "platform/game_thread.h"
#include "platform/guard.h"
#include "platform/log.h"

namespace kindred::steam {

namespace {

// ---- slots (notes: "Steamworks as used by DS2 SotFS") ----
// ISteamClient (017; the first 17 slots are the same in the 012..017 versions shipped by SDK 1.2x-1.3x)
constexpr int kClientGetUser = 5, kClientGetFriends = 8, kClientGetUtils = 9, kClientGetMatchmaking = 10,
              kClientGetNetworking = 16;
// ISteamMatchmaking009
constexpr int kMmRequestLobbyList = 4, kMmAddStringFilter = 5, kMmAddDistanceFilter = 9, kMmAddResultCount = 10,
              kMmGetLobbyByIndex = 12, kMmLeaveLobby = 15, kMmGetNumMembers = 17, kMmGetMemberByIndex = 18,
              kMmGetLobbyData = 19, kMmSetLobbyData = 20, kMmRequestLobbyData = 28, kMmSetMemberLimit = 31,
              kMmSetJoinable = 34, kMmGetLobbyOwner = 35;
// ISteamNetworking005
constexpr int kNetSend = 0, kNetAvailable = 1, kNetRead = 2, kNetAccept = 3, kNetCloseChannel = 5;
// ISteamUtils007
constexpr int kUtilsCompleted = 11, kUtilsResult = 13;
// ISteamUser017
constexpr int kUserGetSteamId = 2;
// ISteamFriends015 (014 = these minus 5 for slots >= 12)
constexpr int kFriendsPersona = 0, kFriendsInviteDialog15 = 33, kFriendsRichPresence15 = 43;

struct Iface {
    const char* name;
    void* ptr = nullptr;
    const char* path = "none";
};

Iface g_mm{"ISteamMatchmaking"}, g_net{"ISteamNetworking"}, g_utils{"ISteamUtils"}, g_user{"ISteamUser"},
    g_friends{"ISteamFriends"};
int g_friendsShift = 0;  // 0 for 015, 5 for 014 (slots >= 12)
bool g_available = false;
std::atomic<bool> g_healthy{true};
const char* g_lastFault = "";
uint64_t g_nextInitMs = 0;
bool g_initLogged = false;

HMODULE Api() { return GetModuleHandleW(L"steam_api64.dll"); }

template <typename F>
F Export(const char* name) {
    HMODULE m = Api();
    return m ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

void CheckThread(const char* what) {
    if (game_thread::IsCurrent()) return;
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 8) KLOG_DEBUG("steam: %s called off the game thread (contract: game thread only)", what);
}

void MarkFault(const char* what) {
    if (g_healthy.exchange(false)) {
        g_lastFault = what;
        KLOG_ERROR("steam: fault in %s; Kindred stops calling Steam this run", what);
    }
}

// Runs fn fault- and exception-contained. False (and the layer is marked broken) on a fault.
template <typename F>
bool Guarded(const char* what, F&& fn) {
    if (!g_healthy.load()) return false;
    bool threw = false;
    const bool ok = guard::Invoke(what, [&] {
        try {
            fn();
        } catch (...) {
            threw = true;
        }
    });
    if (ok && !threw) return true;
    MarkFault(what);
    return false;
}

void* Slot(void* iface, int slot) {
    void** vt = nullptr;
    if (!guard::Read(iface, 0, vt) || !vt) return nullptr;
    void* fn = nullptr;
    guard::Read(vt, static_cast<size_t>(slot) * sizeof(void*), fn);
    return fn;
}

// Calls slot `slot` of `iface` as R(self, args...). R{} if unavailable or on a fault.
template <typename R, typename... Args>
R Call(const Iface& i, const char* what, int slot, Args... args) {
    CheckThread(what);
    R result{};
    if (!i.ptr || !g_healthy.load()) return result;
    void* fn = Slot(i.ptr, slot);
    if (!fn) return result;
    Guarded(what, [&] { result = reinterpret_cast<R (*)(void*, Args...)>(fn)(i.ptr, args...); });
    return result;
}

template <typename... Args>
void CallVoid(const Iface& i, const char* what, int slot, Args... args) {
    CheckThread(what);
    if (!i.ptr || !g_healthy.load()) return;
    void* fn = Slot(i.ptr, slot);
    if (!fn) return;
    Guarded(what, [&] { reinterpret_cast<void (*)(void*, Args...)>(fn)(i.ptr, args...); });
}

// Methods returning CSteamID: member functions return it through a hidden pointer in RDX (this in RCX), the way
// the game's own calls do (re-map: GetLobbyMemberByIndex at exe+0xA741D1).
template <typename... Args>
SteamId CallId(const Iface& i, const char* what, int slot, Args... args) {
    CheckThread(what);
    if (!i.ptr || !g_healthy.load()) return 0;
    void* fn = Slot(i.ptr, slot);
    if (!fn) return 0;
    uint64_t id = 0;
    Guarded(what, [&] { reinterpret_cast<void* (*)(void*, uint64_t*, Args...)>(fn)(i.ptr, &id, args...); });
    return id;
}

// Copies a NUL-terminated string Steam owns, page by page through guard::, at most maxBytes.
std::string SafeString(const char* p, size_t maxBytes) {
    std::string out;
    if (!p) return out;
    uintptr_t a = reinterpret_cast<uintptr_t>(p);
    char chunk[4096];
    while (out.size() < maxBytes) {
        size_t n = 4096 - (a & 4095);  // never cross a page in one read
        if (n > maxBytes - out.size()) n = maxBytes - out.size();
        if (!guard::ReadBytes(reinterpret_cast<const void*>(a), chunk, n)) break;
        const void* nul = memchr(chunk, 0, n);
        if (nul) {
            out.append(chunk, static_cast<const char*>(nul) - chunk);
            break;
        }
        out.append(chunk, n);
        a += n;
    }
    return out;
}

// ---- interface verification ----

bool InModule(const void* addr, wchar_t* name, size_t cap) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(addr), &m) || !m)
        return false;
    if (name && cap) {
        name[0] = 0;
        wchar_t path[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameW(m, path, MAX_PATH);
        if (n) {
            const wchar_t* base = path;
            for (const wchar_t* c = path; *c; ++c)
                if (*c == L'\\' || *c == L'/') base = c + 1;
            size_t i = 0;
            for (; i + 1 < cap && base[i]; ++i) name[i] = base[i];
            name[i] = 0;
        }
    }
    return true;
}

// Non-null, vtable readable, every slot 0..maxSlot inside a loaded module.
bool VerifyInterface(void* iface, int maxSlot, const char* what) {
    if (!iface || !guard::IsReadable(iface, sizeof(void*))) {
        KLOG_DEBUG("steam: %s: no object", what);
        return false;
    }
    void** vt = nullptr;
    if (!guard::Read(iface, 0, vt) || !vt || !guard::IsReadable(vt, (static_cast<size_t>(maxSlot) + 1) * sizeof(void*))) {
        KLOG_WARN("steam: %s at %p: vtable not readable", what, iface);
        return false;
    }
    wchar_t module[64] = {};
    for (int s = 0; s <= maxSlot; ++s) {
        void* fn = nullptr;
        if (!guard::Read(vt, static_cast<size_t>(s) * sizeof(void*), fn) || !fn ||
            !InModule(fn, s == 0 ? module : nullptr, 64)) {
            KLOG_WARN("steam: %s at %p: vtable slot %d (%p) is not inside a loaded module", what, iface, s, fn);
            return false;
        }
    }
    KLOG_DEBUG("steam: %s at %p, vtable in %s", what, iface, log::Utf8(module).c_str());
    return true;
}

using GetUserIface_t = void* (*)(void* self, int32_t hUser, int32_t hPipe, const char* version);
using GetPipeIface_t = void* (*)(void* self, int32_t hPipe, const char* version);

void* Pinned(void* client, int32_t hUser, int32_t hPipe, int slot, bool usesUser, const char* version, int maxSlot) {
    if (!client) return nullptr;
    void* fn = Slot(client, slot);
    if (!fn) return nullptr;
    void* result = nullptr;
    if (!Guarded(version, [&] {
            result = usesUser ? reinterpret_cast<GetUserIface_t>(fn)(client, hUser, hPipe, version)
                              : reinterpret_cast<GetPipeIface_t>(fn)(client, hPipe, version);
        }))
        return nullptr;
    return VerifyInterface(result, maxSlot, version) ? result : nullptr;
}

void* Plain(const char* accessor, int maxSlot) {
    auto get = Export<void* (*)()>(accessor);
    if (!get) return nullptr;
    void* result = nullptr;
    if (!Guarded(accessor, [&] { result = get(); })) return nullptr;
    return VerifyInterface(result, maxSlot, accessor) ? result : nullptr;
}

void Acquire(Iface& i, void* client, int32_t hUser, int32_t hPipe, int slot, bool usesUser, const char* version,
             const char* accessor, int maxSlot) {
    if (i.ptr) return;
    if ((i.ptr = Pinned(client, hUser, hPipe, slot, usesUser, version, maxSlot))) {
        i.path = version;
    } else if (accessor && (i.ptr = Plain(accessor, maxSlot))) {
        i.path = accessor;
        KLOG_WARN("steam: %s: pinned %s unavailable, using the plain %s() accessor (layout assumed identical)",
                  i.name, version, accessor);
    }
}

// ---- broadcast callbacks ----
// CCallbackBase (SDK 1.3x): vptr @0, uint8 m_nCallbackFlags @8 (1 registered, 2 game server), int m_iCallback @0xC.
// MSVC vtable order (overloads reversed): [0] Run(p, ioFailure, call), [1] Run(p), [2] GetCallbackSizeBytes().
// The vtable is a static array of plain functions so the layout doesn't depend on the compiler's virtual layout
// (MinGW's ordering of overloaded virtuals differs from MSVC's). Win64 has one calling convention: `this` in RCX.
struct CallbackObject {
    const void* const* vtable;
    uint8_t flags;
    uint8_t pad[3];
    int32_t id;
    int32_t size;     // ours, after the SDK fields
};
static_assert(offsetof(CallbackObject, flags) == 8, "CCallbackBase::m_nCallbackFlags");
static_assert(offsetof(CallbackObject, id) == 0xC, "CCallbackBase::m_iCallback");
constexpr uint8_t kFlagRegistered = 1;

// Bounded queue (no allocation inside a dispatcher).
SRWLOCK g_queueLock = SRWLOCK_INIT;
CallbackEvent g_queue[kCallbackQueue];
size_t g_queueHead = 0, g_queueCount = 0;
std::atomic<uint64_t> g_dropped{0};

void Enqueue(const CallbackEvent& e) {
    AcquireSRWLockExclusive(&g_queueLock);
    if (g_queueCount < kCallbackQueue) {
        g_queue[(g_queueHead + g_queueCount) % kCallbackQueue] = e;
        ++g_queueCount;
    } else {
        g_dropped.fetch_add(1);
    }
    ReleaseSRWLockExclusive(&g_queueLock);
}

template <typename T>
void Capture(const void* p) {
    T value{};
    if (guard::ReadBytes(p, &value, sizeof(T))) Enqueue(CallbackEvent{value});
}

void Dispatch(CallbackObject* self, void* p) {
    if (!self || !p) return;
    // Fault- and exception-contained: nothing may escape into steam_api's frames.
    guard::Invoke("steam callback", [&] {
        try {
            switch (self->id) {
                case LobbyEnter::kId: Capture<LobbyEnter>(p); break;
                case LobbyDataUpdate::kId: Capture<LobbyDataUpdate>(p); break;
                case LobbyChatUpdate::kId: Capture<LobbyChatUpdate>(p); break;
                case GameLobbyJoinRequested::kId: Capture<GameLobbyJoinRequested>(p); break;
                case P2PSessionRequest::kId: Capture<P2PSessionRequest>(p); break;
                case P2PSessionConnectFail::kId: Capture<P2PSessionConnectFail>(p); break;
                default: break;
            }
        } catch (...) {
        }
    });
}

void CbRunWithCall(CallbackObject* self, void* p, bool /*ioFailure*/, uint64_t /*call*/) { Dispatch(self, p); }
void CbRun(CallbackObject* self, void* p) { Dispatch(self, p); }
int CbSize(CallbackObject* self) { return self ? self->size : 0; }

const void* const g_callbackVtable[3] = {
    reinterpret_cast<const void*>(&CbRunWithCall),
    reinterpret_cast<const void*>(&CbRun),
    reinterpret_cast<const void*>(&CbSize),
};

CallbackObject g_callbacks[] = {
    {g_callbackVtable, 0, {}, LobbyEnter::kId, static_cast<int32_t>(sizeof(LobbyEnter))},
    {g_callbackVtable, 0, {}, LobbyDataUpdate::kId, static_cast<int32_t>(sizeof(LobbyDataUpdate))},
    {g_callbackVtable, 0, {}, LobbyChatUpdate::kId, static_cast<int32_t>(sizeof(LobbyChatUpdate))},
    {g_callbackVtable, 0, {}, GameLobbyJoinRequested::kId, static_cast<int32_t>(sizeof(GameLobbyJoinRequested))},
    {g_callbackVtable, 0, {}, P2PSessionRequest::kId, static_cast<int32_t>(sizeof(P2PSessionRequest))},
    {g_callbackVtable, 0, {}, P2PSessionConnectFail::kId, static_cast<int32_t>(sizeof(P2PSessionConnectFail))},
};
bool g_registered[sizeof(g_callbacks) / sizeof(g_callbacks[0])] = {};

}  // namespace

// ---- lifetime ----

bool Init() {
    if (g_available) return true;
    const uint64_t now = game_thread::NowMs();
    if (now < g_nextInitMs || !g_healthy.load()) return false;
    g_nextInitMs = now + 10000;  // retry at most every 10 s
    CheckThread("Init");
    if (!Api()) {
        if (!g_initLogged) KLOG_INFO("steam: steam_api64.dll not loaded; co-op sessions stay idle");
        g_initLogged = true;
        return false;
    }
    void* client = nullptr;
    int32_t hUser = 0, hPipe = 0;
    auto steamClient = Export<void* (*)()>("SteamClient");
    auto getUser = Export<int32_t (*)()>("SteamAPI_GetHSteamUser");
    auto getPipe = Export<int32_t (*)()>("SteamAPI_GetHSteamPipe");
    if (steamClient && getUser && getPipe) {
        Guarded("SteamClient", [&] {
            client = steamClient();
            hUser = getUser();
            hPipe = getPipe();
        });
        if (!VerifyInterface(client, kClientGetNetworking, "ISteamClient") || hPipe == 0) {
            KLOG_WARN("steam: ISteamClient unusable (client %p, user %d, pipe %d); trying the plain accessors",
                      client, hUser, hPipe);
            client = nullptr;
        }
    }
    Acquire(g_mm, client, hUser, hPipe, kClientGetMatchmaking, true, "SteamMatchMaking009", "SteamMatchmaking",
            kMmGetLobbyOwner);
    Acquire(g_net, client, hUser, hPipe, kClientGetNetworking, true, "SteamNetworking005", "SteamNetworking",
            kNetCloseChannel);
    Acquire(g_utils, client, hUser, hPipe, kClientGetUtils, false, "SteamUtils007", "SteamUtils", kUtilsResult);
    Acquire(g_user, client, hUser, hPipe, kClientGetUser, true, "SteamUser017", "SteamUser", kUserGetSteamId);
    if (!g_friends.ptr) {
        // No plain fallback: SteamFriends() returns whatever version the DLL was built with, slots unknown.
        if ((g_friends.ptr = Pinned(client, hUser, hPipe, kClientGetFriends, true, "SteamFriends015", kFriendsRichPresence15))) {
            g_friends.path = "SteamFriends015";
            g_friendsShift = 0;
        } else if ((g_friends.ptr = Pinned(client, hUser, hPipe, kClientGetFriends, true, "SteamFriends014",
                                           kFriendsRichPresence15 - 5))) {
            g_friends.path = "SteamFriends014";
            g_friendsShift = 5;
        }
    }
    g_available = g_mm.ptr && g_net.ptr && g_utils.ptr && g_user.ptr && g_healthy.load();
    static int attempts = 0;
    if (g_available || ++attempts <= 3) {  // no log spam while retrying
        KLOG_INFO("steam: interfaces: matchmaking %s, networking %s, utils %s, user %s, friends %s", g_mm.path,
                  g_net.path, g_utils.path, g_user.path, g_friends.path);
        if (!g_available) KLOG_WARN("steam: required interfaces missing; co-op sessions stay idle (retrying)");
    }
    return g_available;
}

bool Available() { return g_available && g_healthy.load(); }
bool Healthy() { return g_healthy.load(); }
const char* LastFault() { return g_lastFault; }

bool RegisterCallbacks() {
    CheckThread("RegisterCallbacks");
    auto reg = Export<void (*)(void*, int)>("SteamAPI_RegisterCallback");
    if (!reg || !g_healthy.load()) return false;
    bool all = true;
    for (size_t i = 0; i < sizeof(g_callbacks) / sizeof(g_callbacks[0]); ++i) {
        if (g_registered[i]) continue;
        CallbackObject& cb = g_callbacks[i];
        if (!Guarded("SteamAPI_RegisterCallback", [&] { reg(&cb, cb.id); })) return false;
        g_registered[i] = true;
        if (!(cb.flags & kFlagRegistered)) {
            // Steam sets the flag itself; if it didn't, the layout assumption is wrong. Keep going (it is
            // harmless: the object is still ours and static), but say so.
            KLOG_WARN("steam: callback %d registered but flags = %u (verify in game)", cb.id, cb.flags);
            all = false;
        }
    }
    KLOG_INFO("steam: broadcast callbacks registered (504, 505, 506, 333, 1202, 1203)%s", all ? "" : " with warnings");
    return true;
}

void UnregisterCallbacks() {
    auto unreg = Export<void (*)(void*)>("SteamAPI_UnregisterCallback");
    for (size_t i = 0; i < sizeof(g_callbacks) / sizeof(g_callbacks[0]); ++i) {
        if (!g_registered[i]) continue;
        g_registered[i] = false;
        if (!unreg) continue;  // steam_api64.dll already gone: nothing can call us any more
        CallbackObject* cb = &g_callbacks[i];
        // Not through Guarded(): even after a fault elsewhere, unregistering must still be attempted.
        guard::Invoke("SteamAPI_UnregisterCallback", [&] { unreg(cb); });
    }
}

void Shutdown() {
    UnregisterCallbacks();
    g_available = false;
    g_mm.ptr = g_net.ptr = g_utils.ptr = g_user.ptr = g_friends.ptr = nullptr;
    AcquireSRWLockExclusive(&g_queueLock);
    g_queueHead = g_queueCount = 0;
    ReleaseSRWLockExclusive(&g_queueLock);
}

bool PopCallback(CallbackEvent& out) {
    AcquireSRWLockExclusive(&g_queueLock);
    const bool any = g_queueCount > 0;
    if (any) {
        out = g_queue[g_queueHead];
        g_queueHead = (g_queueHead + 1) % kCallbackQueue;
        --g_queueCount;
    }
    ReleaseSRWLockExclusive(&g_queueLock);
    return any;
}

uint64_t DroppedCallbacks() { return g_dropped.load(); }

// ---- ISteamMatchmaking009 ----

void AddLobbyStringFilter(const char* key, const char* value, LobbyComparison cmp) {
    CallVoid(g_mm, "AddRequestLobbyListStringFilter", kMmAddStringFilter, key, value, static_cast<int>(cmp));
}
void AddLobbyDistanceFilter(LobbyDistance d) {
    CallVoid(g_mm, "AddRequestLobbyListDistanceFilter", kMmAddDistanceFilter, static_cast<int>(d));
}
void AddLobbyResultCountFilter(int maxResults) {
    CallVoid(g_mm, "AddRequestLobbyListResultCountFilter", kMmAddResultCount, maxResults);
}
ApiCall RequestLobbyList() { return Call<uint64_t>(g_mm, "RequestLobbyList", kMmRequestLobbyList); }
SteamId GetLobbyByIndex(int index) { return CallId(g_mm, "GetLobbyByIndex", kMmGetLobbyByIndex, index); }
std::string GetLobbyData(SteamId lobby, const char* key, size_t maxBytes) {
    const char* v = Call<const char*>(g_mm, "GetLobbyData", kMmGetLobbyData, lobby, key);
    return SafeString(v, maxBytes);
}
bool SetLobbyData(SteamId lobby, const char* key, const char* value) {
    return Call<bool>(g_mm, "SetLobbyData", kMmSetLobbyData, lobby, key, value);
}
bool RequestLobbyData(SteamId lobby) { return Call<bool>(g_mm, "RequestLobbyData", kMmRequestLobbyData, lobby); }
int GetNumLobbyMembers(SteamId lobby) {
    if (!g_mm.ptr) return -1;
    return Call<int>(g_mm, "GetNumLobbyMembers", kMmGetNumMembers, lobby);
}
SteamId GetLobbyMemberByIndex(SteamId lobby, int index) {
    return CallId(g_mm, "GetLobbyMemberByIndex", kMmGetMemberByIndex, lobby, index);
}
SteamId GetLobbyOwner(SteamId lobby) { return CallId(g_mm, "GetLobbyOwner", kMmGetLobbyOwner, lobby); }
bool SetLobbyMemberLimit(SteamId lobby, int maxMembers) {
    return Call<bool>(g_mm, "SetLobbyMemberLimit", kMmSetMemberLimit, lobby, maxMembers);
}
bool SetLobbyJoinable(SteamId lobby, bool joinable) {
    return Call<bool>(g_mm, "SetLobbyJoinable", kMmSetJoinable, lobby, joinable);
}
void LeaveLobby(SteamId lobby) { CallVoid(g_mm, "LeaveLobby", kMmLeaveLobby, lobby); }

// ---- ISteamNetworking005 ----

bool SendP2P(SteamId to, const void* data, uint32_t size, P2PSend type) {
    if (!to || !data) return false;
    return Call<bool>(g_net, "SendP2PPacket", kNetSend, to, data, size, static_cast<int>(type), kKindredChannel);
}
bool IsP2PPacketAvailable(uint32_t* size) {
    if (!size) return false;
    *size = 0;
    return Call<bool>(g_net, "IsP2PPacketAvailable", kNetAvailable, size, kKindredChannel);
}
bool ReadP2P(void* out, uint32_t cap, uint32_t* size, SteamId* remote) {
    if (!out || !size || !remote) return false;
    *size = 0;
    *remote = 0;
    return Call<bool>(g_net, "ReadP2PPacket", kNetRead, out, cap, size, remote, kKindredChannel);
}
bool AcceptP2PSession(SteamId remote) {
    if (!remote) return false;
    return Call<bool>(g_net, "AcceptP2PSessionWithUser", kNetAccept, remote);
}
bool CloseP2PChannel(SteamId remote) {
    if (!remote) return false;
    return Call<bool>(g_net, "CloseP2PChannelWithUser", kNetCloseChannel, remote, kKindredChannel);
}

// ---- ISteamUtils007 ----

bool IsApiCallCompleted(ApiCall call, bool* failed) {
    bool f = false;
    const bool done = Call<bool>(g_utils, "IsAPICallCompleted", kUtilsCompleted, call, &f);
    if (failed) *failed = f;
    return done;
}
bool GetApiCallResult(ApiCall call, void* out, int size, int callbackId, bool* failed) {
    bool f = false;
    const bool ok = Call<bool>(g_utils, "GetAPICallResult", kUtilsResult, call, out, size, callbackId, &f);
    if (failed) *failed = f;
    return ok;
}

// ---- ISteamUser017 ----

SteamId GetMySteamId() { return CallId(g_user, "GetSteamID", kUserGetSteamId); }

// ---- ISteamFriends015 / 014 ----

std::string GetPersonaName() {
    return SafeString(Call<const char*>(g_friends, "GetPersonaName", kFriendsPersona), 256);
}
void ActivateInviteDialog(SteamId lobby) {
    CallVoid(g_friends, "ActivateGameOverlayInviteDialog", kFriendsInviteDialog15 - g_friendsShift, lobby);
}
bool SetRichPresence(const char* key, const char* value) {
    return Call<bool>(g_friends, "SetRichPresence", kFriendsRichPresence15 - g_friendsShift, key, value);
}

}  // namespace kindred::steam
