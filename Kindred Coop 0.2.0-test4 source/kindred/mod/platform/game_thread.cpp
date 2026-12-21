#include "platform/game_thread.h"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

#include "features/feature.h"
#include "platform/guard.h"
#include "platform/hooks.h"
#include "platform/log.h"

namespace kindred::game_thread {

namespace {

const uint64_t g_startMs = GetTickCount64();

std::mutex g_mutex;                          // protects g_queue
std::vector<std::function<void()>> g_queue;  // swapped out by Pump
std::atomic<bool> g_shutdown{false};
std::atomic<DWORD> g_gameThread{0};          // first thread that called Pump
std::atomic<bool> g_foreignWarned{false};
std::atomic<uint64_t> g_dropped{0};
std::atomic<size_t> g_queued{0};
thread_local bool t_inPump = false;

using RunCallbacks_t = void (*)();
RunCallbacks_t oRunCallbacks = nullptr;

void NoteDrop(const char* why) {
    const uint64_t n = g_dropped.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n % 1000 == 0) KLOG_WARN("game thread: task dropped (%s), %llu dropped so far", why,
                                           static_cast<unsigned long long>(n));
}

// One task, fault-contained. C++ exceptions are caught here so they never reach the game's frames.
void RunTask(std::function<void()>& task) {
    bool threw = false;
    const bool ok = guard::Invoke("game thread task", [&] {
        try {
            task();
        } catch (...) {
            threw = true;
        }
    });
    if (!ok) KLOG_ERROR("game thread: a task faulted and was dropped");
    else if (threw) KLOG_ERROR("game thread: a task threw and was dropped");
}

// The framework's hook: never throws, always calls the original first.
void hkRunCallbacks() {
    oRunCallbacks();
    Pump();
}

}  // namespace

bool Post(std::function<void()> task) {
    if (!task) return false;
    if (g_shutdown.load(std::memory_order_acquire)) {
        NoteDrop("shutting down");
        return false;
    }
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_queue.size() >= kMaxQueued) {
            // Release the lock before logging? Logging takes its own lock, never ours: no ordering issue.
            NoteDrop("queue full");
            return false;
        }
        g_queue.push_back(std::move(task));
        g_queued.store(g_queue.size(), std::memory_order_relaxed);
        return true;
    } catch (...) {
        NoteDrop("out of memory");
        return false;
    }
}

void Pump() {
    if (g_shutdown.load(std::memory_order_acquire) || t_inPump) return;
    const DWORD self = GetCurrentThreadId();
    DWORD expected = 0;
    if (!g_gameThread.compare_exchange_strong(expected, self) && expected != self) {
        if (!g_foreignWarned.exchange(true))
            KLOG_WARN("game thread: Pump called from thread %lu, but the game thread is %lu; ignored", self, expected);
        return;
    }
    t_inPump = true;
    try {
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            tasks.swap(g_queue);
            g_queued.store(0, std::memory_order_relaxed);
        }
        for (auto& t : tasks) {
            if (g_shutdown.load(std::memory_order_acquire)) break;
            RunTask(t);
        }
        if (!g_shutdown.load(std::memory_order_acquire)) features::TickAll(NowMs());
    } catch (...) {
        KLOG_ERROR("game thread: unexpected exception in Pump");
    }
    t_inPump = false;
}

bool IsCurrent() { return t_inPump; }

uint64_t NowMs() { return GetTickCount64() - g_startMs; }

bool InstallPump() {
    if (!GetModuleHandleW(L"steam_api64.dll")) {
        KLOG_WARN("game thread: steam_api64.dll isn't loaded; no per-frame game thread this run");
        return false;
    }
    if (!hooks::HookExportT({L"steam_api64.dll"}, "SteamAPI_RunCallbacks", &hkRunCallbacks, &oRunCallbacks,
                            hooks::kFrameworkOwner))
        return false;
    return hooks::EnableOwner(hooks::kFrameworkOwner);
}

void Shutdown() {
    g_shutdown.store(true, std::memory_order_release);
    try {
        std::vector<std::function<void()>> drop;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            drop.swap(g_queue);
            g_queued.store(0, std::memory_order_relaxed);
        }
        // `drop` destroyed here, outside the lock (task captures may have destructors that log).
    } catch (...) {
    }
}

size_t QueuedCount() { return g_queued.load(std::memory_order_relaxed); }
uint64_t DroppedCount() { return g_dropped.load(std::memory_order_relaxed); }

}  // namespace kindred::game_thread
