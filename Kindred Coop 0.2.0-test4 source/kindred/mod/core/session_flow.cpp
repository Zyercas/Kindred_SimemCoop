#include "core/session_flow.h"

#include <cctype>

namespace kindred::core::flow {

namespace {

std::string Num(uint64_t v) { return std::to_string(v); }

Step Make(Cmd c, uint64_t id = 0, std::string text = std::string(), bool problem = false) {
    Step s;
    s.cmd = c;
    s.id = id;
    s.text = std::move(text);
    s.problem = problem;
    return s;
}
Step Log(std::string text) { return Make(Cmd::Log, 0, std::move(text)); }
Step Notify(std::string text, bool problem) { return Make(Cmd::Notify, 0, std::move(text), problem); }

const char* Hint(Reason r) {
    switch (r) {
        case Reason::ContentMismatch: return " (game/mod files differ: Seeker of Fire version/files?)";
        case Reason::BadPassword: return " (the passwords differ)";
        case Reason::VersionMismatch: return " (different Kindred versions: both players need the same one)";
        case Reason::BuildMismatch: return " (different game versions)";
        case Reason::SessionFull: return " (the session is full)";
        default: return "";
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Preconditions

Blocker Check(const Preconditions& p) {
    if (!p.supportedBuild) return Blocker::UnsupportedBuild;
    if (!p.symbolsResolved) return Blocker::MissingSymbols;
    if (!p.steamReady) return Blocker::NoSteam;
    if (!p.randomReady) return Blocker::NoRandom;
    if (!p.hasPassword) return Blocker::NoPassword;
    if (p.conflictingMod) return Blocker::ConflictingMod;
    if (p.networkBlocked) return Blocker::NetworkBlocked;
    if (!p.contentReady) return Blocker::ContentNotReady;
    if (!p.managerExists) return Blocker::NoCharacter;
    if (p.systemState != kSystemStateReady) return Blocker::SessionSystemBusy;
    if (p.inSession) return Blocker::AlreadyInSession;
    return Blocker::None;
}

bool IsTransient(Blocker b) {
    return b == Blocker::NoSteam || b == Blocker::ContentNotReady || b == Blocker::NoCharacter ||
           b == Blocker::SessionSystemBusy;
}

const char* ToString(Blocker b) {
    switch (b) {
        case Blocker::None: return "none";
        case Blocker::UnsupportedBuild: return "unsupported_build";
        case Blocker::MissingSymbols: return "missing_symbols";
        case Blocker::NoSteam: return "no_steam";
        case Blocker::NoRandom: return "no_random";
        case Blocker::NoPassword: return "no_password";
        case Blocker::ConflictingMod: return "conflicting_mod";
        case Blocker::NetworkBlocked: return "network_blocked";
        case Blocker::ContentNotReady: return "content_not_ready";
        case Blocker::NoCharacter: return "no_character";
        case Blocker::SessionSystemBusy: return "session_system_busy";
        case Blocker::AlreadyInSession: return "already_in_session";
    }
    return "?";
}

const char* Explain(Blocker b) {
    switch (b) {
        case Blocker::None: return "Ready.";
        case Blocker::UnsupportedBuild:
            return "Kindred sessions need Dark Souls II: Scholar of the First Sin 1.03; this exe is a different version.";
        case Blocker::MissingSymbols:
            return "Some game functions Kindred needs could not be verified on this exe, so sessions are off (see kindred.log).";
        case Blocker::NoSteam: return "Steam isn't available to Kindred yet; try again in a few seconds.";
        case Blocker::NoRandom: return "Windows' secure random number generator is unavailable, so sessions are off.";
        case Blocker::NoPassword:
            return "Set a password in Game\\kindred\\kindred.ini ([session] password = ...). Everyone in a session must use the same one.";
        case Blocker::ConflictingMod:
            return "Another co-op mod (DS2 Seamless Co-op?) is loaded in the game; remove it to use Kindred sessions.";
        case Blocker::NetworkBlocked:
            return "Mod Engine blocks network access: set blockNetworkAccess = 0 in Game\\modengine.ini.";
        case Blocker::ContentNotReady: return "Kindred is still checking your game/mod files; try again in a moment.";
        case Blocker::NoCharacter: return "Load a character first.";
        case Blocker::SessionSystemBusy:
            return "The game's online system isn't ready yet; wait a moment after loading (and check that you are online).";
        case Blocker::AlreadyInSession: return "You are already in a session; leave it first.";
    }
    return "?";
}

// ---------------------------------------------------------------------------------------------------------------
// Lobby candidates

const char* ToString(Verdict v) {
    switch (v) {
        case Verdict::Ok: return "ok";
        case Verdict::Malformed: return "malformed";
        case Verdict::WrongProtocol: return "wrong_protocol";
        case Verdict::WrongPassword: return "wrong_password";
        case Verdict::ContentDiffers: return "content_differs";
        case Verdict::InfoMismatch: return "info_mismatch";
        case Verdict::NotALobby: return "not_a_lobby";
    }
    return "?";
}

bool SessionInfoPointsAt(const std::vector<uint8_t>& info, uint64_t lobby) {
    // 16 bytes of values + at least the 10-byte key at the end.
    if (lobby == 0 || info.size() < 26 || info.size() > lobby::kMaxSessionInfoBytes) return false;
    const size_t n = info.size();
    if (info[n - 10] != 8 || info[n - 9] != 0) return false;
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | info[n - 8 + static_cast<size_t>(i)];
    return v == lobby;
}

bool SessionInfoMentions(const std::vector<uint8_t>& info, uint64_t lobby) {
    if (lobby == 0 || info.size() < 8) return false;
    for (size_t at = 0; at + 8 <= info.size(); ++at) {
        uint64_t v = 0;
        for (int i = 7; i >= 0; --i) v = (v << 8) | info[at + static_cast<size_t>(i)];
        if (v == lobby) return true;
    }
    return false;
}

Evaluation Evaluate(uint64_t lobbyId, const std::map<std::string, std::string>& data, const LocalIdentity& me) {
    Evaluation e;
    e.lobby = lobbyId;
    if (!IsLobbyId(lobbyId)) {
        e.verdict = Verdict::NotALobby;
        e.detail = "not a Steam lobby id";
        return e;
    }
    // Protocol first: a future protocol may change the other keys, and "update Kindred" is the useful message.
    const auto proto = data.find(lobby::kKeyProto);
    uint32_t theirs = 0;
    if (proto != data.end() && lobby::ParseProtocol(proto->second, theirs) && theirs != lobby::kProtocolVersion) {
        e.verdict = Verdict::WrongProtocol;
        e.detail = "host protocol " + Num(theirs) + ", yours " + Num(lobby::kProtocolVersion);
        return e;
    }
    std::string error;
    if (!lobby::ParseLobbyData(data, e.info, &error)) {
        e.verdict = Verdict::Malformed;
        e.detail = error.empty() ? "invalid lobby data" : error;
        return e;
    }
    if (e.info.protocol != lobby::kProtocolVersion) {
        e.verdict = Verdict::WrongProtocol;
        e.detail = "host protocol " + Num(e.info.protocol) + ", yours " + Num(lobby::kProtocolVersion);
        return e;
    }
    if (e.info.tag != me.tag) {
        e.verdict = Verdict::WrongPassword;
        e.detail = "password tag differs";
        return e;
    }
    e.contentDiffers = e.info.fingerprint != me.fingerprint;
    if (e.contentDiffers && me.requireSameContent) {
        e.verdict = Verdict::ContentDiffers;
        e.detail = "host content fp " + ToHex(e.info.fingerprint.data(), 4) + " (" + e.info.modSummary + "), yours " +
                   ToHex(me.fingerprint.data(), 4);
        return e;
    }
    if (!SessionInfoPointsAt(e.info.sessionInfo, lobbyId)) {
        e.verdict = Verdict::InfoMismatch;
        e.detail = SessionInfoMentions(e.info.sessionInfo, lobbyId)
                       ? "session info layout differs from the expected one (verify in game): " +
                             ToHex(e.info.sessionInfo.data(), e.info.sessionInfo.size())
                       : "session info points at another lobby";
        return e;
    }
    e.verdict = Verdict::Ok;
    e.detail = e.contentDiffers ? "ok, but content differs (require_same_content is off)" : "ok";
    return e;
}

Selection Select(const std::vector<std::pair<uint64_t, std::map<std::string, std::string>>>& lobbies,
                 const LocalIdentity& me) {
    Selection s;
    s.all.reserve(lobbies.size());
    for (const auto& l : lobbies) {
        Evaluation e = Evaluate(l.first, l.second, me);
        switch (e.verdict) {
            case Verdict::Ok: ++s.ok; break;
            case Verdict::ContentDiffers: ++s.contentDiffers; break;
            case Verdict::WrongProtocol: ++s.wrongProtocol; break;
            case Verdict::WrongPassword: ++s.wrongPassword; break;
            case Verdict::InfoMismatch: ++s.mismatch; break;
            case Verdict::Malformed:
            case Verdict::NotALobby: ++s.malformed; break;
        }
        if (e.verdict == Verdict::Ok && s.chosen < 0) s.chosen = static_cast<int>(s.all.size());
        s.all.push_back(std::move(e));
    }
    return s;
}

std::string ExplainNoLobby(const Selection& s, size_t listed) {
    if (s.chosen >= 0) return std::string();
    if (listed == 0 || s.all.empty())
        return "No Kindred session found with your password. Is the host hosting, with the same password and the "
               "same Kindred version?";
    if (s.contentDiffers > 0)
        return "Found " + Num(s.contentDiffers) +
               " session(s) with your password, but the host's game content differs from yours (Seeker of Fire "
               "version/files?). Both players need identical files.";
    if (s.wrongProtocol > 0) return "Found a session from a different Kindred version: both players need the same version.";
    if (s.wrongPassword > 0) return "That session uses a different password than yours.";
    return "Found " + Num(s.all.size()) + " session(s), but their data was invalid (see kindred.log).";
}

// ---------------------------------------------------------------------------------------------------------------

uint64_t ParseConnectLobby(const std::string& cmd) {
    std::vector<std::string> tokens;
    std::string cur;
    for (char c : cmd) {
        if (std::isspace(static_cast<unsigned char>(c)) || c == '"') {
            if (!cur.empty()) tokens.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
        if (tokens.size() > 256) break;  // bounded
    }
    if (!cur.empty()) tokens.push_back(cur);
    for (size_t i = 0; i + 1 < tokens.size(); ++i) {
        std::string t = tokens[i];
        for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (t != "+connect_lobby") continue;
        const std::string& v = tokens[i + 1];
        if (v.empty() || v.size() > 20) return 0;
        uint64_t id = 0;
        for (char c : v) {
            if (c < '0' || c > '9') return 0;
            const uint64_t d = static_cast<uint64_t>(c - '0');
            if (id > (UINT64_MAX - d) / 10) return 0;
            id = id * 10 + d;
        }
        return IsLobbyId(id) ? id : 0;
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------

RosterTracker::Diff RosterTracker::Update(const std::vector<PeerId>& members, PeerId self) {
    std::set<PeerId> now;
    for (PeerId p : members) {
        if (p == 0 || p == self) continue;
        if (now.size() >= kMaxMembers) break;
        now.insert(p);
    }
    Diff d;
    for (PeerId p : now)
        if (!members_.count(p)) d.joined.push_back(p);
    for (PeerId p : members_)
        if (!now.count(p)) d.left.push_back(p);
    members_ = std::move(now);
    return d;
}

AcceptPolicy::Decision AcceptPolicy::OnRequest(PeerId remote, uint64_t nowMs) {
    if (remote == 0) return Decision::Ignore;
    if (Allowed(remote)) {
        deferred_.erase(remote);
        return Decision::Accept;
    }
    for (auto it = deferred_.begin(); it != deferred_.end();) it = it->second <= nowMs ? deferred_.erase(it) : ++it;
    if (!deferred_.count(remote) && deferred_.size() >= kMaxDeferred) return Decision::Ignore;
    deferred_[remote] = nowMs + kDeferMs;
    return Decision::Defer;
}

std::vector<PeerId> AcceptPolicy::TakeAllowed(uint64_t nowMs) {
    std::vector<PeerId> out;
    for (auto it = deferred_.begin(); it != deferred_.end();) {
        if (Allowed(it->first)) {
            out.push_back(it->first);
            it = deferred_.erase(it);
        } else if (it->second <= nowMs) {
            it = deferred_.erase(it);
        } else {
            ++it;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Flow

const char* ToString(Phase p) {
    switch (p) {
        case Phase::Idle: return "idle";
        case Phase::HostCreating: return "host_creating";
        case Phase::HostPublishing: return "host_publishing";
        case Phase::Hosting: return "hosting";
        case Phase::GuestSearching: return "guest_searching";
        case Phase::GuestFetching: return "guest_fetching";
        case Phase::GuestJoining: return "guest_joining";
        case Phase::GuestConnected: return "guest_connected";
    }
    return "?";
}

const char* ToString(Cmd c) {
    switch (c) {
        case Cmd::Log: return "log";
        case Cmd::Notify: return "notify";
        case Cmd::CreateHostSession: return "create_host_session";
        case Cmd::PublishLobby: return "publish_lobby";
        case Cmd::PollRoster: return "poll_roster";
        case Cmd::RequestLobbyList: return "request_lobby_list";
        case Cmd::RequestLobbyData: return "request_lobby_data";
        case Cmd::FeedGuestFactory: return "feed_guest_factory";
        case Cmd::StartGuestSession: return "start_guest_session";
        case Cmd::CreateHostController: return "create_host_controller";
        case Cmd::Kick: return "kick";
        case Cmd::StopKindred: return "stop_kindred";
        case Cmd::LeaveGame: return "leave_game";
    }
    return "?";
}

void Flow::Enter(Phase p, uint64_t nowMs, uint64_t timeoutMs) {
    phase_ = p;
    deadlineMs_ = timeoutMs ? nowMs + timeoutMs : 0;
    gameIdleSinceMs_ = 0;
    if (p == Phase::Idle) {
        lobby_ = 0;
        publishAtMs_ = 0;
        publishTry_ = 0;
        rosterDirty_ = false;
    }
}

void Flow::Reset() {
    const Timings t = t_;
    *this = Flow(t);
}

Steps Flow::PressHost(uint64_t nowMs, Blocker b) {
    if (!idle()) return {Notify(Explain(Blocker::AlreadyInSession), true)};
    if (b != Blocker::None) return {Notify(Explain(b), true)};
    Steps out;
    if (invite_) {
        out.push_back(Log("pending invite to lobby " + Num(invite_) + " dropped (hosting instead)"));
        invite_ = 0;
    }
    Enter(Phase::HostCreating, nowMs, 0);
    out.push_back(Make(Cmd::CreateHostSession));
    return out;
}

Steps Flow::OnCreateResult(bool accepted, uint64_t nowMs) {
    if (phase_ != Phase::HostCreating) return {};
    if (!accepted) {
        Enter(Phase::Idle, nowMs, 0);
        return {Notify("The game refused to create a session (is another online activity running?).", true)};
    }
    deadlineMs_ = nowMs + t_.createTimeoutMs;
    return {Log("create host session accepted; waiting for Steam's lobby")};
}

Steps Flow::OnLobbyCreated(uint64_t lobby, bool ok, uint64_t nowMs) {
    if (phase_ != Phase::HostCreating)
        return {Log("lobby " + Num(lobby) + " created outside a Kindred host flow (" + ToString(phase_) + "): ignored")};
    if (!ok || lobby == 0) {
        Enter(Phase::Idle, nowMs, 0);
        return {Notify("Steam could not create the lobby; try again.", true)};
    }
    Enter(Phase::HostPublishing, nowMs, 0);
    lobby_ = lobby;
    publishTry_ = 0;
    publishAtMs_ = nowMs + t_.publishDelayMs;
    return {Log("lobby " + Num(lobby) + " created; publishing in " + Num(t_.publishDelayMs) + " ms")};
}

Steps Flow::OnPublishResult(PublishResult r, uint64_t nowMs) {
    if (phase_ != Phase::HostPublishing) return {};
    if (r == PublishResult::Ok) {
        Enter(Phase::Hosting, nowMs, 0);
        nextPollMs_ = nowMs;
        return {Notify("Hosting: your session is published. Guests with your password can join now.", false)};
    }
    if (r == PublishResult::NotYet && publishTry_ + 1 < t_.publishAttempts) {
        ++publishTry_;
        const uint64_t delay = t_.publishDelayMs << publishTry_;
        publishAtMs_ = nowMs + delay;
        return {Log("publish not possible yet; retry " + Num(publishTry_) + " in " + Num(delay) + " ms")};
    }
    Enter(Phase::Idle, nowMs, 0);
    return {Make(Cmd::StopKindred), Make(Cmd::LeaveGame),
            Notify("Could not publish the session (see kindred.log); it was closed.", true)};
}

Steps Flow::PressJoin(uint64_t nowMs, Blocker b) {
    if (!idle()) return {Notify(Explain(Blocker::AlreadyInSession), true)};
    if (b != Blocker::None) return {Notify(Explain(b), true)};
    Steps out;
    if (invite_) {
        out.push_back(Log("pending invite to lobby " + Num(invite_) + " dropped (searching instead)"));
        invite_ = 0;
    }
    Enter(Phase::GuestSearching, nowMs, t_.searchTimeoutMs);
    out.push_back(Log("searching for sessions with your password"));
    out.push_back(Make(Cmd::RequestLobbyList));
    return out;
}

Steps Flow::Choose(const Selection& s, size_t listed, uint64_t nowMs) {
    Steps out;
    out.push_back(Log(Num(listed) + " lobby(ies) listed, " + Num(s.ok) + " usable"));
    for (const Evaluation& e : s.all)
        out.push_back(Log("  lobby " + Num(e.lobby) + ": " + ToString(e.verdict) + " (" + e.detail + ")"));
    if (s.chosen < 0) {
        Enter(Phase::Idle, nowMs, 0);
        out.push_back(Notify(ExplainNoLobby(s, listed), true));
        return out;
    }
    const Evaluation& e = s.all[static_cast<size_t>(s.chosen)];
    Enter(Phase::GuestJoining, nowMs, t_.joinTimeoutMs);
    lobby_ = e.lobby;
    out.push_back(Log("joining lobby " + Num(e.lobby) + " (" + e.info.modSummary + ")"));
    Step feed = Make(Cmd::FeedGuestFactory, e.lobby);
    feed.bytes = e.info.sessionInfo;
    out.push_back(std::move(feed));
    return out;
}

Steps Flow::OnLobbyList(const std::vector<std::pair<uint64_t, std::map<std::string, std::string>>>& lobbies,
                        const LocalIdentity& me, uint64_t nowMs) {
    if (phase_ != Phase::GuestSearching) return {};
    return Choose(Select(lobbies, me), lobbies.size(), nowMs);
}

Steps Flow::OnLobbyListFailed(const char* why, uint64_t nowMs) {
    if (phase_ != Phase::GuestSearching) return {};
    Enter(Phase::Idle, nowMs, 0);
    return {Notify(std::string("The session search failed (") + (why ? why : "?") + "); try again.", true)};
}

Steps Flow::Invite(uint64_t lobby, uint64_t nowMs, const char* source) {
    const std::string src = source ? source : "invite";
    if (!IsLobbyId(lobby)) return {Log(src + ": " + Num(lobby) + " is not a lobby id; ignored")};
    if (guest() && lobby_ == lobby) return {Log(src + ": already joining lobby " + Num(lobby))};
    if (!idle())
        return {Notify("Invite received, but you are already in a session: leave it first, then accept the invite again.", true)};
    invite_ = lobby;
    inviteSource_ = src;
    inviteExpiryMs_ = nowMs + t_.inviteExpiryMs;
    inviteNextMs_ = nowMs;
    inviteLastBlocker_ = Blocker::None;
    return {Log(src + ": lobby " + Num(lobby) + "; joining as soon as possible")};
}

Steps Flow::OnLobbyData(uint64_t lobby, bool success, const std::map<std::string, std::string>& data,
                        const LocalIdentity& me, uint64_t nowMs) {
    if (phase_ != Phase::GuestFetching || lobby != lobby_) return {};
    if (!success) {
        Enter(Phase::Idle, nowMs, 0);
        return {Notify("Could not read the invited session (it may be closed).", true)};
    }
    return Choose(Select({{lobby, data}}, me), 1, nowMs);
}

Steps Flow::OnGuestFactory(bool created, uint64_t nowMs) {
    if (phase_ != Phase::GuestJoining) return {};
    if (created) return {Log("guest controller created; waiting for Steam to enter lobby " + Num(lobby_))};
    Enter(Phase::Idle, nowMs, 0);
    return {Notify("The game refused to start joining (another multiplayer activity is active?).", true)};
}

Steps Flow::OnLobbyEnter(uint64_t lobby, bool success, uint64_t nowMs) {
    if (phase_ != Phase::GuestJoining) return {};
    if (lobby != lobby_) return {Log("entered lobby " + Num(lobby) + ", but joining " + Num(lobby_) + ": ignored")};
    if (!success) return EndGuest("Steam could not enter the session's lobby (full or closed?).", false, true, nowMs);
    Enter(Phase::GuestConnected, nowMs, 0);
    lobby_ = lobby;
    return {Log("in lobby " + Num(lobby) + "; starting the Kindred handshake with its owner"),
            Make(Cmd::StartGuestSession, lobby)};
}

Steps Flow::OnGuestStartFailed(const char* why, uint64_t nowMs) {
    if (phase_ != Phase::GuestConnected) return {};
    return EndGuest(std::string("Could not start the Kindred handshake (") + (why ? why : "?") + ").", true, true, nowMs);
}

Steps Flow::EndGuest(const std::string& why, bool leaveGame, bool problem, uint64_t nowMs) {
    Steps out;
    out.push_back(Make(Cmd::StopKindred));
    if (leaveGame) out.push_back(Make(Cmd::LeaveGame));
    out.push_back(Notify(why, problem));
    Enter(Phase::Idle, nowMs, 0);
    return out;
}

Steps Flow::OnHostController(PeerId guest, bool created, uint64_t /*nowMs*/) {
    if (phase_ != Phase::Hosting) return {};
    if (created) return {Notify("A guest passed Kindred's checks; the game is summoning them (" + Num(guest) + ").", false)};
    return {Make(Cmd::Kick, guest),
            Notify("The game could not create a summon for guest " + Num(guest) + "; they were removed.", true)};
}

Steps Flow::OnSessionEvent(const Event& e, uint64_t nowMs) {
    const std::string why = std::string(core::ToString(e.reason)) + (e.detail.empty() ? "" : ": " + e.detail);
    if (phase_ == Phase::Hosting) {
        switch (e.type) {
            case EventType::PeerAccepted:
                return {Log("peer " + Num(e.peer) + " passed the handshake (slot " + Num(e.slot) + ")"),
                        Make(Cmd::CreateHostController, e.peer)};
            case EventType::PeerRejected:
                return {Log("peer " + Num(e.peer) + " refused: " + why + Hint(e.reason))};
            case EventType::PeerLeft:
                // TODO: if the game still has a controller for this peer, it is left to the game: Kindred doesn't
                // poke game state it doesn't understand yet.
                return {Log("peer " + Num(e.peer) + " left: " + why)};
            default:
                return {};
        }
    }
    if (phase_ == Phase::GuestConnected) {
        switch (e.type) {
            case EventType::Welcomed:
                return {Notify("Joined the host's session (slot " + Num(e.slot) + ").", false)};
            case EventType::Rejected:
                return EndGuest("The host refused to let you in: " + why + Hint(e.reason), true, true, nowMs);
            case EventType::HostLost:
                return EndGuest("The session ended: " + why, true, true, nowMs);
            default:
                return {};
        }
    }
    return {};
}

Steps Flow::OnGameHostJoinState(uint32_t state, uint64_t nowMs) {
    if (phase_ != Phase::Hosting && phase_ != Phase::GuestConnected) {
        gameIdleSinceMs_ = 0;
        return {};
    }
    if (state != 0) {
        gameIdleSinceMs_ = 0;
        return {};
    }
    if (gameIdleSinceMs_ == 0) {
        gameIdleSinceMs_ = nowMs;
        return {};
    }
    if (gameIdleSinceMs_ != UINT64_MAX && nowMs - gameIdleSinceMs_ >= t_.gameIdleGraceMs) {
        gameIdleSinceMs_ = UINT64_MAX;  // report once per idle stretch
        // Observation only: whether host/join state 0 really means "session over" while hosting or joined is not
        // known yet (VERIFY IN GAME). Ending the Kindred session on a guess could break working sessions.
        return {Log(std::string("the game's host/join state has been idle for ") + Num(t_.gameIdleGraceMs) +
                    " ms while " + ToString(phase_) + " (verify in game: does this mean the session ended?)")};
    }
    return {};
}

Steps Flow::PressLeave(uint64_t nowMs, bool gameInSession) {
    Steps out;
    switch (phase_) {
        case Phase::Idle:
            if (invite_) {
                out.push_back(Log("pending invite to lobby " + Num(invite_) + " cancelled"));
                invite_ = 0;
            }
            if (gameInSession) {
                out.push_back(Make(Cmd::LeaveGame));
                out.push_back(Notify("Left the game's session.", false));
            } else if (out.empty()) {
                out.push_back(Notify("Not in a session.", true));
            }
            return out;
        case Phase::GuestSearching:
        case Phase::GuestFetching:
            Enter(Phase::Idle, nowMs, 0);
            return {Notify("Search cancelled.", false)};
        default:
            Enter(Phase::Idle, nowMs, 0);
            return {Make(Cmd::StopKindred), Make(Cmd::LeaveGame), Notify("Left the session.", false)};
    }
}

Steps Flow::Tick(uint64_t nowMs, Blocker joinBlocker) {
    Steps out;
    if (deadlineMs_ && nowMs >= deadlineMs_) {
        deadlineMs_ = 0;
        switch (phase_) {
            case Phase::HostCreating:
                Enter(Phase::Idle, nowMs, 0);
                out.push_back(Notify("The game did not create a lobby in time. If it is stuck, press the leave key and try again.", true));
                break;
            case Phase::GuestSearching:
                Enter(Phase::Idle, nowMs, 0);
                out.push_back(Notify("The session search timed out; try again.", true));
                break;
            case Phase::GuestFetching:
                Enter(Phase::Idle, nowMs, 0);
                out.push_back(Notify("The invited session didn't answer in time (it may be closed).", true));
                break;
            case Phase::GuestJoining:
                return EndGuest("Joining timed out.", true, true, nowMs);
            default:
                break;
        }
    }
    if (phase_ == Phase::HostPublishing && publishAtMs_ && nowMs >= publishAtMs_) {
        publishAtMs_ = 0;  // until OnPublishResult
        out.push_back(Make(Cmd::PublishLobby, lobby_));
    }
    if (phase_ == Phase::Hosting && (rosterDirty_ || nowMs >= nextPollMs_)) {
        rosterDirty_ = false;
        nextPollMs_ = nowMs + t_.rosterPollMs;
        out.push_back(Make(Cmd::PollRoster, lobby_));
    }
    if (phase_ == Phase::Idle && invite_ && nowMs >= inviteNextMs_) {
        if (nowMs >= inviteExpiryMs_) {
            invite_ = 0;
            out.push_back(Notify("The invite expired before the game was ready; accept it again.", true));
        } else if (joinBlocker == Blocker::None) {
            const uint64_t lobby = invite_;
            invite_ = 0;
            Enter(Phase::GuestFetching, nowMs, t_.dataTimeoutMs);
            lobby_ = lobby;
            out.push_back(Log(inviteSource_ + ": reading lobby " + Num(lobby)));
            out.push_back(Make(Cmd::RequestLobbyData, lobby));
        } else if (IsTransient(joinBlocker)) {
            inviteNextMs_ = nowMs + t_.inviteRetryMs;
            if (joinBlocker != inviteLastBlocker_)
                out.push_back(Log(inviteSource_ + ": waiting (" + ToString(joinBlocker) + ")"));
            inviteLastBlocker_ = joinBlocker;
        } else {
            invite_ = 0;
            out.push_back(Notify(std::string("Can't join the invited session: ") + Explain(joinBlocker), true));
        }
    }
    return out;
}

}  // namespace kindred::core::flow
