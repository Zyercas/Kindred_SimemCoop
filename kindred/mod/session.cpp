#include "session.h"

#include <windows.h>

#include <bcrypt.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "compat.h"
#include "config.h"
#include "crash.h"
#include "events.h"
#include "heapwatch.h"
#include "game.h"
#include "hooks.h"
#include "log.h"
#include "notice.h"
#include "observe.h"
#include "protocol.h"
#include "rules.h"
#include "steam.h"
#include "travel.h"

#if defined(_MSC_VER)
#include <intrin.h>
#define KINDRED_RETURN_ADDRESS() _ReturnAddress()
#else
#define KINDRED_RETURN_ADDRESS() __builtin_return_address(0)
#endif

namespace kindred::session {

namespace {

// --- Game functions (DarkSoulsII.exe 1.03, see docs/re-map.md)
using RunCallbacks_t = void (*)();
// CCallResult::Run(void* param[, bool ioFailure, SteamAPICall_t call]); both overloads take param in the same register.
using ResultRun_t = void (*)(void* self, void* param, uint8_t ioFailure, uint64_t call);
using CreateHostSession_t = char (*)(void* netSessionManager, uintptr_t unused);
using SearchResultCtor_t = void* (*)(void* self);
using SearchResultDtor_t = void (*)(void* self);
using GetSessionKey_t = void (*)(void* session, void* out, uint8_t flag);  // SteamSessionLight method 4
using SerializeKey_t = char (*)(void* info, void* stream);
using ReadSessionInfo_t = char (*)(void* info, const uint8_t* const* range, uint32_t offset);
using StreamCtor_t = void* (*)(void* stream, void* buffer, size_t size);
using StreamWrite_t = size_t (*)(void* stream, const void* src, size_t n);
using GuestValues_t = void* (*)(void* out, uint32_t signType, uint32_t flag1, uint8_t flag2);
using GuestFactory_t = int (*)(void* mgr, void* sessionInfo, void* guestValues, uint32_t extra);
using HostFactory_t = char (*)(void* mgr, const char* guestId, void* summon, void* position);
using SlotFree_t = bool (*)(void* context, uint8_t signType);
using NoPenalty_t = bool (*)(void* penalties, const uint8_t* signType, bool, bool);
using MayAccept_t = bool (*)(void* mgr, const void* request);
using JoinWithKey_t = char (*)(void* netSessionManager, void* sessionInfo);
using GuestEndRequest_t = void (*)(void* ctrl, uint32_t reason);
using LeaveSession_t = void (*)(void* netSessionManager);
// ISteamNetworking (the game calls slots 2, 3, 4; slot 0 is SendP2PPacket). CSteamID is passed by value.
using P2PSend_t = bool (*)(void* self, uint64_t remote, const void* data, uint32_t size, int sendType, int channel);
using P2PRead_t = bool (*)(void* self, void* dest, uint32_t cap, uint32_t* size, uint64_t* remote, int channel);
using P2PPeer_t = bool (*)(void* self, uint64_t remote);
using GuestEvent_t = uint64_t (*)(void* ctrl, void* data, void* a3, void* a4);  // guest controller method 5
using CallbackRun_t = void (*)(void* self, void* param, uint8_t ioFailure, uint64_t call);

// Session info = session key (0xA8 bytes) + two 64-bit values; serialized form is at most 163 bytes.
constexpr size_t kInfoValues = 0xA8;
constexpr size_t kInfoMaxBytes = 163;
// Guesses until the two-player test confirms them (docs/re-map.md).
constexpr uint32_t kWhiteSign = 1;
// Host controller: state at +0x150. 18 = ending; its constructor sets it when it rejects the guest (exe+0x2BC3F0).
constexpr size_t kAcceptState = 0x150;
constexpr uint32_t kAcceptEnding = 18;

RunCallbacks_t oRunCallbacks;
ResultRun_t oCreated[2];
ResultRun_t oEnter[2];
JoinWithKey_t oJoinWithKey;
GuestEndRequest_t oGuestEndRequest;
LeaveSession_t oLeaveSession;
P2PSend_t oP2PSend;
P2PRead_t oP2PRead;
P2PPeer_t oP2PAccept;
P2PPeer_t oP2PClose;
GuestEvent_t oGuestEvent;
CallbackRun_t oChatUpdate[2], oP2PRequest[2], oP2PFail[2];
bool g_hostStarting = false;
bool g_guest = false;           // guest controller created, including while lobby entry is pending
uint64_t g_joinedLobby = 0;    // lobby the guest entered

uint64_t g_publishAt = 0;      // tick count at which to log the host's session info
uint64_t g_openBy = 0;         // the player is told when the session isn't open by then
uint64_t g_hostLobby = 0;      // our hosted lobby, 0 = not hosting
uint64_t g_nextPoll = 0, g_nextAccept = 0, g_lastAttempt = 0;
std::set<uint64_t> g_accepted, g_refused;
rules::SessionActivity g_activity;

// Password mode (kindred.ini [session] password). Lobby data keys and Kindred's own P2P channel (the game uses 0).
constexpr char kKeyVersion[] = "kc_ver", kKeyTag[] = "kc_tag", kKeyFingerprint[] = "kc_fp", kKeyInfo[] = "kc_info";
constexpr int kProofChannel = 7;
constexpr size_t kProofBytes = 16;
// Kindred's messages (protocol.h) use the same channel; none is 16 bytes long, so they can't be mistaken for a proof.
uint32_t g_epoch = 0;           // random number of this host session; a guest learns it from the host's Welcome
uint64_t g_host = 0;            // guest: the host we joined (Steam moves lobby ownership when the owner leaves)
std::set<uint64_t> g_welcomed;  // host: guests whose Hello was answered
struct Seen {
    protocol::Player player;
    uint64_t at = 0;
};
std::map<uint64_t, Seen> g_players;  // the other players' last State
uint64_t g_enteredAt = 0, g_nextHello = 0, g_apartSince = 0, g_nextApartNotice = 0;
bool g_noAnswerShown = false;
bool g_disabled = false;
std::string g_tag;              // published password tag: hash of the password, never the password
std::set<uint64_t> g_verified;  // host: guests whose password proof matched
std::set<uint64_t> g_waiting;   // host: guests told to be waiting for a proof (logged once)
uint64_t g_listCall = 0, g_listDeadline = 0;              // guest: lobby search in flight
uint64_t g_invite = 0, g_inviteDeadline = 0, g_inviteNextRead = 0;  // guest: lobby from an invite / +connect_lobby
bool g_inviteRequested = false;
uint64_t g_proofLobby = 0, g_nextProof = 0;               // guest: proof sent to this lobby's owner
int g_proofSends = 0;

template <typename T>
T Read(const void* p, size_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const char*>(p) + offset);
}

template <typename F>
F Fn(uintptr_t rva) { return reinterpret_cast<F>(game::Addr(rva)); }

bool IsVtable(const void* self, uintptr_t vtableRva) {
    return self && *static_cast<void* const*>(self) == reinterpret_cast<void*>(game::Addr(vtableRva));
}

void* Holder() { return *reinterpret_cast<void**>(game::Addr(game::kNetHolder)); }
void* NetSessionManager() { void* h = Holder(); return h ? Read<void*>(h, 0x00) : nullptr; }
void* MultiplayManager() { void* h = Holder(); return h ? Read<void*>(h, 0x18) : nullptr; }

std::string Hex(const uint8_t* p, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) { out += digits[p[i] >> 4]; out += digits[p[i] & 15]; }
    return out;
}

std::vector<uint8_t> Unhex(const std::string& s) {
    std::vector<uint8_t> out;
    int hi = -1;
    for (char c : s) {
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else { out.push_back(static_cast<uint8_t>(hi * 16 + v)); hi = -1; }
    }
    return out;
}

// Same steps as the game's own writer for summon requests: the two values, then the session key.
size_t WriteSessionInfo(void* info, uint8_t* out, size_t cap) {
    alignas(16) uint8_t stream[0x100] = {};
    Fn<StreamCtor_t>(game::kStreamCtor)(stream, out, cap);
    if (Fn<StreamWrite_t>(game::kStreamWrite)(stream, static_cast<uint8_t*>(info) + kInfoValues, 16) != 16) return 0;
    if (!Fn<SerializeKey_t>(game::kSerializeKey)(info, stream)) return 0;
    return Read<size_t>(stream, 0x30);  // bytes written
}

// The multiplay manager's +8 and +9 bytes turn on ~16 s after the blocked server login fails (the game's
// "offline" flags). The guest refuses to start while +8 is on; the host controller ends the session with
// reason 6 while +9 is on (exe+0x2BF46D, test 10). Both are cleared before starting a controller and kept
// cleared while one runs.
void ClearOfflineFlag(void* mgr, const char* who) {
    auto* flags = static_cast<uint8_t*>(mgr) + 8;
    if (flags[0] || flags[1]) {
        KLOG_INFO("%s: clearing the multiplay manager's offline flags (+8=%u +9=%u)", who, flags[0], flags[1]);
        flags[0] = 0;
        flags[1] = 0;
    }
}

std::atomic<bool> g_coopActive{false};

bool HasController(void* mgr) {
    return mgr && (Read<void*>(mgr, 0x40) || Read<void*>(mgr, 0x48) != Read<void*>(mgr, 0x50));
}

void ClearSession() {
    g_hostStarting = g_guest = false;
    g_hostLobby = g_publishAt = g_joinedLobby = g_lastAttempt = g_nextAccept = 0;
    g_accepted.clear();
    g_refused.clear();
    g_verified.clear();
    g_waiting.clear();
    g_listCall = g_listDeadline = 0;
    g_proofLobby = g_nextProof = 0;
    g_proofSends = 0;
    g_activity = {};
    g_openBy = 0;
    g_epoch = 0;  // an invite stays: it may have been accepted while the old session was ending
    g_host = 0;
    g_welcomed.clear();
    g_players.clear();
    g_enteredAt = g_nextHello = g_apartSince = g_nextApartNotice = 0;
    g_noAnswerShown = false;
    events::SessionOver();
}

void KeepOnline(uint64_t now) {
    void* mgr = MultiplayManager();
    const bool controller = HasController(mgr);
    g_coopActive = controller;
    if (controller) ClearOfflineFlag(mgr, "session");

    if (!g_hostLobby && !g_guest) return;
    void* nsm = NetSessionManager();
    if (g_activity.Ended(controller || (nsm && Read<uint32_t>(nsm, 0xA4) != 0), now)) {
        KLOG_INFO("session: idle for 3 seconds after activity, clearing session");
        ClearSession();
        notice::Show("The co-op session has ended.");
    }
}

bool Busy(void* nsm) {
    return g_hostStarting || g_hostLobby || g_guest || !nsm || Read<uint32_t>(nsm, 0xA4) != 0 ||
           HasController(MultiplayManager());
}

// --- Password mode helpers

bool Sha256(const std::string& text, uint8_t out[32]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
              BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0 &&
              BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()), 0) >= 0 &&
              BCryptFinishHash(hash, out, 32, 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool PasswordMode() { return !config::Get().password.empty(); }

// What a guest sends the host after entering its lobby: proves the password without revealing it, and only works
// for this lobby and this guest.
std::vector<uint8_t> Proof(uint64_t lobby, uint64_t guest) {
    uint8_t h[32] = {};
    Sha256("kindred-proof\n" + config::Get().password + "\n" + std::to_string(lobby) + "\n" + std::to_string(guest), h);
    return std::vector<uint8_t>(h, h + kProofBytes);
}

// F9/F10 and invites refuse when co-op can't work at all in this game.
bool Blocked(const char* key) {
    const std::string conflict = compat::Conflict();
    if (g_disabled) notice::Refused("Co-op is off for this run. Details are in kindred.log.");
    else if (!conflict.empty()) notice::Refused(conflict + ".");
    else if (compat::NetworkBlocked()) notice::Refused("Mod Engine blocks the network. Set blockNetworkAccess=0 in modengine.ini.");
    else return false;
    KLOG_INFO("%s: refused", key);
    return true;
}

std::string LeaveKey() { return "F" + std::to_string(config::Get().leaveKey - 0x6F); }

// --- Host

void HostCreate() {
    KLOG_INFO("F9: host (thread %lu)", GetCurrentThreadId());
    if (Blocked("F9")) return;
    void* nsm = NetSessionManager();
    if (!nsm) {
        KLOG_INFO("F9: the game's session manager doesn't exist yet");
        return notice::Refused("Load a character first, then host.");
    }
    if (!observe::WorldSettled()) {  // the session manager already exists at the title screen
        KLOG_INFO("F9: no character loaded, or still loading");
        return notice::Refused("Load a character first, then host.");
    }
    if (g_listCall || g_invite || Busy(nsm)) {
        // A second session would compete for the same packets (test 9).
        KLOG_INFO("F9: already hosting or joining, or a search or invite is pending. Use the leave key first");
        return notice::Refused("You're already in a session or joining one. Press " + LeaveKey() + " first.");
    }
    const auto create = Fn<CreateHostSession_t>(game::kCreateHostSession);
    const bool started = create(nsm, 0) != 0;
    g_hostStarting = started;
    if (started) g_openBy = GetTickCount64() + 30000;
    KLOG_INFO("F9: create host session -> %s", started ? "started" : "refused by the game");
    if (!started) notice::Refused("The game couldn't start a session. Try again in a moment.");
}

// Logs the host's session info as a line the guest pastes into kindred.ini.
void PublishSessionInfo() {
    if (PasswordMode() && !compat::Ready()) {  // the lobby carries the mod fingerprint: wait for it
        KLOG_INFO("host: waiting for the mod file fingerprint before publishing the lobby");
        g_publishAt = GetTickCount64() + 1500;
        return;
    }
    g_openBy = 0;
    void* nsm = NetSessionManager();
    void* session = nsm ? Read<void*>(nsm, 0x10) : nullptr;
    if (!IsVtable(session, game::kVtSteamSessionLight)) {
        KLOG_INFO("host: no Steam session object at NetSessionManager+0x10");
        return notice::Refused("Couldn't open the session. Press " + LeaveKey() + ", then host again.");
    }
    alignas(16) uint8_t info[0x100] = {};
    Fn<SearchResultCtor_t>(game::kSearchResultCtor)(info);
    reinterpret_cast<GetSessionKey_t>((*static_cast<void***>(session))[4])(session, info, 0);
    // The two 64-bit values: the random pair the host's session manager generates at +0x78/+0x80 when it
    // creates the session (test 9); the guest's join stores them at the same place on its side.
    *reinterpret_cast<uint64_t*>(info + kInfoValues) = Read<uint64_t>(nsm, 0x78);
    *reinterpret_cast<uint64_t*>(info + kInfoValues + 8) = Read<uint64_t>(nsm, 0x80);
    KLOG_INFO("host: session values %016llx %016llx", static_cast<unsigned long long>(Read<uint64_t>(nsm, 0x78)),
              static_cast<unsigned long long>(Read<uint64_t>(nsm, 0x80)));
    uint8_t bytes[256] = {};
    const size_t len = WriteSessionInfo(info, bytes, kInfoMaxBytes);
    Fn<SearchResultDtor_t>(game::kSearchResultDtor)(info);
    if (!len) {
        KLOG_INFO("host: could not write the session info");
        return notice::Refused("Couldn't open the session. Press " + LeaveKey() + ", then host again.");
    }
    KLOG_INFO("HOST: send your guest this line for the [session] section of kindred.ini:");
    KLOG_INFO("join = %s", Hex(bytes, len).c_str());
    const bool limited = steam::SetLobbyMemberLimit(g_hostLobby, 1 + config::Get().maxGuests);
    if (PasswordMode()) {
        // Guests with the same password find this lobby by its tag; the session info is what the join line holds.
        const std::string fp = compat::Fingerprint();
        const bool ok = limited && steam::SetLobbyData(g_hostLobby, kKeyVersion, config::kVersion) &&
                        steam::SetLobbyData(g_hostLobby, kKeyTag, g_tag.c_str()) &&
                        steam::SetLobbyData(g_hostLobby, kKeyFingerprint, fp.c_str()) &&
                        steam::SetLobbyData(g_hostLobby, kKeyInfo, Hex(bytes, len).c_str());
        KLOG_INFO("HOST: lobby %llu %s for guests with the same password (version %s, mod files %s, up to %d guests)",
                  static_cast<unsigned long long>(g_hostLobby), ok ? "published" : "NOT published (Steam refused)",
                  config::kVersion, fp.c_str(), config::Get().maxGuests);
        if (!ok) return notice::Refused("Steam couldn't publish the session. Press " + LeaveKey() + ", then host again.");
    } else if (!limited) {
        KLOG_INFO("host: Steam refused the lobby member limit");
        return notice::Refused("Couldn't open the session. Press " + LeaveKey() + ", then host again.");
    }
    MessageBeep(MB_OK);
    notice::Show(PasswordMode() ? "Your session is open. Friends can join now."
                                : "Your session is open. Send the join line in kindred.log to your friends.");
}

// Creates the host controller for a guest who entered our lobby (what the server's summon reply normally does).
bool AcceptGuest(uint64_t guest) {
    void* mgr = MultiplayManager();
    if (!mgr) return false;
    char id[17];
    snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(guest));  // the network library's player-ID form
    struct Summon {
        uint8_t signType;
        uint8_t pad[3];
        uint32_t slot8;   // summon slot +0x08: unknown, 0 for now
        uint32_t slot10;  // summon slot +0x10: unknown, 0 for now
        uint32_t flag;    // always 1 in the game
    } summon = {static_cast<uint8_t>(kWhiteSign), {}, 0, 0, 1};
    ClearOfflineFlag(mgr, "host");
    // Ask everything the controller's constructor asks. If it refuses, the factory still "succeeds", but with a controller
    // that is already ending, and when the game removes the last one it closes the whole session.
    const struct { uint32_t id; uint8_t signType; uint8_t pad[3]; uint32_t flag; } request = {summon.slot8, summon.signType, {}, summon.flag};
    void* const svr = Read<void*>(Holder(), 0x30);  // mgr exists, so the holder does too
    void* const penalties = svr ? Read<void*>(svr, 0x68) : nullptr;
    const bool noPenalty = penalties && Fn<NoPenalty_t>(game::kNoPenalty)(penalties, &summon.signType, false, false);
    bool ok = noPenalty && Read<void*>(mgr, 0x28) && Read<void*>(mgr, 0x38) &&
              Fn<SlotFree_t>(game::kSlotFree)(static_cast<char*>(mgr) + 0x18, summon.signType) &&
              Fn<MayAccept_t>(game::kMayAccept)(mgr, &request) &&
              Fn<HostFactory_t>(game::kHostFactory)(mgr, id, &summon, nullptr) != 0;
    if (ok) {  // should not refuse any more; the new controller is the last one in the list
        void** const end = Read<void**>(mgr, 0x50);
        void* const ctrl = end != Read<void**>(mgr, 0x48) ? end[-1] : nullptr;
        if (IsVtable(ctrl, game::kVtAcceptCtrl) && Read<uint32_t>(ctrl, kAcceptState) == kAcceptEnding) {
            KLOG_INFO("host: the game rejected guest %s (reason %u)", id, Read<uint32_t>(ctrl, 0x198));
            g_nextAccept = GetTickCount64() + 10000;  // each attempt makes a controller the game must clean up: don't hurry
            ok = false;
        }
    }
    if (ok || g_refused.insert(guest).second) {
        const void* mode = Read<void*>(mgr, 0x38);  // slot rules of the area we are in; 2 and 12 allow no guests
        KLOG_INFO("host: guest %s -> host controller %s (slot mode %d%s)", id, ok ? "created" : "refused, will retry",
                  mode ? Read<int32_t>(mode, 0x0C) : -1, noPenalty ? "" : ", multiplayer penalty or area block");
        if (ok) {
            MessageBeep(MB_OK);
            notice::Show("A player is joining.");
        } else {
            notice::Refused(noPenalty ? "The game can't let another player in here yet. Trying again."
                                      : "The game doesn't allow this character co-op right now. If that doesn't change, use a Bone of Order.");
        }
    }
    return ok;
}

void PollLobby() {
    if (!g_hostLobby) return;
    const uint64_t owner = steam::LobbyOwner(g_hostLobby);
    const int count = steam::LobbyMemberCount(g_hostLobby);
    if (!owner || count < 0 || count > 16) return;
    std::set<uint64_t> members;
    for (int i = 0; i < count; ++i) {
        const uint64_t member = steam::LobbyMember(g_hostLobby, i);
        if (!member) return;  // don't forget accepted guests on a partial read
        if (member != owner) members.insert(member);
    }
    for (auto* guests : {&g_accepted, &g_verified, &g_waiting, &g_refused, &g_welcomed})
        rules::RemoveDeparted(*guests, members);
    for (auto it = g_players.begin(); it != g_players.end();) it = members.count(it->first) ? std::next(it) : g_players.erase(it);
    if (PasswordMode()) {
        for (auto it = members.begin(); it != members.end();) {
            const uint64_t m = *it;
            if (g_verified.count(m)) { ++it; continue; }
            if (g_waiting.insert(m).second) {
                steam::AcceptP2P(m);  // so their proof gets through even if the game hasn't accepted them yet
                KLOG_INFO("host: %016llx entered the lobby; waiting for their password proof", static_cast<unsigned long long>(m));
            }
            it = members.erase(it);
        }
    }
    if (GetTickCount64() < g_nextAccept) return;
    const uint64_t next = rules::NextGuest(members, g_accepted, g_lastAttempt);
    static uint64_t held = 0;
    if (next && (!observe::WorldSettled() || travel::Pending())) {  // a load with a guest arriving is a crash risk
        if (held != next) {
            KLOG_INFO("host: a guest waits until this game has finished loading or travelling");
            notice::Show("A player joins as soon as your game has finished loading.");
        }
        held = next;
        return;
    }
    held = 0;
    g_lastAttempt = next;
    if (g_lastAttempt && AcceptGuest(g_lastAttempt)) {
        g_accepted.insert(g_lastAttempt);
        g_refused.erase(g_lastAttempt);
    }
}

// --- Guest

// Feeds a host's session info to the game's guest factory: the test12 join, unchanged. `who` labels the log lines.
bool JoinWithInfo(const std::vector<uint8_t>& bytes, const char* who) {
    void* mgr = MultiplayManager();
    if (Busy(NetSessionManager())) {
        KLOG_INFO("%s: session manager unavailable or already hosting or joining", who);
        notice::Refused("You're already in a session, or no character is loaded.");
        return false;
    }
    if (bytes.size() < 16 || bytes.size() > kInfoMaxBytes || !mgr) {
        KLOG_INFO("%s: no usable session info (%zu bytes)%s", who, bytes.size(), mgr ? "" : ", or no session manager yet");
        notice::Refused(mgr ? "The host's join line is incomplete. Copy the whole line again." : "Load a character first, then join.");
        return false;
    }
    alignas(16) uint8_t info[0x100] = {};
    Fn<SearchResultCtor_t>(game::kSearchResultCtor)(info);
    const uint8_t* range[2] = {bytes.data(), bytes.data() + bytes.size()};
    bool ok = Fn<ReadSessionInfo_t>(game::kReadSessionInfo)(info, range, 0) != 0;
    KLOG_INFO("%s: session info read %s (%zu bytes)", who, ok ? "ok" : "FAILED", bytes.size());
    if (ok) {
        ClearOfflineFlag(mgr, who);
        alignas(16) uint8_t values[0x40] = {};
        Fn<GuestValues_t>(game::kGuestValues)(values, kWhiteSign, 1, 0);  // same flags the game's push handler uses
        Fn<GuestFactory_t>(game::kGuestFactory)(mgr, info, values, 0);
        void* ctrl = Read<void*>(mgr, 0x40);
        ok = ctrl != nullptr;
        g_guest = ok;
        if (ok) g_listCall = g_invite = 0;  // another pending result must not start a second join
        KLOG_INFO("%s: guest controller %s %p", who, ok ? "created" : "NOT created", ctrl);
    }
    Fn<SearchResultDtor_t>(game::kSearchResultDtor)(info);  // the factory keeps its own copy
    if (ok) {
        MessageBeep(MB_OK);
        notice::Show("Joining the host's world.");
    } else {
        notice::Refused("The game couldn't join. Try again in a moment.");
    }
    return ok;
}

// Password mode: checks a host's lobby data and joins it. False (logged) if it isn't usable.
bool TryLobby(uint64_t lobby, const char* who) {
    const std::string version = steam::LobbyData(lobby, kKeyVersion), tag = steam::LobbyData(lobby, kKeyTag);
    const std::string fp = steam::LobbyData(lobby, kKeyFingerprint), info = steam::LobbyData(lobby, kKeyInfo);
    const unsigned long long id = lobby;
    if (info.empty()) {
        KLOG_INFO("%s: lobby %llu has no Kindred session info (is the host in password mode?)", who, id);
        notice::Refused("That lobby isn't an open Kindred session.");
    } else if (version != config::kVersion) {
        KLOG_INFO("%s: lobby %llu runs Kindred %s, you run %s", who, id, version.c_str(), config::kVersion);
        notice::Refused("The host has a different Kindred version. Install the same one.");
    } else if (tag != g_tag) {
        KLOG_INFO("%s: lobby %llu uses a different password", who, id);
        notice::Refused("The host uses a different password.");
    } else if (config::Get().requireSameContent && fp != compat::Fingerprint()) {
        KLOG_INFO("%s: lobby %llu has different mod files (host %s, you %s); [compat] require_same_content = 0 joins anyway",
                  who, id, fp.c_str(), compat::Fingerprint().c_str());
        notice::Refused("Your mod files differ from the host's. Install the same Seeker of Fire version.");
    } else {
        KLOG_INFO("%s: joining lobby %llu", who, id);
        return JoinWithInfo(Unhex(info), who);
    }
    return false;
}

void Join() {
    KLOG_INFO("F10: join (thread %lu)", GetCurrentThreadId());
    if (Blocked("F10")) return;
    if (!observe::WorldSettled()) {
        KLOG_INFO("F10: no character loaded, or still loading");
        return notice::Refused("Load a character first, then join.");
    }
    if (Busy(NetSessionManager())) {
        KLOG_INFO("F10: session manager unavailable or already hosting or joining");
        return notice::Refused(NetSessionManager() ? "You're already in a session or joining one. Press " + LeaveKey() + " first."
                                                   : "Load a character first, then join.");
    }
    const std::string line = config::ReadJoinLine();
    if (!line.empty()) return (void)JoinWithInfo(Unhex(line), "F10");  // a pasted join line always wins (test12)
    if (!PasswordMode()) {
        KLOG_INFO("F10: no 'join =' line in kindred.ini and no password: paste the host's line, or set the host's password");
        return notice::Refused("Set a password or paste the host's join line in kindred.ini first.");
    }
    if (!compat::Ready()) {
        return notice::Refused("Still checking your mod files. Try again in a moment.");
    }
    if (g_listCall) return (void)KLOG_INFO("F10: a lobby search is already running");
    g_listCall = steam::RequestLobbyList(kKeyTag, g_tag.c_str(), kKeyVersion, config::kVersion);
    g_listDeadline = GetTickCount64() + 15000;
    KLOG_INFO("F10: %s for a host with your password (Kindred %s)", g_listCall ? "searching" : "Steam refused to search",
              config::kVersion);
    if (g_listCall) notice::Show("Looking for the host.");
    else notice::Refused("Steam refused the search. Check that you're online.");
}

// Guest, password mode: the lobby search's answer. Joins the first lobby that passes TryLobby.
void PollSearch(uint64_t now) {
    if (!g_listCall) return;
    uint32_t count = 0;
    const int r = steam::LobbyListResult(g_listCall, count);
    if (r == 0 && now < g_listDeadline) return;
    if (r == 1 && !observe::WorldSettled()) return;  // joins after the loading screen
    g_listCall = 0;
    if (r != 1) {
        KLOG_INFO("F10: lobby search %s", r < 0 ? "failed" : "got no answer from Steam");
        return notice::Refused("Steam didn't answer the search. Try again.");
    }
    KLOG_INFO("F10: %u lobby(s) with your password and version", count);
    for (uint32_t i = 0; i < count && i < 50; ++i)
        if (TryLobby(steam::LobbyByIndex(static_cast<int>(i)), "F10")) return;
    if (!count) notice::Refused("No host found. Check that the host is waiting, with the same password and Kindred version.");
}

// Steam invite or "+connect_lobby": joined once a character is loaded and the game isn't in a session.
void OnInvite(uint64_t lobby, uint64_t from) {
    KLOG_INFO("invite: %016llx invited you to lobby %llu", static_cast<unsigned long long>(from), static_cast<unsigned long long>(lobby));
    g_invite = lobby;
    g_inviteNextRead = 0;
    g_inviteDeadline = GetTickCount64() + 600000;
    g_inviteRequested = false;
}

void PollInvite(uint64_t now) {
    if (!g_invite || now < g_inviteNextRead) return;
    g_inviteNextRead = now + 500;
    if (!PasswordMode() || now > g_inviteDeadline) {
        KLOG_INFO("invite: lobby %llu dropped (%s)", static_cast<unsigned long long>(g_invite),
                  PasswordMode() ? "expired" : "set the host's password in kindred.ini to use invites");
        g_invite = 0;
        return notice::Refused(PasswordMode() ? "The invite expired." : "Set the host's password in kindred.ini to use invites.");
    }
    if (Blocked("invite")) {
        g_invite = 0;
        return;
    }
    void* nsm = NetSessionManager();
    if (Busy(nsm) || Read<uint32_t>(nsm, 0xA0) != 5 || !compat::Ready() || !observe::WorldSettled()) return;
    if (!g_inviteRequested) {
        g_inviteRequested = true;
        g_inviteDeadline = now + 10000;  // the lobby's data should arrive within seconds now
        steam::RequestLobbyData(g_invite);
        return (void)KLOG_INFO("invite: reading lobby %llu", static_cast<unsigned long long>(g_invite));
    }
    if (steam::LobbyData(g_invite, kKeyInfo).empty()) return;  // still waiting (until the deadline)
    const uint64_t lobby = g_invite;
    g_invite = 0;
    TryLobby(lobby, "invite");
}

// Guest, password mode: proves the password to the host of the lobby the game entered (every 2 s for a minute or
// until the host's Kindred answers, in case the host's game accepts the connection or sees the lobby change late).
void SendProofs(uint64_t now) {
    if (!PasswordMode() || !g_joinedLobby) return;
    if (g_joinedLobby != g_proofLobby) {
        g_proofLobby = g_joinedLobby;
        g_proofSends = 0;
        g_nextProof = now;
    }
    if (g_epoch || g_proofSends >= 30 || now < g_nextProof) return;
    const uint64_t host = steam::LobbyOwner(g_proofLobby), me = steam::MySteamId();
    if (!host || !me || host == me) return;
    const std::vector<uint8_t> proof = Proof(g_proofLobby, me);
    const bool ok = steam::SendP2P(host, proof.data(), static_cast<uint32_t>(proof.size()), kProofChannel);
    if (g_proofSends == 0)
        KLOG_INFO("guest: password proof to host %016llx %s", static_cast<unsigned long long>(host), ok ? "sent" : "NOT sent");
    ++g_proofSends;
    g_nextProof = now + 2000;
}

// --- Kindred's channel, both sides. Guests talk only to the host, who passes everyone's State on.

bool SendTo(uint64_t to, protocol::Message m) {
    m.epoch = g_epoch;
    const std::vector<uint8_t> bytes = protocol::Encode(m);
    return !bytes.empty() && steam::SendP2P(to, bytes.data(), static_cast<uint32_t>(bytes.size()), kProofChannel,
                                            m.type != protocol::Type::State);  // the next State comes in a second
}

// Join-line mode has no version check before the join, so a difference is reported here; it doesn't end the session.
void ShowResult(protocol::Result r, bool host) {
    if (r == protocol::Result::OtherVersion)
        notice::Refused(host ? "A player has a different Kindred version. Everyone needs the same one."
                             : "The host has a different Kindred version. Everyone needs the same one.");
    else if (r == protocol::Result::OtherFiles)
        notice::Refused(host ? "A player has different mod files. This can crash the game." : "Your mod files differ from the host's. This can crash the game.");
    else if (host) notice::Show("A player joined.");
    else notice::Show("Connected to the host.");
}

protocol::Hello MyHello() {
    // The fingerprint is 16 hex digits, or "none" (0).
    return {protocol::Hash32(config::kVersion), std::strtoull(compat::Fingerprint().c_str(), nullptr, 16)};
}

void HostMessage(uint64_t from, const protocol::Message& m, uint64_t now) {
    if (m.type == protocol::Type::Hello) {
        if (!compat::Ready()) return;  // the guest asks again
        const protocol::Hello mine = MyHello();
        protocol::Message reply;
        reply.type = protocol::Type::Welcome;
        reply.result = m.hello.versionHash != mine.versionHash ? protocol::Result::OtherVersion
                       : m.hello.contentHash != mine.contentHash ? protocol::Result::OtherFiles
                                                                 : protocol::Result::Ok;
        if (!SendTo(from, reply) || !g_welcomed.insert(from).second) return;  // not sent: the guest asks again
        KLOG_INFO("host: hello from %016llx, result %u", static_cast<unsigned long long>(from), unsigned(reply.result));
        ShowResult(reply.result, true);
        return;
    }
    if (m.epoch != g_epoch) return;
    if (m.type == protocol::Type::State && m.player.id == from) g_players[from] = {m.player, now};
    if (m.type == protocol::Type::Rest) {
        KLOG_INFO("host: %016llx rested", static_cast<unsigned long long>(from));
        if (CoopActive()) events::WorldResetFromGuest();
    }
}

void GuestMessage(const protocol::Message& m, uint64_t now) {
    if (m.type == protocol::Type::Welcome && m.epoch != g_epoch) {
        g_epoch = m.epoch;
        KLOG_INFO("guest: welcome from the host, session %08x, result %u", g_epoch, unsigned(m.result));
        ShowResult(m.result, false);
    }
    if (m.type == protocol::Type::State && m.epoch == g_epoch && m.player.id != steam::MySteamId() &&
        (g_players.count(m.player.id) || g_players.size() < 5))
        g_players[m.player.id] = {m.player, now};
}

void ReadKindredChannel(uint64_t now) {
    uint8_t buf[protocol::kMaxBytes];
    for (int i = 0; i < 16; ++i) {  // bounded per frame
        uint32_t size = 0;
        uint64_t from = 0;
        if (!steam::ReadP2P(buf, sizeof(buf), size, from, kProofChannel)) return;
        if (!g_hostLobby && !g_joinedLobby) continue;  // drop what an old session left behind
        protocol::Message m;
        if (size <= sizeof(buf) && protocol::Decode(buf, size, m)) {
            if (g_hostLobby && g_accepted.count(from)) HostMessage(from, m, now);
            else if (g_joinedLobby && from == g_host) GuestMessage(m, now);
            continue;
        }
        if (!PasswordMode() || !g_hostLobby || size != kProofBytes || g_verified.count(from)) continue;
        const std::vector<uint8_t> want = Proof(g_hostLobby, from);
        const bool ok = std::memcmp(buf, want.data(), kProofBytes) == 0;
        if (ok) g_verified.insert(from);
        else if (!g_refused.insert(from).second) continue;  // already reported
        KLOG_INFO("host: password proof from %016llx %s", static_cast<unsigned long long>(from),
                  ok ? "OK" : "WRONG (different password); not letting them in");
        if (!ok) notice::Refused("Someone tried to join with a different password.");
    }
}

// Guest: introduces itself to the host until the host answers.
void SendHello(uint64_t now) {
    if (!g_joinedLobby || g_epoch || now < g_nextHello || !compat::Ready()) return;
    g_nextHello = now + 2000;
    if (!g_host) {
        const uint64_t owner = steam::LobbyOwner(g_joinedLobby);
        if (!owner || owner == steam::MySteamId()) return;
        g_host = owner;
    }
    protocol::Message m;
    m.type = protocol::Type::Hello;
    m.hello = MyHello();
    SendTo(g_host, m);
    if (!g_noAnswerShown && now - g_enteredAt > 45000) {
        g_noAnswerShown = true;
        notice::Refused("The host hasn't let you in yet. Everyone needs the same password and Kindred version. " + LeaveKey() + " cancels.");
    }
}

// Once a second: where this player is, and on the host also where the other guests are.
void SendStates(uint64_t now) {
    if (!g_epoch) return;
    for (auto it = g_players.begin(); it != g_players.end();) it = now - it->second.at > 5000 ? g_players.erase(it) : std::next(it);
    protocol::Message m;
    m.type = protocol::Type::State;
    m.player = observe::Here();
    m.player.id = steam::MySteamId();
    if (!m.player.id) return;
    if (!g_hostLobby) return (void)SendTo(g_host, m);
    for (uint64_t guest : g_welcomed) {
        SendTo(guest, m);
        for (const auto& [id, seen] : g_players) {
            if (id == guest) continue;
            protocol::Message other = m;
            other.player = seen.player;
            SendTo(guest, other);
        }
    }
}

// Warns when the players are spread over more areas than the game can keep loaded. Only a warning until a test shows
// that these readings are right (verify in game).
void CheckParty(uint64_t now) {
    protocol::Player host = observe::Here();
    std::vector<protocol::Player> guests;
    for (const auto& [id, seen] : g_players)
        if (id != g_host) guests.push_back(seen.player);
    if (!g_hostLobby) {
        const auto it = g_players.find(g_host);
        if (it == g_players.end()) return;
        guests.push_back(host);
        host = it->second.player;
    }
    if (guests.empty() || rules::PartyTogether(host, guests)) {
        g_apartSince = 0;
        return;
    }
    if (!g_apartSince) g_apartSince = now;
    if (now - g_apartSince < 3000 || now < g_nextApartNotice) return;
    g_nextApartNotice = now + 30000;
    auto loaded = [](const protocol::Player& p) {
        std::string s;
        char b[12];
        for (uint32_t a : p.active)
            if (a) snprintf(b, sizeof(b), " %08x", a), s += b;
        return s;
    };
    KLOG_INFO("party: host in %08x (loaded%s)", host.area, loaded(host).c_str());
    for (const auto& g : guests)
        KLOG_INFO("party: guest in %08x (loaded%s)%s", g.area, loaded(g).c_str(), g.settled ? "" : " loading");
    notice::Show("Your group is too far apart. Wait for each other, or the game may crash.");
}

// Call the game's leave function only when the game shows a session.
void Leave() {
    KLOG_INFO("leave: pressed (thread %lu)", GetCurrentThreadId());
    void* nsm = NetSessionManager();
    if (nsm && (Read<uint32_t>(nsm, 0xA4) != 0 || HasController(MultiplayManager()))) {
        Fn<LeaveSession_t>(game::kLeaveSession)(nsm);
        notice::Show("You left the session.");
    } else {
        notice::Show(g_invite || g_listCall ? "Search or invite cancelled." : "You're not in a session.");
    }
    ClearSession();
    g_invite = 0;
    MessageBeep(MB_OK);
}

// --- Both: log every change of the session state and the active controller

void LogChanges() {
    static uint32_t lastSys = ~0u, lastHj = ~0u, lastState = ~0u;
    static void* lastCtrl = reinterpret_cast<void*>(1);
    if (void* nsm = NetSessionManager()) {
        const uint32_t sys = Read<uint32_t>(nsm, 0xA0), hj = Read<uint32_t>(nsm, 0xA4);
        if (sys != lastSys || hj != lastHj) {
            KLOG_INFO("state: session system %u, host/join %u", sys, hj);
            lastSys = sys; lastHj = hj;
        }
    }
    void* mgr = MultiplayManager();
    static int lastBlock = -1;
    if (mgr && Read<uint8_t>(mgr, 8) != lastBlock) {
        lastBlock = Read<uint8_t>(mgr, 8);
        KLOG_INFO("state: multiplay manager +8 = %d (the guest refuses to join while this is above 0)", lastBlock);
    }
    void* ctrl = mgr ? Read<void*>(mgr, 0x40) : nullptr;
    if (ctrl != lastCtrl) {
        KLOG_INFO("state: active controller %p%s", ctrl,
                  IsVtable(ctrl, game::kVtJoinCtrl) ? " (guest)" : IsVtable(ctrl, game::kVtAcceptCtrl) ? " (host)" : "");
        lastCtrl = ctrl;
        lastState = ~0u;
    }
    if (IsVtable(ctrl, game::kVtJoinCtrl)) {
        const uint32_t st = Read<uint32_t>(ctrl, 0xF8);
        if (st != lastState) {
            KLOG_INFO("state: guest controller state %u", st);
            lastState = st;
        }
    }
    // The host controller goes into the manager's list rather than +0x40.
    static void* lastHost = nullptr;
    static std::string lastHostFields;
    void* host = nullptr;
    if (mgr) {
        void** begin = Read<void**>(mgr, 0x48);
        void** end = Read<void**>(mgr, 0x50);
        for (void** it = begin; it && it < end; ++it)
            if (IsVtable(*it, game::kVtAcceptCtrl)) { host = *it; break; }
    }
    if (host != lastHost) {
        KLOG_INFO("state: host controller %p", host);
        lastHost = host;
        lastHostFields.clear();
    }
    if (host) {
        char fields[160];
        snprintf(fields, sizeof(fields), "+150=%u +198=%u +1B0=%u +1B8=%08x", Read<uint32_t>(host, 0x150),
                 Read<uint32_t>(host, 0x198), Read<uint32_t>(host, 0x1B0), Read<uint32_t>(host, 0x1B8));
        if (lastHostFields != fields) {
            KLOG_INFO("state: host controller %s", fields);
            lastHostFields = fields;
        }
    }
}

// --- Diagnostics: the guest's join call and why a guest controller ends

char hkJoinWithKey(void* nsm, void* info) {
    KLOG_INFO("join: start (session system %u, host/join %u)", Read<uint32_t>(nsm, 0xA0), Read<uint32_t>(nsm, 0xA4));
    const char r = oJoinWithKey(nsm, info);
    KLOG_INFO("join: %s (session system %u, host/join %u)", r ? "STARTED" : "REFUSED", Read<uint32_t>(nsm, 0xA0),
              Read<uint32_t>(nsm, 0xA4));
    return r;
}

void hkGuestEndRequest(void* ctrl, uint32_t reason) {
    KLOG_INFO("guest controller: end requested, reason %u (state %u)", reason, Read<uint32_t>(ctrl, 0xF8));
    oGuestEndRequest(ctrl, reason);
}

void hkLeaveSession(void* nsm) {
    const auto caller = reinterpret_cast<uintptr_t>(KINDRED_RETURN_ADDRESS()) - game::Addr(0);
    KLOG_INFO("session: leave requested from exe+0x%zx (host/join %u)", static_cast<size_t>(caller), Read<uint32_t>(nsm, 0xA4));
    oLeaveSession(nsm);
}

// --- Steam peer-to-peer traffic (may be called from network threads)

struct PeerStats {
    uint32_t sent = 0, sentBytes = 0, sendFailed = 0, received = 0, receivedBytes = 0, accepted = 0, closed = 0;
    uint32_t loggedSent = 0, loggedReceived = 0;
    std::map<int, uint32_t> sentPerChannel, receivedPerChannel;
};
std::mutex g_p2pMutex;
std::map<uint64_t, PeerStats> g_p2p;
bool g_p2pChanged = false;

void LogPacket(const char* dir, uint64_t peer, const void* data, uint32_t size, int channel) {
    KLOG_INFO("p2p: %s %016llx: %u bytes, channel %d, starts %s", dir, static_cast<unsigned long long>(peer), size, channel,
              Hex(static_cast<const uint8_t*>(data), size < 32 ? size : 32).c_str());
}

bool hkP2PSend(void* self, uint64_t remote, const void* data, uint32_t size, int sendType, int channel) {
    const bool ok = oP2PSend(self, remote, data, size, sendType, channel);
    bool log = false;
    {
        std::lock_guard<std::mutex> lock(g_p2pMutex);
        PeerStats& st = g_p2p[remote];
        if (ok) { ++st.sent; st.sentBytes += size; ++st.sentPerChannel[channel]; } else { ++st.sendFailed; }
        log = st.loggedSent < 8 && ++st.loggedSent;
        g_p2pChanged = true;
    }
    if (log) LogPacket(ok ? "sent to" : "send FAILED to", remote, data, size, channel);
    return ok;
}

bool hkP2PRead(void* self, void* dest, uint32_t cap, uint32_t* size, uint64_t* remote, int channel) {
    const bool ok = oP2PRead(self, dest, cap, size, remote, channel);
    if (!ok || !size || !remote) return ok;
    bool log = false;
    {
        std::lock_guard<std::mutex> lock(g_p2pMutex);
        PeerStats& st = g_p2p[*remote];
        ++st.received; st.receivedBytes += *size; ++st.receivedPerChannel[channel];
        log = st.loggedReceived < 8 && ++st.loggedReceived;
        g_p2pChanged = true;
    }
    if (log) LogPacket("received from", *remote, dest, *size, channel);
    return ok;
}

bool hkP2PAccept(void* self, uint64_t remote) {
    const bool ok = oP2PAccept(self, remote);
    KLOG_INFO("p2p: accept connection from %016llx -> %s", static_cast<unsigned long long>(remote), ok ? "ok" : "FAILED");
    std::lock_guard<std::mutex> lock(g_p2pMutex);
    ++g_p2p[remote].accepted;
    g_p2pChanged = true;
    return ok;
}

bool hkP2PClose(void* self, uint64_t remote) {
    KLOG_INFO("p2p: close connection with %016llx", static_cast<unsigned long long>(remote));
    {
        std::lock_guard<std::mutex> lock(g_p2pMutex);
        ++g_p2p[remote].closed;
        g_p2pChanged = true;
    }
    return oP2PClose(self, remote);
}

void LogP2PTotals() {
    std::lock_guard<std::mutex> lock(g_p2pMutex);
    if (!g_p2pChanged) return;
    g_p2pChanged = false;
    for (const auto& [peer, st] : g_p2p) {
        std::string channels;
        for (const auto& [ch, n] : st.sentPerChannel) channels += " out[" + std::to_string(ch) + "]=" + std::to_string(n);
        for (const auto& [ch, n] : st.receivedPerChannel) channels += " in[" + std::to_string(ch) + "]=" + std::to_string(n);
        KLOG_INFO("p2p: %016llx sent %u (%u B, %u failed), received %u (%u B), accepted %u, closed %u;%s",
                  static_cast<unsigned long long>(peer), st.sent, st.sentBytes, st.sendFailed, st.received,
                  st.receivedBytes, st.accepted, st.closed, channels.c_str());
    }
}

// Connection state with every peer seen so far, logged when it changes.
void LogP2PStates() {
    std::vector<uint64_t> peers;
    {
        std::lock_guard<std::mutex> lock(g_p2pMutex);
        for (const auto& kv : g_p2p) peers.push_back(kv.first);
    }
    if (g_hostLobby) for (int i = 0, n = steam::LobbyMemberCount(g_hostLobby); i < n; ++i) peers.push_back(steam::LobbyMember(g_hostLobby, i));
    if (g_joinedLobby) for (int i = 0, n = steam::LobbyMemberCount(g_joinedLobby); i < n; ++i) peers.push_back(steam::LobbyMember(g_joinedLobby, i));
    static std::map<uint64_t, std::string> last;
    const uint64_t me = steam::MySteamId();
    for (uint64_t peer : peers) {
        if (!peer || peer == me) continue;
        steam::P2PState st{};
        char line[200];
        if (steam::P2PSessionState(peer, st))
            snprintf(line, sizeof(line), "active %u, connecting %u, error %u, relay %u, queued %d B / %d packets, remote %u.%u.%u.%u:%u",
                     st.active, st.connecting, st.error, st.usingRelay, st.bytesQueued, st.packetsQueued,
                     st.remoteIp >> 24, (st.remoteIp >> 16) & 255, (st.remoteIp >> 8) & 255, st.remoteIp & 255, st.remotePort);
        else
            snprintf(line, sizeof(line), "no session");
        if (last[peer] != line) {
            KLOG_INFO("p2p: connection with %016llx: %s", static_cast<unsigned long long>(peer), line);
            last[peer] = line;
        }
    }
}

// Lobby members, logged when they change (host lobby and the lobby the guest entered).
void LogLobbyMembers() {
    static std::map<uint64_t, std::string> last;
    for (uint64_t lobby : {g_hostLobby, g_joinedLobby}) {
        if (!lobby) continue;
        const uint64_t owner = steam::LobbyOwner(lobby);
        std::string line;
        for (int i = 0, n = steam::LobbyMemberCount(lobby); i < n; ++i) {
            char id[24];
            const uint64_t m = steam::LobbyMember(lobby, i);
            snprintf(id, sizeof(id), " %016llx%s", static_cast<unsigned long long>(m), m == owner ? "(owner)" : "");
            line += id;
        }
        if (last[lobby] != line) {
            KLOG_INFO("lobby %llu members:%s", static_cast<unsigned long long>(lobby), line.empty() ? " none" : line.c_str());
            last[lobby] = line;
        }
    }
}

// --- Field watches: logs every 32-bit value that changes in an object (capped per object)

struct Watch {
    explicit Watch(const char* n) : name(n) {}
    const char* name;
    const void* obj = nullptr;
    std::vector<uint8_t> last;
    std::map<size_t, int> streak;  // consecutive checks a value changed in
    std::set<size_t> muted;        // values that change constantly (timers): no longer logged
    int lines = 0;
};

void DiffWatch(Watch& w, const void* obj, size_t size) {
    if (obj != w.obj) {
        w.obj = obj;
        w.lines = 0;
        w.streak.clear();
        w.muted.clear();
        w.last.assign(size, 0);
        if (obj) {
            std::memcpy(w.last.data(), obj, size);
            KLOG_INFO("watch %s: now %p, first bytes %s", w.name, obj, Hex(static_cast<const uint8_t*>(obj), size < 0x60 ? size : 0x60).c_str());
        }
        return;
    }
    if (!obj || w.lines >= 400) return;
    const auto* cur = static_cast<const uint8_t*>(obj);
    int changed = 0;
    for (size_t off = 0; off + 4 <= size; off += 4) {
        uint32_t a, b;
        std::memcpy(&a, &w.last[off], 4);
        std::memcpy(&b, cur + off, 4);
        if (a == b) { w.streak[off] = 0; continue; }
        if (w.muted.count(off)) continue;
        if (++w.streak[off] >= 4) {
            w.muted.insert(off);
            KLOG_INFO("watch %s +%03zx changes constantly (timer?), no longer logged", w.name, off);
            continue;
        }
        if (changed < 16) KLOG_INFO("watch %s +%03zx: %08x -> %08x", w.name, off, a, b);
        ++changed;
    }
    if (changed > 16) KLOG_INFO("watch %s: %d more changed values", w.name, changed - 16);
    w.lines += changed > 16 ? 17 : changed;
    if (w.lines >= 400) KLOG_INFO("watch %s: line limit reached, no more changes logged for this object", w.name);
    std::memcpy(w.last.data(), cur, size);
}

void WatchObjects() {
    static Watch nsmWatch{"session manager"}, guestWatch{"guest controller"}, hostWatch{"host controller"}, mgrWatch{"multiplay manager"};
    void* mgr = MultiplayManager();
    void* guest = mgr && IsVtable(Read<void*>(mgr, 0x40), game::kVtJoinCtrl) ? Read<void*>(mgr, 0x40) : nullptr;
    void* host = nullptr;
    if (mgr)
        for (void** it = Read<void**>(mgr, 0x48), **end = Read<void**>(mgr, 0x50); it && it < end; ++it)
            if (IsVtable(*it, game::kVtAcceptCtrl)) { host = *it; break; }
    DiffWatch(nsmWatch, NetSessionManager(), 0xC0);
    DiffWatch(mgrWatch, mgr, 0x58);
    DiffWatch(guestWatch, guest, 0x200);
    DiffWatch(hostWatch, host, 0x1C0);
}

// --- Steam events the game receives (its own registered callbacks)

void OnSteamCallback(void* self, void* param) {
    if (!param) return;
    if (IsVtable(self, game::kVtCbLobbyChatUpdate)) {
        const uint32_t change = Read<uint32_t>(param, 24);  // 1 entered, 2 left, 4 disconnected, 8 kicked, 16 banned
        if (g_joinedLobby && Read<uint64_t>(param, 0) == g_joinedLobby && (change & (2 | 4 | 8 | 16))) {
            const uint64_t member = Read<uint64_t>(param, 8);
            g_players.erase(member);
            if (member == g_host) {  // nothing more to send; the game ends the session itself
                g_epoch = 0;
                g_host = 0;
                g_players.clear();
                g_nextHello = ~0ull;
                g_proofSends = 30;
            }
        }
        if (g_hostLobby && Read<uint64_t>(param, 0) == g_hostLobby && (change & (2 | 4 | 8 | 16))) {
            // A member can leave and rejoin between two polls.
            const uint64_t member = Read<uint64_t>(param, 8);
            g_accepted.erase(member);
            g_refused.erase(member);
            g_verified.erase(member);
            g_waiting.erase(member);
            g_welcomed.erase(member);
            g_players.erase(member);
        }
        KLOG_INFO("steam event: lobby %llu, member %016llx changed (%u) by %016llx",
                  static_cast<unsigned long long>(Read<uint64_t>(param, 0)), static_cast<unsigned long long>(Read<uint64_t>(param, 8)),
                  change, static_cast<unsigned long long>(Read<uint64_t>(param, 16)));
    } else if (IsVtable(self, game::kVtCbP2PRequest)) {
        KLOG_INFO("steam event: peer connection request from %016llx", static_cast<unsigned long long>(Read<uint64_t>(param, 0)));
    } else if (IsVtable(self, game::kVtCbP2PFail)) {
        // 1 target not running the app, 2 no rights to the app, 3 target not logged in to Steam, 4 timeout
        KLOG_INFO("steam event: peer connection FAILED with %016llx, error %u",
                  static_cast<unsigned long long>(Read<uint64_t>(param, 0)), Read<uint8_t>(param, 8));
    }
}
void hkChat0(void* s, void* p, uint8_t f, uint64_t c) { OnSteamCallback(s, p); oChatUpdate[0](s, p, f, c); }
void hkChat1(void* s, void* p, uint8_t f, uint64_t c) { OnSteamCallback(s, p); oChatUpdate[1](s, p, f, c); }
void hkReq0(void* s, void* p, uint8_t f, uint64_t c) { OnSteamCallback(s, p); oP2PRequest[0](s, p, f, c); }
void hkReq1(void* s, void* p, uint8_t f, uint64_t c) { OnSteamCallback(s, p); oP2PRequest[1](s, p, f, c); }
void hkFail0(void* s, void* p, uint8_t f, uint64_t c) { OnSteamCallback(s, p); oP2PFail[0](s, p, f, c); }
void hkFail1(void* s, void* p, uint8_t f, uint64_t c) { OnSteamCallback(s, p); oP2PFail[1](s, p, f, c); }

// Guest controller method 5: the only way from state 2 to 3.
uint64_t hkGuestEvent(void* ctrl, void* data, void* a3, void* a4) {
    KLOG_INFO("guest controller: event (method 5) in state %u, offline flag %u, data %p %s", Read<uint32_t>(ctrl, 0xF8),
              MultiplayManager() ? Read<uint8_t>(MultiplayManager(), 8) : 0, data,
              data ? Hex(static_cast<const uint8_t*>(data), 32).c_str() : "");
    const uint64_t r = oGuestEvent(ctrl, data, a3, a4);
    KLOG_INFO("guest controller: after event, state %u", Read<uint32_t>(ctrl, 0xF8));
    return r;
}

void LogSteamIdentity() {
    auto owner = [](const char* accessor) -> std::string {
        void* iface = steam::Interface(accessor);
        if (!iface) return "unavailable";
        HMODULE m = nullptr;
        wchar_t name[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>((*static_cast<void***>(iface))[0]), &m))
            GetModuleFileNameW(m, name, MAX_PATH);
        std::string s = log::Utf8(name);
        const size_t slash = s.find_last_of("\\/");
        return slash == std::string::npos ? s : s.substr(slash + 1);
    };
    KLOG_INFO("steam: app %u, me %016llx, server time %u", steam::AppId(), static_cast<unsigned long long>(steam::MySteamId()),
              steam::ServerTime());
    KLOG_INFO("steam: matchmaking in %s, networking in %s, user in %s, utils in %s", owner("SteamMatchmaking").c_str(),
              owner("SteamNetworking").c_str(), owner("SteamUser").c_str(), owner("SteamUtils").c_str());
}

// Steam's interfaces exist only after the game has started Steam, so these hooks go in on the first update.
void InstallP2PHooks() {
    void* net = steam::Networking();
    if (!net) {
        KLOG_INFO("p2p: no ISteamNetworking");
        return;
    }
    auto** vt = *static_cast<void***>(net);
    HMODULE owner = nullptr;
    wchar_t ownerName[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(vt[0]), &owner))
        GetModuleFileNameW(owner, ownerName, MAX_PATH);
    KLOG_INFO("p2p: ISteamNetworking %p, implemented in %s", net, log::Utf8(ownerName).c_str());
    bool ok = hooks::HookAddress(vt[0], reinterpret_cast<void*>(&hkP2PSend), reinterpret_cast<void**>(&oP2PSend), "SendP2PPacket");
    ok = hooks::HookAddress(vt[2], reinterpret_cast<void*>(&hkP2PRead), reinterpret_cast<void**>(&oP2PRead), "ReadP2PPacket") && ok;
    ok = hooks::HookAddress(vt[3], reinterpret_cast<void*>(&hkP2PAccept), reinterpret_cast<void**>(&oP2PAccept), "AcceptP2PSessionWithUser") && ok;
    ok = hooks::HookAddress(vt[4], reinterpret_cast<void*>(&hkP2PClose), reinterpret_cast<void**>(&oP2PClose), "CloseP2PSessionWithUser") && ok;
    if (ok) ok = hooks::EnableAll();
    KLOG_INFO("p2p: traffic logging %s", ok ? "on" : "FAILED");
}

// --- Per-frame work, right after the game's own Steam update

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

void hkRunCallbacks() {
    oRunCallbacks();
    static bool announced = false, f8 = false, f9 = false, f10 = false, leave = false;
    static uint64_t relinkAt = 0;
    const config::Config& cfg = config::Get();
    if (!announced) {
        announced = true;
        KLOG_INFO("session: Steam update running (thread %lu); F%d = host, F%d = join, F%d = leave, F8 = log marker", GetCurrentThreadId(), cfg.hostKey - 0x6F, cfg.joinKey - 0x6F, cfg.leaveKey - 0x6F);
        LogSteamIdentity();
        InstallP2PHooks();
        KLOG_INFO("session: Steam invites %s", steam::RegisterInviteHandler(&OnInvite) ? "on" : "unavailable");
        if (const uint64_t lobby = rules::ParseConnectLobby(GetCommandLineW())) OnInvite(lobby, 0);  // started from an invite
        relinkAt = GetTickCount64() + 20000;
    }
    if (Pressed(cfg.hostKey, f9)) HostCreate();
    if (Pressed(cfg.joinKey, f10)) Join();
    if (Pressed(cfg.leaveKey, leave)) Leave();
    if (Pressed(VK_F8, f8)) {
        static int mark = 0;
        KLOG_INFO("F8: ---------- MARK %d ----------", ++mark);
        MessageBeep(MB_OK);
    }
    const uint64_t now = GetTickCount64();
    if (g_openBy && now >= g_openBy) {
        g_openBy = 0;
        KLOG_INFO("host: the session isn't open after 30 s (%s)", g_hostStarting ? "no answer from Steam" : "mod files still being checked");
        notice::Refused("Opening the session takes long. Wait, or press " + LeaveKey() + " and host again.");
    }
    if (g_publishAt && now >= g_publishAt) {
        g_publishAt = 0;
        PublishSessionInfo();
    }
    if (relinkAt && now >= relinkAt) {  // the game and Steam install their crash filters after start-up
        relinkAt = 0;
        crash::Relink();
    }
    PollSearch(now);
    PollInvite(now);
    SendProofs(now);
    ReadKindredChannel(now);
    SendHello(now);
    if (g_guest && g_epoch && events::TakeRestNotice()) {  // tell the host's Kindred to reset the world (Seamless rule)
        protocol::Message m;
        m.type = protocol::Type::Rest;
        KLOG_INFO("guest: rested at a bonfire -> asked the host to reset the world: %s", SendTo(g_host, m) ? "sent" : "NOT sent");
    }
    observe::Tick(now);
    events::Tick();
    heapwatch::Tick(g_hostLobby != 0);
    KeepOnline(now);
    LogChanges();
    static uint64_t nextWatch = 0, nextClock = 0;
    if (now >= nextWatch) {
        nextWatch = now + 250;
        WatchObjects();
    }
    if (now >= g_nextPoll) {
        g_nextPoll = now + 1000;
        PollLobby();
        SendStates(now);
        CheckParty(now);
        static int totals = 0;
        if (++totals % 10 == 1) LogP2PTotals();
        LogP2PStates();
        LogLobbyMembers();
    }
    if (now >= nextClock) {
        nextClock = now + 30000;
        KLOG_INFO("clock: steam server time %u", steam::ServerTime());
    }
}

// --- Steam's answers to the game's own lobby calls

void OnLobbyCreated(void* self, void* param, uint8_t ioFailure) {
    if (!IsVtable(self, game::kVtLobbyCreated) || !param) return;
    const int32_t result = Read<int32_t>(param, 0);   // LobbyCreated_t::m_eResult (1 = OK)
    const uint64_t lobby = Read<uint64_t>(param, 8);  // LobbyCreated_t::m_ulSteamIDLobby
    KLOG_INFO("steam: lobby created, result %d%s, lobby %llu", result, ioFailure ? " (IO failure)" : "",
              static_cast<unsigned long long>(lobby));
    if (!g_hostStarting) return;  // leave key pressed while creation was pending
    g_hostStarting = false;
    if (result == 1 && !ioFailure) {
        g_hostLobby = lobby;
        g_publishAt = GetTickCount64() + 1500;  // let the game finish handling the new lobby first
        BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&g_epoch), sizeof(g_epoch), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!g_epoch) g_epoch = 1;  // 0 means "not known"
    } else {
        g_openBy = 0;
        notice::Refused("Steam couldn't create the session. Check that you're online.");
    }
}

void OnLobbyEnter(void* self, void* param, uint8_t ioFailure) {
    if (!IsVtable(self, game::kVtLobbyEnter) || !param) return;
    const uint64_t lobby = Read<uint64_t>(param, 0);     // LobbyEnter_t::m_ulSteamIDLobby
    const uint32_t response = Read<uint32_t>(param, 16); // LobbyEnter_t::m_EChatRoomEnterResponse (1 = OK)
    KLOG_INFO("steam: lobby entered %llu, response %u%s, members %d", static_cast<unsigned long long>(lobby), response,
              ioFailure ? " (IO failure)" : "", steam::LobbyMemberCount(lobby));
    if (g_guest && !ioFailure && response == 1 && lobby != g_hostLobby) {
        g_joinedLobby = lobby;
        g_enteredAt = GetTickCount64();
        g_nextHello = g_enteredAt + 3000;  // the game's own handshake goes first
        g_proofLobby = 0;  // restart proofs even on re-entry to the same lobby
        const std::string tag = steam::LobbyData(lobby, kKeyTag);  // joined by join line: the host may still use a password
        if (!tag.empty() && tag != g_tag) {
            KLOG_INFO("guest: this host uses a password that isn't ours, so it won't let us in");
            notice::Refused("The host uses a different password. Press " + LeaveKey() + ", set it in kindred.ini and restart the game.");
        }
    }
}

// Slot 0 is Run(param, ioFailure, call): the game only uses it when `call` is the one it is waiting for.
// Slot 1 is Run(param): no IO-failure flag.
bool Awaited(const void* self, uint64_t call) { return self && Read<uint64_t>(self, 0x10) == call; }
void hkCreated0(void* s, void* p, uint8_t f, uint64_t c) { if (Awaited(s, c)) OnLobbyCreated(s, p, f); oCreated[0](s, p, f, c); }
void hkCreated1(void* s, void* p, uint8_t f, uint64_t c) { OnLobbyCreated(s, p, 0); oCreated[1](s, p, f, c); }
void hkEnter0(void* s, void* p, uint8_t f, uint64_t c) { if (Awaited(s, c)) OnLobbyEnter(s, p, f); oEnter[0](s, p, f, c); }
void hkEnter1(void* s, void* p, uint8_t f, uint64_t c) { OnLobbyEnter(s, p, 0); oEnter[1](s, p, f, c); }

}  // namespace

bool CoopActive() { return g_coopActive; }

void Disable() { g_disabled = true; }

bool Install() {
    if (!game::IsSupportedBuild()) {
        KLOG_INFO("session: DarkSoulsII.exe isn't version 1.03, co-op sessions are off");
        return false;
    }
    if (PasswordMode()) {
        uint8_t h[32] = {};
        Sha256("kindred-tag\n" + config::Get().password, h);
        g_tag = Hex(h, 16);
    }
    if (config::Get().maxGuests > 3) {  // the game allows 3 of our sign type (2 in some areas); it has 5 slots
        for (const uintptr_t rva : game::kSlotRules) {
            auto* rule = reinterpret_cast<uint32_t*>(game::Addr(rva));
            if ((rule[0] == 2 || rule[0] == 3) && (rule[1] & 4)) rule[0] = 5;
            else KLOG_INFO("session: unexpected slot rule at exe+%llx, left alone", static_cast<unsigned long long>(rva));
        }
        KLOG_INFO("session: guest slots raised to 5 (untested with more than 1 guest)");
    }
    auto** created = reinterpret_cast<void**>(game::Addr(game::kVtLobbyCreated));
    auto** enter = reinterpret_cast<void**>(game::Addr(game::kVtLobbyEnter));
    bool ok = hooks::HookExportT({L"steam_api64.dll"}, "SteamAPI_RunCallbacks", &hkRunCallbacks, &oRunCallbacks);
    ok = hooks::HookAddress(created[0], reinterpret_cast<void*>(&hkCreated0), reinterpret_cast<void**>(&oCreated[0]), "LobbyCreated 0") && ok;
    ok = hooks::HookAddress(created[1], reinterpret_cast<void*>(&hkCreated1), reinterpret_cast<void**>(&oCreated[1]), "LobbyCreated 1") && ok;
    ok = hooks::HookAddress(enter[0], reinterpret_cast<void*>(&hkEnter0), reinterpret_cast<void**>(&oEnter[0]), "LobbyEnter 0") && ok;
    ok = hooks::HookAddress(enter[1], reinterpret_cast<void*>(&hkEnter1), reinterpret_cast<void**>(&oEnter[1]), "LobbyEnter 1") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kJoinWithKey)), reinterpret_cast<void*>(&hkJoinWithKey),
                            reinterpret_cast<void**>(&oJoinWithKey), "join with key") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kGuestEndRequest)), reinterpret_cast<void*>(&hkGuestEndRequest),
                            reinterpret_cast<void**>(&oGuestEndRequest), "guest end request") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kLeaveSession)), reinterpret_cast<void*>(&hkLeaveSession),
                            reinterpret_cast<void**>(&oLeaveSession), "leave session") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kGuestEvent)), reinterpret_cast<void*>(&hkGuestEvent),
                            reinterpret_cast<void**>(&oGuestEvent), "guest event (method 5)") && ok;
    auto** chat = reinterpret_cast<void**>(game::Addr(game::kVtCbLobbyChatUpdate));
    auto** req = reinterpret_cast<void**>(game::Addr(game::kVtCbP2PRequest));
    auto** fail = reinterpret_cast<void**>(game::Addr(game::kVtCbP2PFail));
    ok = hooks::HookAddress(chat[0], reinterpret_cast<void*>(&hkChat0), reinterpret_cast<void**>(&oChatUpdate[0]), "LobbyChatUpdate 0") && ok;
    ok = hooks::HookAddress(chat[1], reinterpret_cast<void*>(&hkChat1), reinterpret_cast<void**>(&oChatUpdate[1]), "LobbyChatUpdate 1") && ok;
    ok = hooks::HookAddress(req[0], reinterpret_cast<void*>(&hkReq0), reinterpret_cast<void**>(&oP2PRequest[0]), "P2PSessionRequest 0") && ok;
    ok = hooks::HookAddress(req[1], reinterpret_cast<void*>(&hkReq1), reinterpret_cast<void**>(&oP2PRequest[1]), "P2PSessionRequest 1") && ok;
    ok = hooks::HookAddress(fail[0], reinterpret_cast<void*>(&hkFail0), reinterpret_cast<void**>(&oP2PFail[0]), "P2PSessionConnectFail 0") && ok;
    ok = hooks::HookAddress(fail[1], reinterpret_cast<void*>(&hkFail1), reinterpret_cast<void**>(&oP2PFail[1]), "P2PSessionConnectFail 1") && ok;
    return ok;
}

}  // namespace kindred::session
