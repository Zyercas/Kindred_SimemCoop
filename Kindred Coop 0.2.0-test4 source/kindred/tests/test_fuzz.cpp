// Seeded fuzzing: random and mutated frames into the decoder, the host and the guest. Nothing may crash, state
// must stay bounded, and no fuzzing peer may ever be accepted.
#include <string>
#include <vector>

#include "check.h"
#include "core/bytes.h"
#include "core/protocol.h"
#include "core/replica.h"
#include "core/session.h"
#include "fake_transport.h"
#include "session_harness.h"

using namespace kindred::core;
using kt::BaseConfig;
using kt::kHostId;
using kt::Sim;

namespace {

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    uint64_t Next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint32_t Below(uint32_t n) { return n ? static_cast<uint32_t>(Next() % n) : 0; }
    uint8_t Byte() { return static_cast<uint8_t>(Next()); }
};

std::string RandomString(Rng& r, size_t maxLen) {
    std::string s;
    const size_t n = r.Below(static_cast<uint32_t>(maxLen + 1));
    for (size_t i = 0; i < n; ++i) s.push_back(static_cast<char>('a' + r.Below(26)));
    return s;
}

Fact RandomFact(Rng& r) {
    Fact f;
    f.key.scope = r.Below(3) == 0 ? 0 : r.Below(5);
    f.key.domain = static_cast<uint16_t>(r.Below(4));
    f.key.id = r.Below(50);
    f.value = static_cast<int32_t>(r.Next());
    return f;
}

// A structurally valid message of a random type (with plausible, sometimes matching, fields).
Message RandomMessage(Rng& r) {
    switch (r.Below(13)) {
        case 0: {
            HelloMsg m;
            m.modVersion = RandomString(r, kMaxModVersion);
            m.gameBuild = r.Below(2) ? 0x103 : r.Below(1000);
            if (r.Below(2)) m.contentFingerprint.fill(0x5F);  // the right content, but no password
            else for (auto& b : m.contentFingerprint) b = r.Byte();
            m.playerName = RandomString(r, kMaxPlayerName);
            return m;
        }
        case 1: {
            ChallengeMsg m;
            for (auto& b : m.nonce) b = r.Byte();
            return m;
        }
        case 2: {
            ProofMsg m;
            for (auto& b : m.proof) b = r.Byte();
            return m;
        }
        case 3: {
            WelcomeMsg m;
            m.sessionId = 1 + r.Below(5);
            m.slot = static_cast<uint8_t>(1 + r.Below(3));
            m.rules.resize(r.Below(64));
            m.roster.epoch = r.Below(10);
            return m;
        }
        case 4: {
            RejectMsg m;
            m.reason = static_cast<Reason>(1 + r.Below(kMaxReason));
            m.detail = RandomString(r, kMaxRejectDetail);
            return m;
        }
        case 5: {
            RosterMsg m;
            m.epoch = r.Below(100);
            const uint32_t n = r.Below(5);
            for (uint32_t i = 0; i < n; ++i) m.members.push_back(RosterMember{100 + i, static_cast<uint8_t>(i), "p"});
            return m;
        }
        case 6: {
            HeartbeatMsg m;
            m.nowMs = r.Next();
            m.lastSeqSeen = static_cast<uint32_t>(r.Next());
            return m;
        }
        case 7: {
            LeaveMsg m;
            m.reason = static_cast<Reason>(1 + r.Below(kMaxReason));
            return m;
        }
        case 8: {
            CurrentMapMsg m;
            m.mapId = r.Below(5);
            return m;
        }
        case 9: {
            ProposalMsg m;
            m.fact = RandomFact(r);
            return m;
        }
        case 10: {
            CommitMsg m;
            m.revision = 1 + r.Below(20);
            m.fact = RandomFact(r);
            return m;
        }
        case 11: {
            SnapshotRequestMsg m;
            m.scope = r.Below(5);
            return m;
        }
        default: {
            SnapshotChunkMsg m;
            m.scope = r.Below(5);
            m.revision = r.Below(20);
            m.count = static_cast<uint16_t>(1 + r.Below(3));
            m.index = static_cast<uint16_t>(r.Below(m.count));
            const uint32_t n = r.Below(20);
            for (uint32_t i = 0; i < n; ++i) {
                Fact f;
                f.key = FactKey{m.scope, 1, i * 3 + r.Below(3)};
                f.value = static_cast<int32_t>(r.Next());
                m.facts.push_back(f);
            }
            return m;
        }
    }
}

// What a host sends an active guest, biased so the replica paths get exercised (in-order commits, whole
// single-chunk snapshots) rather than dying on the first Reject.
Message RandomHostMessage(Rng& r, uint64_t& revision) {
    const uint32_t k = r.Below(20);
    if (k < 8) {
        CommitMsg m;
        m.revision = r.Below(5) == 0 ? 1 + r.Below(30) : ++revision;
        m.fact = RandomFact(r);
        if (r.Below(2)) m.fact.key.scope = 0;
        return m;
    }
    if (k < 12) {
        SnapshotChunkMsg m;
        m.scope = r.Below(2) ? 0 : r.Below(5);
        m.revision = revision;
        m.count = r.Below(4) == 0 ? static_cast<uint16_t>(1 + r.Below(3)) : 1;
        m.index = static_cast<uint16_t>(r.Below(m.count));
        const uint32_t n = r.Below(20);
        for (uint32_t i = 0; i < n; ++i) {
            Fact f;
            f.key = FactKey{m.scope, 1, i * 3 + r.Below(3)};
            f.value = static_cast<int32_t>(r.Next());
            m.facts.push_back(f);
        }
        return m;
    }
    if (k < 15) {
        HeartbeatMsg m;
        return m;
    }
    if (k < 17) {
        RosterMsg m;
        m.epoch = r.Below(50);
        m.members.push_back(RosterMember{kHostId, 0, "h"});
        return m;
    }
    return RandomMessage(r);
}

void FixCrc(std::vector<uint8_t>& f) {
    if (f.size() < 4) return;
    const uint32_t crc = Crc32(f.data(), f.size() - 4);
    for (int i = 0; i < 4; ++i) f[f.size() - 4 + static_cast<size_t>(i)] = static_cast<uint8_t>(crc >> (8 * i));
}

std::vector<uint8_t> Mutate(Rng& r, std::vector<uint8_t> f) {
    const uint32_t kind = r.Below(6);
    if (kind == 0 && !f.empty()) {
        f[r.Below(static_cast<uint32_t>(f.size()))] ^= static_cast<uint8_t>(1u << r.Below(8));
    } else if (kind == 1) {
        f.resize(r.Below(static_cast<uint32_t>(f.size() + 1)));
    } else if (kind == 2) {
        const uint32_t n = 1 + r.Below(40);
        for (uint32_t i = 0; i < n; ++i) f.push_back(r.Byte());
    } else if (kind == 3 && f.size() > kHeaderSize) {
        // Corrupt the payload but keep the CRC valid, so the payload checks are what has to catch it.
        const uint32_t n = 1 + r.Below(4);
        for (uint32_t i = 0; i < n; ++i)
            f[kHeaderSize + r.Below(static_cast<uint32_t>(f.size() - kHeaderSize))] = r.Byte();
        FixCrc(f);
    } else if (kind == 4 && f.size() >= kHeaderSize) {
        // Lie about the payload length (CRC fixed).
        f[kHeaderSize - 2] = r.Byte();
        f[kHeaderSize - 1] = static_cast<uint8_t>(r.Below(5));
        FixCrc(f);
    } else {
        for (auto& b : f)
            if (r.Below(20) == 0) b = r.Byte();
    }
    return f;
}

}  // namespace

TEST(FuzzDecoderNeverCrashesAndIsCanonical) {
    Rng r(0xF00D);
    size_t decoded = 0;
    for (int i = 0; i < 40000; ++i) {
        std::vector<uint8_t> bytes;
        const uint32_t mode = r.Below(3);
        if (mode == 0) {
            bytes.resize(r.Below(1200));
            for (auto& b : bytes) b = r.Byte();
        } else {
            const std::vector<uint8_t> valid = Encode(r.Below(3), 1 + r.Below(100), RandomMessage(r));
            bytes = mode == 1 ? valid : Mutate(r, valid);
        }
        const DecodeResult d = Decode(bytes);
        if (!d.ok()) continue;
        ++decoded;
        // Whatever decodes re-encodes to exactly the same bytes: one encoding per message, nothing hidden.
        CHECK(Encode(d.frame.sessionId, d.frame.seq, d.frame.message) == bytes);
    }
    CHECK(decoded > 1000);
}

TEST(FuzzHostSession) {
    Sim sim;
    sim.host->Start(sim.now);
    sim.AddGuest(1);
    sim.AddGuest(2);
    sim.Join(0);
    sim.Join(1);
    sim.net.record = true;
    sim.Run(3000);  // collect real traffic to mutate
    std::vector<std::vector<uint8_t>> corpus;
    for (PeerId id : {PeerId(1), PeerId(2)})
        for (const auto& kv : sim.net.Get(id)->log) corpus.push_back(kv.second);
    sim.net.record = false;
    CHECK(!corpus.empty());

    Rng r(0xBADC0DE);
    for (PeerId p = 50; p < 80; ++p) sim.net.Add(p);
    const size_t acceptedBefore = Sim::Count(sim.hostEvents, EventType::PeerAccepted);
    for (int round = 0; round < 400; ++round) {
        const uint32_t n = 1 + r.Below(30);
        for (uint32_t i = 0; i < n; ++i) {
            // Mostly strangers; sometimes spoofing as a member (that can get the member dropped, which is fine).
            const PeerId from = r.Below(10) == 0 ? PeerId(1 + r.Below(2)) : PeerId(50 + r.Below(30));
            std::vector<uint8_t> bytes;
            switch (r.Below(4)) {
                case 0:
                    bytes.resize(r.Below(1200));
                    for (auto& b : bytes) b = r.Byte();
                    break;
                case 1:
                    bytes = Mutate(r, corpus[r.Below(static_cast<uint32_t>(corpus.size()))]);
                    break;
                default:
                    bytes = Encode(r.Below(2) ? 0 : sim.host->sessionId(), 1 + r.Below(5), RandomMessage(r));
                    break;
            }
            sim.net.Inject(from, kHostId, bytes);
        }
        if (r.Below(4) == 0) {
            // A plausible stranger: right build and content, but guessing the password.
            const PeerId from = 50 + r.Below(30);
            HelloMsg h;
            h.gameBuild = 0x103;
            h.contentFingerprint.fill(0x5F);
            sim.net.Inject(from, kHostId, Encode(0, 1, h));
            ProofMsg p;
            for (auto& b : p.proof) b = r.Byte();
            sim.net.Inject(from, kHostId, Encode(0, 2, p));
        }
        if (r.Below(20) == 0) sim.host->OnLobbyMemberJoined(50 + r.Below(30), sim.now);
        if (r.Below(20) == 0) sim.host->OnLobbyMemberLeft(50 + r.Below(30));
        sim.Run(16 * (1 + r.Below(40)));
        CHECK(sim.host->PendingCount() <= sim.host->config().maxPending);
        CHECK(sim.host->MemberCount() <= 3);
        CHECK(sim.host->PendingEvents() == 0);  // drained every frame
    }
    // No stranger got in; anything accepted later is a real guest re-joining.
    size_t strangers = 0;
    for (size_t i = acceptedBefore; i < sim.hostEvents.size(); ++i)
        if (sim.hostEvents[i].type == EventType::PeerAccepted && sim.hostEvents[i].peer >= 50) ++strangers;
    CHECK_EQ(strangers, size_t(0));
    CHECK(sim.host->stats().droppedEvents == 0);
    // The fuzz reached deep: strangers got as far as the password check, and bad frames were counted.
    size_t badPassword = 0;
    for (const Event& e : sim.hostEvents) badPassword += (e.type == EventType::PeerRejected && e.reason == Reason::BadPassword);
    CHECK(badPassword > 0);
    CHECK(sim.host->stats().badFrames > 0);
    // The host still works afterwards.
    sim.Run(3000);
    sim.AddGuest(9);
    sim.Join(sim.guests.size() - 1);
    CHECK(sim.guest(sim.guests.size() - 1).active() || sim.host->MemberCount() == 3);
}

TEST(FuzzGuestSession) {
    // The "host" is the fuzzer: the guest must never crash, never grow without bound, and end cleanly.
    Rng r(0xC0FFEE);
    size_t applied = 0, synced = 0, ended = 0;
    for (int trial = 0; trial < 60; ++trial) {
        kt::FakeNetwork net;
        net.Add(kHostId);
        net.Add(77);
        GuestSession g(net.Add(1), BaseConfig(1, "G"));
        uint64_t now = 1000;
        g.Join(kHostId, now);
        uint32_t seq = 0;
        uint64_t revision = 0;
        // Sometimes walk it to Active with a real handshake first, so the active-state handlers get fuzzed too.
        if (trial % 2 == 0) {
            ChallengeMsg c;
            net.Inject(kHostId, 1, Encode(0, ++seq, c));
            WelcomeMsg w;
            w.sessionId = 1234;
            w.slot = 1;
            net.Inject(kHostId, 1, Encode(0, ++seq, w));
            g.Update(now);
            CHECK(g.active());
            g.SetCurrentMap(1 + r.Below(4), now);
        }
        Event e;
        for (int round = 0; round < 200 && g.state() != GuestSession::State::Ended; ++round) {
            const uint32_t n = 1 + r.Below(10);
            for (uint32_t i = 0; i < n; ++i) {
                const PeerId from = r.Below(8) == 0 ? PeerId(77) : kHostId;
                std::vector<uint8_t> bytes;
                if (r.Below(3) == 0) {
                    bytes.resize(r.Below(1200));
                    for (auto& b : bytes) b = r.Byte();
                } else {
                    // Mostly well-sequenced, so frames get past the link checks into the handlers.
                    const uint32_t s = r.Below(4) == 0 ? r.Below(100) + 1 : ++seq;
                    bytes = Encode(g.active() ? 1234 : 0, s,
                                   g.active() ? RandomHostMessage(r, revision) : RandomMessage(r));
                    if (r.Below(4) == 0) bytes = Mutate(r, bytes);
                }
                net.Inject(from, 1, bytes);
            }
            now += 16 * (1 + r.Below(100));
            g.Update(now);
            while (g.PopEvent(e)) {
                applied += e.type == EventType::FactApplied;
                synced += e.type == EventType::ScopeSynced;
            }
            CHECK(g.replica().Facts(0).size() <= kMaxFactsPerScope);
        }
        CHECK(g.PendingEvents() == 0);
        ended += g.state() == GuestSession::State::Ended;
    }
    // Coverage: the active-state handlers ran, and hostile hosts got the guest to leave.
    CHECK(applied + synced > 0);
    CHECK(ended > 0);
}

TEST(FuzzReplicaGuestBounded) {
    Rng r(0xABCD);
    ReplicaLimits lim;
    lim.maxFactsPerScope = 300;
    ReplicaGuest g(lim, 100);
    g.Begin(0);
    for (int i = 0; i < 20000; ++i) {
        if (r.Below(50) == 0) g.SetMap(r.Below(4), static_cast<uint64_t>(i));
        const Message m = RandomMessage(r);
        if (const CommitMsg* c = std::get_if<CommitMsg>(&m)) g.OnCommit(*c, static_cast<uint64_t>(i));
        if (const SnapshotChunkMsg* s = std::get_if<SnapshotChunkMsg>(&m)) g.OnChunk(*s, static_cast<uint64_t>(i));
        g.DueRequests(static_cast<uint64_t>(i));
        CHECK(g.Facts(0).size() <= lim.maxFactsPerScope);
        if (g.Map()) CHECK(g.Facts(g.Map()).size() <= lim.maxFactsPerScope);
    }
}
