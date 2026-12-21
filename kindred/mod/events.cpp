// The game's area events decide fog walls, lock-in and boss rooms with event condition objects. Six of them
// ask about multiplayer (EventConditionNet_* and EventConditionMap_IsPlayerInsideMultiPlayZone); each has an
// evaluate method (vtable slot 1) taking the condition object and returning bool. These hooks log the first
// answer of every condition object and every change, so a test shows which checks drive what players see.
//
// World rules (test 16):
// - Area events and event scripts never see a multiplayer session ("solo rules", on from the start). The black fog
//   walls are area events that switch on when IsMultiPlay turns true, so they are never created. Test 13
//   crashed when the session ended and those fog objects were torn down after area changes.
// - In a Kindred session the guest's event and talk scripts are told the guest is not a visitor (EzState function
//   130602), so levers, doors and NPC talk run for the guest, and the bonfire prompt is shown to the guest.
// - In a Kindred session the bonfire's "can I rest" check (test 18) and the resting state machine (test 19) are told
//   there is no session, so host and guest can rest and get the bonfire menu; vanilla refuses during any session.
// - Resting is a world reset (enemies come back). The host's game does it for both players; a guest's game can't
//   (the host owns the enemies). When the guest rests, session.cpp tells the host, whose game then runs the same reset
//   (test 19), unless the host is in a boss fight. Seamless Co-op does the same: one rest resets the world for all.
// - Every other "visitor" or "in a session" check that answers yes is logged once per call site, for the next step.
#include "events.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "game.h"
#include "hooks.h"
#include "log.h"
#include "session.h"

namespace kindred::events {
namespace {

using Check_t = bool(__fastcall*)(void* cond);

template <typename T>
T At(const void* cond, size_t off) {
    T v;
    std::memcpy(&v, static_cast<const uint8_t*>(cond) + off, sizeof v);
    return v;
}

std::mutex g_mutex;
std::unordered_map<const void*, bool> g_last;
int g_lines = 0;
constexpr int kMaxLines = 3000;
std::atomic<bool> g_solo{true};

// True for a condition object's first answer and every later change (until the line limit).
bool Changed(const void* cond, bool result, bool& fresh) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto [it, inserted] = g_last.try_emplace(cond, result);
    fresh = inserted;
    if (!inserted && it->second == result) return false;
    it->second = result;
    if (g_lines >= kMaxLines) return false;
    if (++g_lines == kMaxLines) KLOG_INFO("event: line limit reached, no more event checks logged");
    return true;
}

#define KINDRED_NOTE(cond, r, fmt, ...)                                                                      \
    do {                                                                                                     \
        bool fresh_;                                                                                         \
        if (Changed(cond, r, fresh_))                                                                        \
            KLOG_INFO("event: " fmt " @%p -> %s%s", __VA_ARGS__, cond, (r) ? "true" : "false",              \
                      fresh_ ? "" : " (changed)");                                                           \
    } while (0)

Check_t oIsMultiPlay, oIsHost, oIsHostDead, oIsOffline, oInsideZone, oPlayerCount;

bool __fastcall hkIsMultiPlay(void* cond) {
    const unsigned want = At<uint8_t>(cond, 0x10);
    const bool r = oIsMultiPlay(cond);  // asks kNetIsMultiPlay, answered below
    KINDRED_NOTE(cond, r, "IsMultiPlay(want %u)%s", want, g_solo.load() ? " [solo rules]" : "");
    return r;
}

// --- The game's answers behind the checks

using Net_t = bool(__fastcall*)(void* net);
Net_t oNetIsMultiPlay, oNetIsClient, oIsVisitor, oInSession;
uintptr_t g_retScriptIsClient, g_retBonfireGuide, g_retBonfireUse, g_retBonfireRest, g_retBonfireState2, g_exe;
using State_t = int(__fastcall*)(void* session);
State_t oSessionState;
using Void_t = void (*)();
Void_t oWorldReset;
std::atomic<bool> g_restNotice{false};  // guest: rested during a session, the host has to be told (session.cpp)

// Call sites whose "guest/visitor" check answered yes on this game: logged once each by Tick.
struct Site {
    std::atomic<uintptr_t> ret{0};
    std::atomic<bool> logged{false};
    std::atomic<char> kind{0};  // written right after ret; Tick waits for it
    bool overridden = false;
};
Site g_sites[128];

void NoteSite(uintptr_t ret, char kind, bool overridden) {
    size_t i = (ret >> 2) % 128;
    for (size_t n = 0; n < 128; ++n, i = (i + 1) % 128) {
        uintptr_t cur = g_sites[i].ret.load(std::memory_order_relaxed);
        if (cur == ret) return;
        if (cur == 0) {
            if (g_sites[i].ret.compare_exchange_strong(cur, ret)) {
                g_sites[i].overridden = overridden;
                g_sites[i].kind.store(kind, std::memory_order_release);
                return;
            }
            if (cur == ret) return;
        }
    }
}

bool __fastcall hkNetIsMultiPlay(void* net) {
    if (g_solo.load(std::memory_order_relaxed)) return false;
    return oNetIsMultiPlay(net);
}

bool __fastcall hkNetIsClient(void* net) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!oNetIsClient(net)) return false;
    const bool override = ret == g_retScriptIsClient && session::CoopActive();
    NoteSite(ret, 'c', override);
    return !override;
}

bool __fastcall hkInSession(void* session) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!oInSession(session)) return false;
    const bool override = (ret == g_retBonfireUse || ret == g_retBonfireRest) && session::CoopActive();
    NoteSite(ret, 's', override);
    return !override;
}

int __fastcall hkSessionState(void* session) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    const int r = oSessionState(session);
    if (!r) return 0;
    const bool override = ret == g_retBonfireState2 && session::CoopActive();
    NoteSite(ret, 's', override);
    return override ? 0 : r;
}

void hkWorldReset() {
    // The visitor thunk ignores its argument (it reads the GameManagerImp global itself).
    if (session::CoopActive() && oIsVisitor(nullptr)) g_restNotice = true;
    oWorldReset();
}

// Enemy sync for an area this game hasn't loaded: skip that enemy instead of crashing (test 20).
using EnemyLookup_t = bool(__fastcall*)(void* sync, uint16_t index, uint32_t* out);
using AreaById_t = uint8_t*(__fastcall*)(void* mapManager, uint32_t id);
EnemyLookup_t oEnemyLookup;
AreaById_t g_areaById;
std::atomic<uint32_t> g_skipArea{0};
std::atomic<int> g_skips{0};

bool __fastcall hkEnemyLookup(void* sync, uint16_t index, uint32_t* out) {
    if (!(index & 0x800)) {  // the other list (+0x160) is already checked by the game
        auto* gm = *reinterpret_cast<uint8_t**>(game::Addr(game::kGameManager));
        const uint32_t id = *reinterpret_cast<const uint32_t*>(static_cast<uint8_t*>(sync) + 0x18);
        uint8_t* area = gm ? g_areaById(*reinterpret_cast<void**>(gm + 0x38), id) : nullptr;
        if (area && !*reinterpret_cast<void**>(area + 0x168)) {
            g_skipArea = id;
            g_skips.fetch_add(1);
            return false;
        }
    }
    return oEnemyLookup(sync, index, out);
}

bool __fastcall hkIsVisitor(void* net) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (!oIsVisitor(net)) return false;
    const bool override = ret == g_retBonfireGuide && session::CoopActive();
    NoteSite(ret, 'v', override);
    return !override;
}

bool __fastcall hkIsHost(void* cond) {
    const bool r = oIsHost(cond);
    KINDRED_NOTE(cond, r, "IsHost(want %u, mode %u)", unsigned(At<uint8_t>(cond, 0x10)), unsigned(At<uint8_t>(cond, 0x11)));
    return r;
}

bool __fastcall hkIsHostDead(void* cond) {
    const bool r = oIsHostDead(cond);
    KINDRED_NOTE(cond, r, "IsHostDead(want %u)", unsigned(At<uint8_t>(cond, 0x10)));
    return r;
}

bool __fastcall hkIsOffline(void* cond) {
    const bool r = oIsOffline(cond);
    KINDRED_NOTE(cond, r, "IsOffline(want %u)", unsigned(At<uint8_t>(cond, 0x10)));
    return r;
}

bool __fastcall hkInsideZone(void* cond) {
    const bool r = oInsideZone(cond);
    KINDRED_NOTE(cond, r, "IsPlayerInsideMultiPlayZone(zone %d, want %u)", At<int32_t>(cond, 0x10),
                 unsigned(At<uint8_t>(cond, 0x14)));
    return r;
}

bool __fastcall hkPlayerCount(void* cond) {
    const bool r = oPlayerCount(cond);
    KINDRED_NOTE(cond, r, "CompareMultiPlayNum(%d, %d, %d, %u)", At<int32_t>(cond, 0x10), At<int32_t>(cond, 0x14),
                 At<int32_t>(cond, 0x18), unsigned(At<uint8_t>(cond, 0x1C)));
    return r;
}

bool Hook(uintptr_t rva, void* detour, Check_t* original, const char* name) {
    return hooks::HookAddress(reinterpret_cast<void*>(game::Addr(rva)), detour, reinterpret_cast<void**>(original), name);
}

}  // namespace

bool Install() {
    g_exe = game::Addr(0);
    g_retScriptIsClient = game::Addr(game::kRetScriptIsClient);
    g_retBonfireGuide = game::Addr(game::kRetBonfireGuide);
    g_retBonfireUse = game::Addr(game::kRetBonfireUse);
    g_retBonfireRest = game::Addr(game::kRetBonfireRest);
    g_retBonfireState2 = game::Addr(game::kRetBonfireState2);
    bool ok = Hook(game::kNetIsMultiPlay, reinterpret_cast<void*>(&hkNetIsMultiPlay), &oNetIsMultiPlay, "net IsMultiPlay");
    ok = Hook(game::kNetIsClient, reinterpret_cast<void*>(&hkNetIsClient), &oNetIsClient, "net IsClient") && ok;
    ok = Hook(game::kIsVisitor, reinterpret_cast<void*>(&hkIsVisitor), &oIsVisitor, "visitor flag") && ok;
    ok = Hook(game::kInSession, reinterpret_cast<void*>(&hkInSession), &oInSession, "in-session check") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kSessionState)), reinterpret_cast<void*>(&hkSessionState),
                            reinterpret_cast<void**>(&oSessionState), "session state") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kWorldReset)), reinterpret_cast<void*>(&hkWorldReset),
                            reinterpret_cast<void**>(&oWorldReset), "rest world reset") && ok;
    g_areaById = reinterpret_cast<AreaById_t>(game::Addr(game::kAreaById));
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kNetEnemyLookup)), reinterpret_cast<void*>(&hkEnemyLookup),
                            reinterpret_cast<void**>(&oEnemyLookup), "enemy sync lookup") && ok;
    KLOG_INFO("world rules: area events see no multiplayer session (no black fog); in a Kindred session the guest's "
              "event/talk scripts and bonfire prompt treat the guest as a host, both players can rest at bonfires, and a "
              "guest's rest resets the host's world too");
    ok = Hook(game::kEvIsMultiPlay, reinterpret_cast<void*>(&hkIsMultiPlay), &oIsMultiPlay, "event IsMultiPlay");
    ok = Hook(game::kEvIsHost, reinterpret_cast<void*>(&hkIsHost), &oIsHost, "event IsHost") && ok;
    ok = Hook(game::kEvIsHostDead, reinterpret_cast<void*>(&hkIsHostDead), &oIsHostDead, "event IsHostDead") && ok;
    ok = Hook(game::kEvIsOffline, reinterpret_cast<void*>(&hkIsOffline), &oIsOffline, "event IsOffline") && ok;
    ok = Hook(game::kEvInsideZone, reinterpret_cast<void*>(&hkInsideZone), &oInsideZone, "event IsPlayerInsideMultiPlayZone") && ok;
    ok = Hook(game::kEvPlayerCount, reinterpret_cast<void*>(&hkPlayerCount), &oPlayerCount, "event CompareMultiPlayNum") && ok;
    return ok;
}

void ToggleSoloRules() {
    const bool on = !g_solo.load();
    g_solo = on;
    {
        // Log every condition's next answer again, so the log shows what the switch changed.
        std::lock_guard<std::mutex> lock(g_mutex);
        g_last.clear();
    }
    KLOG_INFO("F11: solo rules %s (area events %s a multiplayer session%s)", on ? "ON" : "OFF", on ? "no longer see" : "see",
              on ? "" : "; black fog comes back; test only, may crash when it is removed");
    MessageBeep(on ? MB_OK : MB_ICONHAND);
}

bool TakeRestNotice() { return g_restNotice.exchange(false); }

bool WorldResetFromGuest() {
    if (!oWorldReset) return false;
    // A boss fight in progress: [[GameManagerImp +0x70] +0x88] +0x14 > 0. Seamless Co-op refuses rests during boss fights.
    auto* gm = *reinterpret_cast<uint8_t**>(game::Addr(game::kGameManager));
    uint8_t* events = gm ? *reinterpret_cast<uint8_t**>(gm + 0x70) : nullptr;
    uint8_t* boss = events ? *reinterpret_cast<uint8_t**>(events + 0x88) : nullptr;
    const int32_t fight = boss ? *reinterpret_cast<int32_t*>(boss + 0x14) : 0;
    if (fight > 0) {
        KLOG_INFO("world: the guest rested, but a boss fight (%d) is on: world not reset", fight);
        return false;
    }
    KLOG_INFO("world: the guest rested at a bonfire -> resetting this world (enemies come back for both players)");
    oWorldReset();
    return true;
}

void Tick() {
    static int logged = 0;
    static uint64_t lastAt = 0;
    const int skips = g_skips.load();
    if (skips != logged && (logged == 0 || GetTickCount64() - lastAt >= 5000)) {
        const uint32_t a = g_skipArea.load();
        KLOG_INFO("net: enemy data from the other player for area m%02u_%02u_%02u_%02u, which this game has not loaded: "
                  "skipped (%d enemy updates so far; the game crashed on these in test 19)",
                  a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255, skips);
        logged = skips;
        lastAt = GetTickCount64();
    }
    for (Site& s : g_sites) {
        const uintptr_t ret = s.ret.load(std::memory_order_acquire);
        const char kind = s.kind.load(std::memory_order_acquire);
        if (!ret || !kind || s.logged.load(std::memory_order_relaxed)) continue;
        s.logged = true;
        KLOG_INFO("world: %s check answered yes, called from exe+%llx%s",
                  kind == 'c' ? "guest (130602 helper)" : kind == 's' ? "in-session" : "visitor",
                  static_cast<unsigned long long>(ret - 5 - g_exe), s.overridden ? " -> answered no for Kindred" : "");
    }
}

}  // namespace kindred::events
