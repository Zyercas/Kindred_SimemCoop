// The game thread: the one thread allowed to touch game state, call game functions or Steam interfaces.
//
// In game it is the thread that calls SteamAPI_RunCallbacks (confirmed in 0.2.0-test2); the hook on that
// export (InstallPump, owned by the framework, not by any feature) calls Pump() right after the game's own
// Steam update, once per frame. Other threads (init, file/DNS hook detours, background hashing) Post() work
// instead of doing it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>

namespace kindred::game_thread {

// Queues `task` to run on the game thread at the next Pump(). Safe from any thread, never blocks long.
// Tasks posted after shutdown started, or while kMaxQueued tasks are already waiting, are dropped (logged).
// Returns false if the task was dropped.
bool Post(std::function<void()> task);

constexpr size_t kMaxQueued = 4096;

// Runs queued tasks (each fault-contained: a task that faults or throws is logged and dropped, the others
// still run), then every feature's Tick (features::TickAll). Game thread only: the first thread that calls
// Pump becomes the game thread; calls from any other thread are ignored (logged once). Not reentrant: a
// nested call from inside a task or Tick returns immediately.
void Pump();

// True while running inside Pump() on the game thread.
bool IsCurrent();

// Milliseconds since start, monotonic. The clock every core state machine is fed with.
uint64_t NowMs();

// Hooks steam_api64.dll!SteamAPI_RunCallbacks (hook owner "framework") so Pump runs once per frame after
// the game's own Steam update, and enables that hook. Init thread, after hooks::Init(). False if Steam's
// DLL isn't loaded (e.g. the end-to-end stand-in game): features then simply never tick.
bool InstallPump();

// Process detach / shutdown: drops queued tasks, later Post()s are dropped and Pump() does nothing.
void Shutdown();

// Tests / diagnostics.
size_t QueuedCount();
uint64_t DroppedCount();

}  // namespace kindred::game_thread
