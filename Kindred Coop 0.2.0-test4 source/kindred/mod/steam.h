// Calls into the Steam interfaces the game already uses, through its own steam_api64.dll.
// Slot numbers follow the Steamworks ISteamMatchmaking layout the game itself calls.
#pragma once
#include <cstdint>

namespace kindred::steam {

int LobbyMemberCount(uint64_t lobby);    // ISteamMatchmaking::GetNumLobbyMembers, -1 if unavailable
uint64_t LobbyMember(uint64_t lobby, int index);  // ISteamMatchmaking::GetLobbyMemberByIndex, 0 if unavailable
uint64_t LobbyOwner(uint64_t lobby);     // ISteamMatchmaking::GetLobbyOwner, 0 if unavailable

}  // namespace kindred::steam
