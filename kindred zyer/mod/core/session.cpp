#include "core/session.h"

#include <limits>

#include "core/bytes.h"

namespace kindred::core {

namespace {

constexpr size_t kMaxCooldown = 32;

uint64_t Elapsed(uint64_t now, uint64_t since) { return now >= since ? now - since : 0; }

std::string Num(uint64_t v) { return std::to_string(v); }

Event MakeEvent(EventType type, PeerId peer, Reason reason = Reason::None, std::string detail = {}) {
    Event e;
    e.type = type;
    e.peer = peer;
    e.reason = reason;
    e.detail = std::move(detail);
    return e;
}

}  // namespace

std::string ValidateConfig(const SessionConfig& c, bool host) {
    if (!c.random) return "no random source";
    if (c.self == 0) return "own peer id is 0";
    if (c.modVersion.size() > kMaxModVersion || !IsValidUtf8(c.modVersion)) return "mod version too long or not UTF-8";
    if (c.playerName.size() > kMaxPlayerName || !IsValidUtf8(c.playerName)) return "player name too long or not UTF-8";
    if (host) {
        if (c.maxGuests < 1 || c.maxGuests > kMaxGuests) return "max guests must be 1..3";
        if (c.rules.size() > kMaxRules) return "session rules too large";
    }
    if (c.handshakeTimeoutMs == 0 || c.peerTimeoutMs == 0 || c.heartbeatIntervalMs == 0) return "timeouts must be > 0";
    if (c.heartbeatIntervalMs >= c.peerTimeoutMs) return "heartbeat interval must be shorter than the peer timeout";
    if (c.maxDatagramsPerPoll == 0 || c.maxPending == 0 || c.maxEvents == 0) return "limits must be > 0";
    return {};
}

// --- SessionBase ---

SessionBase::SessionBase(Transport& transport, SessionConfig config)
    : transport_(transport), config_(std::move(config)) {}

bool SessionBase::PopEvent(Event& out) {
    if (events_.empty()) return false;
    out = std::move(events_.front());
    events_.pop_front();
    return true;
}

void SessionBase::Push(Event e) {
    if (events_.size() >= config_.maxEvents) {
        ++stats_.droppedEvents;
        return;
    }
    events_.push_back(std::move(e));
}

bool SessionBase::SendFrame(PeerId to, Link& link, uint32_t sessionId, const Message& m, uint64_t nowMs) {
    if (link.sendSeq == std::numeric_limits<uint32_t>::max()) {  // ~136 years at 1 frame/s; refuse rather than wrap
        ++stats_.sendFailures;
        return false;
    }
    const std::vector<uint8_t> bytes = Encode(sessionId, link.sendSeq + 1, m);
    if (bytes.empty()) {
        ++stats_.sendFailures;
        return false;
    }
    ++link.sendSeq;  // consumed even if the send fails: the receiver only needs "strictly increasing"
    link.lastSentMs = nowMs;
    if (!transport_.Send(to, bytes.data(), bytes.size())) {
        ++stats_.sendFailures;
        return false;
    }
    return true;
}

// --- HostSession ---

HostSession::HostSession(Transport& transport, SessionConfig config)
    : SessionBase(transport, std::move(config)), replica_(config_.replica) {}

bool HostSession::Start(uint64_t nowMs) {
    if (running_ || !ValidateConfig(config_, true).empty()) return false;
    sessionId_ = 0;
    for (int i = 0; i < 8 && sessionId_ == 0; ++i) {
        uint8_t b[4] = {0, 0, 0, 0};
        config_.random(b, sizeof(b));
        sessionId_ = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
                     (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    }
    if (sessionId_ == 0) sessionId_ = 1;  // a broken random source still gets a valid (if guessable) id
    peers_.clear();
    cooldown_.clear();
    replica_ = ReplicaHost(config_.replica);
    replica_.SetValidator(validator_);
    accepting_ = true;
    epoch_ = 1;
    roster_ = MakeRoster(epoch_);
    lastNowMs_ = nowMs;
    running_ = true;
    return true;
}

void HostSession::Stop() {
    if (!running_) return;
    for (auto& kv : peers_) {
        LeaveMsg leave;
        leave.reason = Reason::HostLeft;
        Send(kv.second, leave, lastNowMs_);
        transport_.Close(kv.first);
    }
    peers_.clear();
    cooldown_.clear();
    roster_ = RosterMsg{};
    running_ = false;
}

void HostSession::SetValidator(ReplicaHost::Validator v) {
    validator_ = std::move(v);
    replica_.SetValidator(validator_);
}

void HostSession::OnLobbyMemberJoined(PeerId peer, uint64_t nowMs) {
    if (!running_ || peer == 0 || peer == config_.self) return;
    lastNowMs_ = nowMs;
    if (Find(peer) || InCooldown(peer, nowMs) || PendingCount() >= config_.maxPending) return;
    Peer p;
    p.id = peer;
    p.state = State::AwaitHello;
    p.deadlineMs = nowMs + config_.handshakeTimeoutMs;
    p.link.lastHeardMs = nowMs;
    peers_.emplace(peer, p);
}

void HostSession::OnLobbyMemberLeft(PeerId peer) {
    if (!running_ || !Find(peer)) return;
    Forget(peer, Reason::Quit, "left the lobby", true);
    FlushRoster(lastNowMs_);
}

void HostSession::Poll(uint64_t nowMs) {
    // Always drain, even when stopped, so nothing queues up without bound.
    inbox_.clear();
    transport_.Receive(inbox_, config_.maxDatagramsPerPoll);
    if (running_) lastNowMs_ = nowMs;
    for (const Datagram& d : inbox_) {
        if (!running_) {
            ++stats_.ignoredFrames;
            continue;
        }
        Handle(d, nowMs);
    }
    inbox_.clear();
    if (!running_) return;
    FlushRoster(nowMs);
    ServiceSnapshots(nowMs);
}

void HostSession::Tick(uint64_t nowMs) {
    if (!running_) return;
    lastNowMs_ = nowMs;
    std::vector<PeerId> ids;
    ids.reserve(peers_.size());
    for (const auto& kv : peers_) ids.push_back(kv.first);
    for (PeerId id : ids) {
        Peer* p = Find(id);
        if (!p) continue;
        if (p->state != State::Active) {
            if (nowMs >= p->deadlineMs) RejectPeer(id, Reason::Timeout, "handshake timed out", nowMs);
            continue;
        }
        if (Elapsed(nowMs, p->link.lastHeardMs) >= config_.peerTimeoutMs) {
            Forget(id, Reason::Timeout, "stopped responding", true);
            continue;
        }
        if (Elapsed(nowMs, p->link.lastSentMs) >= config_.heartbeatIntervalMs) {
            HeartbeatMsg hb;
            hb.nowMs = nowMs;
            hb.lastSeqSeen = p->link.recvSeq;
            Send(*p, hb, nowMs);
        }
    }
    for (size_t i = 0; i < cooldown_.size();) {
        if (nowMs >= cooldown_[i].untilMs) cooldown_.erase(cooldown_.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    FlushRoster(nowMs);
    ServiceSnapshots(nowMs);
}

bool HostSession::Kick(PeerId peer) {
    if (!running_ || !Find(peer)) return false;
    RejectPeer(peer, Reason::Kicked, "kicked by the host", lastNowMs_);
    FlushRoster(lastNowMs_);
    return true;
}

bool HostSession::SetFact(const Fact& fact) {
    if (!running_) return false;
    const std::optional<CommitMsg> c = replica_.Set(fact);
    if (!c) return false;
    Broadcast(*c, lastNowMs_);
    return true;
}

size_t HostSession::MemberCount() const {
    size_t n = 0;
    for (const auto& kv : peers_) n += kv.second.state == State::Active ? 1 : 0;
    return n;
}

size_t HostSession::PendingCount() const { return peers_.size() - MemberCount(); }

bool HostSession::IsMember(PeerId peer) const {
    const auto it = peers_.find(peer);
    return it != peers_.end() && it->second.state == State::Active;
}

uint32_t HostSession::MemberMap(PeerId peer) const {
    const auto it = peers_.find(peer);
    return (it != peers_.end() && it->second.state == State::Active) ? it->second.map : 0;
}

void HostSession::Handle(const Datagram& d, uint64_t nowMs) {
    const PeerId from = d.from;
    if (from == 0 || from == config_.self || InCooldown(from, nowMs)) {
        ++stats_.ignoredFrames;
        return;
    }
    const DecodeResult r = Decode(d.bytes);
    Peer* p = Find(from);
    if (!r.ok()) {
        if (r.error == DecodeError::BadVersion && (!p || p->state != State::Active)) {
            const std::string detail =
                "host protocol " + Num(kProtocolVersion) + ", yours " + Num(r.version) + ": update Kindred";
            if (p) RejectPeer(from, Reason::VersionMismatch, detail, nowMs);
            else RejectUnknown(from, Reason::VersionMismatch, detail, nowMs);
            return;
        }
        if (p) Bad(*p, nowMs);
        else ++stats_.ignoredFrames;
        return;
    }

    const Frame& f = r.frame;
    const HelloMsg* hello = std::get_if<HelloMsg>(&f.message);
    if (p && hello && f.sessionId == 0 && f.seq == 1) {
        // The guest restarted its join (fresh handshake, sequence back at 1): forget the old state, keep the
        // connection (closing it would also drop the frames it is about to send).
        Forget(from, Reason::Quit, "rejoined", false);
        p = nullptr;
    }
    if (!p) {
        if (!hello) {  // unknown peers may only start a handshake
            ++stats_.ignoredFrames;
            return;
        }
        if (PendingCount() >= config_.maxPending) {
            RejectUnknown(from, Reason::NotAccepting, "too many players joining at once, try again", nowMs);
            return;
        }
        Peer np;
        np.id = from;
        np.state = State::AwaitHello;
        np.deadlineMs = nowMs + config_.handshakeTimeoutMs;
        np.link.lastHeardMs = nowMs;
        p = &peers_.emplace(from, np).first->second;
    }

    const uint32_t expectedSession = p->state == State::Active ? sessionId_ : 0;
    if (f.sessionId != expectedSession || f.seq <= p->link.recvSeq) {
        Bad(*p, nowMs);
        return;
    }
    p->link.recvSeq = f.seq;
    p->link.lastHeardMs = nowMs;

    switch (p->state) {
        case State::AwaitHello:
            if (hello) HandleHello(*p, *hello, nowMs);
            else if (std::holds_alternative<LeaveMsg>(f.message)) Forget(from, Reason::Quit, "left", true);
            else Bad(*p, nowMs);
            break;
        case State::AwaitProof:
            if (const ProofMsg* proof = std::get_if<ProofMsg>(&f.message)) HandleProof(*p, *proof, nowMs);
            else if (std::holds_alternative<LeaveMsg>(f.message)) Forget(from, Reason::Quit, "left", true);
            else Bad(*p, nowMs);
            break;
        case State::Active:
            HandleActive(*p, f.message, nowMs);
            break;
    }
}

void HostSession::HandleHello(Peer& p, const HelloMsg& m, uint64_t nowMs) {
    if (m.gameBuild != config_.gameBuild) {
        RejectPeer(p.id, Reason::BuildMismatch,
                   "host game build " + Num(config_.gameBuild) + ", yours " + Num(m.gameBuild), nowMs);
        return;
    }
    if (m.contentFingerprint != config_.contentFingerprint) {
        RejectPeer(p.id, Reason::ContentMismatch,
                   "mod content differs from the host's (host " + ToHex(config_.contentFingerprint).substr(0, 12) +
                       ", yours " + ToHex(m.contentFingerprint).substr(0, 12) + ")",
                   nowMs);
        return;
    }
    if (!accepting_) {
        RejectPeer(p.id, Reason::NotAccepting, "the host is not accepting players", nowMs);
        return;
    }
    if (MemberCount() >= config_.maxGuests) {
        RejectPeer(p.id, Reason::SessionFull, "the session is full", nowMs);
        return;
    }
    p.name = m.playerName;
    config_.random(p.nonce.data(), p.nonce.size());
    p.state = State::AwaitProof;
    ChallengeMsg c;
    c.nonce = p.nonce;
    Send(p, c, nowMs);  // if this fails, the handshake deadline cleans up
}

void HostSession::HandleProof(Peer& p, const ProofMsg& m, uint64_t nowMs) {
    if (!ConstantTimeEqual(ComputeProof(p.nonce, config_.password), m.proof)) {
        RejectPeer(p.id, Reason::BadPassword, "wrong password", nowMs);
        return;
    }
    // Re-checked: other guests may have completed their handshake since this one's Hello.
    if (!accepting_) {
        RejectPeer(p.id, Reason::NotAccepting, "the host is not accepting players", nowMs);
        return;
    }
    const uint8_t slot = FreeSlot();
    if (MemberCount() >= config_.maxGuests || slot == 0) {
        RejectPeer(p.id, Reason::SessionFull, "the session is full", nowMs);
        return;
    }

    // Welcome carries the roster that includes the new member; it still travels with session id 0 because the
    // guest only learns the session id by reading it.
    p.state = State::Active;
    p.slot = slot;
    WelcomeMsg w;
    w.sessionId = sessionId_;
    w.slot = slot;
    w.rules = config_.rules;
    w.roster = MakeRoster(epoch_ + 1);
    if (!SendFrame(p.id, p.link, 0, w, nowMs)) {
        p.state = State::AwaitProof;
        p.slot = 0;
        RejectPeer(p.id, Reason::ProtocolError, "could not send welcome", nowMs);
        return;
    }
    p.link.lastHeardMs = nowMs;
    p.map = 0;
    p.owedGlobal = true;  // the global facts follow right after (ServiceSnapshots)
    p.owedMap = false;
    p.snapshotSent = false;

    Event accepted = MakeEvent(EventType::PeerAccepted, p.id, Reason::None, p.name);
    accepted.slot = slot;
    Push(std::move(accepted));
    MembershipChanged();
    p.rosterEpochSent = epoch_;
}

void HostSession::HandleActive(Peer& p, const Message& m, uint64_t nowMs) {
    switch (TypeOf(m)) {
        case MsgType::Heartbeat:
            break;  // liveness already recorded
        case MsgType::Leave:
            Forget(p.id, std::get<LeaveMsg>(m).reason, "left", true);
            break;
        case MsgType::CurrentMap: {
            const uint32_t map = std::get<CurrentMapMsg>(m).mapId;
            if (map != p.map) {
                p.map = map;
                p.owedMap = map != 0;  // its facts go out with the next snapshot service (rate-limited, never lost)
            }
            break;
        }
        case MsgType::Proposal: {
            const Fact& fact = std::get<ProposalMsg>(m).fact;
            // A guest may only affect the world it is in. A mismatch can be an honest race with a map change,
            // so it is ignored rather than counted as bad.
            if (fact.key.scope != 0 && fact.key.scope != p.map) {
                ++stats_.ignoredFrames;
                break;
            }
            const PeerId proposer = p.id;
            const std::optional<CommitMsg> c = replica_.Propose(proposer, fact);
            if (c) {
                Broadcast(*c, nowMs);
                Event e = MakeEvent(EventType::FactApplied, proposer);
                e.fact = c->fact;
                Push(std::move(e));
            }
            break;
        }
        case MsgType::SnapshotRequest: {
            const uint32_t scope = std::get<SnapshotRequestMsg>(m).scope;
            if (scope == 0) p.owedGlobal = true;
            else if (scope == p.map) p.owedMap = true;
            else ++stats_.ignoredFrames;  // a map it already left
            break;
        }
        default:
            Bad(p, nowMs);  // guests never send Hello/Welcome/Commit/... once active
            break;
    }
}

void HostSession::Bad(Peer& p, uint64_t nowMs) {
    ++stats_.badFrames;
    if (++p.link.badFrames > config_.maxBadFrames)
        RejectPeer(p.id, Reason::ProtocolError, "too many invalid frames", nowMs);
}

void HostSession::RejectPeer(PeerId id, Reason reason, const std::string& detail, uint64_t nowMs) {
    Peer* p = Find(id);
    if (!p) return;
    const bool member = p->state == State::Active;
    RejectMsg rm;
    rm.reason = reason;
    rm.detail = TruncateUtf8(detail, kMaxRejectDetail);
    Send(*p, rm, nowMs);
    Cooldown(id, nowMs);
    transport_.Close(id);
    peers_.erase(id);
    Push(MakeEvent(member ? EventType::PeerLeft : EventType::PeerRejected, id, reason, detail));
    if (member) MembershipChanged();
}

void HostSession::RejectUnknown(PeerId id, Reason reason, const std::string& detail, uint64_t nowMs) {
    Link link;
    RejectMsg rm;
    rm.reason = reason;
    rm.detail = TruncateUtf8(detail, kMaxRejectDetail);
    SendFrame(id, link, 0, rm, nowMs);
    Cooldown(id, nowMs);
    transport_.Close(id);
    Push(MakeEvent(EventType::PeerRejected, id, reason, detail));
}

void HostSession::Forget(PeerId id, Reason reason, const std::string& detail, bool close) {
    const auto it = peers_.find(id);
    if (it == peers_.end()) return;
    const bool member = it->second.state == State::Active;
    peers_.erase(it);
    if (close) transport_.Close(id);
    if (member) {
        Push(MakeEvent(EventType::PeerLeft, id, reason, detail));
        MembershipChanged();
    }
}

bool HostSession::Send(Peer& p, const Message& m, uint64_t nowMs) {
    return SendFrame(p.id, p.link, p.state == State::Active ? sessionId_ : 0, m, nowMs);
}

void HostSession::Broadcast(const CommitMsg& c, uint64_t nowMs) {
    const uint32_t scope = c.fact.key.scope;
    for (auto& kv : peers_) {
        Peer& p = kv.second;
        if (p.state != State::Active || (scope != 0 && p.map != scope)) continue;
        // A lost commit would leave the guest silently behind until the next one; resync it instead.
        if (!Send(p, c, nowMs)) {
            if (scope == 0) p.owedGlobal = true;
            else p.owedMap = true;
        }
    }
}

void HostSession::ServiceSnapshots(uint64_t nowMs) {
    for (auto& kv : peers_) {
        Peer& p = kv.second;
        if (p.state != State::Active || !(p.owedGlobal || p.owedMap)) continue;
        if (p.snapshotSent && Elapsed(nowMs, p.lastSnapshotMs) < config_.snapshotMinIntervalMs) continue;
        SendSnapshots(p, nowMs);
    }
}

void HostSession::SendSnapshots(Peer& p, uint64_t nowMs) {
    p.snapshotSent = true;
    p.lastSnapshotMs = nowMs;
    // All chunks of one snapshot go out back to back, so no commit of that scope can fall between them.
    if (p.owedGlobal) {
        p.owedGlobal = false;
        for (const SnapshotChunkMsg& chunk : replica_.Snapshot(0)) {
            if (!Send(p, chunk, nowMs)) {
                p.owedGlobal = true;
                break;
            }
        }
    }
    if (p.owedMap) {
        p.owedMap = false;
        if (p.map == 0) return;
        for (const SnapshotChunkMsg& chunk : replica_.Snapshot(p.map)) {
            if (!Send(p, chunk, nowMs)) {
                p.owedMap = true;
                break;
            }
        }
    }
}

RosterMsg HostSession::MakeRoster(uint32_t epoch) const {
    RosterMsg r;
    r.epoch = epoch;
    RosterMember self;
    self.peer = config_.self;
    self.slot = 0;
    self.name = config_.playerName;
    r.members.push_back(self);
    for (const auto& kv : peers_) {
        if (kv.second.state != State::Active) continue;
        RosterMember m;
        m.peer = kv.first;
        m.slot = kv.second.slot;
        m.name = kv.second.name;
        r.members.push_back(m);
    }
    return r;
}

void HostSession::MembershipChanged() {
    ++epoch_;
    roster_ = MakeRoster(epoch_);
    Push(MakeEvent(EventType::RosterChanged, 0));
}

void HostSession::FlushRoster(uint64_t nowMs) {
    for (auto& kv : peers_) {
        Peer& p = kv.second;
        if (p.state != State::Active || p.rosterEpochSent >= epoch_) continue;
        if (Send(p, roster_, nowMs)) p.rosterEpochSent = epoch_;
    }
}

void HostSession::Cooldown(PeerId id, uint64_t nowMs) {
    for (size_t i = 0; i < cooldown_.size(); ++i) {
        if (cooldown_[i].id == id) {
            cooldown_.erase(cooldown_.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    if (cooldown_.size() >= kMaxCooldown) cooldown_.erase(cooldown_.begin());  // oldest
    CooldownEntry e;
    e.id = id;
    e.untilMs = nowMs + config_.rejectCooldownMs;
    cooldown_.push_back(e);
}

bool HostSession::InCooldown(PeerId id, uint64_t nowMs) {
    for (size_t i = 0; i < cooldown_.size(); ++i) {
        if (cooldown_[i].id != id) continue;
        if (nowMs < cooldown_[i].untilMs) return true;
        cooldown_.erase(cooldown_.begin() + static_cast<std::ptrdiff_t>(i));
        return false;
    }
    return false;
}

HostSession::Peer* HostSession::Find(PeerId id) {
    const auto it = peers_.find(id);
    return it == peers_.end() ? nullptr : &it->second;
}

uint8_t HostSession::FreeSlot() const {
    for (uint8_t s = 1; s <= kMaxGuests; ++s) {
        bool used = false;
        for (const auto& kv : peers_)
            if (kv.second.state == State::Active && kv.second.slot == s) used = true;
        if (!used) return s;
    }
    return 0;
}

// --- GuestSession ---

GuestSession::GuestSession(Transport& transport, SessionConfig config)
    : SessionBase(transport, std::move(config)), replica_(config_.replica, config_.snapshotRetryMs) {}

bool GuestSession::Join(PeerId host, uint64_t nowMs) {
    if (state_ == State::AwaitChallenge || state_ == State::AwaitWelcome || state_ == State::Active) return false;
    if (!ValidateConfig(config_, false).empty() || host == 0 || host == config_.self) return false;
    host_ = host;
    link_ = Link{};
    link_.lastHeardMs = nowMs;
    deadlineMs_ = nowMs + config_.handshakeTimeoutMs;
    sessionId_ = 0;
    slot_ = 0;
    rules_.clear();
    roster_ = RosterMsg{};
    replica_.Reset();
    state_ = State::AwaitChallenge;

    HelloMsg h;
    h.modVersion = config_.modVersion;
    h.gameBuild = config_.gameBuild;
    h.contentFingerprint = config_.contentFingerprint;
    h.playerName = config_.playerName;
    if (!Send(h, nowMs)) {
        state_ = State::Idle;
        host_ = 0;
        return false;
    }
    return true;
}

void GuestSession::Leave() {
    if (state_ != State::AwaitChallenge && state_ != State::AwaitWelcome && state_ != State::Active) return;
    LeaveMsg leave;
    leave.reason = Reason::Quit;
    Send(leave, link_.lastSentMs);
    transport_.Close(host_);
    state_ = State::Ended;
    replica_.Reset();
}

void GuestSession::Poll(uint64_t nowMs) {
    inbox_.clear();
    transport_.Receive(inbox_, config_.maxDatagramsPerPoll);
    for (const Datagram& d : inbox_) Handle(d, nowMs);
    inbox_.clear();
    if (state_ == State::Active) RequestSnapshots(nowMs);
}

void GuestSession::Tick(uint64_t nowMs) {
    if (state_ == State::AwaitChallenge || state_ == State::AwaitWelcome) {
        if (nowMs >= deadlineMs_) End(EventType::Rejected, Reason::Timeout, "the host did not answer", true, nowMs);
        return;
    }
    if (state_ != State::Active) return;
    if (Elapsed(nowMs, link_.lastHeardMs) >= config_.peerTimeoutMs) {
        End(EventType::HostLost, Reason::Timeout, "the host stopped responding", false, nowMs);
        return;
    }
    if (Elapsed(nowMs, link_.lastSentMs) >= config_.heartbeatIntervalMs) {
        HeartbeatMsg hb;
        hb.nowMs = nowMs;
        hb.lastSeqSeen = link_.recvSeq;
        Send(hb, nowMs);
    }
    RequestSnapshots(nowMs);
}

void GuestSession::SetCurrentMap(uint32_t mapId, uint64_t nowMs) {
    if (mapId == map_) return;
    map_ = mapId;
    if (state_ != State::Active) return;  // reported right after Welcome
    replica_.SetMap(mapId, nowMs);
    CurrentMapMsg cm;
    cm.mapId = mapId;
    Send(cm, nowMs);
}

bool GuestSession::Propose(const Fact& fact, uint64_t nowMs) {
    if (state_ != State::Active) return false;
    if (fact.key.scope != 0 && fact.key.scope != map_) return false;  // the host would ignore it
    ProposalMsg p;
    p.fact = fact;
    return Send(p, nowMs);
}

void GuestSession::Handle(const Datagram& d, uint64_t nowMs) {
    if (state_ != State::AwaitChallenge && state_ != State::AwaitWelcome && state_ != State::Active) {
        ++stats_.ignoredFrames;
        return;
    }
    // Only the host talks to us on this channel. Others are ignored, not counted against the session:
    // otherwise any third party could get us disconnected.
    if (d.from != host_) {
        ++stats_.ignoredFrames;
        return;
    }
    const DecodeResult r = Decode(d.bytes);
    if (!r.ok()) {
        if (r.error == DecodeError::BadVersion && state_ != State::Active) {
            End(EventType::Rejected, Reason::VersionMismatch,
                "the host runs Kindred protocol " + Num(r.version) + ", you run " + Num(kProtocolVersion), false,
                nowMs);
            return;
        }
        Bad(nowMs);
        return;
    }
    const Frame& f = r.frame;
    const uint32_t expectedSession = state_ == State::Active ? sessionId_ : 0;
    if (f.sessionId != expectedSession || f.seq <= link_.recvSeq) {
        Bad(nowMs);
        return;
    }
    link_.recvSeq = f.seq;
    link_.lastHeardMs = nowMs;

    if (const RejectMsg* rej = std::get_if<RejectMsg>(&f.message)) {
        End(EventType::Rejected, rej->reason, rej->detail, false, nowMs);
        return;
    }
    if (const LeaveMsg* leave = std::get_if<LeaveMsg>(&f.message)) {
        End(state_ == State::Active ? EventType::HostLost : EventType::Rejected, leave->reason, "the host left", false,
            nowMs);
        return;
    }

    switch (state_) {
        case State::AwaitChallenge:
            if (const ChallengeMsg* c = std::get_if<ChallengeMsg>(&f.message)) {
                ProofMsg proof;
                proof.proof = ComputeProof(c->nonce, config_.password);
                state_ = State::AwaitWelcome;
                Send(proof, nowMs);
            } else {
                Bad(nowMs);
            }
            break;
        case State::AwaitWelcome:
            if (const WelcomeMsg* w = std::get_if<WelcomeMsg>(&f.message)) {
                sessionId_ = w->sessionId;
                slot_ = w->slot;
                rules_ = w->rules;
                roster_ = w->roster;
                state_ = State::Active;
                replica_.Begin(nowMs);
                Event e = MakeEvent(EventType::Welcomed, host_);
                e.slot = slot_;
                e.rules = rules_;
                Push(std::move(e));
                Push(MakeEvent(EventType::RosterChanged, host_));
                if (map_ != 0) {
                    replica_.SetMap(map_, nowMs);
                    CurrentMapMsg cm;
                    cm.mapId = map_;
                    Send(cm, nowMs);
                }
            } else {
                Bad(nowMs);
            }
            break;
        case State::Active:
            HandleActive(f.message, nowMs);
            break;
        default:
            break;
    }
}

void GuestSession::HandleActive(const Message& m, uint64_t nowMs) {
    switch (TypeOf(m)) {
        case MsgType::Heartbeat:
            break;
        case MsgType::Roster: {
            const RosterMsg& r = std::get<RosterMsg>(m);
            if (r.epoch > roster_.epoch) {  // older or repeated epochs are harmless and ignored
                roster_ = r;
                Push(MakeEvent(EventType::RosterChanged, host_));
            }
            break;
        }
        case MsgType::Commit: {
            const CommitMsg& c = std::get<CommitMsg>(m);
            const ReplicaGuest::Result res = replica_.OnCommit(c, nowMs);
            if (res == ReplicaGuest::Result::Applied) {
                Event e = MakeEvent(EventType::FactApplied, host_);
                e.fact = c.fact;
                Push(std::move(e));
            } else if (res == ReplicaGuest::Result::Bad) {
                Bad(nowMs);
            }
            break;
        }
        case MsgType::SnapshotChunk: {
            const SnapshotChunkMsg& c = std::get<SnapshotChunkMsg>(m);
            const ReplicaGuest::Result res = replica_.OnChunk(c, nowMs);
            if (res == ReplicaGuest::Result::Synced) {
                Event e = MakeEvent(EventType::ScopeSynced, host_);
                e.scope = c.scope;
                Push(std::move(e));
            } else if (res == ReplicaGuest::Result::Bad) {
                Bad(nowMs);
            }
            break;
        }
        default:
            Bad(nowMs);
            break;
    }
}

void GuestSession::Bad(uint64_t nowMs) {
    ++stats_.badFrames;
    if (++link_.badFrames > config_.maxBadFrames) {
        End(state_ == State::Active ? EventType::HostLost : EventType::Rejected, Reason::ProtocolError,
            "the host sent too many invalid frames", true, nowMs);
    }
}

void GuestSession::End(EventType event, Reason reason, const std::string& detail, bool sendLeave, uint64_t nowMs) {
    if (sendLeave) {
        LeaveMsg leave;
        leave.reason = reason;
        Send(leave, nowMs);
    }
    transport_.Close(host_);
    state_ = State::Ended;
    replica_.Reset();
    Push(MakeEvent(event, host_, reason, detail));
}

bool GuestSession::Send(const Message& m, uint64_t nowMs) {
    return SendFrame(host_, link_, state_ == State::Active ? sessionId_ : 0, m, nowMs);
}

void GuestSession::RequestSnapshots(uint64_t nowMs) {
    for (uint32_t scope : replica_.DueRequests(nowMs)) {
        SnapshotRequestMsg req;
        req.scope = scope;
        Send(req, nowMs);
    }
}

}  // namespace kindred::core
