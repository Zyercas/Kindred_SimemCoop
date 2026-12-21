// Steam through the game's own steam_api64.dll (SDK 1.31/1.32, no SDK headers).
//
// Interfaces are requested by EXACT version through ISteamClient (SteamClient() + GetISteamX(hUser, hPipe, "...")),
// so the vtable slots used below are pinned to the versions this file was written against:
//   SteamMatchMaking009, SteamNetworking005, SteamUtils007, SteamUser017, SteamFriends015 (014 accepted, slots shifted).
// Every returned interface is checked before use (non-null, vtable readable, every used slot inside a loaded
// module). Only if the pinned path fails is the plain exported accessor (SteamMatchmaking() ...) used, and the log
// says which path each interface came from. Friends has no plain fallback (its version would be unknown).
//
// Threads: game thread only (the one that calls SteamAPI_RunCallbacks). Calls from elsewhere are logged at debug
// level (the first few). Every call into Steam runs through guard::; a contained fault marks the layer broken
// (Healthy() turns false, every wrapper becomes a no-op) and the owning feature is expected to disable itself.
//
// Broadcast callbacks (P2PSessionRequest_t, LobbyChatUpdate_t, ...) are received by hand-built CCallbackBase
// objects registered with SteamAPI_RegisterCallback. Their dispatchers only copy the struct into a bounded queue
// (PopCallback); all processing happens in the session feature's Tick.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>

namespace kindred::steam {

using SteamId = uint64_t;     // CSteamID as uint64 (0 = invalid)
using ApiCall = uint64_t;     // SteamAPICall_t (0 = k_uAPICallInvalid)

// Kindred's own P2P channel for its control traffic (ISteamNetworking channels are independent queues:
// ReadP2PPacket(ch) only returns packets sent on ch). 0x4B44 = "KD".
// VERIFY IN GAME: that the game never sends on / reads from this channel (it reads its own channels only, per
// re-map the game calls ReadP2PPacket with fixed channels; which ones is still to be logged).
constexpr int kKindredChannel = 0x4B44;  // 19268

// ---- lifetime ----

// Game thread, Steam already initialised by the game (i.e. from a feature Tick). Acquires the interfaces once;
// false (logged) if steam_api64.dll isn't loaded or no usable interfaces were found. Safe to call again (retries).
bool Init();
bool Available();  // Init succeeded and no fault since
bool Healthy();    // no contained fault in a Steam call so far (false = the layer refuses further calls)
const char* LastFault();  // what faulted, "" if nothing

// Registers the broadcast callbacks below (idempotent). Game thread. False if registration is impossible.
bool RegisterCallbacks();
// Unregisters every registered callback object (idempotent). Must run before our memory goes away:
// session Shutdown and DLL detach both call it. Any thread (Steam's registry is a simple list).
void UnregisterCallbacks();
// UnregisterCallbacks + forget the interfaces.
void Shutdown();

// ---- callback structs (Win64, pack 8; see notes "Callback structs") ----
struct LobbyEnter {              // LobbyEnter_t 504
    static constexpr int kId = 504;
    uint64_t lobby;
    uint32_t permissions;
    uint8_t locked;
    uint32_t response;           // 1 = k_EChatRoomEnterResponseSuccess
};
struct LobbyDataUpdate {         // LobbyDataUpdate_t 505
    static constexpr int kId = 505;
    uint64_t lobby;
    uint64_t member;             // == lobby: the lobby's own data changed
    uint8_t success;
};
struct LobbyChatUpdate {         // LobbyChatUpdate_t 506
    static constexpr int kId = 506;
    uint64_t lobby;
    uint64_t userChanged;
    uint64_t makingChange;
    uint32_t flags;              // 1 entered, 2 left, 4 disconnected, 8 kicked, 0x10 banned
};
struct LobbyMatchList {          // LobbyMatchList_t 510 (call result of RequestLobbyList)
    static constexpr int kId = 510;
    uint32_t count;
};
struct GameLobbyJoinRequested {  // GameLobbyJoinRequested_t 333
    static constexpr int kId = 333;
    uint64_t lobby;
    uint64_t friendId;
};
struct P2PSessionRequest {       // P2PSessionRequest_t 1202
    static constexpr int kId = 1202;
    uint64_t remote;
};
struct P2PSessionConnectFail {   // P2PSessionConnectFail_t 1203
    static constexpr int kId = 1203;
    uint64_t remote;
    uint8_t error;
};
static_assert(sizeof(LobbyEnter) == 0x18, "LobbyEnter_t");
static_assert(sizeof(LobbyDataUpdate) == 0x18, "LobbyDataUpdate_t");
static_assert(sizeof(LobbyChatUpdate) == 0x20, "LobbyChatUpdate_t");
static_assert(sizeof(LobbyMatchList) == 4, "LobbyMatchList_t");
static_assert(sizeof(GameLobbyJoinRequested) == 0x10, "GameLobbyJoinRequested_t");
static_assert(sizeof(P2PSessionRequest) == 8, "P2PSessionRequest_t");
static_assert(sizeof(P2PSessionConnectFail) == 0x10, "P2PSessionConnectFail_t");

using CallbackEvent = std::variant<LobbyEnter, LobbyDataUpdate, LobbyChatUpdate, GameLobbyJoinRequested,
                                   P2PSessionRequest, P2PSessionConnectFail>;

// Takes the oldest queued callback. Game thread. The queue is bounded (kCallbackQueue); overflow is counted.
bool PopCallback(CallbackEvent& out);
constexpr size_t kCallbackQueue = 256;
uint64_t DroppedCallbacks();

// ---- ISteamMatchmaking009 ----
enum class LobbyComparison : int { EqualToOrLessThan = -2, LessThan = -1, Equal = 0, GreaterThan = 1,
                                   EqualToOrGreaterThan = 2, NotEqual = 3 };
enum class LobbyDistance : int { Close = 0, Default = 1, Far = 2, Worldwide = 3 };

void AddLobbyStringFilter(const char* key, const char* value, LobbyComparison cmp);  // slot 5
void AddLobbyDistanceFilter(LobbyDistance d);                                          // slot 9
void AddLobbyResultCountFilter(int maxResults);                                        // slot 10
ApiCall RequestLobbyList();                                    // slot 4 -> LobbyMatchList (0 on failure)
SteamId GetLobbyByIndex(int index);                            // slot 12 (valid after the list result)
// Copies at most maxBytes of the value (Steam owns the original); "" if missing or unavailable.
std::string GetLobbyData(SteamId lobby, const char* key, size_t maxBytes = 4096);  // slot 19
bool SetLobbyData(SteamId lobby, const char* key, const char* value);  // slot 20 (owner only)
bool RequestLobbyData(SteamId lobby);                         // slot 28 -> LobbyDataUpdate broadcast
int GetNumLobbyMembers(SteamId lobby);                        // slot 17 (-1 if unavailable; members only)
SteamId GetLobbyMemberByIndex(SteamId lobby, int index);      // slot 18
SteamId GetLobbyOwner(SteamId lobby);                         // slot 35 (members only)
bool SetLobbyMemberLimit(SteamId lobby, int maxMembers);      // slot 31 (owner only)
bool SetLobbyJoinable(SteamId lobby, bool joinable);          // slot 34 (owner only)
void LeaveLobby(SteamId lobby);                               // slot 15. Kindred lets the game leave its own lobbies.

// ---- ISteamNetworking005 ----
enum class P2PSend : int { Unreliable = 0, UnreliableNoDelay = 1, Reliable = 2, ReliableWithBuffering = 3 };
// All on kKindredChannel unless stated otherwise. NEVER CloseP2PSessionWithUser: it closes every channel,
// including the game's own traffic with that peer.
bool SendP2P(SteamId to, const void* data, uint32_t size, P2PSend type = P2PSend::Reliable);  // slot 0
bool IsP2PPacketAvailable(uint32_t* size);                                                    // slot 1
bool ReadP2P(void* out, uint32_t cap, uint32_t* size, SteamId* remote);                       // slot 2
// Accepting is idempotent and the game needs its own peers accepted too: Kindred only ever ADDS accepts (for
// members of its lobby), it never rejects or closes sessions the game may need.
bool AcceptP2PSession(SteamId remote);                                                        // slot 3
bool CloseP2PChannel(SteamId remote);                                                         // slot 5, our channel

// ---- ISteamUtils007 ----
bool IsApiCallCompleted(ApiCall call, bool* failed);                                  // slot 11
bool GetApiCallResult(ApiCall call, void* out, int size, int callbackId, bool* failed);  // slot 13

// Polls a call result (RequestLobbyList -> LobbyMatchList ...) through ISteamUtils, with a timeout.
// T: one of the callback structs above (T::kId, exact size).
template <typename T>
class PendingCall {
public:
    enum class Status { Idle, Pending, Done, Failed, TimedOut };

    // False (stays Idle) if call is 0.
    bool Start(ApiCall call, uint64_t nowMs, uint64_t timeoutMs) {
        call_ = call;
        deadlineMs_ = nowMs + timeoutMs;
        active_ = call != 0;
        return active_;
    }
    void Reset() { active_ = false; call_ = 0; }
    bool active() const { return active_; }

    // Done fills `out`. Every status other than Pending ends the call (active() turns false).
    Status Poll(uint64_t nowMs, T& out) {
        if (!active_) return Status::Idle;
        bool ioFailed = false;
        if (!IsApiCallCompleted(call_, &ioFailed)) {
            if (!Healthy()) return Finish(Status::Failed);
            if (nowMs >= deadlineMs_) return Finish(Status::TimedOut);
            return Status::Pending;
        }
        if (ioFailed) return Finish(Status::Failed);
        T result{};
        bool failed = false;
        if (!GetApiCallResult(call_, &result, static_cast<int>(sizeof(T)), T::kId, &failed) || failed)
            return Finish(Status::Failed);
        out = result;
        return Finish(Status::Done);
    }

private:
    Status Finish(Status s) {
        active_ = false;
        call_ = 0;
        return s;
    }
    ApiCall call_ = 0;
    uint64_t deadlineMs_ = 0;
    bool active_ = false;
};

// ---- ISteamUser017 ----
SteamId GetMySteamId();  // slot 2 (0 if unavailable)

// ---- ISteamFriends015 (014: slots >= 12 are 5 lower) ----
std::string GetPersonaName();                       // slot 0 ("" if unavailable)
void ActivateInviteDialog(SteamId lobby);           // slot 33 / 28
bool SetRichPresence(const char* key, const char* value);  // slot 43 / 38

// ---- Steam ID helpers (pure) ----
// Account type nibble (bits 52..55): 1 individual, 8 chat (lobbies).
inline bool IsIndividual(SteamId id) { return id != 0 && ((id >> 52) & 0xF) == 1; }
inline bool IsLobby(SteamId id) { return id != 0 && ((id >> 52) & 0xF) == 8; }

}  // namespace kindred::steam
