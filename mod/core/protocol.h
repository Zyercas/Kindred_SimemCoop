// Kindred's control-channel wire format (docs/architecture.md, "Sessions").
//
// Frame (all integers little-endian):
//   "KDRD" | version u16 | type u8 | flags u8 (0) | session id u32 | sequence u32 | payload length u16 |
//   payload | CRC-32 u32 over everything before it
// A frame is at most Transport::kMaxDatagram bytes. Decoding is strict: every length, count and enum is
// range-checked, strings must be valid UTF-8, and trailing bytes are an error. Nothing here trusts the peer.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "core/sha256.h"
#include "core/transport.h"

namespace kindred::core {

constexpr uint16_t kProtocolVersion = 1;

constexpr size_t kHeaderSize = 18;
constexpr size_t kCrcSize = 4;
constexpr size_t kMaxPayload = Transport::kMaxDatagram - kHeaderSize - kCrcSize;

// Field limits (bytes for strings and blobs).
constexpr size_t kMaxModVersion = 32;
constexpr size_t kMaxPlayerName = 64;
constexpr size_t kMaxRejectDetail = 128;
constexpr size_t kMaxRules = 512;
constexpr size_t kMaxRosterMembers = 4;  // host + up to 3 phantoms
constexpr uint8_t kMaxGuests = 3;

// World-fact limits. A snapshot chunk carries domain u16 + id u32 + value i32 = 10 bytes per fact.
constexpr size_t kMaxFactsPerChunk = 100;
constexpr size_t kMaxFactsPerScope = 65536;
constexpr size_t kMaxSnapshotChunks = (kMaxFactsPerScope + kMaxFactsPerChunk - 1) / kMaxFactsPerChunk;

using Nonce = std::array<uint8_t, 32>;

enum class MsgType : uint8_t {
    Hello = 1,
    Challenge,
    Proof,
    Welcome,
    Reject,
    Roster,
    Heartbeat,
    Leave,
    CurrentMap,
    Proposal,
    Commit,
    SnapshotRequest,
    SnapshotChunk,
};

enum class DecodeError : uint8_t {
    None = 0,
    BadMagic,     // not a Kindred frame
    BadVersion,   // a Kindred frame from another protocol version (the header after it may differ)
    BadCrc,
    Truncated,    // shorter than the header / declared payload says
    TooLong,      // over kMaxDatagram, or bytes after the CRC
    UnknownType,
    BadField,     // payload malformed: bad length, count, enum, string, flags or trailing payload bytes
};

// Why a peer was refused or a session ended. Used by Reject and Leave.
enum class Reason : uint8_t {
    None = 0,  // never on the wire
    VersionMismatch,
    BuildMismatch,
    ContentMismatch,
    BadPassword,
    SessionFull,
    NotAccepting,
    Timeout,
    ProtocolError,
    Kicked,
    HostLeft,
    Quit,  // a guest leaving normally
};
constexpr uint8_t kMaxReason = static_cast<uint8_t>(Reason::Quit);

// --- World facts (see replica.h) ---

struct FactKey {
    uint32_t scope = 0;   // 0 = global, else a map ID
    uint16_t domain = 0;  // what kind of fact (event flag, bonfire...): a number, meaning is data
    uint32_t id = 0;
};
inline bool operator==(const FactKey& a, const FactKey& b) {
    return a.scope == b.scope && a.domain == b.domain && a.id == b.id;
}
inline bool operator!=(const FactKey& a, const FactKey& b) { return !(a == b); }
inline bool operator<(const FactKey& a, const FactKey& b) {
    if (a.scope != b.scope) return a.scope < b.scope;
    if (a.domain != b.domain) return a.domain < b.domain;
    return a.id < b.id;
}

struct Fact {
    FactKey key;
    int32_t value = 0;
};
inline bool operator==(const Fact& a, const Fact& b) { return a.key == b.key && a.value == b.value; }
inline bool operator!=(const Fact& a, const Fact& b) { return !(a == b); }

// --- Messages ---

struct RosterMember {
    PeerId peer = 0;
    uint8_t slot = 0;  // 0 = host, 1..3 = guests
    std::string name;
};

struct HelloMsg {
    std::string modVersion;  // informational (the protocol version is in the frame header)
    uint32_t gameBuild = 0;
    Digest contentFingerprint{};
    std::string playerName;
};
struct ChallengeMsg {
    Nonce nonce{};
};
struct ProofMsg {
    Digest proof{};  // ComputeProof(nonce, password)
};
struct RosterMsg {
    uint32_t epoch = 0;  // increases with every membership change; old epochs are ignored
    std::vector<RosterMember> members;  // <= 4, peers and slots unique
};
struct WelcomeMsg {
    uint32_t sessionId = 0;  // non-zero
    uint8_t slot = 0;        // 1..3
    std::vector<uint8_t> rules;  // opaque session rules (core::config), <= kMaxRules.
                                 // SHA-256 of it travels with it and is verified on decode.
    RosterMsg roster;
};
struct RejectMsg {
    Reason reason = Reason::ProtocolError;
    std::string detail;
};
struct HeartbeatMsg {
    uint64_t nowMs = 0;        // sender's clock, informational
    uint32_t lastSeqSeen = 0;  // informational
};
struct LeaveMsg {
    Reason reason = Reason::Quit;
};
struct CurrentMapMsg {
    uint32_t mapId = 0;  // 0 = none / loading
};
struct ProposalMsg {
    Fact fact;
};
struct CommitMsg {
    uint64_t revision = 0;  // of fact.key.scope, after this commit
    Fact fact;
};
struct SnapshotRequestMsg {
    uint32_t scope = 0;
};
struct SnapshotChunkMsg {
    uint32_t scope = 0;
    uint64_t revision = 0;  // the scope's revision this snapshot reflects
    uint16_t index = 0;     // < count
    uint16_t count = 1;     // 1..kMaxSnapshotChunks
    std::vector<Fact> facts;  // <= kMaxFactsPerChunk, all in `scope`, strictly increasing (domain, id)
};

// Alternative order == MsgType order (type = index + 1).
using Message = std::variant<HelloMsg, ChallengeMsg, ProofMsg, WelcomeMsg, RejectMsg, RosterMsg, HeartbeatMsg,
                             LeaveMsg, CurrentMapMsg, ProposalMsg, CommitMsg, SnapshotRequestMsg, SnapshotChunkMsg>;

inline MsgType TypeOf(const Message& m) { return static_cast<MsgType>(m.index() + 1); }

struct Frame {
    uint32_t sessionId = 0;  // 0 until the guest is welcomed
    uint32_t seq = 0;        // per sender and link, starts at 1, strictly increasing
    Message message;
};

struct DecodeResult {
    DecodeError error = DecodeError::None;
    uint16_t version = 0;  // header version, when it could be read (useful with BadVersion)
    Frame frame;           // valid only if ok()
    bool ok() const { return error == DecodeError::None; }
};

// Encodes a frame. Returns an empty vector if the message breaks a limit or the frame wouldn't fit
// (a frame we encode always decodes on the other side: Encode checks its own output).
std::vector<uint8_t> Encode(uint32_t sessionId, uint32_t seq, const Message& message);

DecodeResult Decode(const uint8_t* data, size_t size);
inline DecodeResult Decode(const std::vector<uint8_t>& v) { return Decode(v.data(), v.size()); }

// SHA-256("kindred-proof-v1" || nonce || password). Proves knowledge of the password without sending it.
Digest ComputeProof(const Nonce& nonce, const std::string& password);
// Compares without an early exit, so timing doesn't tell how many leading bytes matched.
bool ConstantTimeEqual(const Digest& a, const Digest& b);

const char* ToString(Reason r);
const char* ToString(DecodeError e);
const char* ToString(MsgType t);

}  // namespace kindred::core
