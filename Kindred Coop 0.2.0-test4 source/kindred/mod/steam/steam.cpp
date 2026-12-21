#include "steam/steam.h"

#include <windows.h>

namespace kindred::steam {

namespace {

void* Interface(const char* accessor) {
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
    void* mm = Interface("SteamMatchmaking");
    return mm ? Call<int>(mm, kGetNumLobbyMembers, lobby) : -1;
}

uint64_t LobbyMember(uint64_t lobby, int index) {
    void* mm = Interface("SteamMatchmaking");
    return mm ? CallSteamId(mm, kGetLobbyMemberByIndex, lobby, index) : 0;
}

uint64_t LobbyOwner(uint64_t lobby) {
    void* mm = Interface("SteamMatchmaking");
    return mm ? CallSteamId(mm, kGetLobbyOwner, lobby) : 0;
}

}  // namespace kindred::steam
