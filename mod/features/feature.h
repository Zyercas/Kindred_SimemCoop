// What a feature is, and how a broken one gets switched off instead of taking the game down with it.
//
// Lifecycle (docs/architecture.md):
//   Install()   init thread, game still suspended by the launcher: resolve symbols, create hooks.
//   Tick()      game thread, once per frame, only while enabled.
//   Shutdown()  once, when the feature is disabled (fault, failed install, or process exit). Must leave
//               the game in a vanilla state: its hooks pass straight through afterwards, its sessions are left.
#pragma once
#include <cstdint>
#include <memory>

namespace kindred::features {

class Feature {
public:
    virtual ~Feature() = default;
    virtual const char* Name() const = 0;

    // Critical features protect the player's files or accounts (save redirect, server block). If one
    // can't be installed the game is closed instead of running unprotected. Everything else just turns off.
    virtual bool Critical() const { return false; }

    virtual bool Install() = 0;
    virtual void Tick(uint64_t /*nowMs*/) {}
    virtual void Shutdown() {}
};

// Registration happens in dllmain before InstallAll(). Order of registration = install and tick order.
void Register(std::unique_ptr<Feature> feature);

// Installs every registered feature. Returns false if a critical feature failed (caller closes the game).
bool InstallAll();

// Game thread. Ticks every enabled feature; a feature whose Tick faults (guard::) is disabled.
void TickAll(uint64_t nowMs);

// Switches a feature off for the rest of the run: logs `reason`, disables its hooks, calls Shutdown().
// Safe to call from the feature itself. Never called for critical features (those close the game).
void Disable(Feature* feature, const char* reason);

bool IsEnabled(const char* name);

// The registered feature called `name`, or nullptr. The pointer stays valid for the whole run.
Feature* Find(const char* name);

// Process exit: Shutdown() on every enabled feature, in reverse order. Hooks of critical features stay
// active (the game may still save while exiting); hooks of the others are disabled.
void ShutdownAll();

}  // namespace kindred::features
