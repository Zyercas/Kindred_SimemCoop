// Calls into the Steam interfaces the game already uses, through its own steam_api64.dll.
// Slot numbers follow the Steamworks ISteamMatchmaking layout the game itself calls.
#pragma once
#include <cstdint>
#include <string>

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

// Password lobbies (ISteamMatchmaking009 / ISteamUtils007 slots, as in the Steamworks SDK the game ships)
bool SetLobbyData(uint64_t lobby, const char* key, const char* value);  // owner only
std::string LobbyData(uint64_t lobby, const char* key);                  // "" if unset or unknown
bool SetLobbyMemberLimit(uint64_t lobby, int members);
bool RequestLobbyData(uint64_t lobby);                                   // for a lobby we're not in (invites)
// Lobby search filtered by string keys (equal), worldwide. Returns the call id, 0 on failure.
uint64_t RequestLobbyList(const char* key1, const char* value1, const char* key2, const char* value2);
// 1 = done (count set), 0 = still waiting, -1 = failed.
int LobbyListResult(uint64_t call, uint32_t& count);
uint64_t LobbyByIndex(int index);  // valid after LobbyListResult returned 1

// Kindred's own P2P channel (the game uses 0). Not reliable = dropped if there is no open connection, so it never opens one.
bool SendP2P(uint64_t to, const void* data, uint32_t size, int channel, bool reliable = true);
bool ReadP2P(void* out, uint32_t cap, uint32_t& size, uint64_t& from, int channel);  // false if nothing waits
bool AcceptP2P(uint64_t remote);

// Steam friend invites (GameLobbyJoinRequested_t): `handler` runs inside SteamAPI_RunCallbacks.
bool RegisterInviteHandler(void (*handler)(uint64_t lobby, uint64_t from));

}  // namespace kindred::steam
