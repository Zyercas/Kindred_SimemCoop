// Session feature: glue between core/session_flow (decisions), core/session (Kindred handshake), steam/ (lobbies,
// P2P) and features/session_game (the game's own session functions). See session.h for the player-facing flow.
//
// Everything here runs on the game thread (Tick, from the framework's SteamAPI_RunCallbacks hook), except Install
// (init thread: hooks only, no Steam, no game objects) and Shutdown (game thread, or the detach thread at exit).
// Every call into Steam or the game is fault-contained (steam:: and gamecalls:: use guard::); a contained fault
// disables the feature, whose Shutdown leaves the Kindred session and unregisters the Steam callbacks without
// touching game state that may be mid-change.
#include "features/session.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "core/bytes.h"
#include "core/config.h"
#include "core/lobby.h"
#include "core/protocol.h"
#include "core/session.h"
#include "core/session_flow.h"
#include "core/sha256.h"
#include "features/feature.h"
#include "features/mod_compat.h"
#include "features/session_game.h"
#include "game/layout.h"
#include "game/symbols.h"
#include "platform/game_thread.h"
#include "platform/log.h"
#include "steam/p2p_transport.h"
#include "steam/steam.h"

namespace kindred::session {

namespace {

namespace flow = core::flow;
namespace gc = gamecalls;
namespace L = game::layout;
using ull = unsigned long long;

constexpr int kMaxListResults = 50;
constexpr int kMaxLobbyMembers = 16;  // DS2 lobbies hold at most 4-6; bounds every member loop
constexpr uint64_t kStateLogMs = 1000;
constexpr int kMaxStepsPerExecute = 64;
constexpr int kMaxCallbacksPerTick = 128;

// ---- OS random (handshake nonces, session ids): BCryptGenRandom, loaded at runtime (no import-lib changes) ----
using BCryptGenRandom_t = LONG(WINAPI*)(void* alg, PUCHAR out, ULONG size, ULONG flags);
constexpr ULONG kUseSystemPreferredRng = 0x2;  // BCRYPT_USE_SYSTEM_PREFERRED_RNG
BCryptGenRandom_t g_genRandom = nullptr;

bool InitRandom() {
    HMODULE m = LoadLibraryW(L"bcrypt.dll");  // init thread, not under the loader lock
    if (m) g_genRandom = reinterpret_cast<BCryptGenRandom_t>(reinterpret_cast<void*>(GetProcAddress(m, "BCryptGenRandom")));
    if (!g_genRandom) return false;
    uint8_t probe[16];
    return g_genRandom(nullptr, probe, sizeof(probe), kUseSystemPreferredRng) >= 0;
}

void OsRandom(uint8_t* out, size_t size) {
    if (g_genRandom && size <= ULONG_MAX && g_genRandom(nullptr, out, static_cast<ULONG>(size), kUseSystemPreferredRng) >= 0)
        return;
    // Not expected after the probe in Install. Never crash: derive bytes from timers (weak, logged).
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) KLOG_ERROR("session: BCryptGenRandom failed; nonces are weak this run");
    static uint64_t counter = 0;
    size_t done = 0;
    while (done < size) {
        core::Sha256 h;
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        const uint64_t t = GetTickCount64(), c = ++counter;
        h.Update(&q, sizeof(q));
        h.Update(&t, sizeof(t));
        h.Update(&c, sizeof(c));
        const core::Digest d = h.Final();
        const size_t n = std::min(d.size(), size - done);
        memcpy(out + done, d.data(), n);
        done += n;
    }
}

// ---- non-blocking user notice: a message box on its own thread (never on the game thread), one at a time ----
std::atomic<bool> g_noticeOpen{false};

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

DWORD WINAPI NoticeThread(LPVOID p) {
    std::unique_ptr<std::wstring> text(static_cast<std::wstring*>(p));
    MessageBoxW(nullptr, text->c_str(), L"Kindred Co-op", MB_OK | MB_ICONWARNING | MB_TOPMOST);
    g_noticeOpen.store(false);
    return 0;
}

void ShowNoticeAsync(const std::string& utf8) {
    if (g_noticeOpen.exchange(true)) return;
    auto* text = new (std::nothrow) std::wstring(Widen(utf8 + "\n\nDetails are in Game\\kindred\\kindred.log."));
    if (!text) {
        g_noticeOpen.store(false);
        return;
    }
    if (HANDLE t = CreateThread(nullptr, 0, NoticeThread, text, 0, nullptr)) {
        CloseHandle(t);
    } else {
        delete text;
        g_noticeOpen.store(false);
    }
}

bool OwnsForeground() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

bool Pressed(int vk, bool& wasDown) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge && OwnsForeground();
}

int KeyOr(const std::string& name, int fallback) {
    const int vk = core::VirtualKeyFromName(name);
    return vk ? vk : fallback;
}

const char* KindName(gc::State::Kind k) {
    switch (k) {
        case gc::State::Kind::Guest: return " (guest)";
        case gc::State::Kind::Host: return " (host)";
        case gc::State::Kind::Unknown: return " (unknown type)";
        default: return "";
    }
}

bool IsPermanent(flow::Blocker b) {
    return b == flow::Blocker::UnsupportedBuild || b == flow::Blocker::MissingSymbols || b == flow::Blocker::NoRandom ||
           b == flow::Blocker::NoPassword || b == flow::Blocker::ConflictingMod || b == flow::Blocker::NetworkBlocked;
}

class Session final : public features::Feature {
public:
    Session(std::wstring modDir, core::Config config) : modDir_(std::move(modDir)), config_(std::move(config)) {
        transport_.SetFilter([this](core::PeerId p) { return AllowDatagram(p); });
    }
    const char* Name() const override { return kFeatureName; }

    bool Install() override {
        if (!game::IsSupportedBuild()) {
            KLOG_INFO("session: DarkSoulsII.exe isn't version 1.03, co-op sessions are off");
            return false;
        }
        // Only the call-result hooks are needed up front; every other symbol resolves when a key is pressed.
        if (!gc::InstallHooks(kFeatureName)) return false;
        randomReady_ = InitRandom();
        if (!randomReady_) KLOG_WARN("session: BCryptGenRandom unavailable; hosting and joining are off");
        tag_ = core::lobby::PasswordTag(config_.session.password);
        vkHost_ = KeyOr(config_.session.hostKey, VK_F9);
        vkJoin_ = KeyOr(config_.session.joinKey, VK_F10);
        vkLeave_ = KeyOr(config_.session.leaveKey, VK_F11);
        cmdLobby_ = flow::ParseConnectLobby(log::Utf8(GetCommandLineW()));
        KLOG_INFO("session: keys host %s / join %s / leave %s, max guests %d, password %s, P2P channel %d",
                  config_.session.hostKey.c_str(), config_.session.joinKey.c_str(), config_.session.leaveKey.c_str(),
                  config_.session.maxGuests, config_.session.HasPassword() ? "set" : "NOT SET",
                  steam::kKindredChannel);
        if (!config_.session.HasPassword())
            KLOG_WARN("session: no [session] password in kindred.ini: hosting and joining stay off until one is set");
        if (cmdLobby_) KLOG_INFO("session: started with +connect_lobby %llu", static_cast<ull>(cmdLobby_));
        return true;
    }

    void Tick(uint64_t now) override {
        if (shutdown_) return;
        if (gc::HookFaulted()) return Fail("fault in a Steam call-result detour");
        EnsureSteam(now);
        if (shutdown_) return;
        DrainLobbyResults(now);
        if (steamReady_) PumpSteamCallbacks(now);
        if (shutdown_) return;
        HandleKeys(now);
        if (shutdown_) return;
        PollList(now);
        if (shutdown_) return;
        PumpCore(now);
        if (shutdown_) return;
        // Preconditions for a pending invite, re-evaluated at most twice a second (they read game state).
        if (!flow_.pendingInvite()) {
            inviteBlocker_ = flow::Blocker::None;
        } else if (now >= nextInviteCheckMs_) {
            nextInviteCheckMs_ = now + 500;
            inviteBlocker_ = flow::Check(Gather(false, gc::Read()));
        }
        Execute(flow_.Tick(now, inviteBlocker_), now);
        if (shutdown_) return;
        if (now >= nextStateMs_) {
            nextStateMs_ = now + kStateLogMs;
            const gc::State st = gc::Read();
            LogChanges(st);
            Execute(flow_.OnGameHostJoinState(st.hostJoin, now), now);
            if (shutdown_) return;
        }
        LogPhase();
        if (!steam::Healthy()) Fail("fault in a Steam call");
    }

    void Shutdown() override {
        if (shutdown_) return;
        shutdown_ = true;
        // Leave Kindred's own session (Leave messages) only from the game thread with a healthy Steam layer; at
        // process detach just drop it. The game's session state is never touched here: it may be mid-change.
        const bool canSend = game_thread::IsCurrent() && steam::Healthy();
        const bool active = host_ || guest_ || !flow_.idle();
        StopKindred(canSend);
        steam::UnregisterCallbacks();
        flow_.Reset();
        if (active)
            KLOG_INFO("session: shut down (Kindred session %s; the game's own session was not touched)",
                      canSend ? "left" : "dropped");
    }

private:
    // ---- plumbing ----

    void Fail(const char* reason) {
        if (!shutdown_) features::Disable(this, reason);  // runs Shutdown()
    }

    bool EnsureSteam(uint64_t now) {
        if (steamReady_) return true;
        if (!steam::Init()) {
            if (!steam::Healthy()) Fail("fault while acquiring the Steam interfaces");
            return false;
        }
        const steam::SteamId self = steam::GetMySteamId();
        if (!steam::IsIndividual(self)) {
            if (!steam::Healthy()) Fail("fault in ISteamUser::GetSteamID");
            else if (!selfWarned_) KLOG_WARN("session: Steam returned no user id (%llu); retrying", static_cast<ull>(self));
            selfWarned_ = true;
            return false;
        }
        if (!steam::RegisterCallbacks()) {
            if (!steam::Healthy()) {
                Fail("fault while registering Steam callbacks");
                return false;
            }
            // Not fatal: the roster poll is the backstop for lobby updates; invites and P2P accepts won't work.
            KLOG_WARN("session: Steam callbacks unavailable (no invites, no P2P accepts by Kindred)");
        }
        self_ = self;
        std::string name = core::TruncateUtf8(steam::GetPersonaName(), core::kMaxPlayerName);
        if (name.empty() || !core::IsValidUtf8(name)) name = "Player";
        playerName_ = name;
        steamReady_ = true;
        KLOG_INFO("session: ready (Steam id %llu, thread %lu); host %s, join %s, leave %s", static_cast<ull>(self_),
                  GetCurrentThreadId(), config_.session.hostKey.c_str(), config_.session.joinKey.c_str(),
                  config_.session.leaveKey.c_str());
        if (cmdLobby_) {
            Execute(flow_.Invite(cmdLobby_, now, "+connect_lobby"), now);
            cmdLobby_ = 0;
        }
        return true;
    }

    flow::Preconditions Gather(bool host, const gc::State& st) {
        flow::Preconditions p;
        p.supportedBuild = game::IsSupportedBuild();
        p.symbolsResolved = host ? gc::HostSymbols() : gc::GuestSymbols();
        p.steamReady = steamReady_ && steam::Available();
        p.randomReady = randomReady_;
        p.hasPassword = config_.session.HasPassword();
        p.contentReady = features::ContentReady();
        p.conflictingMod = features::ConflictDetected(nullptr);
        p.networkBlocked = features::NetworkBlockedByModEngine();
        p.managerExists = st.managerExists;
        p.systemState = st.systemState;
        p.inSession = !flow_.idle() || st.hostJoin != L::kHostJoinIdle || host_ || guest_;
        return p;
    }

    void LogBlocker(flow::Blocker b) {
        if (b == flow::Blocker::None) return;
        KLOG_INFO("session: preconditions not met: %s", flow::ToString(b));
        if (b == flow::Blocker::ConflictingMod) {
            std::string why;
            features::ConflictDetected(&why);
            KLOG_INFO("session: conflicting mod: %s", why.c_str());
        } else if (b == flow::Blocker::ContentNotReady && !features::IsEnabled("mod_compat")) {
            KLOG_WARN("session: mod_compat is off, so the content fingerprint never becomes ready (see above)");
        }
        if (IsPermanent(b) && !noticeShown_.count(b)) {
            noticeShown_.insert(b);
            ShowNoticeAsync(flow::Explain(b));
        }
    }

    flow::LocalIdentity Identity() const {
        flow::LocalIdentity me;
        me.tag = tag_;
        me.fingerprint = features::ContentFingerprint();
        me.requireSameContent = features::RequireSameContent();
        return me;
    }

    core::SessionConfig BuildConfig(bool host) const {
        core::SessionConfig c;
        c.self = self_;
        c.password = config_.session.password;
        c.maxGuests = static_cast<uint8_t>(std::clamp(config_.session.maxGuests, 1, static_cast<int>(core::kMaxGuests)));
        c.modVersion = kModVersion;
        c.gameBuild = game::kBuildTimestamp;
        c.contentFingerprint = features::ContentFingerprint();
        c.playerName = playerName_;
        if (host) c.rules = core::EncodeRules(config_.rules);
        c.random = &OsRandom;
        return c;
    }

    // Executes steps (and the steps their results produce), bounded.
    void Execute(flow::Steps steps, uint64_t now) {
        std::deque<flow::Step> q(std::make_move_iterator(steps.begin()), std::make_move_iterator(steps.end()));
        for (int budget = kMaxStepsPerExecute; !q.empty() && budget > 0 && !shutdown_; --budget) {
            flow::Step s = std::move(q.front());
            q.pop_front();
            flow::Steps more = Do(s, now);
            if (shutdown_) return;
            if (!steam::Healthy()) return Fail("fault in a Steam call");
            LogPhase();
            q.insert(q.begin(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
        }
        if (!q.empty() && !shutdown_) KLOG_ERROR("session: step budget exhausted, %zu steps dropped", q.size());
    }

    flow::Steps Do(const flow::Step& s, uint64_t now) {
        KLOG_DEBUG("session: step %s %llu", flow::ToString(s.cmd), static_cast<ull>(s.id));
        switch (s.cmd) {
            case flow::Cmd::Log:
                KLOG_INFO("session: %s", s.text.c_str());
                return {};
            case flow::Cmd::Notify:
                if (s.problem) KLOG_WARN("NOTICE: %s", s.text.c_str());
                else KLOG_INFO("NOTICE: %s", s.text.c_str());
                MessageBeep(s.problem ? MB_ICONHAND : MB_OK);
                return {};
            case flow::Cmd::CreateHostSession: {
                bool accepted = false;
                if (!gc::CreateHostSession(accepted)) return Fail("fault in the game's create-host-session"), flow::Steps{};
                KLOG_INFO("session: create host session -> %s", accepted ? "started" : "refused by the game");
                return flow_.OnCreateResult(accepted, now);
            }
            case flow::Cmd::PublishLobby: return Publish(s.id, now);
            case flow::Cmd::PollRoster:
                RefreshRoster(now);
                return {};
            case flow::Cmd::RequestLobbyList: return StartListRequest(now);
            case flow::Cmd::RequestLobbyData: {
                if (steam::RequestLobbyData(s.id)) return {};  // answer: LobbyDataUpdate (505)
                // False also when the data is already cached locally: use what is there.
                const auto data = ReadLobbyData(s.id);
                return flow_.OnLobbyData(s.id, !data.empty(), data, Identity(), now);
            }
            case flow::Cmd::FeedGuestFactory: {
                bool created = false;
                std::string why;
                if (!gc::FeedGuestFactory(s.bytes, created, why)) return Fail("fault in the game's guest factory"), flow::Steps{};
                KLOG_INFO("session: guest factory (%zu bytes of session info) -> %s%s%s", s.bytes.size(),
                          created ? "controller created" : "no controller", why.empty() ? "" : ": ", why.c_str());
                return flow_.OnGuestFactory(created, now);
            }
            case flow::Cmd::StartGuestSession: return StartGuest(s.id, now);
            case flow::Cmd::CreateHostController: {
                bool created = false;
                if (!gc::CreateHostController(s.id, created)) return Fail("fault in the game's host factory"), flow::Steps{};
                return flow_.OnHostController(s.id, created, now);
            }
            case flow::Cmd::Kick:
                if (host_ && host_->Kick(s.id)) KLOG_INFO("session: kicked %llu", static_cast<ull>(s.id));
                return {};
            case flow::Cmd::StopKindred:
                StopKindred(true);
                return {};
            case flow::Cmd::LeaveGame: {
                // Only when the game shows a session (host/join state or an active controller): calling its
                // leave-session on an idle session manager is a path nobody has observed.
                const gc::State st = gc::Read();
                if (st.hostJoin == L::kHostJoinIdle && !st.controller) {
                    KLOG_INFO("session: the game shows no session (host/join 0, no controller); nothing to leave");
                    return {};
                }
                bool called = false;
                if (!gc::LeaveSession(called)) return Fail("fault in the game's leave-session"), flow::Steps{};
                if (called) KLOG_INFO("session: the game left its session");
                else KLOG_WARN("session: the game's leave-session is unavailable this run; the game will time out on its own");
                return {};
            }
        }
        return {};
    }

    // ---- host ----

    flow::Steps Publish(uint64_t lobby, uint64_t now) {
        std::vector<uint8_t> info;
        std::string why;
        if (!gc::BuildSessionInfo(info, why)) return Fail("fault while writing the session info"), flow::Steps{};
        if (info.empty()) {
            KLOG_INFO("session: session info not available yet (%s)", why.c_str());
            return flow_.OnPublishResult(flow::PublishResult::NotYet, now);
        }
        const std::string hex = core::ToHex(info.data(), info.size());
        if (!flow::SessionInfoMentions(info, lobby)) {
            KLOG_INFO("session: session info doesn't name lobby %llu yet: %s", static_cast<ull>(lobby), hex.c_str());
            return flow_.OnPublishResult(flow::PublishResult::NotYet, now);
        }
        if (!flow::SessionInfoPointsAt(info, lobby))
            KLOG_WARN("session: session info layout differs from the expected one (verify in game); guests will "
                      "refuse it: %s", hex.c_str());
        if (!host_) {
            host_ = std::make_unique<core::HostSession>(transport_, BuildConfig(true));
            if (!host_->Start(now)) {
                KLOG_ERROR("session: host config invalid: %s", core::ValidateConfig(host_->config(), true).c_str());
                host_.reset();
                return flow_.OnPublishResult(flow::PublishResult::Failed, now);
            }
            roster_.Reset();
            accept_.Clear();
        }
        const int limit = 1 + std::clamp(config_.session.maxGuests, 1, static_cast<int>(core::kMaxGuests));
        if (!steam::SetLobbyMemberLimit(lobby, limit)) KLOG_WARN("session: SetLobbyMemberLimit(%d) refused", limit);
        core::lobby::LobbyInfo li;
        li.tag = tag_;
        li.fingerprint = features::ContentFingerprint();
        li.sessionInfo = info;
        li.modSummary = core::lobby::SanitizeSummary(features::ContentSummary());
        for (const auto& kv : core::lobby::FormatLobbyData(li)) {
            if (!steam::SetLobbyData(lobby, kv.first.c_str(), kv.second.c_str())) {
                KLOG_ERROR("session: SetLobbyData(%s) refused by Steam", kv.first.c_str());
                host_->Stop();
                host_.reset();
                return flow_.OnPublishResult(flow::PublishResult::Failed, now);
            }
        }
        KLOG_INFO("HOST: lobby %llu published: protocol %u, tag %s, content fp %s (%s), session info %zu bytes %s",
                  static_cast<ull>(lobby), core::lobby::kProtocolVersion, tag_.c_str(),
                  core::ToHex(li.fingerprint.data(), 4).c_str(), li.modSummary.c_str(), info.size(), hex.c_str());
        return flow_.OnPublishResult(flow::PublishResult::Ok, now);
    }

    // Lobby members (bounded). Empty if Steam doesn't answer.
    std::vector<core::PeerId> LobbyMembers(uint64_t lobby) {
        std::vector<core::PeerId> members;
        const int n = std::min(steam::GetNumLobbyMembers(lobby), kMaxLobbyMembers);
        for (int i = 0; i < n; ++i)
            if (const steam::SteamId id = steam::GetLobbyMemberByIndex(lobby, i)) members.push_back(id);
        return members;
    }

    void RefreshRoster(uint64_t now) {
        const uint64_t lobby = flow_.lobby();
        if (!host_ || !lobby) return;
        const auto members = LobbyMembers(lobby);
        if (members.empty()) return;  // we (the owner) are always a member: Steam didn't answer
        const auto diff = roster_.Update(members, self_);
        for (core::PeerId p : diff.joined) {
            KLOG_INFO("session: lobby member %llu joined; waiting for their Kindred handshake", static_cast<ull>(p));
            host_->OnLobbyMemberJoined(p, now);
        }
        for (core::PeerId p : diff.left) {
            KLOG_INFO("session: lobby member %llu left", static_cast<ull>(p));
            host_->OnLobbyMemberLeft(p);
        }
        accept_.SetAllowed(roster_.members());
        for (core::PeerId p : accept_.TakeAllowed(now)) Accept(p, "now a lobby member");
    }

    // ---- guest ----

    flow::Steps StartListRequest(uint64_t now) {
        const std::string proto = std::to_string(core::lobby::kProtocolVersion);
        steam::AddLobbyStringFilter(core::lobby::kKeyProto, proto.c_str(), steam::LobbyComparison::Equal);
        steam::AddLobbyStringFilter(core::lobby::kKeyTag, tag_.c_str(), steam::LobbyComparison::Equal);
        steam::AddLobbyDistanceFilter(steam::LobbyDistance::Worldwide);
        steam::AddLobbyResultCountFilter(kMaxListResults);
        const steam::ApiCall call = steam::RequestLobbyList();
        if (!listCall_.Start(call, now, flow::Timings{}.searchTimeoutMs))
            return flow_.OnLobbyListFailed("Steam refused the request", now);
        KLOG_INFO("session: lobby list requested (protocol %s, tag %s, worldwide)", proto.c_str(), tag_.c_str());
        return {};
    }

    std::map<std::string, std::string> ReadLobbyData(uint64_t lobby) {
        std::map<std::string, std::string> data;
        static const char* const kKeys[] = {core::lobby::kKeyProto, core::lobby::kKeyTag, core::lobby::kKeyFingerprint,
                                            core::lobby::kKeySessionInfo, core::lobby::kKeyMod};
        for (const char* key : kKeys) {
            std::string v = steam::GetLobbyData(lobby, key, 2 * core::lobby::kMaxSessionInfoBytes + 2);
            if (!v.empty()) data[key] = std::move(v);
        }
        return data;
    }

    void PollList(uint64_t now) {
        if (!listCall_.active()) return;
        if (flow_.phase() != flow::Phase::GuestSearching) {
            listCall_.Reset();
            return;
        }
        steam::LobbyMatchList result{};
        switch (listCall_.Poll(now, result)) {
            case steam::PendingCall<steam::LobbyMatchList>::Status::Done: {
                const int count = std::min(static_cast<int>(std::min<uint32_t>(result.count, 1000)), kMaxListResults);
                std::vector<std::pair<uint64_t, std::map<std::string, std::string>>> lobbies;
                for (int i = 0; i < count; ++i)
                    if (const steam::SteamId id = steam::GetLobbyByIndex(i)) lobbies.emplace_back(id, ReadLobbyData(id));
                KLOG_INFO("session: lobby list: Steam reported %u, read %zu", result.count, lobbies.size());
                Execute(flow_.OnLobbyList(lobbies, Identity(), now), now);
                break;
            }
            case steam::PendingCall<steam::LobbyMatchList>::Status::Failed:
                Execute(flow_.OnLobbyListFailed("Steam reported a failure", now), now);
                break;
            case steam::PendingCall<steam::LobbyMatchList>::Status::TimedOut:
                Execute(flow_.OnLobbyListFailed("no answer from Steam", now), now);
                break;
            default:
                break;
        }
    }

    flow::Steps StartGuest(uint64_t lobby, uint64_t now) {
        const steam::SteamId owner = steam::GetLobbyOwner(lobby);
        if (!steam::IsIndividual(owner) || owner == self_)
            return flow_.OnGuestStartFailed("the lobby has no valid owner", now);
        guest_ = std::make_unique<core::GuestSession>(transport_, BuildConfig(false));
        lastMap_ = 0;
        accept_.SetAllowed({owner});
        for (core::PeerId p : accept_.TakeAllowed(now)) Accept(p, "the host");
        if (!guest_->Join(owner, now)) {
            KLOG_ERROR("session: guest config invalid: %s", core::ValidateConfig(guest_->config(), false).c_str());
            guest_.reset();
            return flow_.OnGuestStartFailed("invalid session config", now);
        }
        KLOG_INFO("session: Kindred handshake with host %llu started (lobby %llu)", static_cast<ull>(owner),
                  static_cast<ull>(lobby));
        return {};
    }

    // ---- both ----

    void StopKindred(bool canSend) {
        if (host_) {
            if (canSend) host_->Stop();
            host_.reset();
            KLOG_INFO("session: Kindred host session stopped");
        }
        if (guest_) {
            if (canSend) guest_->Leave();
            guest_.reset();
            KLOG_INFO("session: Kindred guest session left");
        }
        roster_.Reset();
        accept_.Clear();
        listCall_.Reset();
        haveHostRules_ = false;
        lastMap_ = 0;
    }

    void Accept(core::PeerId p, const char* why) {
        const bool ok = steam::AcceptP2PSession(p);
        KLOG_INFO("session: P2P session with %llu accepted (%s)%s", static_cast<ull>(p), why, ok ? "" : " - Steam said no");
    }

    // Transport filter: host = members of our lobby (checked live if the cached roster doesn't know them yet);
    // guest = the host only.
    bool AllowDatagram(core::PeerId p) {
        if (host_) {
            if (roster_.Contains(p)) return true;
            const auto members = LobbyMembers(flow_.lobby());
            if (std::find(members.begin(), members.end(), p) != members.end()) {
                flow_.RosterDirty();
                return true;
            }
            return false;
        }
        return guest_ && p == guest_->host();
    }

    void DrainLobbyResults(uint64_t now) {
        gc::LobbyResult r;
        while (!shutdown_ && gc::PopLobbyResult(r)) {
            if (r.created) {
                KLOG_INFO("steam: lobby created, result %d%s, lobby %llu", r.result, r.ioFailure ? " (IO failure)" : "",
                          static_cast<ull>(r.lobby));
                Execute(flow_.OnLobbyCreated(r.lobby, r.result == L::kEResultOK && !r.ioFailure, now), now);
            } else {
                KLOG_INFO("steam: lobby entered %llu, response %u%s", static_cast<ull>(r.lobby), r.response,
                          r.ioFailure ? " (IO failure)" : "");
                Execute(flow_.OnLobbyEnter(r.lobby, r.response == L::kChatRoomEnterSuccess && !r.ioFailure, now), now);
            }
        }
    }

    void PumpSteamCallbacks(uint64_t now) {
        steam::CallbackEvent ev;
        for (int budget = kMaxCallbacksPerTick; budget > 0 && !shutdown_ && steam::PopCallback(ev); --budget) {
            if (const auto* x = std::get_if<steam::LobbyEnter>(&ev)) {
                KLOG_DEBUG("steam: LobbyEnter_t %llu response %u", static_cast<ull>(x->lobby), x->response);
                Execute(flow_.OnLobbyEnter(x->lobby, x->response == L::kChatRoomEnterSuccess, now), now);
            } else if (const auto* d = std::get_if<steam::LobbyDataUpdate>(&ev)) {
                if (d->lobby == d->member && flow_.phase() == flow::Phase::GuestFetching && d->lobby == flow_.lobby()) {
                    const auto data = ReadLobbyData(d->lobby);
                    Execute(flow_.OnLobbyData(d->lobby, d->success != 0 && !data.empty(), data, Identity(), now), now);
                }
            } else if (const auto* c = std::get_if<steam::LobbyChatUpdate>(&ev)) {
                if (c->lobby == flow_.lobby() && c->lobby) {
                    KLOG_INFO("steam: lobby %llu: member %llu %s (flags 0x%x)", static_cast<ull>(c->lobby),
                              static_cast<ull>(c->userChanged), (c->flags & 1) ? "entered" : "left/disconnected",
                              c->flags);
                    if (flow_.hosting()) flow_.RosterDirty();
                }
            } else if (const auto* j = std::get_if<steam::GameLobbyJoinRequested>(&ev)) {
                KLOG_INFO("steam: invite to lobby %llu from %llu", static_cast<ull>(j->lobby), static_cast<ull>(j->friendId));
                Execute(flow_.Invite(j->lobby, now, "Steam invite"), now);
            } else if (const auto* r = std::get_if<steam::P2PSessionRequest>(&ev)) {
                OnP2PRequest(r->remote, now);
            } else if (const auto* f = std::get_if<steam::P2PSessionConnectFail>(&ev)) {
                const bool ours = (guest_ && f->remote == guest_->host()) || (host_ && roster_.Contains(f->remote));
                KLOG_INFO("steam: P2P connection with %llu failed (error %u)%s", static_cast<ull>(f->remote), f->error,
                          ours ? " - a Kindred peer" : "");
            }
        }
    }

    // Accept only peers Kindred expects; never reject (the game accepts its own peers itself).
    void OnP2PRequest(uint64_t remote, uint64_t now) {
        if (host_) RefreshRoster(now);  // the request can arrive before the roster poll sees the new member
        switch (accept_.OnRequest(remote, now)) {
            case flow::AcceptPolicy::Decision::Accept: Accept(remote, host_ ? "lobby member" : "the host"); break;
            case flow::AcceptPolicy::Decision::Defer:
                KLOG_INFO("session: P2P request from %llu: not in our lobby (yet); not accepted by Kindred",
                          static_cast<ull>(remote));
                break;
            case flow::AcceptPolicy::Decision::Ignore:
                KLOG_DEBUG("session: P2P request from %llu ignored", static_cast<ull>(remote));
                break;
        }
    }

    void HandleKeys(uint64_t now) {
        if (Pressed(vkHost_, downHost_)) {
            KLOG_INFO("session: host key pressed");
            const flow::Blocker b = flow::Check(Gather(true, gc::Read()));
            LogBlocker(b);
            Execute(flow_.PressHost(now, b), now);
        }
        if (shutdown_) return;
        if (Pressed(vkJoin_, downJoin_)) {
            KLOG_INFO("session: join key pressed");
            const flow::Blocker b = flow::Check(Gather(false, gc::Read()));
            LogBlocker(b);
            Execute(flow_.PressJoin(now, b), now);
        }
        if (shutdown_) return;
        if (Pressed(vkLeave_, downLeave_)) {
            KLOG_INFO("session: leave key pressed");
            const gc::State st = gc::Read();
            Execute(flow_.PressLeave(now, st.hostJoin != L::kHostJoinIdle || st.controller != nullptr), now);
        }
    }

    void PumpCore(uint64_t now) {
        std::vector<core::Event> events;
        core::Event e;
        if (host_) {
            host_->Update(now);
            while (host_->PopEvent(e)) events.push_back(std::move(e));
        }
        if (guest_) {
            if (guest_->active()) {
                // TODO: the world adapter reports 0 until map/event-flag RE is verified in game.
                const uint32_t map = world_->CurrentMap();
                if (map != lastMap_) {
                    guest_->SetCurrentMap(map, now);
                    lastMap_ = map;
                }
            }
            guest_->Update(now);
            while (guest_->PopEvent(e)) events.push_back(std::move(e));
        }
        for (const core::Event& ev : events) {
            Observe(ev);
            Execute(flow_.OnSessionEvent(ev, now), now);
            if (shutdown_) return;
        }
    }

    // What the feature itself does with Kindred events (the flow decides the rest).
    void Observe(const core::Event& ev) {
        switch (ev.type) {
            case core::EventType::Welcomed: {
                core::Config::Rules rules;
                std::string error;
                if (core::DecodeRules(ev.rules, rules, &error)) {
                    hostRules_ = rules;
                    haveHostRules_ = true;
                    KLOG_INFO("session: host rules: sync_world_progress %d, send_home_on_boss_kill %d, "
                              "send_home_on_host_death %d, phantom_respawn_at_bonfire %d, allow_invasions %d",
                              rules.syncWorldProgress, rules.sendHomeOnBossKill, rules.sendHomeOnHostDeath,
                              rules.phantomRespawnAtBonfire, rules.allowInvasions);
                } else {
                    // Nothing uses the rules yet; once seamless features do, an undecodable rule set must end the
                    // session instead (TODO).
                    KLOG_WARN("session: the host's rules can't be decoded (%s); using defaults", error.c_str());
                }
                break;
            }
            case core::EventType::FactApplied:
                world_->Apply(ev.fact);
                break;
            case core::EventType::ScopeSynced:
                if (guest_)
                    for (const core::Fact& f : guest_->replica().Facts(ev.scope)) world_->Apply(f);
                break;
            case core::EventType::RosterChanged: {
                const core::RosterMsg& r = host_ ? host_->roster() : guest_ ? guest_->roster() : core::RosterMsg{};
                std::string list;
                for (const auto& m : r.members)
                    list += " [" + std::to_string(m.slot) + "] " + std::to_string(m.peer) + " " + m.name;
                KLOG_INFO("session: roster epoch %u:%s", r.epoch, list.c_str());
                break;
            }
            default:
                break;
        }
    }

    void LogChanges(const gc::State& st) {
        if (st.systemState != lastSys_ || st.hostJoin != lastHj_ || st.managerExists != lastMgr_) {
            KLOG_INFO("state: session system %u, host/join %u%s", st.systemState, st.hostJoin,
                      st.managerExists ? "" : " (no session manager)");
            lastSys_ = st.systemState;
            lastHj_ = st.hostJoin;
            lastMgr_ = st.managerExists;
        }
        if (st.controller != lastCtrl_) {
            KLOG_INFO("state: active controller %p%s", st.controller, KindName(st.kind));
            lastCtrl_ = st.controller;
            lastGuestState_ = ~0u;
        }
        if (st.hasGuestState && st.guestState != lastGuestState_) {
            KLOG_INFO("state: guest controller state %u", st.guestState);
            lastGuestState_ = st.guestState;
        }
    }

    void LogPhase() {
        if (flow_.phase() == lastPhase_) return;
        KLOG_INFO("state: kindred %s -> %s (lobby %llu)", flow::ToString(lastPhase_), flow::ToString(flow_.phase()),
                  static_cast<ull>(flow_.lobby()));
        lastPhase_ = flow_.phase();
    }

    std::wstring modDir_;
    core::Config config_;
    std::string tag_;
    bool randomReady_ = false;
    bool steamReady_ = false;
    bool selfWarned_ = false;
    bool shutdown_ = false;
    steam::SteamId self_ = 0;
    std::string playerName_;
    uint64_t cmdLobby_ = 0;
    flow::Blocker inviteBlocker_ = flow::Blocker::None;
    uint64_t nextInviteCheckMs_ = 0;

    flow::Flow flow_;
    flow::RosterTracker roster_;
    flow::AcceptPolicy accept_;
    steam::PendingCall<steam::LobbyMatchList> listCall_;
    steam::P2pTransport transport_;                // outlives the sessions below (declared first)
    std::unique_ptr<core::HostSession> host_;
    std::unique_ptr<core::GuestSession> guest_;
    std::unique_ptr<flow::WorldAdapter> world_ = std::make_unique<flow::NullWorldAdapter>();
    uint32_t lastMap_ = 0;
    core::Config::Rules hostRules_;
    bool haveHostRules_ = false;

    int vkHost_ = VK_F9, vkJoin_ = VK_F10, vkLeave_ = VK_F11;
    bool downHost_ = false, downJoin_ = false, downLeave_ = false;
    std::set<flow::Blocker> noticeShown_;

    uint64_t nextStateMs_ = 0;
    uint32_t lastSys_ = ~0u, lastHj_ = ~0u, lastGuestState_ = ~0u;
    bool lastMgr_ = true;
    const void* lastCtrl_ = reinterpret_cast<const void*>(1);
    flow::Phase lastPhase_ = flow::Phase::Idle;
};

}  // namespace

std::unique_ptr<features::Feature> MakeSession(const std::wstring& modDir, const core::Config& config) {
    return std::make_unique<Session>(modDir, config);
}

}  // namespace kindred::session
