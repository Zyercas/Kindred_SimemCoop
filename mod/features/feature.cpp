// Feature registry: install order, per-feature fault isolation, and switching broken features off.
//
// Threads: Register/InstallAll run on the init thread before the game is resumed. TickAll runs on the game
// thread. Disable may run on either (and from a feature's own Tick). The entry list is frozen when InstallAll
// starts, so later readers iterate it without a lock; per-entry state is atomic.
#include "features/feature.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <vector>

#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"

namespace kindred::features {

namespace {

struct Entry {
    std::unique_ptr<Feature> feature;
    std::atomic<bool> enabled{false};   // installed and not disabled
    std::atomic<bool> disabled{false};  // Disable() ran (or started)
    std::atomic<bool> shutDown{false};  // Shutdown() ran (or started)
};

SRWLOCK g_lock = SRWLOCK_INIT;  // only for Register vs. InstallAll
std::vector<std::unique_ptr<Entry>> g_entries;
std::atomic<bool> g_frozen{false};

Entry* EntryOf(const Feature* f) {
    if (!f) return nullptr;
    for (auto& e : g_entries)
        if (e->feature.get() == f) return e.get();
    return nullptr;
}

const char* NameOf(const Feature* f) {
    const char* n = f ? f->Name() : nullptr;
    return n ? n : "?";
}

// Runs a feature callback fault-contained and exception-contained. False if it faulted or threw.
template <typename Fn>
bool Contained(const char* what, Fn&& fn, bool* threw) {
    bool t = false;
    const bool ok = guard::Invoke(what, [&] {
        try {
            fn();
        } catch (...) {
            t = true;
        }
    });
    if (threw) *threw = t;
    return ok && !t;
}

void RunShutdown(Entry* e) {
    if (e->shutDown.exchange(true)) return;
    bool threw = false;
    if (!Contained(NameOf(e->feature.get()), [&] { e->feature->Shutdown(); }, &threw))
        KLOG_ERROR("feature %s: Shutdown %s", NameOf(e->feature.get()), threw ? "threw" : "faulted");
}

}  // namespace

void Register(std::unique_ptr<Feature> feature) {
    if (!feature) return;
    if (g_frozen.load()) {
        KLOG_ERROR("feature %s registered after InstallAll; ignored", NameOf(feature.get()));
        return;
    }
    try {
        auto e = std::make_unique<Entry>();
        e->feature = std::move(feature);
        AcquireSRWLockExclusive(&g_lock);
        try {
            g_entries.push_back(std::move(e));
        } catch (...) {
            ReleaseSRWLockExclusive(&g_lock);
            throw;
        }
        ReleaseSRWLockExclusive(&g_lock);
    } catch (...) {
        KLOG_ERROR("feature registration failed (out of memory)");
    }
}

bool InstallAll() {
    AcquireSRWLockExclusive(&g_lock);
    g_frozen.store(true);
    ReleaseSRWLockExclusive(&g_lock);

    for (auto& e : g_entries) {
        Feature* f = e->feature.get();
        const char* name = NameOf(f);
        bool installed = false, threw = false;
        const bool clean = Contained(name, [&] { installed = f->Install(); }, &threw);
        if (clean && installed) {
            e->enabled.store(true);
            KLOG_INFO("feature %s: installed%s", name, f->Critical() ? " (critical)" : "");
            continue;
        }
        const char* why = !clean ? (threw ? "Install threw" : "Install faulted") : "Install failed";
        if (f->Critical()) {
            KLOG_ERROR("feature %s (critical): %s", name, why);
            return false;
        }
        e->enabled.store(true);  // so Disable() runs its full path (hooks off + Shutdown)
        Disable(f, why);
    }

    // Hooks are created disabled; switch on those of every feature that installed, in registration order.
    for (auto& e : g_entries) {
        if (!e->enabled.load()) continue;
        Feature* f = e->feature.get();
        if (hooks::EnableOwner(NameOf(f))) continue;
        if (f->Critical()) {
            KLOG_ERROR("feature %s (critical): its hooks could not be enabled", NameOf(f));
            return false;
        }
        Disable(f, "hooks could not be enabled");
    }
    return true;
}

void TickAll(uint64_t nowMs) {
    if (!g_frozen.load(std::memory_order_acquire)) return;
    for (auto& e : g_entries) {
        if (!e->enabled.load(std::memory_order_acquire)) continue;
        Feature* f = e->feature.get();
        bool threw = false;
        if (!Contained(NameOf(f), [&] { f->Tick(nowMs); }, &threw)) Disable(f, threw ? "Tick threw" : "Tick faulted");
    }
}

void Disable(Feature* feature, const char* reason) {
    Entry* e = EntryOf(feature);
    if (!e) return;
    const char* name = NameOf(feature);
    if (!reason) reason = "no reason given";
    if (feature->Critical()) {
        // Turning off the save redirect or the server block would leave the player unprotected: keep it on.
        KLOG_ERROR("feature %s (critical) reported a problem (%s); it stays active", name, reason);
        return;
    }
    if (e->disabled.exchange(true)) return;  // idempotent, also when called from its own Shutdown
    e->enabled.store(false, std::memory_order_release);
    KLOG_WARN("feature %s disabled: %s", name, reason);
    hooks::DisableOwner(name);
    RunShutdown(e);
}

bool IsEnabled(const char* name) {
    if (!name) return false;
    for (auto& e : g_entries)
        if (!strcmp(NameOf(e->feature.get()), name)) return e->enabled.load(std::memory_order_acquire);
    return false;
}

Feature* Find(const char* name) {
    if (!name) return nullptr;
    for (auto& e : g_entries)
        if (!strcmp(NameOf(e->feature.get()), name)) return e->feature.get();
    return nullptr;
}

void ShutdownAll() {
    for (auto it = g_entries.rbegin(); it != g_entries.rend(); ++it) {
        Entry* e = it->get();
        if (!e->enabled.exchange(false)) continue;
        if (!e->feature->Critical()) hooks::DisableOwner(NameOf(e->feature.get()));
        RunShutdown(e);
    }
}

}  // namespace kindred::features
