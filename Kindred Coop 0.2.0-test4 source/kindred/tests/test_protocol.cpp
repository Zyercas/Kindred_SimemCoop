// Wire format: round trips for every message, every DecodeError path, field limits.
#include <string>
#include <vector>

#include "check.h"
#include "core/bytes.h"
#include "core/protocol.h"

using namespace kindred::core;

namespace {

// A raw frame with a correct CRC, so tests can reach the checks behind it.
std::vector<uint8_t> RawFrame(uint8_t type, const std::vector<uint8_t>& payload, uint16_t version = kProtocolVersion,
                              uint8_t flags = 0, uint32_t sessionId = 0, uint32_t seq = 1) {
    ByteWriter w;
    const uint8_t magic[4] = {'K', 'D', 'R', 'D'};
    w.Bytes(magic, 4);
    w.U16(version);
    w.U8(type);
    w.U8(flags);
    w.U32(sessionId);
    w.U32(seq);
    w.U16(static_cast<uint16_t>(payload.size()));
    w.Bytes(payload.data(), payload.size());
    w.U32(Crc32(w.data().data(), w.size()));
    return w.Take();
}

void FixCrc(std::vector<uint8_t>& f) {
    if (f.size() < 4) return;
    const uint32_t crc = Crc32(f.data(), f.size() - 4);
    for (int i = 0; i < 4; ++i) f[f.size() - 4 + static_cast<size_t>(i)] = static_cast<uint8_t>(crc >> (8 * i));
}

std::vector<uint8_t> PayloadOf(const std::vector<uint8_t>& frame) {
    return std::vector<uint8_t>(frame.begin() + kHeaderSize, frame.end() - kCrcSize);
}

DecodeError ErrorOf(const std::vector<uint8_t>& f) { return Decode(f).error; }

template <typename T>
T RoundTrip(const T& m, uint32_t sid = 0x11223344, uint32_t seq = 42) {
    const std::vector<uint8_t> bytes = Encode(sid, seq, Message(m));
    CHECK(!bytes.empty());
    CHECK(bytes.size() <= Transport::kMaxDatagram);
    const DecodeResult r = Decode(bytes);
    CHECK_EQ(r.error, DecodeError::None);
    CHECK_EQ(r.frame.sessionId, sid);
    CHECK_EQ(r.frame.seq, seq);
    const T* out = std::get_if<T>(&r.frame.message);
    CHECK(out != nullptr);
    return out ? *out : T{};
}

Digest DigestOf(uint8_t seed) {
    Digest d{};
    for (size_t i = 0; i < d.size(); ++i) d[i] = static_cast<uint8_t>(seed + i);
    return d;
}

RosterMsg SampleRoster() {
    RosterMsg r;
    r.epoch = 7;
    r.members.push_back(RosterMember{76561198000000001ull, 0, "Host \xE2\x98\x80"});
    r.members.push_back(RosterMember{76561198000000002ull, 1, "Lucatiel"});
    r.members.push_back(RosterMember{76561198000000003ull, 3, ""});
    return r;
}

}  // namespace

TEST(ProtocolRoundTripHandshake) {
    HelloMsg h;
    h.modVersion = "0.3.0";
    h.gameBuild = 0x5A1B2C3D;
    h.contentFingerprint = DigestOf(3);
    h.playerName = "Bearer of the Curse";
    const HelloMsg h2 = RoundTrip(h, 0, 1);
    CHECK_EQ(h2.modVersion, h.modVersion);
    CHECK_EQ(h2.gameBuild, h.gameBuild);
    CHECK(h2.contentFingerprint == h.contentFingerprint);
    CHECK_EQ(h2.playerName, h.playerName);

    ChallengeMsg c;
    c.nonce = DigestOf(99);
    CHECK(RoundTrip(c).nonce == c.nonce);

    ProofMsg p;
    p.proof = ComputeProof(c.nonce, "pw");
    CHECK(RoundTrip(p).proof == p.proof);

    WelcomeMsg w;
    w.sessionId = 0xCAFEBABE;
    w.slot = 2;
    w.rules = std::vector<uint8_t>(kMaxRules, 0x5A);
    w.roster = SampleRoster();
    const WelcomeMsg w2 = RoundTrip(w);
    CHECK_EQ(w2.sessionId, w.sessionId);
    CHECK_EQ(w2.slot, w.slot);
    CHECK(w2.rules == w.rules);
    CHECK_EQ(w2.roster.epoch, 7u);
    CHECK_EQ(w2.roster.members.size(), size_t(3));
    CHECK_EQ(w2.roster.members[0].name, w.roster.members[0].name);
    CHECK_EQ(w2.roster.members[2].slot, uint8_t(3));

    RejectMsg rj;
    rj.reason = Reason::ContentMismatch;
    rj.detail = std::string(kMaxRejectDetail, 'd');
    const RejectMsg rj2 = RoundTrip(rj);
    CHECK_EQ(rj2.reason, Reason::ContentMismatch);
    CHECK_EQ(rj2.detail, rj.detail);
}

TEST(ProtocolRoundTripSession) {
    const RosterMsg r2 = RoundTrip(SampleRoster());
    CHECK_EQ(r2.members.size(), size_t(3));
    CHECK_EQ(r2.members[1].peer, 76561198000000002ull);

    RosterMsg empty;
    CHECK(RoundTrip(empty).members.empty());

    HeartbeatMsg hb;
    hb.nowMs = 0xFFFFFFFFFFFFull;
    hb.lastSeqSeen = 77;
    const HeartbeatMsg hb2 = RoundTrip(hb);
    CHECK_EQ(hb2.nowMs, hb.nowMs);
    CHECK_EQ(hb2.lastSeqSeen, 77u);

    for (uint8_t v = 1; v <= kMaxReason; ++v) {
        LeaveMsg l;
        l.reason = static_cast<Reason>(v);
        CHECK_EQ(RoundTrip(l).reason, l.reason);
    }

    CurrentMapMsg cm;
    cm.mapId = 0x0A0B0C0D;
    CHECK_EQ(RoundTrip(cm).mapId, cm.mapId);
}

TEST(ProtocolRoundTripReplica) {
    ProposalMsg p;
    p.fact.key = FactKey{0x10020000, 1, 0xFFFFFFFF};
    p.fact.value = -123456;
    CHECK(RoundTrip(p).fact == p.fact);

    CommitMsg c;
    c.revision = 0x1234567890ull;
    c.fact.key = FactKey{0, 2, 5};
    c.fact.value = 1;
    const CommitMsg c2 = RoundTrip(c);
    CHECK_EQ(c2.revision, c.revision);
    CHECK(c2.fact == c.fact);

    SnapshotRequestMsg sr;
    sr.scope = 99;
    CHECK_EQ(RoundTrip(sr).scope, 99u);

    SnapshotChunkMsg sc;
    sc.scope = 0x10020000;
    sc.revision = 55;
    sc.index = 3;
    sc.count = 9;
    for (uint32_t i = 0; i < kMaxFactsPerChunk; ++i) {
        Fact f;
        f.key = FactKey{sc.scope, static_cast<uint16_t>(1 + i / 50), i};
        f.value = static_cast<int32_t>(i) - 50;
        sc.facts.push_back(f);
    }
    const SnapshotChunkMsg sc2 = RoundTrip(sc);
    CHECK_EQ(sc2.scope, sc.scope);
    CHECK_EQ(sc2.revision, 55ull);
    CHECK_EQ(sc2.index, uint16_t(3));
    CHECK_EQ(sc2.count, uint16_t(9));
    CHECK_EQ(sc2.facts.size(), kMaxFactsPerChunk);
    bool same = sc2.facts.size() == sc.facts.size();
    for (size_t i = 0; same && i < sc.facts.size(); ++i) same = sc2.facts[i] == sc.facts[i];
    CHECK(same);

    SnapshotChunkMsg emptyChunk;
    emptyChunk.scope = 0;
    CHECK(RoundTrip(emptyChunk).facts.empty());
}

TEST(ProtocolEncodeRefusesBadMessages) {
    HelloMsg h;
    h.playerName = std::string(kMaxPlayerName + 1, 'n');
    CHECK(Encode(0, 1, h).empty());
    h.playerName = "\xC0\xAF";  // invalid UTF-8
    CHECK(Encode(0, 1, h).empty());
    h.playerName = "ok";
    h.modVersion = std::string(kMaxModVersion + 1, 'v');
    CHECK(Encode(0, 1, h).empty());
    h.modVersion = "1";
    CHECK(!Encode(0, 1, h).empty());
    CHECK(Encode(0, 0, h).empty());  // sequence 0 is never valid

    WelcomeMsg w;
    w.sessionId = 1;
    w.slot = 1;
    w.rules = std::vector<uint8_t>(kMaxRules + 1);
    CHECK(Encode(0, 1, w).empty());
    w.rules.clear();
    w.slot = 0;
    CHECK(Encode(0, 1, w).empty());
    w.slot = 4;
    CHECK(Encode(0, 1, w).empty());
    w.slot = 1;
    w.sessionId = 0;
    CHECK(Encode(0, 1, w).empty());
    w.sessionId = 1;
    w.roster = SampleRoster();
    w.roster.members.push_back(RosterMember{5, 2, "x"});
    w.roster.members.push_back(RosterMember{6, 2, "y"});  // 5 members
    CHECK(Encode(0, 1, w).empty());
    w.roster = SampleRoster();
    w.roster.members[1].slot = 0;  // duplicate slot
    CHECK(Encode(0, 1, w).empty());
    w.roster = SampleRoster();
    w.roster.members[1].peer = w.roster.members[0].peer;  // duplicate peer
    CHECK(Encode(0, 1, w).empty());
    w.roster = SampleRoster();
    w.roster.members[1].peer = 0;
    CHECK(Encode(0, 1, w).empty());

    RejectMsg r;
    r.reason = Reason::None;
    CHECK(Encode(0, 1, r).empty());
    r.reason = static_cast<Reason>(kMaxReason + 1);
    CHECK(Encode(0, 1, r).empty());

    CommitMsg c;
    c.revision = 0;
    CHECK(Encode(0, 1, c).empty());

    SnapshotChunkMsg sc;
    sc.count = 0;
    CHECK(Encode(0, 1, sc).empty());
    sc.count = 2;
    sc.index = 2;
    CHECK(Encode(0, 1, sc).empty());
    sc.index = 0;
    sc.facts.resize(kMaxFactsPerChunk + 1);
    CHECK(Encode(0, 1, sc).empty());
    sc.facts.clear();
    Fact a, b;
    a.key = FactKey{0, 1, 2};
    b.key = FactKey{0, 1, 2};
    sc.facts = {a, b};  // duplicate key
    CHECK(Encode(0, 1, sc).empty());
    b.key.id = 1;
    sc.facts = {a, b};  // not increasing
    CHECK(Encode(0, 1, sc).empty());
    b.key = FactKey{7, 1, 3};
    sc.facts = {a, b};  // wrong scope
    CHECK(Encode(0, 1, sc).empty());
}

TEST(ProtocolDecodeErrors) {
    HeartbeatMsg hb;
    const std::vector<uint8_t> good = Encode(5, 9, hb);
    CHECK(Decode(good).ok());

    CHECK_EQ(ErrorOf({}), DecodeError::Truncated);
    CHECK_EQ(Decode(nullptr, 10).error, DecodeError::Truncated);
    CHECK_EQ(ErrorOf(std::vector<uint8_t>(good.begin(), good.begin() + 5)), DecodeError::Truncated);

    std::vector<uint8_t> f = good;
    f[0] = 'X';
    CHECK_EQ(ErrorOf(f), DecodeError::BadMagic);

    // Another version is reported as such before anything else is checked (its layout may differ).
    f = RawFrame(static_cast<uint8_t>(MsgType::Heartbeat), PayloadOf(good), 2);
    const DecodeResult vr = Decode(f);
    CHECK_EQ(vr.error, DecodeError::BadVersion);
    CHECK_EQ(vr.version, uint16_t(2));
    f.resize(6);
    CHECK_EQ(ErrorOf(f), DecodeError::BadVersion);

    f = good;
    f[kHeaderSize] ^= 1;  // payload bit flip
    CHECK_EQ(ErrorOf(f), DecodeError::BadCrc);
    f = good;
    f.back() ^= 0x80;  // CRC bit flip
    CHECK_EQ(ErrorOf(f), DecodeError::BadCrc);

    f = good;
    f.pop_back();  // shorter than declared
    CHECK_EQ(ErrorOf(f), DecodeError::Truncated);
    f = std::vector<uint8_t>(good.begin(), good.begin() + kHeaderSize + 2);
    CHECK_EQ(ErrorOf(f), DecodeError::Truncated);
    f = good;
    f.push_back(0);  // a byte after the CRC
    CHECK_EQ(ErrorOf(f), DecodeError::TooLong);
    f = std::vector<uint8_t>(Transport::kMaxDatagram + 1, 0);
    f[0] = 'K'; f[1] = 'D'; f[2] = 'R'; f[3] = 'D'; f[4] = 1; f[5] = 0;
    CHECK_EQ(ErrorOf(f), DecodeError::TooLong);
    // Declared payload length larger than the datagram.
    f = good;
    f[kHeaderSize - 2] = 0xFF;
    f[kHeaderSize - 1] = 0x03;
    CHECK_EQ(ErrorOf(f), DecodeError::Truncated);

    CHECK_EQ(ErrorOf(RawFrame(0, {})), DecodeError::UnknownType);
    CHECK_EQ(ErrorOf(RawFrame(14, {})), DecodeError::UnknownType);
    CHECK_EQ(ErrorOf(RawFrame(255, {})), DecodeError::UnknownType);

    const uint8_t hbType = static_cast<uint8_t>(MsgType::Heartbeat);
    CHECK(Decode(RawFrame(hbType, PayloadOf(good))).ok());
    CHECK_EQ(ErrorOf(RawFrame(hbType, PayloadOf(good), kProtocolVersion, 1)), DecodeError::BadField);  // flags
    CHECK_EQ(ErrorOf(RawFrame(hbType, PayloadOf(good), kProtocolVersion, 0, 0, 0)), DecodeError::BadField);  // seq 0
    std::vector<uint8_t> payload = PayloadOf(good);
    payload.push_back(0);  // trailing payload byte
    CHECK_EQ(ErrorOf(RawFrame(hbType, payload)), DecodeError::BadField);
    payload.resize(5);  // short payload
    CHECK_EQ(ErrorOf(RawFrame(hbType, payload)), DecodeError::BadField);
}

TEST(ProtocolDecodeBadFields) {
    // Reject / Leave reason out of range.
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Leave), {0})), DecodeError::BadField);
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Leave), {static_cast<uint8_t>(kMaxReason + 1)})),
             DecodeError::BadField);
    CHECK(Decode(RawFrame(static_cast<uint8_t>(MsgType::Leave), {kMaxReason})).ok());
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Reject), {0, 0})), DecodeError::BadField);

    // Welcome with a rules hash that doesn't match the rules.
    WelcomeMsg w;
    w.sessionId = 3;
    w.slot = 1;
    w.rules = {1, 2, 3};
    std::vector<uint8_t> f = Encode(0, 1, w);
    CHECK(!f.empty());
    f[kHeaderSize + 4 + 1 + 2] ^= 0xFF;  // first rules byte
    FixCrc(f);
    CHECK_EQ(ErrorOf(f), DecodeError::BadField);

    // Welcome with rules longer than allowed (hand-built: Encode refuses).
    ByteWriter pw;
    pw.U32(3);
    pw.U8(1);
    pw.Blob(std::vector<uint8_t>(kMaxRules + 1), 65535);
    pw.Fixed(Sha256::Of(std::vector<uint8_t>(kMaxRules + 1).data(), kMaxRules + 1));
    pw.U32(0);
    pw.U8(0);
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Welcome), pw.data())), DecodeError::BadField);

    // Roster with 5 members.
    ByteWriter rw;
    rw.U32(1);
    rw.U8(5);
    for (uint8_t i = 0; i < 5; ++i) {
        rw.U64(100u + i);
        rw.U8(i);
        rw.String("", 64);
    }
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Roster), rw.data())), DecodeError::BadField);

    // Hello with a name over the limit and with invalid UTF-8.
    ByteWriter hw;
    hw.String("1", 32);
    hw.U32(1);
    hw.Fixed(Digest{});
    hw.String(std::string(kMaxPlayerName + 1, 'a'), 255);
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Hello), hw.data())), DecodeError::BadField);
    ByteWriter hw2;
    hw2.String("1", 32);
    hw2.U32(1);
    hw2.Fixed(Digest{});
    hw2.String("\xFF\xFE", 255);
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Hello), hw2.data())), DecodeError::BadField);

    // Snapshot chunk: index >= count, count 0, too many facts, duplicate keys.
    auto chunk = [](uint16_t index, uint16_t count, uint16_t n, bool dup) {
        ByteWriter cw;
        cw.U32(1);
        cw.U64(1);
        cw.U16(index);
        cw.U16(count);
        cw.U16(n);
        for (uint16_t i = 0; i < n; ++i) {
            cw.U16(1);
            cw.U32(dup ? 0u : i);
            cw.I32(0);
        }
        return RawFrame(static_cast<uint8_t>(MsgType::SnapshotChunk), cw.data());
    };
    CHECK(Decode(chunk(0, 1, 3, false)).ok());
    CHECK_EQ(ErrorOf(chunk(1, 1, 0, false)), DecodeError::BadField);
    CHECK_EQ(ErrorOf(chunk(0, 0, 0, false)), DecodeError::BadField);
    CHECK_EQ(ErrorOf(chunk(0, static_cast<uint16_t>(kMaxSnapshotChunks + 1), 0, false)), DecodeError::BadField);
    CHECK_EQ(ErrorOf(chunk(0, 1, static_cast<uint16_t>(kMaxFactsPerChunk + 1), false)), DecodeError::BadField);
    CHECK_EQ(ErrorOf(chunk(0, 1, 2, true)), DecodeError::BadField);

    // Commit revision 0.
    ByteWriter cw;
    cw.U64(0);
    cw.U32(0);
    cw.U16(1);
    cw.U32(1);
    cw.I32(1);
    CHECK_EQ(ErrorOf(RawFrame(static_cast<uint8_t>(MsgType::Commit), cw.data())), DecodeError::BadField);

    // Every fixed-size message with one byte missing / one byte extra.
    const MsgType fixedTypes[] = {MsgType::Challenge, MsgType::Proof, MsgType::Heartbeat, MsgType::CurrentMap,
                                  MsgType::Proposal, MsgType::SnapshotRequest};
    const size_t sizes[] = {32, 32, 12, 4, 14, 4};
    for (size_t i = 0; i < 6; ++i) {
        const uint8_t t = static_cast<uint8_t>(fixedTypes[i]);
        CHECK(Decode(RawFrame(t, std::vector<uint8_t>(sizes[i], 1))).ok());
        CHECK_EQ(ErrorOf(RawFrame(t, std::vector<uint8_t>(sizes[i] - 1, 1))), DecodeError::BadField);
        CHECK_EQ(ErrorOf(RawFrame(t, std::vector<uint8_t>(sizes[i] + 1, 1))), DecodeError::BadField);
    }
}

TEST(ProtocolProofAndCompare) {
    Nonce n{};
    n[0] = 1;
    const Digest a = ComputeProof(n, "secret");
    CHECK(ConstantTimeEqual(a, ComputeProof(n, "secret")));
    CHECK(!ConstantTimeEqual(a, ComputeProof(n, "Secret")));
    CHECK(!ConstantTimeEqual(a, ComputeProof(n, "")));
    Nonce m = n;
    m[31] = 9;
    CHECK(!ConstantTimeEqual(a, ComputeProof(m, "secret")));
    // Pinned so a change to the proof construction can't slip by: it would split old and new peers silently.
    Sha256 s;
    s.Update("kindred-proof-v1");
    s.Update(n.data(), n.size());
    s.Update("secret");
    CHECK(s.Final() == a);
    CHECK(std::string(ToString(Reason::BadPassword)).size() > 0);
    CHECK(std::string(ToString(DecodeError::BadCrc)).size() > 0);
    CHECK(std::string(ToString(MsgType::SnapshotChunk)) == "SnapshotChunk");
}
