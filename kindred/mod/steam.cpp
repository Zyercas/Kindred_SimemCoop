#include "steam.h"

#include <windows.h>

#include <cstring>

namespace kindred::steam {

namespace {

void* GetInterface(const char* accessor) {
    HMODULE api = GetModuleHandleW(L"steam_api64.dll");
    if (!api) return nullptr;
    auto get = reinterpret_cast<void* (*)()>(reinterpret_cast<void*>(GetProcAddress(api, accessor)));
    return get ? get() : nullptr;
}

template <typename R, typename... Args>
R Call(void* iface, int slot, Args... args) {
    auto** vtable = *static_cast<void***>(iface);
    return reinterpret_cast<R (*)(void*, Args...)>(vtable[slot])(iface, args...);
}

constexpr int kGetNumLobbyMembers = 17;
constexpr int kGetLobbyMemberByIndex = 18;
constexpr int kGetLobbyOwner = 35;

// These two return a CSteamID: as member functions they return it through a hidden pointer (as the game's own calls do).
template <typename... Args>
uint64_t CallSteamId(void* iface, int slot, Args... args) {
    uint64_t id = 0;
    auto** vtable = *static_cast<void***>(iface);
    reinterpret_cast<void* (*)(void*, uint64_t*, Args...)>(vtable[slot])(iface, &id, args...);
    return id;
}

}  // namespace

int LobbyMemberCount(uint64_t lobby) {
    void* mm = GetInterface("SteamMatchmaking");
    return mm ? Call<int>(mm, kGetNumLobbyMembers, lobby) : -1;
}

uint64_t LobbyMember(uint64_t lobby, int index) {
    void* mm = GetInterface("SteamMatchmaking");
    return mm ? CallSteamId(mm, kGetLobbyMemberByIndex, lobby, index) : 0;
}

uint64_t LobbyOwner(uint64_t lobby) {
    void* mm = GetInterface("SteamMatchmaking");
    return mm ? CallSteamId(mm, kGetLobbyOwner, lobby) : 0;
}

void* Networking() { return GetInterface("SteamNetworking"); }
void* Interface(const char* accessor) { return GetInterface(accessor); }

uint32_t AppId() {
    void* u = GetInterface("SteamUtils");
    return u ? Call<uint32_t>(u, 9) : 0;
}

uint32_t ServerTime() {
    void* u = GetInterface("SteamUtils");
    return u ? Call<uint32_t>(u, 3) : 0;
}

uint64_t MySteamId() {
    void* u = GetInterface("SteamUser");
    return u ? CallSteamId(u, 2) : 0;
}

bool P2PSessionState(uint64_t peer, P2PState& out) {
    void* n = GetInterface("SteamNetworking");
    return n && Call<bool>(n, 6, peer, &out);
}

// --- Password lobbies

namespace {
void* Mm() { return GetInterface("SteamMatchmaking"); }
}  // namespace

bool SetLobbyData(uint64_t lobby, const char* key, const char* value) {
    void* mm = Mm();
    return mm && Call<bool>(mm, 20, lobby, key, value);
}

std::string LobbyData(uint64_t lobby, const char* key) {
    void* mm = Mm();
    const char* v = mm ? Call<const char*>(mm, 19, lobby, key) : nullptr;
    return v ? std::string(v, strnlen(v, 1024)) : std::string();
}

bool SetLobbyMemberLimit(uint64_t lobby, int members) {
    void* mm = Mm();
    return mm && Call<bool>(mm, 31, lobby, members);
}

bool RequestLobbyData(uint64_t lobby) {
    void* mm = Mm();
    return mm && Call<bool>(mm, 28, lobby);
}

uint64_t RequestLobbyList(const char* key1, const char* value1, const char* key2, const char* value2) {
    void* mm = Mm();
    if (!mm) return 0;
    Call<void>(mm, 5, key1, value1, 0);  // AddRequestLobbyListStringFilter(key, value, k_ELobbyComparisonEqual)
    Call<void>(mm, 5, key2, value2, 0);
    Call<void>(mm, 9, 3);                // AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide)
    Call<void>(mm, 10, 50);              // AddRequestLobbyListResultCountFilter
    return Call<uint64_t>(mm, 4);        // RequestLobbyList -> LobbyMatchList_t
}

int LobbyListResult(uint64_t call, uint32_t& count) {
    void* u = GetInterface("SteamUtils");
    if (!u || !call) return -1;
    bool failed = false;
    if (!Call<bool>(u, 11, call, &failed)) return 0;  // IsAPICallCompleted
    uint32_t matching = 0;                            // LobbyMatchList_t::m_nLobbiesMatching (id 510)
    if (failed || !Call<bool>(u, 13, call, &matching, static_cast<int>(sizeof(matching)), 510, &failed) || failed) return -1;
    count = matching;
    return 1;
}

uint64_t LobbyByIndex(int index) {
    void* mm = Mm();
    return mm ? CallSteamId(mm, 12, index) : 0;
}

// --- Kindred's P2P channel

bool SendP2P(uint64_t to, const void* data, uint32_t size, int channel, bool reliable) {
    void* n = Networking();
    return n && Call<bool>(n, 0, to, data, size, reliable ? 2 : 1 /* k_EP2PSendReliable, ...UnreliableNoDelay */, channel);
}

bool ReadP2P(void* out, uint32_t cap, uint32_t& size, uint64_t& from, int channel) {
    void* n = Networking();
    uint32_t waiting = 0;
    if (!n || !Call<bool>(n, 1, &waiting, channel)) return false;  // IsP2PPacketAvailable
    return Call<bool>(n, 2, out, cap, &size, &from, channel);
}

bool AcceptP2P(uint64_t remote) {
    void* n = Networking();
    return n && Call<bool>(n, 3, remote);
}

// --- Invites: a hand-built CCallbackBase (MSVC vtable order: Run(p, ioFailure, call), Run(p), GetCallbackSizeBytes)

namespace {

struct CallbackObject {
    const void* const* vtable;
    uint8_t flags;
    uint8_t pad[3];
    int32_t id;
};
void (*g_inviteHandler)(uint64_t, uint64_t) = nullptr;

void OnInvite(void* param) {  // GameLobbyJoinRequested_t {CSteamID lobby; CSteamID friend}
    if (param && g_inviteHandler) g_inviteHandler(static_cast<uint64_t*>(param)[0], static_cast<uint64_t*>(param)[1]);
}
void RunWithCall(CallbackObject*, void* p, bool, uint64_t) { OnInvite(p); }
void Run(CallbackObject*, void* p) { OnInvite(p); }
int Size(CallbackObject*) { return 16; }
const void* const g_inviteVtable[3] = {reinterpret_cast<const void*>(&RunWithCall), reinterpret_cast<const void*>(&Run),
                                       reinterpret_cast<const void*>(&Size)};
CallbackObject g_invite{g_inviteVtable, 0, {}, 333};

}  // namespace

bool RegisterInviteHandler(void (*handler)(uint64_t lobby, uint64_t from)) {
    HMODULE api = GetModuleHandleW(L"steam_api64.dll");
    auto reg = api ? reinterpret_cast<void (*)(void*, int)>(reinterpret_cast<void*>(GetProcAddress(api, "SteamAPI_RegisterCallback")))
                   : nullptr;
    if (!reg) return false;
    g_inviteHandler = handler;
    reg(&g_invite, 333);
    return true;
}

}  // namespace kindred::steam
