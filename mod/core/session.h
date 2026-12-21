// Kindred's control-channel sessions: the handshake that keeps mismatched players apart, membership, liveness,
// and transport of world facts (core::replica). Host and guest are separate state machines over a Transport.
//
// The owner (features/session, on the game thread) calls Poll(nowMs) to read the transport and Tick(nowMs) for
// timers (or Update for both) every frame, then drains events with PopEvent. Nothing here blocks, throws or
// calls back into the owner; all time comes from nowMs, all randomness from SessionConfig::random.
//
// Handshake:  guest Hello -> host Challenge(nonce) -> guest Proof -> host Welcome | Reject
// The host checks the frame's protocol version, game build, content fingerprint, password proof and capacity.
// PeerAccepted is raised only after the complete handshake: the feature layer creates the game's host-side
// controller for a guest on that event and nothing earlier.
//
// Every frame is checked: wrong session id, a sequence number that doesn't increase, an unexpected message or an
// undecodable frame counts as a bad frame; too many and the peer is dropped (Reject ProtocolError). Frames from
// unknown peers are ignored unless they are a Hello. All per-peer state is bounded.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "core/protocol.h"
#include "core/replica.h"
#include "core/sha256.h"
#include "core/transport.h"

namespace kindred::core {

// Fills `size` bytes with unpredictable data (in game: the OS CSPRNG). Required.
using RandomSource = std::function<void(uint8_t* out, size_t size)>;

struct SessionConfig {
    PeerId self = 0;                 // our own peer id (SteamID64); listed in the host's roster
    std::string password;            // may be empty
    uint8_t maxGuests = kMaxGuests;  // host: 1..3 (DS2 allows up to 3 phantoms)
    std::string modVersion;          // <= kMaxModVersion bytes
    uint32_t gameBuild = 0;          // must match between peers
    Digest contentFingerprint{};     // must match between peers (core::fingerprint)
    std::string playerName;          // <= kMaxPlayerName bytes UTF-8 (use TruncateUtf8)
    std::vector<uint8_t> rules;      // host: session rules sent in Welcome, <= kMaxRules bytes

    uint64_t handshakeTimeoutMs = 10000;
    uint64_t heartbeatIntervalMs = 1000;
    uint64_t peerTimeoutMs = 10000;
    uint32_t maxBadFrames = 8;            // a peer exceeding this is dropped
    size_t maxPending = 8;                // host: handshakes in progress at once
    size_t maxDatagramsPerPoll = 256;     // bounds the work done in one game frame
    uint64_t rejectCooldownMs = 2000;     // host: frames from a peer just refused are ignored this long
    uint64_t snapshotMinIntervalMs = 500; // host: per guest; owed snapshots wait, they are never lost
    uint64_t snapshotRetryMs = 5000;      // guest: re-request a snapshot that didn't arrive
    size_t maxEvents = 4096;              // events beyond this (owner not draining) are dropped and counted
    ReplicaLimits replica;

    RandomSource random;
};

// Empty string if the config is usable; otherwise what is wrong.
std::string ValidateConfig(const SessionConfig& config, bool host);

enum class EventType : uint8_t {
    PeerAccepted,   // host: `peer` completed the handshake and is a member (slot). Create the game's controller now.
    PeerRejected,   // host: `peer` was refused during the handshake (reason, detail)
    PeerLeft,       // host: member `peer` is gone (reason: Quit, Timeout, Kicked, ProtocolError)
    Welcomed,       // guest: handshake done (rules, slot, peer = host)
    Rejected,       // guest: the host refused us, kicked us, or the handshake failed (reason, detail)
    HostLost,       // guest: session over after Welcome (reason: Timeout, HostLeft, ProtocolError)
    RosterChanged,  // both: roster() changed
    FactApplied,    // both: a committed fact to apply to the game (fact; host: peer = the guest who proposed it)
    ScopeSynced,    // guest: `scope` was replaced by a snapshot; re-apply replica().Facts(scope)
};

struct Event {
    EventType type = EventType::RosterChanged;
    PeerId peer = 0;
    Reason reason = Reason::None;
    std::string detail;
    uint8_t slot = 0;
    std::vector<uint8_t> rules;  // Welcomed
    Fact fact;                   // FactApplied
    uint32_t scope = 0;          // ScopeSynced
};

struct SessionStats {
    uint64_t badFrames = 0;      // counted against a peer
    uint64_t ignoredFrames = 0;  // from unknown/foreign peers or while idle
    uint64_t sendFailures = 0;
    uint64_t droppedEvents = 0;
};

// Shared plumbing: config, transport, event queue, framing.
class SessionBase {
public:
    SessionBase(const SessionBase&) = delete;
    SessionBase& operator=(const SessionBase&) = delete;

    bool PopEvent(Event& out);
    size_t PendingEvents() const { return events_.size(); }
    const SessionStats& stats() const { return stats_; }
    const RosterMsg& roster() const { return roster_; }
    const SessionConfig& config() const { return config_; }

protected:
    // One direction pair with a peer: our send sequence, the last sequence we accepted, liveness, misbehaviour.
    struct Link {
        uint32_t sendSeq = 0;
        uint32_t recvSeq = 0;
        uint64_t lastHeardMs = 0;
        uint64_t lastSentMs = 0;
        uint32_t badFrames = 0;
    };

    SessionBase(Transport& transport, SessionConfig config);
    ~SessionBase() = default;

    bool SendFrame(PeerId to, Link& link, uint32_t sessionId, const Message& m, uint64_t nowMs);
    void Push(Event e);

    Transport& transport_;
    SessionConfig config_;
    std::deque<Event> events_;
    SessionStats stats_;
    RosterMsg roster_;
    std::vector<Datagram> inbox_;  // reused between polls
};

class HostSession final : public SessionBase {
public:
    HostSession(Transport& transport, SessionConfig config);

    // Validates the config and starts accepting guests. False = invalid config (nothing happens).
    bool Start(uint64_t nowMs);
    // Ends the session: Leave(HostLeft) to everyone, connections closed. No events.
    void Stop();
    bool running() const { return running_; }

    // Steam lobby events from the feature layer. A joined member gets handshakeTimeoutMs to complete the handshake.
    void OnLobbyMemberJoined(PeerId peer, uint64_t nowMs);
    void OnLobbyMemberLeft(PeerId peer);

    void Poll(uint64_t nowMs);
    void Tick(uint64_t nowMs);
    void Update(uint64_t nowMs) { Poll(nowMs); Tick(nowMs); }

    // Removes a member or a peer mid-handshake (Reject Kicked). False if unknown.
    bool Kick(PeerId peer);
    // While false, new handshakes are refused with NotAccepting (members stay).
    void SetAccepting(bool accepting) { accepting_ = accepting; }

    // World facts. SetFact is the host's own write: committed and sent to the members holding the scope.
    // False if unchanged or over a limit.
    bool SetFact(const Fact& fact);
    void SetValidator(ReplicaHost::Validator v);
    const ReplicaHost& replica() const { return replica_; }

    uint32_t sessionId() const { return sessionId_; }
    size_t MemberCount() const;
    size_t PendingCount() const;
    bool IsMember(PeerId peer) const;
    // The map a member reported (0 = none/loading or not a member).
    uint32_t MemberMap(PeerId peer) const;

private:
    enum class State { AwaitHello, AwaitProof, Active };
    struct Peer {
        PeerId id = 0;
        State state = State::AwaitHello;
        Link link;
        uint64_t deadlineMs = 0;  // handshake deadline
        Nonce nonce{};
        std::string name;
        uint8_t slot = 0;
        uint32_t map = 0;
        uint32_t rosterEpochSent = 0;
        bool owedGlobal = false;  // snapshot of scope 0 to send
        bool owedMap = false;     // snapshot of scope `map` to send
        bool snapshotSent = false;
        uint64_t lastSnapshotMs = 0;
    };

    void Handle(const Datagram& d, uint64_t nowMs);
    void HandleHello(Peer& p, const HelloMsg& m, uint64_t nowMs);
    void HandleProof(Peer& p, const ProofMsg& m, uint64_t nowMs);
    void HandleActive(Peer& p, const Message& m, uint64_t nowMs);
    void Bad(Peer& p, uint64_t nowMs);
    // Sends Reject, closes, forgets the peer, raises PeerRejected/PeerLeft. `p` is invalid afterwards.
    void RejectPeer(PeerId id, Reason reason, const std::string& detail, uint64_t nowMs);
    // Forgets a peer without sending anything (optionally closing the connection). Raises PeerLeft for members.
    void Forget(PeerId id, Reason reason, const std::string& detail, bool close);
    void RejectUnknown(PeerId id, Reason reason, const std::string& detail, uint64_t nowMs);
    bool Send(Peer& p, const Message& m, uint64_t nowMs);
    void Broadcast(const CommitMsg& c, uint64_t nowMs);
    void ServiceSnapshots(uint64_t nowMs);
    void SendSnapshots(Peer& p, uint64_t nowMs);
    RosterMsg MakeRoster(uint32_t epoch) const;
    void MembershipChanged();
    void FlushRoster(uint64_t nowMs);
    void Cooldown(PeerId id, uint64_t nowMs);
    bool InCooldown(PeerId id, uint64_t nowMs);
    Peer* Find(PeerId id);
    uint8_t FreeSlot() const;

    bool running_ = false;
    bool accepting_ = true;
    uint32_t sessionId_ = 0;
    uint32_t epoch_ = 0;
    uint64_t lastNowMs_ = 0;
    std::map<PeerId, Peer> peers_;  // pending + members; bounded by maxPending + maxGuests
    struct CooldownEntry {
        PeerId id;
        uint64_t untilMs;
    };
    std::vector<CooldownEntry> cooldown_;  // bounded (kMaxCooldown)
    ReplicaHost replica_;
    ReplicaHost::Validator validator_;  // kept across Start() calls
};

class GuestSession final : public SessionBase {
public:
    enum class State { Idle, AwaitChallenge, AwaitWelcome, Active, Ended };

    GuestSession(Transport& transport, SessionConfig config);

    // Starts the handshake with `host`. False if the config is invalid, `host` is 0/self, or a session is running.
    bool Join(PeerId host, uint64_t nowMs);
    // Leaves cleanly (Leave Quit to the host). No event.
    void Leave();

    void Poll(uint64_t nowMs);
    void Tick(uint64_t nowMs);
    void Update(uint64_t nowMs) { Poll(nowMs); Tick(nowMs); }

    // The map this player has loaded (0 = none / loading). Reported to the host, which then sends that map's facts.
    void SetCurrentMap(uint32_t mapId, uint64_t nowMs);
    // Asks the host to commit a fact. Fire-and-forget: it is applied (FactApplied) only once the host commits it.
    bool Propose(const Fact& fact, uint64_t nowMs);

    State state() const { return state_; }
    bool active() const { return state_ == State::Active; }
    PeerId host() const { return host_; }
    uint32_t sessionId() const { return sessionId_; }
    uint8_t slot() const { return slot_; }
    const std::vector<uint8_t>& rules() const { return rules_; }
    const ReplicaGuest& replica() const { return replica_; }

private:
    void Handle(const Datagram& d, uint64_t nowMs);
    void HandleActive(const Message& m, uint64_t nowMs);
    void Bad(uint64_t nowMs);
    // Ends the session: optional Leave to the host, Close, event.
    void End(EventType event, Reason reason, const std::string& detail, bool sendLeave, uint64_t nowMs);
    bool Send(const Message& m, uint64_t nowMs);
    void RequestSnapshots(uint64_t nowMs);

    State state_ = State::Idle;
    PeerId host_ = 0;
    Link link_;
    uint64_t deadlineMs_ = 0;
    uint32_t sessionId_ = 0;
    uint8_t slot_ = 0;
    uint32_t map_ = 0;
    std::vector<uint8_t> rules_;
    ReplicaGuest replica_;
};

}  // namespace kindred::core
