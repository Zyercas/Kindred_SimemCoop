#include "steam.h"

#include <windows.h>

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

}  // namespace kindred::steam
