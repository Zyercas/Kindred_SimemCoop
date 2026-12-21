// Calls into the Steam interfaces the game already uses, through its own steam_api64.dll.
// Slot numbers follow the Steamworks ISteamMatchmaking layout the game itself calls.
#pragma once
#include <cstdint>

namespace kindred::steam {

int LobbyMemberCount(uint64_t lobby);    // ISteamMatchmaking::GetNumLobbyMembers, -1 if unavailable
uint64_t LobbyMember(uint64_t lobby, int index);  // ISteamMatchmaking::GetLobbyMemberByIndex, 0 if unavailable
uint64_t LobbyOwner(uint64_t lobby);     // ISteamMatchmaking::GetLobbyOwner, 0 if unavailable
void* Networking();                      // ISteamNetworking the game uses, nullptr if unavailable
void* Interface(const char* accessor);   // e.g. "SteamUtils", "SteamUser"; nullptr if unavailable
uint32_t AppId();                        // ISteamUtils::GetAppID (logged only)
uint32_t ServerTime();                   // ISteamUtils::GetServerRealTime, unix seconds (logged, to align logs)
uint64_t MySteamId();                    // ISteamUser::GetSteamID
struct P2PState {                        // P2PSessionState_t
    uint8_t active, connecting, error, usingRelay;
    int32_t bytesQueued, packetsQueued;
    uint32_t remoteIp;
    uint16_t remotePort;
};
bool P2PSessionState(uint64_t peer, P2PState& out);  // ISteamNetworking::GetP2PSessionState

}  // namespace kindred::steam
