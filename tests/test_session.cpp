// Multi-peer session simulations over the fake transport: handshake outcomes, liveness, leave/kick, hostile
// frames, and world facts through the session (scoping, snapshots, convergence).
#include <map>
#include <string>
#include <vector>

#include "check.h"
#include "core/bytes.h"
#include "core/protocol.h"
#include "core/session.h"
#include "fake_transport.h"
#include "session_harness.h"

using namespace kindred::core;
using kt::BaseConfig;
using kt::kHostId;
using kt::Sim;

namespace {

Fact F(uint32_t scope, uint16_t domain, uint32_t id, int32_t value) {
    Fact f;
    f.key = FactKey{scope, domain, id};
    f.value = value;
    return f;
}

bool SameFacts(const std::vector<Fact>& a, const std::vector<Fact>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

std::vector<uint8_t> RawFrame(uint8_t type, const std::vector<uint8_t>& payload, uint16_t version, uint32_t sid,
                              uint32_t seq) {
    ByteWriter w;
    const uint8_t magic[4] = {'K', 'D', 'R', 'D'};
    w.Bytes(magic, 4);
    w.U16(version);
    w.U8(type);
    w.U8(0);
    w.U32(sid);
    w.U32(seq);
    w.U16(static_cast<uint16_t>(payload.size()));
    w.Bytes(payload.data(), payload.size());
    w.U32(Crc32(w.data().data(), w.size()));
    return w.Take();
}

}  // namespace

TEST(SessionHappyPathThreeGuests) {
    Sim sim;
    CHECK(sim.host->Start(sim.now));
    CHECK(sim.host->sessionId() != 0);
    for (PeerId id = 1; id <= 3; ++id) sim.AddGuest(id);
    for (size_t i = 0; i < 3; ++i) CHECK(sim.Join(i));

    CHECK_EQ(sim.host->MemberCount(), size_t(3));
    CHECK_EQ(sim.host->PendingCount(), size_t(0));
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted), size_t(3));
    std::vector<int> slotSeen(4, 0);
    for (size_t i = 0; i < 3; ++i) {
        GuestSession& g = sim.guest(i);
        CHECK(g.active());
        CHECK_EQ(g.sessionId(), sim.host->sessionId());
        CHECK(g.rules() == (std::vector<uint8_t>{1, 2, 3, 4}));
        const Event* w = Sim::Find(sim.guests[i].events, EventType::Welcomed);
        CHECK(w != nullptr);
        if (w) {
            CHECK(w->rules == g.rules());
            CHECK_EQ(w->slot, g.slot());
        }
        CHECK(g.slot() >= 1 && g.slot() <= 3);
        if (g.slot() >= 1 && g.slot() <= 3) slotSeen[g.slot()]++;
        // Everyone converges on the host's roster.
        CHECK_EQ(g.roster().epoch, sim.host->roster().epoch);
        CHECK_EQ(g.roster().members.size(), size_t(4));
        // The global scope snapshot arrived right after Welcome.
        CHECK(g.replica().Synced(0));
    }
    CHECK(slotSeen[1] == 1 && slotSeen[2] == 1 && slotSeen[3] == 1);
    const Event* acc = Sim::Find(sim.hostEvents, EventType::PeerAccepted, 2);
    CHECK(acc && acc->detail == "Guest2");

    // A minute of play: heartbeats keep everyone in.
    sim.Run(60000, 50);
    CHECK_EQ(sim.host->MemberCount(), size_t(3));
    for (size_t i = 0; i < 3; ++i) CHECK(sim.guest(i).active());
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerLeft), size_t(0));
    CHECK_EQ(sim.host->stats().badFrames, 0ull);
    for (size_t i = 0; i < 3; ++i) CHECK_EQ(sim.guest(i).stats().badFrames, 0ull);
}

TEST(SessionFourthGuestIsRefused) {
    Sim sim;
    sim.host->Start(sim.now);
    for (PeerId id = 1; id <= 4; ++id) sim.AddGuest(id);
    for (size_t i = 0; i < 4; ++i) sim.Join(i);
    CHECK_EQ(sim.host->MemberCount(), size_t(3));
    CHECK(sim.guest(3).state() == GuestSession::State::Ended);
    const Event* r = Sim::Find(sim.guests[3].events, EventType::Rejected);
    CHECK(r && r->reason == Reason::SessionFull);
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted, 4), size_t(0));
    const Event* hr = Sim::Find(sim.hostEvents, EventType::PeerRejected, 4);
    CHECK(hr && hr->reason == Reason::SessionFull);
    CHECK(sim.net.Get(kHostId)->Closes(4) >= 1);

    // maxGuests 1
    SessionConfig hc = BaseConfig(kHostId, "Host");
    hc.maxGuests = 1;
    Sim one(hc);
    one.host->Start(one.now);
    one.AddGuest(1);
    one.AddGuest(2);
    one.Join(0);
    one.Join(1);
    CHECK(one.guest(0).active());
    const Event* r2 = Sim::Find(one.guests[1].events, EventType::Rejected);
    CHECK(r2 && r2->reason == Reason::SessionFull);
}

TEST(SessionConcurrentHandshakesRespectCapacity) {
    // Four guests say Hello in the same frame: only three may finish.
    Sim sim;
    sim.host->Start(sim.now);
    for (PeerId id = 1; id <= 4; ++id) sim.AddGuest(id);
    for (size_t i = 0; i < 4; ++i) sim.guest(i).Join(kHostId, sim.now);
    sim.Run(500);
    CHECK_EQ(sim.host->MemberCount(), size_t(3));
    size_t active = 0, full = 0;
    for (size_t i = 0; i < 4; ++i) {
        active += sim.guest(i).active() ? 1 : 0;
        const Event* r = Sim::Find(sim.guests[i].events, EventType::Rejected);
        full += (r && r->reason == Reason::SessionFull) ? 1 : 0;
    }
    CHECK_EQ(active, size_t(3));
    CHECK_EQ(full, size_t(1));
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted), size_t(3));
}

TEST(SessionWrongPassword) {
    Sim sim;
    sim.host->Start(sim.now);
    SessionConfig gc = BaseConfig(1, "G");
    gc.password = "praise the moon";
    sim.AddGuest(1, gc);
    sim.Join(0);
    const Event* r = Sim::Find(sim.guests[0].events, EventType::Rejected);
    CHECK(r && r->reason == Reason::BadPassword);
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted), size_t(0));
    CHECK_EQ(sim.host->MemberCount(), size_t(0));
    CHECK_EQ(sim.host->PendingCount(), size_t(0));

    // Empty password on both sides works.
    SessionConfig hc = BaseConfig(kHostId, "H");
    hc.password.clear();
    Sim open(hc);
    open.host->Start(open.now);
    SessionConfig gc2 = BaseConfig(1, "G");
    gc2.password.clear();
    open.AddGuest(1, gc2);
    open.Join(0);
    CHECK(open.guest(0).active());
}

TEST(SessionContentAndBuildMismatch) {
    Sim sim;
    sim.host->Start(sim.now);
    SessionConfig content = BaseConfig(1, "G");
    content.contentFingerprint[7] ^= 1;  // e.g. a different Seeker of Fire version
    SessionConfig build = BaseConfig(2, "G");
    build.gameBuild = 0x102;
    sim.AddGuest(1, content);
    sim.AddGuest(2, build);
    sim.Join(0);
    sim.Join(1);
    const Event* r1 = Sim::Find(sim.guests[0].events, EventType::Rejected);
    const Event* r2 = Sim::Find(sim.guests[1].events, EventType::Rejected);
    CHECK(r1 && r1->reason == Reason::ContentMismatch);
    CHECK(r2 && r2->reason == Reason::BuildMismatch);
    CHECK(r1 && !r1->detail.empty());
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted), size_t(0));
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerRejected), size_t(2));
}

TEST(SessionVersionMismatch) {
    // Host side: a Hello from a future protocol version.
    Sim sim;
    sim.host->Start(sim.now);
    sim.net.Add(9);
    sim.net.Inject(9, kHostId, RawFrame(static_cast<uint8_t>(MsgType::Hello), {1, 2, 3}, 2, 0, 1));
    sim.Run(50);
    const Event* r = Sim::Find(sim.hostEvents, EventType::PeerRejected, 9);
    CHECK(r && r->reason == Reason::VersionMismatch);
    CHECK_EQ(sim.host->PendingCount(), size_t(0));
    // It got a Reject back (in our version; a newer build can still read the reason from its header + payload).
    std::vector<Datagram> got;
    sim.net.Get(9)->Receive(got, 10);
    CHECK_EQ(got.size(), size_t(1));
    if (!got.empty()) {
        const DecodeResult d = Decode(got[0].bytes);
        CHECK(d.ok() && std::holds_alternative<RejectMsg>(d.frame.message));
        if (d.ok()) CHECK(std::get<RejectMsg>(d.frame.message).reason == Reason::VersionMismatch);
    }
    // Cooldown: a burst from the same peer doesn't produce a burst of events.
    for (int i = 0; i < 20; ++i)
        sim.net.Inject(9, kHostId, RawFrame(static_cast<uint8_t>(MsgType::Hello), {1}, 2, 0, 1));
    sim.Run(50);
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerRejected, 9), size_t(1));

    // Guest side: the host answers in another version.
    kt::FakeNetwork net;
    net.Add(kHostId);
    GuestSession g(net.Add(1), BaseConfig(1, "G"));
    CHECK(g.Join(kHostId, 0));
    net.Inject(kHostId, 1, RawFrame(static_cast<uint8_t>(MsgType::Challenge), std::vector<uint8_t>(32), 3, 0, 1));
    g.Update(10);
    Event e;
    CHECK(g.PopEvent(e));
    CHECK(e.type == EventType::Rejected && e.reason == Reason::VersionMismatch);
    CHECK(g.state() == GuestSession::State::Ended);
}

TEST(SessionHandshakeTimeouts) {
    // Guest: the host never answers.
    kt::FakeNetwork net;
    net.Add(kHostId);
    GuestSession g(net.Add(1), BaseConfig(1, "G"));
    CHECK(g.Join(kHostId, 0));
    CHECK(!g.Join(kHostId, 0));  // already joining
    g.Update(9999);
    CHECK(g.state() == GuestSession::State::AwaitChallenge);
    g.Update(10000);
    Event e;
    CHECK(g.PopEvent(e));
    CHECK(e.type == EventType::Rejected && e.reason == Reason::Timeout);
    CHECK(g.state() == GuestSession::State::Ended);
    // It said goodbye so the host can clean up.
    std::vector<Datagram> got;
    net.Get(kHostId)->Receive(got, 10);
    CHECK_EQ(got.size(), size_t(2));  // Hello, Leave
    if (got.size() == 2) {
        const DecodeResult d = Decode(got[1].bytes);
        CHECK(d.ok() && std::holds_alternative<LeaveMsg>(d.frame.message));
    }

    // Host: a lobby member that never says Hello, and one that stops after Hello.
    Sim sim;
    sim.host->Start(sim.now);
    sim.net.Add(5);
    sim.host->OnLobbyMemberJoined(5, sim.now);
    CHECK_EQ(sim.host->PendingCount(), size_t(1));
    SessionConfig gc = BaseConfig(6, "G");
    sim.AddGuest(6, gc);
    sim.guest(0).Join(kHostId, sim.now);
    sim.net.SetLink(6, kHostId, false);  // the Hello already went through; nothing more does
    sim.Run(500);
    CHECK_EQ(sim.host->PendingCount(), size_t(2));
    sim.Run(10000, 100);
    CHECK_EQ(sim.host->PendingCount(), size_t(0));
    const Event* r5 = Sim::Find(sim.hostEvents, EventType::PeerRejected, 5);
    const Event* r6 = Sim::Find(sim.hostEvents, EventType::PeerRejected, 6);
    CHECK(r5 && r5->reason == Reason::Timeout);
    CHECK(r6 && r6->reason == Reason::Timeout);
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted), size_t(0));
}

TEST(SessionHostLossAndGuestLoss) {
    Sim sim;
    sim.host->Start(sim.now);
    sim.AddGuest(1);
    sim.AddGuest(2);
    sim.Join(0);
    sim.Join(1);
    // Guest 2's process vanishes: the host notices after peerTimeoutMs, guest 1 sees the roster shrink.
    sim.net.SetLink(2, kHostId, false);
    sim.Run(9000, 100);
    CHECK(sim.host->IsMember(2));
    sim.Run(1500, 100);
    CHECK(!sim.host->IsMember(2));
    const Event* left = Sim::Find(sim.hostEvents, EventType::PeerLeft, 2);
    CHECK(left && left->reason == Reason::Timeout);
    CHECK_EQ(sim.guest(0).roster().members.size(), size_t(2));
    const Event* lost2 = Sim::Find(sim.guests[1].events, EventType::HostLost);
    CHECK(lost2 && lost2->reason == Reason::Timeout);

    // Now the host vanishes.
    sim.net.Disconnect(kHostId);
    sim.Run(11000, 100);
    const Event* lost = Sim::Find(sim.guests[0].events, EventType::HostLost);
    CHECK(lost && lost->reason == Reason::Timeout);
    CHECK(sim.guest(0).state() == GuestSession::State::Ended);
}

TEST(SessionLeaveKickStop) {
    Sim sim;
    sim.host->Start(sim.now);
    for (PeerId id = 1; id <= 3; ++id) sim.AddGuest(id);
    for (size_t i = 0; i < 3; ++i) sim.Join(i);
    const uint32_t epoch = sim.host->roster().epoch;

    sim.guest(0).Leave();
    sim.Run(100);
    const Event* left = Sim::Find(sim.hostEvents, EventType::PeerLeft, 1);
    CHECK(left && left->reason == Reason::Quit);
    CHECK_EQ(sim.host->MemberCount(), size_t(2));
    CHECK(sim.host->roster().epoch > epoch);
    CHECK_EQ(sim.guest(1).roster().members.size(), size_t(3));
    CHECK_EQ(sim.guest(1).roster().epoch, sim.host->roster().epoch);

    CHECK(sim.host->Kick(2));
    CHECK(!sim.host->Kick(2));
    CHECK(!sim.host->Kick(77));
    sim.Run(100);
    const Event* kicked = Sim::Find(sim.guests[1].events, EventType::Rejected);
    CHECK(kicked && kicked->reason == Reason::Kicked);
    const Event* hk = Sim::Find(sim.hostEvents, EventType::PeerLeft, 2);
    CHECK(hk && hk->reason == Reason::Kicked);
    // A kicked guest can't come straight back (cooldown), but can later.
    sim.guests[1].events.clear();
    sim.guest(1).Join(kHostId, sim.now);
    sim.Run(500);
    CHECK(!sim.guest(1).active());
    sim.Run(11000, 100);  // its join times out
    sim.Join(1);
    CHECK(sim.guest(1).active());

    // Slot reuse: the leaver's slot is free again.
    sim.guests[0].events.clear();
    sim.Join(0);
    CHECK(sim.guest(0).active());
    CHECK_EQ(sim.host->MemberCount(), size_t(3));

    sim.host->Stop();
    CHECK(!sim.host->running());
    sim.Run(100);
    for (size_t i = 0; i < 3; ++i) {
        const Event* e = Sim::Find(sim.guests[i].events, EventType::HostLost);
        CHECK(e && e->reason == Reason::HostLeft);
    }
    // A stopped host drains and ignores traffic; it can be restarted with a new session id.
    const uint32_t oldSid = sim.host->sessionId();
    CHECK(sim.host->Start(sim.now));
    CHECK(sim.host->sessionId() != oldSid);
    sim.guests[0].events.clear();
    sim.Join(0);
    CHECK(sim.guest(0).active());
}

TEST(SessionLobbyLeaveAndRejoin) {
    Sim sim;
    sim.host->Start(sim.now);
    sim.AddGuest(1);
    sim.Join(0);
    sim.host->OnLobbyMemberLeft(1);
    sim.Drain();
    CHECK(!sim.host->IsMember(1));
    CHECK(Sim::Find(sim.hostEvents, EventType::PeerLeft, 1) != nullptr);

    // A guest that restarted (new session object, sequence back to 1) replaces its old membership cleanly.
    Sim sim2;
    sim2.host->Start(sim2.now);
    sim2.AddGuest(1);
    sim2.Join(0);
    CHECK(sim2.host->IsMember(1));
    sim2.guests[0].s = std::make_unique<GuestSession>(*sim2.net.Get(1), BaseConfig(1, "Guest1"));
    sim2.Join(0);
    CHECK(sim2.guest(0).active());
    CHECK(sim2.host->IsMember(1));
    CHECK_EQ(Sim::Count(sim2.hostEvents, EventType::PeerAccepted, 1), size_t(2));
    CHECK_EQ(Sim::Count(sim2.hostEvents, EventType::PeerLeft, 1), size_t(1));
    CHECK_EQ(sim2.host->MemberCount(), size_t(1));
}

TEST(SessionReplayAndBadFrames) {
    Sim sim;
    sim.net.record = true;
    sim.host->Start(sim.now);
    sim.AddGuest(1);
    sim.AddGuest(2);
    sim.Join(0);
    sim.Join(1);
    sim.Run(2000);  // some heartbeats

    // Replay one of guest 1's own frames: dropped and counted.
    const auto& log = sim.net.Get(1)->log;
    CHECK(log.size() > 3);
    const uint64_t badBefore = sim.host->stats().badFrames;
    sim.net.Inject(1, kHostId, log[log.size() - 1].second);  // duplicate of the last frame
    sim.net.Inject(1, kHostId, log[2].second);               // an old one
    sim.Run(50);
    CHECK_EQ(sim.host->stats().badFrames, badBefore + 2);
    CHECK(sim.host->IsMember(1));

    // Wrong session id with a fresh sequence number.
    HeartbeatMsg hb;
    sim.net.Inject(1, kHostId, Encode(sim.host->sessionId() + 1, 1000000, hb));
    sim.Run(50);
    CHECK_EQ(sim.host->stats().badFrames, badBefore + 3);

    // A Hello from an active member that isn't a restart (sequence not 1) is just a bad frame.
    HelloMsg hello;
    hello.playerName = "x";
    sim.net.Inject(1, kHostId, Encode(0, 2000000, hello));
    sim.Run(50);
    CHECK_EQ(sim.host->stats().badFrames, badBefore + 4);
    CHECK(sim.host->IsMember(1));

    // Out of order: a future frame then an older one (valid otherwise).
    sim.net.Inject(1, kHostId, Encode(sim.host->sessionId(), 3000001, hb));
    sim.net.Inject(1, kHostId, Encode(sim.host->sessionId(), 3000000, hb));
    sim.Run(50);
    // (>=: from here on guest 1's own heartbeats are behind the injected sequence number and count as bad too)
    CHECK(sim.host->stats().badFrames >= badBefore + 5);

    // Enough garbage and the peer is dropped with ProtocolError; the guest learns why.
    for (int i = 0; i < 10; ++i) sim.net.Inject(1, kHostId, std::vector<uint8_t>{1, 2, 3});
    sim.Run(50);
    CHECK(!sim.host->IsMember(1));
    const Event* pe = Sim::Find(sim.hostEvents, EventType::PeerLeft, 1);
    CHECK(pe && pe->reason == Reason::ProtocolError);
    // The injected frames reordered guest 1's sequence numbers, so its own later frames don't matter; what
    // matters is that it ended. (It either read the Reject or will time out.)
    sim.Run(11000, 100);
    CHECK(!sim.guest(0).active());
    // Guest 2 never noticed anything.
    CHECK(sim.guest(1).active());
    CHECK_EQ(sim.guest(1).stats().badFrames, 0ull);
}

TEST(SessionGuestIgnoresNonHost) {
    Sim sim;
    sim.host->Start(sim.now);
    sim.AddGuest(1);
    sim.Join(0);
    sim.net.Add(66);
    // Perfectly valid frames, wrong sender: ignored, not counted against the session.
    for (uint32_t i = 0; i < 50; ++i) {
        RejectMsg r;
        r.reason = Reason::Kicked;
        sim.net.Inject(66, 1, Encode(sim.host->sessionId(), 100 + i, r));
        LeaveMsg l;
        l.reason = Reason::HostLeft;
        sim.net.Inject(66, 1, Encode(sim.host->sessionId(), 200 + i, l));
    }
    sim.Run(100);
    CHECK(sim.guest(0).active());
    CHECK(sim.guest(0).stats().ignoredFrames >= 100);
    CHECK_EQ(sim.guest(0).stats().badFrames, 0ull);
    CHECK_EQ(sim.net.Get(1)->Closes(66), 0);  // must not tear down someone else's P2P session

    // A host that sends garbage gets left after maxBadFrames.
    for (int i = 0; i < 9; ++i) sim.net.Inject(kHostId, 1, std::vector<uint8_t>{'K', 'D', 'R', 'D', 1, 0, 9});
    sim.Run(50);
    const Event* e = Sim::Find(sim.guests[0].events, EventType::HostLost);
    CHECK(e && e->reason == Reason::ProtocolError);
}

TEST(SessionUnknownPeersAndPendingBound) {
    Sim sim;
    sim.host->Start(sim.now);
    // Non-Hello frames from strangers create no state.
    for (PeerId p = 500; p < 600; ++p) {
        sim.net.Add(p);
        HeartbeatMsg hb;
        sim.net.Inject(p, kHostId, Encode(0, 1, hb));
        sim.net.Inject(p, kHostId, std::vector<uint8_t>(40, 0xAA));
    }
    sim.Run(50);
    CHECK_EQ(sim.host->PendingCount(), size_t(0));
    CHECK(sim.host->stats().ignoredFrames >= 200);

    // Many Hellos at once: at most maxPending handshakes exist.
    for (PeerId p = 600; p < 700; ++p) {
        sim.net.Add(p);
        HelloMsg h;
        h.gameBuild = 0x103;
        h.contentFingerprint.fill(0x5F);
        sim.net.Inject(p, kHostId, Encode(0, 1, h));
    }
    sim.host->Poll(sim.now);
    CHECK(sim.host->PendingCount() <= sim.host->config().maxPending);
    CHECK_EQ(sim.host->MemberCount(), size_t(0));
    CHECK_EQ(Sim::Count(sim.hostEvents, EventType::PeerAccepted), size_t(0));
}

TEST(SessionConfigValidation) {
    kt::FakeNetwork net;
    SessionConfig c = BaseConfig(kHostId, "H");
    CHECK(ValidateConfig(c, true).empty());
    SessionConfig bad = c;
    bad.maxGuests = 0;
    CHECK(!ValidateConfig(bad, true).empty());
    bad = c;
    bad.maxGuests = 4;
    CHECK(!ValidateConfig(bad, true).empty());
    bad = c;
    bad.rules.resize(kMaxRules + 1);
    CHECK(!ValidateConfig(bad, true).empty());
    CHECK(ValidateConfig(bad, false).empty());  // guests don't send rules
    bad = c;
    bad.random = nullptr;
    CHECK(!ValidateConfig(bad, true).empty());
    bad = c;
    bad.playerName = std::string(kMaxPlayerName + 1, 'x');
    CHECK(!ValidateConfig(bad, false).empty());
    bad = c;
    bad.heartbeatIntervalMs = bad.peerTimeoutMs;
    CHECK(!ValidateConfig(bad, false).empty());
    bad = c;
    bad.self = 0;
    CHECK(!ValidateConfig(bad, false).empty());

    bad = c;
    bad.maxGuests = 9;
    HostSession h(net.Add(kHostId), bad);
    CHECK(!h.Start(0));
    CHECK(!h.running());
    GuestSession g(net.Add(1), BaseConfig(1, "G"));
    CHECK(!g.Join(0, 0));
    CHECK(!g.Join(1, 0));  // ourselves
    net.Get(1)->failSends = true;
    CHECK(!g.Join(kHostId, 0));  // transport down
    CHECK(g.state() == GuestSession::State::Idle);
}

TEST(SessionNotAccepting) {
    Sim sim;
    sim.host->Start(sim.now);
    sim.host->SetAccepting(false);
    sim.AddGuest(1);
    sim.Join(0);
    const Event* r = Sim::Find(sim.guests[0].events, EventType::Rejected);
    CHECK(r && r->reason == Reason::NotAccepting);
    sim.host->SetAccepting(true);
    sim.Run(3000);  // past the cooldown
    sim.guests[0].events.clear();
    sim.Join(0);
    CHECK(sim.guest(0).active());
}

TEST(SessionFactsScopedByMap) {
    Sim sim;
    sim.host->Start(sim.now);
    for (PeerId id = 1; id <= 3; ++id) sim.AddGuest(id);
    sim.guest(0).SetCurrentMap(100, sim.now);  // known before joining: reported right after Welcome
    for (size_t i = 0; i < 3; ++i) sim.Join(i);
    sim.guest(1).SetCurrentMap(200, sim.now);
    sim.Run(1000);
    CHECK_EQ(sim.host->MemberMap(1), 100u);
    CHECK_EQ(sim.host->MemberMap(2), 200u);
    CHECK_EQ(sim.host->MemberMap(3), 0u);

    CHECK(sim.host->SetFact(F(0, 1, 1, 1)));
    CHECK(!sim.host->SetFact(F(0, 1, 1, 1)));  // unchanged
    CHECK(sim.host->SetFact(F(100, 1, 5, 7)));
    CHECK(sim.host->SetFact(F(200, 2, 6, 8)));
    sim.Run(200);
    for (size_t i = 0; i < 3; ++i) {
        CHECK(sim.guest(i).replica().Get(FactKey{0, 1, 1}) == std::optional<int32_t>(1));
    }
    CHECK(sim.guest(0).replica().Get(FactKey{100, 1, 5}) == std::optional<int32_t>(7));
    CHECK(!sim.guest(1).replica().Get(FactKey{100, 1, 5}));
    CHECK(!sim.guest(2).replica().Get(FactKey{100, 1, 5}));
    CHECK(sim.guest(1).replica().Get(FactKey{200, 2, 6}) == std::optional<int32_t>(8));
    CHECK(!sim.guest(0).replica().Get(FactKey{200, 2, 6}));
    // Guest 3 (no map) received exactly one fact event; guest 1 two.
    CHECK_EQ(Sim::Count(sim.guests[2].events, EventType::FactApplied), size_t(1));
    CHECK_EQ(Sim::Count(sim.guests[0].events, EventType::FactApplied), size_t(2));

    // A guest proposal: committed by the host (host gets FactApplied with the proposer), sent to its map only.
    CHECK(sim.guest(0).Propose(F(100, 1, 9, 3), sim.now));
    CHECK(!sim.guest(0).Propose(F(200, 1, 9, 3), sim.now));  // not its map
    sim.Run(200);
    const Event* hf = Sim::Find(sim.hostEvents, EventType::FactApplied, 1);
    CHECK(hf && hf->fact == F(100, 1, 9, 3));
    CHECK(sim.host->replica().Get(FactKey{100, 1, 9}) == std::optional<int32_t>(3));
    CHECK(sim.guest(0).replica().Get(FactKey{100, 1, 9}) == std::optional<int32_t>(3));

    // Validator: the host can refuse.
    sim.host->SetValidator([](PeerId, const Fact& f) { return f.key.domain != 13; });
    sim.guest(0).Propose(F(0, 13, 1, 1), sim.now);
    sim.Run(200);
    CHECK(!sim.host->replica().Get(FactKey{0, 13, 1}));

    // Guest 2 moves to map 100: gets a snapshot (ScopeSynced) and drops map 200.
    sim.guests[1].events.clear();
    sim.guest(1).SetCurrentMap(100, sim.now);
    sim.Run(1000);
    const Event* synced = Sim::Find(sim.guests[1].events, EventType::ScopeSynced);
    CHECK(synced && synced->scope == 100);
    CHECK(SameFacts(sim.guest(1).replica().Facts(100), sim.host->replica().Facts(100)));
    CHECK(!sim.guest(1).replica().Get(FactKey{200, 2, 6}));
    // Loading screen: map 0 drops the map scope, keeps global.
    sim.guest(1).SetCurrentMap(0, sim.now);
    sim.Run(100);
    CHECK(sim.guest(1).replica().Facts(100).empty());
    CHECK(sim.guest(1).replica().Synced(0));
}

TEST(SessionSnapshotOfLargeScope) {
    // A map with thousands of facts arrives over several polls (maxDatagramsPerPoll) and still syncs.
    Sim sim;
    sim.host->Start(sim.now);
    for (uint32_t i = 0; i < 30000; ++i) sim.host->SetFact(F(300, static_cast<uint16_t>(1 + i % 4), i, 1));
    sim.AddGuest(1);
    sim.Join(0);
    sim.guest(0).SetCurrentMap(300, sim.now);
    sim.Run(500);
    CHECK(sim.guest(0).replica().Synced(300));
    CHECK_EQ(sim.guest(0).replica().Facts(300).size(), size_t(30000));
    CHECK_EQ(sim.guest(0).replica().Revision(300), sim.host->replica().Revision(300));
}

TEST(SessionSendFailureResyncs) {
    // If a commit can't be sent to a guest, it is resynced by snapshot rather than left behind silently.
    Sim sim;
    sim.host->Start(sim.now);
    sim.AddGuest(1);
    sim.Join(0);
    sim.net.Get(kHostId)->failSends = true;
    sim.host->SetFact(F(0, 1, 1, 42));
    sim.net.Get(kHostId)->failSends = false;
    sim.host->SetFact(F(0, 1, 2, 43));  // would be a gap; the owed snapshot fixes it either way
    sim.Run(2000);
    CHECK(sim.guest(0).replica().Synced(0));
    CHECK(SameFacts(sim.guest(0).replica().Facts(0), sim.host->replica().Facts(0)));
}

namespace {

uint64_t Mix(uint64_t& s) {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

}  // namespace

TEST(SessionPropertyAllGuestsConverge) {
    const uint32_t maps[] = {0, 101, 202, 303};
    for (uint64_t seed = 1; seed <= 25; ++seed) {
        uint64_t rng = seed * 7919;
        Sim sim;
        sim.host->Start(sim.now);
        for (PeerId id = 1; id <= 3; ++id) sim.AddGuest(id);
        for (size_t i = 0; i < 3; ++i) sim.Join(i);
        for (int step = 0; step < 300; ++step) {
            const uint64_t r = Mix(rng);
            const uint32_t op = static_cast<uint32_t>(r % 10);
            const size_t gi = static_cast<size_t>((r >> 8) % 3);
            const uint32_t scope = maps[(r >> 16) % 4];
            const Fact f = F(scope, static_cast<uint16_t>(1 + (r >> 20) % 3), static_cast<uint32_t>((r >> 24) % 40),
                             static_cast<int32_t>((r >> 32) % 5));
            if (op < 4) {
                sim.host->SetFact(f);
            } else if (op < 7) {
                GuestSession& g = sim.guest(gi);
                Fact pf = f;
                pf.key.scope = ((r >> 40) & 1) ? 0 : g.replica().Map();
                g.Propose(pf, sim.now);
            } else if (op == 7) {
                sim.guest(gi).SetCurrentMap(maps[(r >> 44) % 4], sim.now);
            }
            sim.Run(16 * (1 + (r >> 48) % 4));
        }
        sim.Run(3000);
        bool ok = true;
        for (size_t i = 0; i < 3; ++i) {
            const GuestSession& g = sim.guest(i);
            ok = ok && g.active() && g.replica().Synced(0);
            ok = ok && SameFacts(g.replica().Facts(0), sim.host->replica().Facts(0));
            ok = ok && g.replica().Revision(0) == sim.host->replica().Revision(0);
            const uint32_t m = g.replica().Map();
            CHECK_EQ(m, sim.host->MemberMap(sim.guests[i].id));
            if (m) {
                ok = ok && g.replica().Synced(m);
                ok = ok && SameFacts(g.replica().Facts(m), sim.host->replica().Facts(m));
            }
            // Only the scopes it holds.
            for (uint32_t other : maps)
                if (other != 0 && other != m) ok = ok && g.replica().Facts(other).empty();
            ok = ok && g.stats().badFrames == 0;
        }
        CHECK(ok);
        CHECK_EQ(sim.host->stats().badFrames, 0ull);
    }
}
