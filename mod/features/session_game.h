// The session feature's calls into DarkSoulsII.exe 1.03 (docs/re-map.md "Starting co-op without the server").
// Everything confirmed in game in 0.2.0-test2..test4 is kept as it was: create host session, the session info
// writer/reader, the guest factory, the host factory, and the hooks on the game's LobbyCreated / LobbyEnter call
// results. Game thread only.
//
// Return convention: functions returning bool return FALSE ONLY WHEN A CALL FAULTED (guard:: contained it). The
// caller must then disable the feature (features::Disable). Whether the game accepted the request is reported
// through the out parameters.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace kindred::session::gamecalls {

struct State {
    bool managerExists = false;     // NetSessionManager present (a character is loaded)
    uint32_t systemState = 0;       // NetSessionManager +0xA0 (5 = ready)
    uint32_t hostJoin = 0;          // NetSessionManager +0xA4 (0 idle, 1 hosting, 3 joining)
    const void* controller = nullptr;  // multiplay manager's active controller
    enum class Kind : uint8_t { None, Guest, Host, Unknown } kind = Kind::None;
    bool hasGuestState = false;
    uint32_t guestState = 0;        // NetSummonJoinMultiplayCtrl +0xF8
};
// Reads through guard:: only (never faults; unreadable = defaults).
State Read();

// Resolves (and verifies) the symbols each action needs; logs failures under "session". True if all resolved.
bool HostSymbols();
bool GuestSymbols();
bool LeaveSymbol();  // optional: without it Kindred can't make the game leave, the game times out on its own

// Create host session (NetSessionManager, needs system state 5). accepted = the game started creating a lobby.
bool CreateHostSession(bool& accepted);

// The host's serialized session info (session key + two values, as the game writes it for its server request).
// `out` empty (with `why`) if it isn't available yet (no session object, writer failed).
bool BuildSessionInfo(std::vector<uint8_t>& out, std::string& why);

// Feeds a host's session info to the guest factory (creates NetSummonJoinMultiplayCtrl, which joins the lobby).
// created = a guest controller is active afterwards; refused (with `why`) if another controller was already active.
bool FeedGuestFactory(const std::vector<uint8_t>& info, bool& created, std::string& why);

// Creates the host-side controller (NetSummonAcceptMultiplayCtrl) for `guest` (SteamID64). created = the factory
// accepted (it refuses when a controller is already active).
bool CreateHostController(uint64_t guest, bool& created);

// The game's leave-session (NetSessionManager). called = the function was available and called.
bool LeaveSession(bool& called);

// ---- hooks on the game's own LobbyCreated / LobbyEnter call results (owner "session") ----
bool InstallHooks(const char* owner);

struct LobbyResult {
    bool created = false;   // true: LobbyCreated_t, false: LobbyEnter_t
    uint64_t lobby = 0;
    int32_t result = 0;     // LobbyCreated: EResult (1 = OK)
    uint32_t response = 0;  // LobbyEnter: EChatRoomEnterResponse (1 = success)
    bool ioFailure = false;
};
// Results the detours queued since the last call (bounded). Game thread.
bool PopLobbyResult(LobbyResult& out);
// A detour's own code faulted or threw (the original was still called): the feature must disable itself.
bool HookFaulted();

}  // namespace kindred::session::gamecalls
