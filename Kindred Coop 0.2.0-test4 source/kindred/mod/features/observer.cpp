#include "features/observer.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>

#include "game/layout.h"
#include "game/symbols.h"
#include "game/world.h"
#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"

#if defined(_MSC_VER)
#include <intrin.h>
#define KINDRED_CALLER() (_ReturnAddress())
#else
#define KINDRED_CALLER() (__builtin_return_address(0))
#endif

namespace kindred::features {

namespace {

// Hooked functions have unknown arity and return type, so every detour takes eight integer-sized arguments (the
// four register ones plus four stack slots that always exist above the return address) and forwards all of them
// unchanged, returning the original's rax. Nothing is called into the game from a detour; only logging.
using Fn8 = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
#define OBS_ARGS uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7
#define OBS_PASS a0, a1, a2, a3, a4, a5, a6, a7

constexpr uint32_t kMaxLinesPerHook = 400;  // rare events: log each, but never unboundedly
constexpr uint32_t kFlagMaxPerWindow = 200;
constexpr uint64_t kFlagWindowMs = 60000;
constexpr uint64_t kFlagDedupeMs = 5000;
constexpr uint64_t kTickMs = 500;

Fn8 oGuestEnd, oLeave, oSendHome, oPhantomReturn, oFlagSet;
std::atomic<uint32_t> nGuestEnd{0}, nLeave{0}, nSendHome{0}, nPhantomReturn{0}, nFlagSet{0};
uintptr_t g_vtJoinCtrl = 0;  // resolved at Install; compared in the GuestEndRequest detour

struct Where {
    char text[96];
    explicit Where(const void* addr) { log::DescribeAddress(addr, text, sizeof(text)); }
};

// True if this call should still be logged (first kMaxLinesPerHook per hook; the last one says so).
bool Admit(std::atomic<uint32_t>& counter, const char* what) {
    const uint32_t n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == kMaxLinesPerHook + 1) KLOG_INFO("observer: %s: further calls are counted but not logged", what);
    return n <= kMaxLinesPerHook;
}

uintptr_t hkGuestEnd(OBS_ARGS) {
    if (Admit(nGuestEnd, "GuestEndRequest")) {
        const Where w(KINDRED_CALLER());
        uint32_t state = 0xFFFFFFFFu;
        uintptr_t vt = 0;
        const bool isJoin = guard::Read(reinterpret_cast<const void*>(a0), 0, vt) && vt == g_vtJoinCtrl && vt != 0;
        if (isJoin) guard::Read(reinterpret_cast<const void*>(a0), game::layout::kJoinCtrlState, state);
        KLOG_INFO("observer: GuestEndRequest reason=%d ctrl_state=%d ctrl=%s (#%u) from %s",
                  static_cast<int>(static_cast<int32_t>(a1)), static_cast<int>(state), isJoin ? "join" : "OTHER?",
                  nGuestEnd.load(std::memory_order_relaxed), w.text);
    }
    return oGuestEnd(OBS_PASS);
}
uintptr_t hkLeave(OBS_ARGS) {
    if (Admit(nLeave, "LeaveSession")) {
        const Where w(KINDRED_CALLER());
        KLOG_INFO("observer: LeaveSession (#%u) from %s", nLeave.load(std::memory_order_relaxed), w.text);
    }
    return oLeave(OBS_PASS);
}
uintptr_t hkSendHome(OBS_ARGS) {
    if (Admit(nSendHome, "SendEveryoneHome")) {
        const Where w(KINDRED_CALLER());
        KLOG_INFO("observer: SendEveryoneHome reason=%d (#%u) from %s", static_cast<int>(static_cast<int32_t>(a1)),
                  nSendHome.load(std::memory_order_relaxed), w.text);
    }
    return oSendHome(OBS_PASS);
}
uintptr_t hkPhantomReturn(OBS_ARGS) {
    if (Admit(nPhantomReturn, "PhantomReturnAfterBoss")) {
        const Where w(KINDRED_CALLER());
        KLOG_INFO("observer: PhantomReturnAfterBoss (#%u) from %s", nPhantomReturn.load(std::memory_order_relaxed),
                  w.text);
    }
    return oPhantomReturn(OBS_PASS);
}

// --- EventFlagSet(mgr, id, value): rate limited and de-duplicated.
class FlagLog {
public:
    void Note(uint32_t id, uint32_t value, const void* caller, uint64_t now) {
        std::lock_guard<std::mutex> lock(mu_);
        Roll(now);
        const uint64_t key = (static_cast<uint64_t>(id) << 8) | (value & 0xFF);
        Slot& s = slots_[(key * 0x9E3779B97F4A7C15ull) >> 58];  // 64 slots
        if (s.key == key && s.at != 0 && now - s.at < kFlagDedupeMs) {
            ++dups_;
            s.at = now;
            return;
        }
        s.key = key;
        s.at = now;
        if (logged_ >= kFlagMaxPerWindow) {
            ++suppressed_;
            return;
        }
        ++logged_;
        const Where w(caller);
        KLOG_INFO("observer: EventFlagSet id=%u value=%u from %s", id, value & 0xFF, w.text);
    }
    void Flush(uint64_t now) {
        std::lock_guard<std::mutex> lock(mu_);
        Roll(now);
    }

private:
    struct Slot {
        uint64_t key = ~0ull;
        uint64_t at = 0;
    };
    void Roll(uint64_t now) {
        if (windowStart_ == 0) windowStart_ = now;
        if (now - windowStart_ < kFlagWindowMs) return;
        if (suppressed_ || dups_)
            KLOG_INFO("observer: EventFlagSet: %u lines suppressed (rate limit), %u repeats skipped in the last minute",
                      suppressed_, dups_);
        windowStart_ = now;
        logged_ = suppressed_ = dups_ = 0;
    }
    std::mutex mu_;
    Slot slots_[64];
    uint64_t windowStart_ = 0;
    uint32_t logged_ = 0, suppressed_ = 0, dups_ = 0;
};
FlagLog g_flagLog;

uintptr_t hkFlagSet(OBS_ARGS) {
    nFlagSet.fetch_add(1, std::memory_order_relaxed);
    g_flagLog.Note(static_cast<uint32_t>(a1), static_cast<uint32_t>(a2), KINDRED_CALLER(), GetTickCount64());
    return oFlagSet(OBS_PASS);
}

// --- Tick: world state changes.
struct Snapshot {
    int state = -2, loading = -2, phantom = -2, conn = -2;  // -2 = never read, -1 = unavailable
    uint32_t map = 0xFFFFFFFEu;                             // 0xFFFFFFFE never read, 0xFFFFFFFF unavailable
    bool operator==(const Snapshot& o) const {
        return state == o.state && loading == o.loading && phantom == o.phantom && conn == o.conn && map == o.map;
    }
};

class Observer final : public Feature {
public:
    explicit Observer(bool enabled) : enabled_(enabled) {}
    const char* Name() const override { return kObserverName; }

    bool Install() override {
        if (!enabled_) {
            KLOG_INFO("observer: off ([debug] observers = false)");
            return true;
        }
        // Resolve (and log verification of) the world symbols up front so the log shows them even if the world
        // never becomes readable.
        game::Resolve(game::Sym::GameManager);
        game::Resolve(game::Sym::NetHolder);
        g_vtJoinCtrl = game::Resolve(game::Sym::VtJoinCtrl);

        int hooked = 0, missing = 0;
        auto hook = [&](game::Sym s, Fn8 detour, Fn8* orig) {
            if (hooks::HookVerified(s, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(orig), kObserverName))
                ++hooked;
            else {
                ++missing;
                KLOG_WARN("observer: no hook for %s (symbol unavailable); continuing without it", game::Def(s).name);
            }
        };
        hook(game::Sym::GuestEndRequest, &hkGuestEnd, &oGuestEnd);
        hook(game::Sym::LeaveSession, &hkLeave, &oLeave);
        hook(game::Sym::SendEveryoneHome, &hkSendHome, &oSendHome);
        hook(game::Sym::PhantomReturnAfterBoss, &hkPhantomReturn, &oPhantomReturn);
        hook(game::Sym::EventFlagSet, &hkFlagSet, &oFlagSet);
        KLOG_INFO("observer: %d hook(s) installed, %d unavailable; world ticks every %llu ms", hooked, missing,
                  static_cast<unsigned long long>(kTickMs));
        return true;
    }

    void Tick(uint64_t nowMs) override {
        if (!enabled_ || nowMs - lastTick_ < kTickMs) return;
        lastTick_ = nowMs;
        g_flagLog.Flush(GetTickCount64());

        Snapshot s;
        const auto state = game::world::GameState();
        const auto loading = game::world::IsLoading();
        const auto map = game::world::CurrentMapId();
        const auto phantom = game::world::PlayerPhantomId();
        const auto conn = game::world::ConnectionType();
        s.state = state ? *state : -1;
        s.loading = loading ? (*loading ? 1 : 0) : -1;
        s.map = map ? *map : 0xFFFFFFFFu;
        s.phantom = phantom ? *phantom : -1;
        s.conn = conn ? *conn : -1;
        if (s == last_) return;

        char changed[96] = "";
        size_t n = 0;
        auto note = [&](bool diff, const char* name) {
            if (diff && n + 12 < sizeof(changed)) n += static_cast<size_t>(snprintf(changed + n, sizeof(changed) - n, "%s%s", n ? "," : "", name));
        };
        note(s.state != last_.state, "state");
        note(s.loading != last_.loading, "loading");
        note(s.map != last_.map, "map");
        note(s.phantom != last_.phantom, "phantom");
        note(s.conn != last_.conn, "conn");
        last_ = s;

        char mapText[32] = "?";
        if (map) snprintf(mapText, sizeof(mapText), "%s", game::worldmath::FormatMapId(*map).text);
        char st[16] = "?", ld[16] = "?", ph[16] = "?", cn[16] = "?";
        if (state) snprintf(st, sizeof(st), "%d", *state);
        if (loading) snprintf(ld, sizeof(ld), "%d", *loading ? 1 : 0);
        if (phantom) snprintf(ph, sizeof(ph), "%d", *phantom);
        if (conn) snprintf(cn, sizeof(cn), "%d", *conn);
        KLOG_INFO("world: map %s state %s loading %s phantom %s conn %s (changed: %s)", mapText, st, ld, ph, cn, changed);
    }

private:
    bool enabled_;
    uint64_t lastTick_ = 0;
    Snapshot last_;
};

}  // namespace

std::unique_ptr<Feature> MakeObserver(const core::Config& config) {
    return std::make_unique<Observer>(config.debug.observers);
}

}  // namespace kindred::features
