// What the session feature decides, without Windows, Steam or the game: preconditions for hosting/joining, which
// lobby to join, the P2P accept policy, lobby roster diffs, and the host/guest flow with its timers.
//
// features/session*.cpp is thin glue: it gathers inputs (key presses, Steam results, game state), feeds them to
// Flow, and executes the Steps Flow returns (create the game's host session, publish the lobby, call the guest
// factory, ...). Every decision and every timeout lives here, deterministic and unit-tested
// (tests/test_session_flow.cpp). All time comes from the caller (nowMs).
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/lobby.h"
#include "core/protocol.h"
#include "core/session.h"
#include "core/sha256.h"
#include "core/transport.h"

namespace kindred::core::flow {

// ---------------------------------------------------------------------------------------------------------------
// Preconditions

struct Preconditions {
    bool supportedBuild = false;    // DarkSoulsII.exe 1.03
    bool symbolsResolved = false;   // every game symbol the action needs verified
    bool steamReady = false;        // steam interfaces acquired, callbacks registered
    bool randomReady = false;       // OS CSPRNG available (handshake nonces)
    bool hasPassword = false;       // [session] password set
    bool contentReady = false;      // content fingerprint computed (mod_compat)
    bool conflictingMod = false;    // e.g. DS2 Seamless Co-op loaded in the same process
    bool networkBlocked = false;    // Mod Engine blockNetworkAccess = 1
    bool managerExists = false;     // NetSessionManager exists (a character is loaded)
    uint32_t systemState = 0;       // NetSessionManager session-system state (5 = ready)
    bool inSession = false;         // Kindred flow not idle, or the game's host/join state isn't idle
};

enum class Blocker : uint8_t {
    None,
    UnsupportedBuild,
    MissingSymbols,
    NoSteam,
    NoRandom,
    NoPassword,
    ConflictingMod,
    NetworkBlocked,
    ContentNotReady,
    NoCharacter,
    SessionSystemBusy,
    AlreadyInSession,
};

constexpr uint32_t kSystemStateReady = 5;

// The first blocker in the order above (permanent problems before transient ones).
Blocker Check(const Preconditions& p);
// Transient blockers clear up on their own (fingerprint still hashing, no character loaded yet, ...): a pending
// invite waits for them instead of being dropped.
bool IsTransient(Blocker b);
// Short id for log lines ("no_password").
const char* ToString(Blocker b);
// What the player should do, one sentence.
const char* Explain(Blocker b);

// ---------------------------------------------------------------------------------------------------------------
// Lobby candidates (everything read from a lobby is attacker-controlled)

struct LocalIdentity {
    std::string tag;               // lobby::PasswordTag(password)
    Digest fingerprint{};          // our content fingerprint
    bool requireSameContent = true;
};

enum class Verdict : uint8_t {
    Ok,
    Malformed,        // lobby data missing/invalid (ParseLobbyData failed)
    WrongProtocol,    // another Kindred protocol version
    WrongPassword,    // password tag differs (only possible for invites: the list is filtered by tag)
    ContentDiffers,   // fingerprint differs and require_same_content is on
    InfoMismatch,     // the session info doesn't point at this lobby (would make the game join another lobby)
    NotALobby,        // the id isn't a Steam lobby id
};
const char* ToString(Verdict v);

struct Evaluation {
    uint64_t lobby = 0;
    Verdict verdict = Verdict::Malformed;
    std::string detail;           // why, for the log
    lobby::LobbyInfo info;        // valid if verdict is Ok (and for ContentDiffers: the summary)
    bool contentDiffers = false;  // also set when Ok because require_same_content is off
};

// Account type nibble of a SteamID64 (bits 52..55): 1 individual, 8 chat/lobby.
inline bool IsLobbyId(uint64_t id) { return id != 0 && ((id >> 52) & 0xF) == 8; }
inline bool IsIndividualId(uint64_t id) { return id != 0 && ((id >> 52) & 0xF) == 1; }

// True if the game's serialized session info ends with the key for `lobby`: key length u16 = 8, then the lobby
// id (little-endian), as written by the game for a Steam lobby (re-map "Session info", test3: 63 bytes).
// VERIFY IN GAME with a second lobby: the exact layout of the middle part is not fully known, the tail is.
bool SessionInfoPointsAt(const std::vector<uint8_t>& info, uint64_t lobby);
// The lobby id appears anywhere in the bytes (diagnostics only: tells "layout differs" from "foreign lobby").
bool SessionInfoMentions(const std::vector<uint8_t>& info, uint64_t lobby);

Evaluation Evaluate(uint64_t lobby, const std::map<std::string, std::string>& data, const LocalIdentity& me);

struct Selection {
    std::vector<Evaluation> all;  // in input order
    int chosen = -1;              // index into all, -1 = none usable
    size_t ok = 0, contentDiffers = 0, wrongProtocol = 0, wrongPassword = 0, malformed = 0, mismatch = 0;
};
// First usable lobby in input order (keep it simple; friend preference is a later refinement).
Selection Select(const std::vector<std::pair<uint64_t, std::map<std::string, std::string>>>& lobbies,
                 const LocalIdentity& me);
// User-facing message when nothing usable was found ("" if something was chosen).
std::string ExplainNoLobby(const Selection& s, size_t listed);

// ---------------------------------------------------------------------------------------------------------------
// Command line: "+connect_lobby <id>" (Steam passes it when the game is started from an invite). 0 if absent or
// not a lobby id.
uint64_t ParseConnectLobby(const std::string& commandLine);

// ---------------------------------------------------------------------------------------------------------------
// Lobby roster (host): diff of successive member lists.

class RosterTracker {
public:
    struct Diff {
        std::vector<PeerId> joined, left;
        bool empty() const { return joined.empty() && left.empty(); }
    };
    // `members` = the lobby's current members (any order, may contain self and 0s, which are ignored).
    Diff Update(const std::vector<PeerId>& members, PeerId self);
    void Reset() { members_.clear(); }
    bool Contains(PeerId p) const { return members_.count(p) != 0; }
    const std::set<PeerId>& members() const { return members_; }

    static constexpr size_t kMaxMembers = 16;  // more than DS2 lobbies hold; extra ids are ignored

private:
    std::set<PeerId> members_;
};

// ---------------------------------------------------------------------------------------------------------------
// P2P accept policy: accept a P2PSessionRequest only from peers Kindred expects (host: members of its lobby;
// guest: the host). Others are deferred briefly (the request can arrive before the lobby roster shows the member)
// and then forgotten — never rejected: the game accepts its own peers itself, and accepting is idempotent.

class AcceptPolicy {
public:
    enum class Decision { Accept, Defer, Ignore };

    void SetAllowed(std::set<PeerId> allowed) { allowed_ = std::move(allowed); }
    void Clear() { allowed_.clear(); deferred_.clear(); }
    bool Allowed(PeerId p) const { return p != 0 && allowed_.count(p) != 0; }

    Decision OnRequest(PeerId remote, uint64_t nowMs);
    // Deferred peers that are now allowed (accept them now); expired ones are dropped.
    std::vector<PeerId> TakeAllowed(uint64_t nowMs);
    size_t DeferredCount() const { return deferred_.size(); }

    static constexpr size_t kMaxDeferred = 16;
    static constexpr uint64_t kDeferMs = 15000;

private:
    std::set<PeerId> allowed_;
    std::map<PeerId, uint64_t> deferred_;  // peer -> expiry
};

// ---------------------------------------------------------------------------------------------------------------
// The flow

struct Timings {
    uint64_t createTimeoutMs = 20000;   // host: CreateHostSession accepted -> LobbyCreated
    uint64_t publishDelayMs = 1500;     // host: LobbyCreated -> first publish (let the game finish with the lobby)
    uint32_t publishAttempts = 4;       // host: publish retries, delay doubling (1.5, 3, 6, 12 s)
    uint64_t searchTimeoutMs = 15000;   // guest: RequestLobbyList
    uint64_t dataTimeoutMs = 10000;     // guest: RequestLobbyData (invites)
    uint64_t joinTimeoutMs = 30000;     // guest: guest factory -> LobbyEnter
    uint64_t rosterPollMs = 1000;       // host: lobby member poll (backstop for LobbyChatUpdate)
    uint64_t inviteRetryMs = 1000;      // pending invite: re-check preconditions
    uint64_t inviteExpiryMs = 600000;   // pending invite: give up after 10 min
    uint64_t gameIdleGraceMs = 5000;    // game host/join state idle this long while in session -> session over
};

enum class Phase : uint8_t {
    Idle,
    HostCreating,    // waiting for the game's lobby (LobbyCreated)
    HostPublishing,  // lobby exists; publishing lobby data (with retries)
    Hosting,         // HostSession running, lobby published
    GuestSearching,  // RequestLobbyList in flight
    GuestFetching,   // RequestLobbyData in flight (join by lobby id)
    GuestJoining,    // guest factory called, waiting for LobbyEnter
    GuestConnected,  // in the lobby, GuestSession running (handshake or active)
};
const char* ToString(Phase p);

enum class Cmd : uint8_t {
    Log,                // write `text` to the log (no user-facing effect)
    Notify,             // tell the player `text` (problem = error beep + notice; else confirmation beep)
    CreateHostSession,  // call the game's create-host-session; report OnCreateResult
    PublishLobby,       // `id` = lobby: publish lobby data + start HostSession; report OnPublishResult
    PollRoster,         // `id` = lobby: read the member list, feed RosterTracker/HostSession
    RequestLobbyList,   // filtered by protocol + tag, worldwide; report OnLobbyList / OnLobbyListFailed
    RequestLobbyData,   // `id` = lobby; report OnLobbyData
    FeedGuestFactory,   // `id` = lobby, `bytes` = session info; report OnGuestFactory
    StartGuestSession,  // `id` = lobby: GuestSession.Join(lobby owner); report OnGuestStartFailed on failure
    CreateHostController,  // `id` = guest peer; report OnHostController
    Kick,               // `id` = guest peer: HostSession.Kick
    StopKindred,        // end Kindred's own session (host Stop / guest Leave), keep the game's
    LeaveGame,          // the game's leave-session (guarded)
};
const char* ToString(Cmd c);

struct Step {
    Cmd cmd = Cmd::Notify;
    uint64_t id = 0;
    std::string text;
    bool problem = false;
    std::vector<uint8_t> bytes;
};
using Steps = std::vector<Step>;

enum class PublishResult : uint8_t { Ok, NotYet, Failed };

class Flow {
public:
    explicit Flow(Timings t = Timings{}) : t_(t) {}

    Phase phase() const { return phase_; }
    uint64_t lobby() const { return lobby_; }       // host: our lobby; guest: the lobby being joined / joined
    uint64_t pendingInvite() const { return invite_; }
    bool idle() const { return phase_ == Phase::Idle; }
    bool hosting() const { return phase_ == Phase::HostCreating || phase_ == Phase::HostPublishing || phase_ == Phase::Hosting; }
    bool guest() const { return !idle() && !hosting(); }

    // --- player input. `b` = Check() of the current preconditions for that action.
    Steps PressHost(uint64_t nowMs, Blocker b);
    Steps PressJoin(uint64_t nowMs, Blocker b);
    // gameInSession: the game's host/join state isn't idle (lets F11 also clean up a session Kindred lost track of).
    Steps PressLeave(uint64_t nowMs, bool gameInSession);
    // Steam friend invite (GameLobbyJoinRequested_t) or +connect_lobby: joined by id once preconditions allow.
    Steps Invite(uint64_t lobby, uint64_t nowMs, const char* source);

    // --- results of the steps above
    Steps OnCreateResult(bool accepted, uint64_t nowMs);
    Steps OnLobbyCreated(uint64_t lobby, bool ok, uint64_t nowMs);
    Steps OnPublishResult(PublishResult r, uint64_t nowMs);
    Steps OnLobbyList(const std::vector<std::pair<uint64_t, std::map<std::string, std::string>>>& lobbies,
                      const LocalIdentity& me, uint64_t nowMs);
    Steps OnLobbyListFailed(const char* why, uint64_t nowMs);
    Steps OnLobbyData(uint64_t lobby, bool success, const std::map<std::string, std::string>& data,
                      const LocalIdentity& me, uint64_t nowMs);
    Steps OnGuestFactory(bool created, uint64_t nowMs);
    Steps OnLobbyEnter(uint64_t lobby, bool success, uint64_t nowMs);
    Steps OnGuestStartFailed(const char* why, uint64_t nowMs);
    Steps OnHostController(PeerId guest, bool created, uint64_t nowMs);
    // Kindred session events (core::HostSession / GuestSession).
    Steps OnSessionEvent(const Event& e, uint64_t nowMs);
    // The game's NetSessionManager host/join state (0 = idle), polled about once a second.
    Steps OnGameHostJoinState(uint32_t state, uint64_t nowMs);
    // A LobbyChatUpdate for our lobby: poll the roster on the next Tick.
    void RosterDirty() { rosterDirty_ = true; }

    // Timers. `joinBlocker` = Check() for joining right now (pending invites wait for it).
    Steps Tick(uint64_t nowMs, Blocker joinBlocker);

    // Drops everything (feature shutdown). No steps.
    void Reset();

private:
    void Enter(Phase p, uint64_t nowMs, uint64_t timeoutMs);
    Steps Choose(const Selection& s, size_t listed, uint64_t nowMs);
    Steps EndGuest(const std::string& why, bool leaveGame, bool problem, uint64_t nowMs);

    Timings t_;
    Phase phase_ = Phase::Idle;
    uint64_t deadlineMs_ = 0;      // 0 = none
    uint64_t lobby_ = 0;
    uint32_t publishTry_ = 0;
    uint64_t publishAtMs_ = 0;
    uint64_t nextPollMs_ = 0;
    bool rosterDirty_ = false;
    uint64_t invite_ = 0;
    uint64_t inviteExpiryMs_ = 0;
    uint64_t inviteNextMs_ = 0;
    std::string inviteSource_;
    Blocker inviteLastBlocker_ = Blocker::None;
    uint64_t gameIdleSinceMs_ = 0;  // 0 = not idle
};

// ---------------------------------------------------------------------------------------------------------------
// World adapter: the seam between Kindred's replicated facts and the game's world state. Filled in once event
// flag RE is verified in game; until then the null adapter applies nothing and reports no map (0).

class WorldAdapter {
public:
    virtual ~WorldAdapter() = default;
    virtual void Apply(const Fact& fact) = 0;  // idempotent
    virtual uint32_t CurrentMap() = 0;         // 0 = none / loading
};

class NullWorldAdapter final : public WorldAdapter {
public:
    void Apply(const Fact&) override { ++applied_; }
    uint32_t CurrentMap() override { return 0; }  // TODO: map id from the game, once verified in game
    uint64_t applied() const { return applied_; }

private:
    uint64_t applied_ = 0;
};

}  // namespace kindred::core::flow
