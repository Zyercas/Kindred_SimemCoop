#include "core/protocol.h"

#include "core/bytes.h"

namespace kindred::core {

static_assert(std::variant_size_v<Message> == static_cast<size_t>(MsgType::SnapshotChunk),
              "Message alternatives must match MsgType one to one");
static_assert(kHeaderSize + 18 + kMaxFactsPerChunk * 10 + kCrcSize <= Transport::kMaxDatagram,
              "a full snapshot chunk must fit a datagram");
static_assert(kMaxSnapshotChunks <= 65535, "chunk index/count are u16");

namespace {

constexpr uint8_t kMagic[4] = {'K', 'D', 'R', 'D'};

// --- payload writers ---

void PutString(ByteWriter& w, const std::string& s, size_t maxLen) {
    if (!IsValidUtf8(s)) w.Fail();
    w.String(s, maxLen);
}

void PutReason(ByteWriter& w, Reason r) {
    const uint8_t v = static_cast<uint8_t>(r);
    if (v == 0 || v > kMaxReason) w.Fail();
    w.U8(v);
}

void PutFact(ByteWriter& w, const Fact& f) {
    w.U32(f.key.scope);
    w.U16(f.key.domain);
    w.U32(f.key.id);
    w.I32(f.value);
}

void PutRoster(ByteWriter& w, const RosterMsg& m) {
    w.U32(m.epoch);
    if (m.members.size() > kMaxRosterMembers) { w.Fail(); return; }
    w.U8(static_cast<uint8_t>(m.members.size()));
    for (const RosterMember& mem : m.members) {
        w.U64(mem.peer);
        w.U8(mem.slot);
        PutString(w, mem.name, kMaxPlayerName);
    }
}

void Put(ByteWriter& w, const HelloMsg& m) {
    PutString(w, m.modVersion, kMaxModVersion);
    w.U32(m.gameBuild);
    w.Fixed(m.contentFingerprint);
    PutString(w, m.playerName, kMaxPlayerName);
}
void Put(ByteWriter& w, const ChallengeMsg& m) { w.Fixed(m.nonce); }
void Put(ByteWriter& w, const ProofMsg& m) { w.Fixed(m.proof); }
void Put(ByteWriter& w, const WelcomeMsg& m) {
    w.U32(m.sessionId);
    w.U8(m.slot);
    w.Blob(m.rules, kMaxRules);
    w.Fixed(Sha256::Of(m.rules.data(), m.rules.size()));
    PutRoster(w, m.roster);
}
void Put(ByteWriter& w, const RejectMsg& m) {
    PutReason(w, m.reason);
    PutString(w, m.detail, kMaxRejectDetail);
}
void Put(ByteWriter& w, const RosterMsg& m) { PutRoster(w, m); }
void Put(ByteWriter& w, const HeartbeatMsg& m) {
    w.U64(m.nowMs);
    w.U32(m.lastSeqSeen);
}
void Put(ByteWriter& w, const LeaveMsg& m) { PutReason(w, m.reason); }
void Put(ByteWriter& w, const CurrentMapMsg& m) { w.U32(m.mapId); }
void Put(ByteWriter& w, const ProposalMsg& m) { PutFact(w, m.fact); }
void Put(ByteWriter& w, const CommitMsg& m) {
    w.U64(m.revision);
    PutFact(w, m.fact);
}
void Put(ByteWriter& w, const SnapshotRequestMsg& m) { w.U32(m.scope); }
void Put(ByteWriter& w, const SnapshotChunkMsg& m) {
    w.U32(m.scope);
    w.U64(m.revision);
    w.U16(m.index);
    w.U16(m.count);
    if (m.facts.size() > kMaxFactsPerChunk) { w.Fail(); return; }
    w.U16(static_cast<uint16_t>(m.facts.size()));
    for (const Fact& f : m.facts) {
        if (f.key.scope != m.scope) w.Fail();
        w.U16(f.key.domain);
        w.U32(f.key.id);
        w.I32(f.value);
    }
}

// --- payload readers: return false on any semantic problem; the caller also checks r.ok() ---

bool GetString(ByteReader& r, std::string& out, size_t maxLen) {
    out = r.String(maxLen);
    return r.ok() && IsValidUtf8(out);
}

bool GetReason(ByteReader& r, Reason& out) {
    const uint8_t v = r.U8();
    out = static_cast<Reason>(v);
    return v != 0 && v <= kMaxReason;
}

void GetFact(ByteReader& r, Fact& f) {
    f.key.scope = r.U32();
    f.key.domain = r.U16();
    f.key.id = r.U32();
    f.value = r.I32();
}

bool GetRoster(ByteReader& r, RosterMsg& m) {
    m.epoch = r.U32();
    const size_t n = r.U8();
    if (n > kMaxRosterMembers) return false;
    m.members.clear();
    for (size_t i = 0; i < n; ++i) {
        RosterMember mem;
        mem.peer = r.U64();
        mem.slot = r.U8();
        if (!GetString(r, mem.name, kMaxPlayerName)) return false;
        if (mem.peer == 0 || mem.slot >= kMaxRosterMembers) return false;
        for (const RosterMember& other : m.members)
            if (other.peer == mem.peer || other.slot == mem.slot) return false;
        m.members.push_back(std::move(mem));
    }
    return true;
}

bool Get(ByteReader& r, HelloMsg& m) {
    if (!GetString(r, m.modVersion, kMaxModVersion)) return false;
    m.gameBuild = r.U32();
    m.contentFingerprint = r.Fixed<32>();
    return GetString(r, m.playerName, kMaxPlayerName);
}
bool Get(ByteReader& r, ChallengeMsg& m) {
    m.nonce = r.Fixed<32>();
    return true;
}
bool Get(ByteReader& r, ProofMsg& m) {
    m.proof = r.Fixed<32>();
    return true;
}
bool Get(ByteReader& r, WelcomeMsg& m) {
    m.sessionId = r.U32();
    m.slot = r.U8();
    m.rules = r.Blob(kMaxRules);
    const Digest hash = r.Fixed<32>();
    if (!r.ok()) return false;
    if (m.sessionId == 0 || m.slot == 0 || m.slot > kMaxGuests) return false;
    if (hash != Sha256::Of(m.rules.data(), m.rules.size())) return false;
    return GetRoster(r, m.roster);
}
bool Get(ByteReader& r, RejectMsg& m) {
    if (!GetReason(r, m.reason)) return false;
    return GetString(r, m.detail, kMaxRejectDetail);
}
bool Get(ByteReader& r, RosterMsg& m) { return GetRoster(r, m); }
bool Get(ByteReader& r, HeartbeatMsg& m) {
    m.nowMs = r.U64();
    m.lastSeqSeen = r.U32();
    return true;
}
bool Get(ByteReader& r, LeaveMsg& m) { return GetReason(r, m.reason); }
bool Get(ByteReader& r, CurrentMapMsg& m) {
    m.mapId = r.U32();
    return true;
}
bool Get(ByteReader& r, ProposalMsg& m) {
    GetFact(r, m.fact);
    return true;
}
bool Get(ByteReader& r, CommitMsg& m) {
    m.revision = r.U64();
    GetFact(r, m.fact);
    return m.revision != 0;  // revision 0 means "nothing committed yet"; a commit is always >= 1
}
bool Get(ByteReader& r, SnapshotRequestMsg& m) {
    m.scope = r.U32();
    return true;
}
bool Get(ByteReader& r, SnapshotChunkMsg& m) {
    m.scope = r.U32();
    m.revision = r.U64();
    m.index = r.U16();
    m.count = r.U16();
    const size_t n = r.U16();
    if (!r.ok()) return false;
    if (m.count == 0 || m.count > kMaxSnapshotChunks || m.index >= m.count) return false;
    if (n > kMaxFactsPerChunk) return false;
    m.facts.clear();
    m.facts.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        Fact f;
        f.key.scope = m.scope;
        f.key.domain = r.U16();
        f.key.id = r.U32();
        f.value = r.I32();
        // Strictly increasing keys: no duplicates, and the receiver can check order across chunks in O(1).
        if (!m.facts.empty() && !(m.facts.back().key < f.key)) return false;
        m.facts.push_back(f);
    }
    return true;
}

template <typename T>
bool DecodePayload(ByteReader& r, Message& out) {
    T m;
    if (!Get(r, m)) return false;
    if (!r.expectEnd()) return false;
    out = std::move(m);
    return true;
}

bool DecodeMessage(MsgType type, ByteReader& r, Message& out) {
    switch (type) {
        case MsgType::Hello: return DecodePayload<HelloMsg>(r, out);
        case MsgType::Challenge: return DecodePayload<ChallengeMsg>(r, out);
        case MsgType::Proof: return DecodePayload<ProofMsg>(r, out);
        case MsgType::Welcome: return DecodePayload<WelcomeMsg>(r, out);
        case MsgType::Reject: return DecodePayload<RejectMsg>(r, out);
        case MsgType::Roster: return DecodePayload<RosterMsg>(r, out);
        case MsgType::Heartbeat: return DecodePayload<HeartbeatMsg>(r, out);
        case MsgType::Leave: return DecodePayload<LeaveMsg>(r, out);
        case MsgType::CurrentMap: return DecodePayload<CurrentMapMsg>(r, out);
        case MsgType::Proposal: return DecodePayload<ProposalMsg>(r, out);
        case MsgType::Commit: return DecodePayload<CommitMsg>(r, out);
        case MsgType::SnapshotRequest: return DecodePayload<SnapshotRequestMsg>(r, out);
        case MsgType::SnapshotChunk: return DecodePayload<SnapshotChunkMsg>(r, out);
    }
    return false;
}

uint32_t ReadU32At(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

}  // namespace

std::vector<uint8_t> Encode(uint32_t sessionId, uint32_t seq, const Message& message) {
    ByteWriter w;
    w.Bytes(kMagic, sizeof(kMagic));
    w.U16(kProtocolVersion);
    w.U8(static_cast<uint8_t>(TypeOf(message)));
    w.U8(0);  // flags: none defined in version 1
    w.U32(sessionId);
    w.U32(seq);
    w.U16(0);  // payload length, patched below
    std::visit([&w](const auto& m) { Put(w, m); }, message);
    if (!w.ok() || w.size() - kHeaderSize > kMaxPayload) return {};
    w.PatchU16(kHeaderSize - 2, static_cast<uint16_t>(w.size() - kHeaderSize));
    w.U32(Crc32(w.data().data(), w.size()));
    if (!w.ok()) return {};
    std::vector<uint8_t> out = w.Take();
    // Self-check: never put a frame on the wire that the peer's (identical) decoder would refuse.
    if (!Decode(out).ok()) return {};
    return out;
}

DecodeResult Decode(const uint8_t* data, size_t size) {
    DecodeResult res;
    if (!data || size < 6) { res.error = DecodeError::Truncated; return res; }
    for (size_t i = 0; i < 4; ++i)
        if (data[i] != kMagic[i]) { res.error = DecodeError::BadMagic; return res; }
    res.version = static_cast<uint16_t>(data[4] | (data[5] << 8));
    if (res.version != kProtocolVersion) { res.error = DecodeError::BadVersion; return res; }
    if (size > Transport::kMaxDatagram) { res.error = DecodeError::TooLong; return res; }
    if (size < kHeaderSize + kCrcSize) { res.error = DecodeError::Truncated; return res; }

    ByteReader h(data + 6, kHeaderSize - 6);
    const uint8_t type = h.U8();
    const uint8_t flags = h.U8();
    const uint32_t sessionId = h.U32();
    const uint32_t seq = h.U32();
    const size_t payloadLen = h.U16();
    const size_t expected = kHeaderSize + payloadLen + kCrcSize;
    if (size < expected) { res.error = DecodeError::Truncated; return res; }
    if (size > expected) { res.error = DecodeError::TooLong; return res; }
    if (ReadU32At(data + size - kCrcSize) != Crc32(data, size - kCrcSize)) {
        res.error = DecodeError::BadCrc;
        return res;
    }
    if (type == 0 || type > static_cast<uint8_t>(MsgType::SnapshotChunk)) {
        res.error = DecodeError::UnknownType;
        return res;
    }
    if (flags != 0 || seq == 0) { res.error = DecodeError::BadField; return res; }

    ByteReader r(data + kHeaderSize, payloadLen);
    if (!DecodeMessage(static_cast<MsgType>(type), r, res.frame.message) || !r.ok()) {
        res.error = DecodeError::BadField;
        res.frame = Frame{};
        return res;
    }
    res.frame.sessionId = sessionId;
    res.frame.seq = seq;
    return res;
}

Digest ComputeProof(const Nonce& nonce, const std::string& password) {
    Sha256 s;
    s.Update("kindred-proof-v1");
    s.Update(nonce.data(), nonce.size());
    s.Update(password);
    return s.Final();
}

bool ConstantTimeEqual(const Digest& a, const Digest& b) {
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff = static_cast<uint8_t>(diff | (a[i] ^ b[i]));
    return diff == 0;
}

const char* ToString(Reason r) {
    switch (r) {
        case Reason::None: return "none";
        case Reason::VersionMismatch: return "protocol version mismatch";
        case Reason::BuildMismatch: return "game build mismatch";
        case Reason::ContentMismatch: return "mod content mismatch";
        case Reason::BadPassword: return "wrong password";
        case Reason::SessionFull: return "session full";
        case Reason::NotAccepting: return "host not accepting players";
        case Reason::Timeout: return "timed out";
        case Reason::ProtocolError: return "protocol error";
        case Reason::Kicked: return "kicked";
        case Reason::HostLeft: return "host left";
        case Reason::Quit: return "left";
    }
    return "unknown";
}

const char* ToString(DecodeError e) {
    switch (e) {
        case DecodeError::None: return "ok";
        case DecodeError::BadMagic: return "bad magic";
        case DecodeError::BadVersion: return "bad version";
        case DecodeError::BadCrc: return "bad crc";
        case DecodeError::Truncated: return "truncated";
        case DecodeError::TooLong: return "too long";
        case DecodeError::UnknownType: return "unknown type";
        case DecodeError::BadField: return "bad field";
    }
    return "unknown";
}

const char* ToString(MsgType t) {
    switch (t) {
        case MsgType::Hello: return "Hello";
        case MsgType::Challenge: return "Challenge";
        case MsgType::Proof: return "Proof";
        case MsgType::Welcome: return "Welcome";
        case MsgType::Reject: return "Reject";
        case MsgType::Roster: return "Roster";
        case MsgType::Heartbeat: return "Heartbeat";
        case MsgType::Leave: return "Leave";
        case MsgType::CurrentMap: return "CurrentMap";
        case MsgType::Proposal: return "Proposal";
        case MsgType::Commit: return "Commit";
        case MsgType::SnapshotRequest: return "SnapshotRequest";
        case MsgType::SnapshotChunk: return "SnapshotChunk";
    }
    return "unknown";
}

}  // namespace kindred::core
