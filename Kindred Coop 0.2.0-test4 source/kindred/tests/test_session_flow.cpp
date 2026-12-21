// core::flow: preconditions, lobby selection, accept policy, roster diffs and the host/guest flow with its timers.
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "core/lobby.h"
#include "core/session_flow.h"

using namespace kindred::core;
using namespace kindred::core::flow;

namespace {

constexpr uint64_t kLobbyA = (8ull << 52) | 0x0000000100001234ull;
constexpr uint64_t kLobbyB = (8ull << 52) | 0x0000000100005678ull;
constexpr uint64_t kUser1 = 0x0110000100000001ull;
constexpr uint64_t kUser2 = (1ull << 52) | 0x0000000100000002ull;
constexpr uint64_t kUser3 = (1ull << 52) | 0x0000000100000003ull;

std::vector<uint8_t> SessionInfoFor(uint64_t lobby) {
    std::vector<uint8_t> v(16, 0);
    const char magic[] = {'N', 'X', 'R', 'V', 0x64, 0, 0, 0};
    v.insert(v.end(), magic, magic + 8);
    const char16_t name[] = u"Host";
    for (char16_t c : name) {  // includes the terminator
        v.push_back(static_cast<uint8_t>(c & 0xFF));
        v.push_back(static_cast<uint8_t>(c >> 8));
    }
    for (int i = 0; i < 8; ++i) v.push_back(static_cast<uint8_t>(kUser1 >> (8 * i)));
    v.push_back(8);
    v.push_back(0);
    for (int i = 0; i < 8; ++i) v.push_back(static_cast<uint8_t>(lobby >> (8 * i)));
    return v;
}

LocalIdentity Me(const std::string& password = "praise the sun") {
    LocalIdentity me;
    me.tag = lobby::PasswordTag(password);
    me.fingerprint.fill(0x5F);
    me.requireSameContent = true;
    return me;
}

std::map<std::string, std::string> DataFor(uint64_t lobbyId, const std::string& password = "praise the sun",
                                           uint8_t fp = 0x5F) {
    lobby::LobbyInfo info;
    info.tag = lobby::PasswordTag(password);
    info.fingerprint.fill(fp);
    info.sessionInfo = SessionInfoFor(lobbyId);
    info.modSummary = "SoF 2.1.6";
    std::map<std::string, std::string> m;
    for (const auto& kv : lobby::FormatLobbyData(info)) m[kv.first] = kv.second;
    return m;
}

Preconditions AllGood() {
    Preconditions p;
    p.supportedBuild = p.symbolsResolved = p.steamReady = p.randomReady = p.hasPassword = p.contentReady = true;
    p.managerExists = true;
    p.systemState = kSystemStateReady;
    return p;
}

bool Has(const Steps& s, Cmd c) {
    for (const Step& st : s)
        if (st.cmd == c) return true;
    return false;
}
const Step* Get(const Steps& s, Cmd c) {
    for (const Step& st : s)
        if (st.cmd == c) return &st;
    return nullptr;
}
bool HasProblem(const Steps& s) {
    for (const Step& st : s)
        if (st.cmd == Cmd::Notify && st.problem) return true;
    return false;
}

}  // namespace

// ---- preconditions ----

TEST(flow_preconditions_order) {
    CHECK(Check(AllGood()) == Blocker::None);
    Preconditions p = AllGood();
    p.hasPassword = false;
    p.contentReady = false;
    p.managerExists = false;
    CHECK(Check(p) == Blocker::NoPassword);  // permanent problems first
    p.hasPassword = true;
    CHECK(Check(p) == Blocker::ContentNotReady);
    p.contentReady = true;
    CHECK(Check(p) == Blocker::NoCharacter);
    p.managerExists = true;
    p.systemState = 3;
    CHECK(Check(p) == Blocker::SessionSystemBusy);
    p.systemState = kSystemStateReady;
    p.inSession = true;
    CHECK(Check(p) == Blocker::AlreadyInSession);

    p = AllGood(); p.supportedBuild = false; CHECK(Check(p) == Blocker::UnsupportedBuild);
    p = AllGood(); p.symbolsResolved = false; CHECK(Check(p) == Blocker::MissingSymbols);
    p = AllGood(); p.steamReady = false; CHECK(Check(p) == Blocker::NoSteam);
    p = AllGood(); p.randomReady = false; CHECK(Check(p) == Blocker::NoRandom);
    p = AllGood(); p.conflictingMod = true; CHECK(Check(p) == Blocker::ConflictingMod);
    p = AllGood(); p.networkBlocked = true; CHECK(Check(p) == Blocker::NetworkBlocked);

    CHECK(IsTransient(Blocker::NoCharacter));
    CHECK(IsTransient(Blocker::ContentNotReady));
    CHECK(!IsTransient(Blocker::NoPassword));
    CHECK(!IsTransient(Blocker::AlreadyInSession));
    for (int b = 0; b <= static_cast<int>(Blocker::AlreadyInSession); ++b) {
        CHECK(std::string(ToString(static_cast<Blocker>(b))) != "?");
        CHECK(std::string(Explain(static_cast<Blocker>(b))).size() > 3);
    }
}

// ---- lobby evaluation ----

TEST(flow_session_info_points_at) {
    const auto si = SessionInfoFor(kLobbyA);
    CHECK(SessionInfoPointsAt(si, kLobbyA));
    CHECK(!SessionInfoPointsAt(si, kLobbyB));
    CHECK(!SessionInfoPointsAt(si, 0));
    CHECK(SessionInfoMentions(si, kLobbyA));
    CHECK(!SessionInfoMentions(si, kLobbyB));
    std::vector<uint8_t> shortInfo(si.end() - 10, si.end());
    CHECK(!SessionInfoPointsAt(shortInfo, kLobbyA));  // too short to hold the values
    auto bad = si;
    bad[bad.size() - 10] = 7;  // key length != 8
    CHECK(!SessionInfoPointsAt(bad, kLobbyA));
    CHECK(SessionInfoMentions(bad, kLobbyA));
}

TEST(flow_evaluate_verdicts) {
    const LocalIdentity me = Me();
    CHECK(Evaluate(kLobbyA, DataFor(kLobbyA), me).verdict == Verdict::Ok);
    CHECK(Evaluate(kUser1, DataFor(kUser1), me).verdict == Verdict::NotALobby);
    CHECK(Evaluate(kLobbyA, {}, me).verdict == Verdict::Malformed);
    CHECK(Evaluate(kLobbyA, DataFor(kLobbyA, "other"), me).verdict == Verdict::WrongPassword);

    const Evaluation diff = Evaluate(kLobbyA, DataFor(kLobbyA, "praise the sun", 0x11), me);
    CHECK(diff.verdict == Verdict::ContentDiffers);
    CHECK(diff.contentDiffers);
    LocalIdentity lax = me;
    lax.requireSameContent = false;
    const Evaluation laxed = Evaluate(kLobbyA, DataFor(kLobbyA, "praise the sun", 0x11), lax);
    CHECK(laxed.verdict == Verdict::Ok);
    CHECK(laxed.contentDiffers);

    // A lobby whose session info sends the game to another lobby is refused.
    auto redirected = DataFor(kLobbyB);
    CHECK(Evaluate(kLobbyA, redirected, me).verdict == Verdict::InfoMismatch);

    auto future = DataFor(kLobbyA);
    future[lobby::kKeyProto] = "2";
    const Evaluation f = Evaluate(kLobbyA, future, me);
    CHECK(f.verdict == Verdict::WrongProtocol);
    future.erase(lobby::kKeyFingerprint);  // even with other keys broken, the protocol message wins
    CHECK(Evaluate(kLobbyA, future, me).verdict == Verdict::WrongProtocol);

    auto garbage = DataFor(kLobbyA);
    garbage[lobby::kKeyFingerprint] = "zz";
    CHECK(Evaluate(kLobbyA, garbage, me).verdict == Verdict::Malformed);
    garbage = DataFor(kLobbyA);
    garbage[lobby::kKeySessionInfo] = std::string(10000, 'a');
    CHECK(Evaluate(kLobbyA, garbage, me).verdict == Verdict::Malformed);
}

TEST(flow_select_first_valid_and_explain) {
    const LocalIdentity me = Me();
    Selection s = Select({{kLobbyA, DataFor(kLobbyA, "praise the sun", 0x11)}, {kLobbyB, DataFor(kLobbyB)}}, me);
    CHECK_EQ(s.chosen, 1);
    CHECK_EQ(s.contentDiffers, size_t(1));
    CHECK(ExplainNoLobby(s, 2).empty());

    s = Select({{kLobbyA, DataFor(kLobbyA, "praise the sun", 0x11)}}, me);
    CHECK_EQ(s.chosen, -1);
    CHECK(ExplainNoLobby(s, 1).find("Seeker of Fire") != std::string::npos);

    s = Select({}, me);
    CHECK(ExplainNoLobby(s, 0).find("No Kindred session") != std::string::npos);

    auto future = DataFor(kLobbyA);
    future[lobby::kKeyProto] = "9";
    s = Select({{kLobbyA, future}}, me);
    CHECK(ExplainNoLobby(s, 1).find("Kindred version") != std::string::npos);
}

TEST(flow_connect_lobby_parse) {
    const std::string id = std::to_string(kLobbyA);
    CHECK_EQ(ParseConnectLobby("\"C:\\Game\\DarkSoulsII.exe\" +connect_lobby " + id), kLobbyA);
    CHECK_EQ(ParseConnectLobby("game.exe +CONNECT_LOBBY   " + id + " -other"), kLobbyA);
    CHECK_EQ(ParseConnectLobby("game.exe +connect_lobby"), uint64_t(0));
    CHECK_EQ(ParseConnectLobby("game.exe +connect_lobby 12abc"), uint64_t(0));
    CHECK_EQ(ParseConnectLobby("game.exe +connect_lobby 99999999999999999999999"), uint64_t(0));
    CHECK_EQ(ParseConnectLobby("game.exe +connect_lobby 18446744073709551616"), uint64_t(0));  // overflow
    CHECK_EQ(ParseConnectLobby("game.exe +connect_lobby " + std::to_string(kUser1)), uint64_t(0));  // not a lobby
    CHECK_EQ(ParseConnectLobby(""), uint64_t(0));
}

// ---- roster + accept policy ----

TEST(flow_roster_diff) {
    RosterTracker r;
    auto d = r.Update({kUser1, kUser2, 0}, kUser1);
    CHECK_EQ(d.joined.size(), size_t(1));
    CHECK_EQ(d.joined[0], kUser2);
    CHECK(d.left.empty());
    d = r.Update({kUser1, kUser2}, kUser1);
    CHECK(d.empty());
    d = r.Update({kUser1, kUser3}, kUser1);
    CHECK_EQ(d.joined.size(), size_t(1));
    CHECK_EQ(d.left.size(), size_t(1));
    CHECK_EQ(d.left[0], kUser2);
    CHECK(r.Contains(kUser3));
    CHECK(!r.Contains(kUser1));
    std::vector<PeerId> many;
    for (uint64_t i = 1; i <= 100; ++i) many.push_back((1ull << 52) | i);
    r.Update(many, kUser1);
    CHECK_EQ(r.members().size(), RosterTracker::kMaxMembers);
}

TEST(flow_accept_policy) {
    AcceptPolicy p;
    p.SetAllowed({kUser2});
    CHECK(p.OnRequest(kUser2, 0) == AcceptPolicy::Decision::Accept);
    CHECK(p.OnRequest(0, 0) == AcceptPolicy::Decision::Ignore);
    CHECK(p.OnRequest(kUser3, 1000) == AcceptPolicy::Decision::Defer);  // not (yet) in the roster
    CHECK(p.TakeAllowed(2000).empty());
    p.SetAllowed({kUser2, kUser3});
    auto now = p.TakeAllowed(3000);
    CHECK_EQ(now.size(), size_t(1));
    CHECK_EQ(now[0], kUser3);
    CHECK_EQ(p.DeferredCount(), size_t(0));

    // Deferred requests expire; the set is bounded.
    CHECK(p.OnRequest(kUser1, 0) == AcceptPolicy::Decision::Defer);
    CHECK(p.TakeAllowed(AcceptPolicy::kDeferMs + 1).empty());
    CHECK_EQ(p.DeferredCount(), size_t(0));
    for (uint64_t i = 0; i < AcceptPolicy::kMaxDeferred; ++i)
        CHECK(p.OnRequest((1ull << 52) | (1000 + i), 10) == AcceptPolicy::Decision::Defer);
    CHECK(p.OnRequest((1ull << 52) | 5000, 10) == AcceptPolicy::Decision::Ignore);
}

// ---- host flow ----

TEST(flow_host_happy_path) {
    Flow f;
    uint64_t now = 1000;
    Steps s = f.PressHost(now, Blocker::None);
    CHECK(Has(s, Cmd::CreateHostSession));
    CHECK(f.phase() == Phase::HostCreating);
    CHECK(f.OnCreateResult(true, now).size() == 1);
    s = f.OnLobbyCreated(kLobbyA, true, now + 250);
    CHECK(f.phase() == Phase::HostPublishing);
    CHECK_EQ(f.lobby(), kLobbyA);
    CHECK(!Has(f.Tick(now + 1000, Blocker::None), Cmd::PublishLobby));  // publish delay
    s = f.Tick(now + 1800, Blocker::None);
    CHECK(Has(s, Cmd::PublishLobby));
    CHECK_EQ(Get(s, Cmd::PublishLobby)->id, kLobbyA);
    CHECK(!Has(f.Tick(now + 1900, Blocker::None), Cmd::PublishLobby));  // once, until the result
    s = f.OnPublishResult(PublishResult::Ok, now + 1900);
    CHECK(f.phase() == Phase::Hosting);
    CHECK(!HasProblem(s));
    CHECK(Has(f.Tick(now + 1900, Blocker::None), Cmd::PollRoster));
    CHECK(!Has(f.Tick(now + 2000, Blocker::None), Cmd::PollRoster));
    CHECK(Has(f.Tick(now + 2900, Blocker::None), Cmd::PollRoster));
    f.RosterDirty();
    CHECK(Has(f.Tick(now + 2901, Blocker::None), Cmd::PollRoster));

    Event accepted;
    accepted.type = EventType::PeerAccepted;
    accepted.peer = kUser2;
    accepted.slot = 1;
    s = f.OnSessionEvent(accepted, now + 3000);
    CHECK(Has(s, Cmd::CreateHostController));
    CHECK_EQ(Get(s, Cmd::CreateHostController)->id, kUser2);
    s = f.OnHostController(kUser2, false, now + 3000);
    CHECK(Has(s, Cmd::Kick));
    CHECK(HasProblem(s));
    Event left;
    left.type = EventType::PeerLeft;
    left.peer = kUser2;
    s = f.OnSessionEvent(left, now + 4000);
    CHECK(!Has(s, Cmd::LeaveGame));  // the game keeps its own state

    s = f.PressLeave(now + 5000, true);
    CHECK(Has(s, Cmd::StopKindred));
    CHECK(Has(s, Cmd::LeaveGame));
    CHECK(f.idle());
}

TEST(flow_host_failures) {
    Flow f;
    Steps s = f.PressHost(0, Blocker::NoPassword);
    CHECK(HasProblem(s));
    CHECK(f.idle());

    f.PressHost(0, Blocker::None);
    s = f.OnCreateResult(false, 0);
    CHECK(HasProblem(s));
    CHECK(f.idle());

    f.PressHost(0, Blocker::None);
    f.OnCreateResult(true, 0);
    s = f.Tick(Timings{}.createTimeoutMs + 1, Blocker::None);
    CHECK(HasProblem(s));
    CHECK(f.idle());

    f.PressHost(0, Blocker::None);
    f.OnCreateResult(true, 0);
    s = f.OnLobbyCreated(kLobbyA, false, 10);
    CHECK(HasProblem(s));
    CHECK(f.idle());

    // A lobby created while not hosting (the game's own) is ignored.
    s = f.OnLobbyCreated(kLobbyA, true, 10);
    CHECK(f.idle());
    CHECK(!HasProblem(s));

    // Publishing retries with doubling delays, then gives up and closes the session.
    f.PressHost(0, Blocker::None);
    f.OnCreateResult(true, 0);
    f.OnLobbyCreated(kLobbyA, true, 0);
    uint64_t now = 0;
    int publishes = 0;
    for (int i = 0; i < 200 && f.phase() == Phase::HostPublishing; ++i) {
        now += 500;
        s = f.Tick(now, Blocker::None);
        if (Has(s, Cmd::PublishLobby)) {
            ++publishes;
            s = f.OnPublishResult(PublishResult::NotYet, now);
        }
    }
    CHECK_EQ(publishes, static_cast<int>(Timings{}.publishAttempts));
    CHECK(Has(s, Cmd::LeaveGame));
    CHECK(f.idle());

    f.PressHost(0, Blocker::None);
    CHECK(HasProblem(f.PressHost(0, Blocker::None)));  // already hosting
    CHECK(HasProblem(f.PressJoin(0, Blocker::None)));
}

// ---- guest flow ----

TEST(flow_guest_happy_path) {
    Flow f;
    const LocalIdentity me = Me();
    Steps s = f.PressJoin(0, Blocker::None);
    CHECK(Has(s, Cmd::RequestLobbyList));
    CHECK(f.phase() == Phase::GuestSearching);
    s = f.OnLobbyList({{kLobbyA, DataFor(kLobbyA, "praise the sun", 0x11)}, {kLobbyB, DataFor(kLobbyB)}}, me, 100);
    CHECK(f.phase() == Phase::GuestJoining);
    const Step* feed = Get(s, Cmd::FeedGuestFactory);
    CHECK(feed != nullptr);
    if (feed) {
        CHECK_EQ(feed->id, kLobbyB);
        CHECK(feed->bytes == SessionInfoFor(kLobbyB));
    }
    f.OnGuestFactory(true, 100);
    CHECK(f.OnLobbyEnter(kLobbyA, true, 200).size() == 1);  // another lobby: ignored
    CHECK(f.phase() == Phase::GuestJoining);
    s = f.OnLobbyEnter(kLobbyB, true, 300);
    CHECK(Has(s, Cmd::StartGuestSession));
    CHECK(f.phase() == Phase::GuestConnected);
    CHECK(f.OnLobbyEnter(kLobbyB, true, 301).empty());  // duplicate (game hook + broadcast)

    Event welcomed;
    welcomed.type = EventType::Welcomed;
    welcomed.slot = 1;
    s = f.OnSessionEvent(welcomed, 400);
    CHECK(!HasProblem(s));
    CHECK(f.phase() == Phase::GuestConnected);

    Event lost;
    lost.type = EventType::HostLost;
    lost.reason = Reason::Timeout;
    s = f.OnSessionEvent(lost, 500);
    CHECK(Has(s, Cmd::StopKindred));
    CHECK(Has(s, Cmd::LeaveGame));
    CHECK(f.idle());
}

TEST(flow_guest_failures) {
    const LocalIdentity me = Me();
    Flow f;
    f.PressJoin(0, Blocker::None);
    Steps s = f.OnLobbyList({}, me, 10);
    CHECK(HasProblem(s));
    CHECK(f.idle());

    f.PressJoin(0, Blocker::None);
    s = f.Tick(Timings{}.searchTimeoutMs, Blocker::None);
    CHECK(HasProblem(s));
    CHECK(f.idle());
    CHECK(f.OnLobbyList({{kLobbyA, DataFor(kLobbyA)}}, me, 20).empty());  // late result ignored

    f.PressJoin(0, Blocker::None);
    f.OnLobbyList({{kLobbyA, DataFor(kLobbyA)}}, me, 0);
    s = f.OnGuestFactory(false, 0);
    CHECK(HasProblem(s));
    CHECK(f.idle());

    f.PressJoin(0, Blocker::None);
    f.OnLobbyList({{kLobbyA, DataFor(kLobbyA)}}, me, 0);
    f.OnGuestFactory(true, 0);
    s = f.Tick(Timings{}.joinTimeoutMs, Blocker::None);
    CHECK(Has(s, Cmd::LeaveGame));
    CHECK(f.idle());

    f.PressJoin(0, Blocker::None);
    f.OnLobbyList({{kLobbyA, DataFor(kLobbyA)}}, me, 0);
    f.OnGuestFactory(true, 0);
    s = f.OnLobbyEnter(kLobbyA, false, 10);
    CHECK(HasProblem(s));
    CHECK(!Has(s, Cmd::LeaveGame));  // the game's controller handles its own failed join
    CHECK(f.idle());

    f.PressJoin(0, Blocker::None);
    f.OnLobbyList({{kLobbyA, DataFor(kLobbyA)}}, me, 0);
    f.OnGuestFactory(true, 0);
    f.OnLobbyEnter(kLobbyA, true, 10);
    Event rejected;
    rejected.type = EventType::Rejected;
    rejected.reason = Reason::ContentMismatch;
    s = f.OnSessionEvent(rejected, 20);
    CHECK(Has(s, Cmd::LeaveGame));
    CHECK(HasProblem(s));
    const Step* n = Get(s, Cmd::Notify);
    CHECK(n && n->text.find("Seeker of Fire") != std::string::npos);
    CHECK(f.idle());

    f.PressJoin(0, Blocker::None);
    f.OnLobbyList({{kLobbyA, DataFor(kLobbyA)}}, me, 0);
    f.OnGuestFactory(true, 0);
    f.OnLobbyEnter(kLobbyA, true, 10);
    s = f.OnGuestStartFailed("no owner", 11);
    CHECK(Has(s, Cmd::LeaveGame));
    CHECK(f.idle());

    // Leaving while searching only cancels (nothing in the game yet).
    f.PressJoin(0, Blocker::None);
    s = f.PressLeave(5, false);
    CHECK(!Has(s, Cmd::LeaveGame));
    CHECK(f.idle());
    s = f.PressLeave(5, false);
    CHECK(HasProblem(s));  // not in a session
    s = f.PressLeave(5, true);
    CHECK(Has(s, Cmd::LeaveGame));  // escape hatch: the game still has a session
}

TEST(flow_invite_waits_for_preconditions) {
    const LocalIdentity me = Me();
    Flow f;
    CHECK(f.Invite(kUser1, 0, "invite").size() == 1);  // not a lobby: logged, ignored
    CHECK_EQ(f.pendingInvite(), uint64_t(0));
    f.Invite(kLobbyA, 0, "+connect_lobby");
    CHECK_EQ(f.pendingInvite(), kLobbyA);
    Steps s = f.Tick(0, Blocker::NoCharacter);
    CHECK(!Has(s, Cmd::RequestLobbyData));
    CHECK(f.idle());
    s = f.Tick(500, Blocker::None);  // retry interval not reached
    CHECK(!Has(s, Cmd::RequestLobbyData));
    s = f.Tick(1000, Blocker::None);
    CHECK(Has(s, Cmd::RequestLobbyData));
    CHECK(f.phase() == Phase::GuestFetching);
    CHECK(f.OnLobbyData(kLobbyB, true, DataFor(kLobbyB), me, 1100).empty());  // other lobby
    s = f.OnLobbyData(kLobbyA, true, DataFor(kLobbyA), me, 1100);
    CHECK(Has(s, Cmd::FeedGuestFactory));
    CHECK(f.phase() == Phase::GuestJoining);

    // Wrong password on an invite: refused with a clear message.
    Flow g;
    g.Invite(kLobbyA, 0, "invite");
    g.Tick(0, Blocker::None);
    s = g.OnLobbyData(kLobbyA, true, DataFor(kLobbyA, "nope"), me, 10);
    CHECK(HasProblem(s));
    CHECK(Get(s, Cmd::Notify)->text.find("password") != std::string::npos);
    CHECK(g.idle());

    // Permanent blockers drop the invite; expiry drops it too.
    Flow h;
    h.Invite(kLobbyA, 0, "invite");
    s = h.Tick(0, Blocker::NoPassword);
    CHECK(HasProblem(s));
    CHECK_EQ(h.pendingInvite(), uint64_t(0));
    h.Invite(kLobbyA, 0, "invite");
    h.Tick(0, Blocker::NoCharacter);
    s = h.Tick(Timings{}.inviteExpiryMs, Blocker::NoCharacter);
    CHECK(HasProblem(s));
    CHECK_EQ(h.pendingInvite(), uint64_t(0));

    // Invite while in a session: refused.
    Flow k;
    k.PressHost(0, Blocker::None);
    s = k.Invite(kLobbyA, 0, "invite");
    CHECK(HasProblem(s));
    CHECK_EQ(k.pendingInvite(), uint64_t(0));

    // Fetch timeout.
    Flow m;
    m.Invite(kLobbyA, 0, "invite");
    m.Tick(0, Blocker::None);
    s = m.Tick(Timings{}.dataTimeoutMs, Blocker::None);
    CHECK(HasProblem(s));
    CHECK(m.idle());
}

TEST(flow_game_idle_is_observed_not_acted_on) {
    Flow f;
    f.PressHost(0, Blocker::None);
    f.OnCreateResult(true, 0);
    f.OnLobbyCreated(kLobbyA, true, 0);
    f.Tick(2000, Blocker::None);
    f.OnPublishResult(PublishResult::Ok, 2000);
    CHECK(f.OnGameHostJoinState(0, 3000).empty());
    Steps s = f.OnGameHostJoinState(0, 3000 + Timings{}.gameIdleGraceMs);
    CHECK_EQ(s.size(), size_t(1));
    CHECK(s[0].cmd == Cmd::Log);
    CHECK(f.OnGameHostJoinState(0, 20000).empty());  // once per idle stretch
    CHECK(f.phase() == Phase::Hosting);
    f.Reset();
    CHECK(f.idle());
    CHECK_EQ(f.lobby(), uint64_t(0));
}

TEST(flow_null_world_adapter) {
    NullWorldAdapter w;
    WorldAdapter& a = w;
    CHECK_EQ(a.CurrentMap(), 0u);
    a.Apply(Fact{});
    CHECK_EQ(w.applied(), uint64_t(1));
    for (int c = 0; c <= static_cast<int>(Cmd::LeaveGame); ++c) CHECK(std::string(ToString(static_cast<Cmd>(c))) != "?");
    for (int p = 0; p <= static_cast<int>(Phase::GuestConnected); ++p)
        CHECK(std::string(ToString(static_cast<Phase>(p))) != "?");
}
