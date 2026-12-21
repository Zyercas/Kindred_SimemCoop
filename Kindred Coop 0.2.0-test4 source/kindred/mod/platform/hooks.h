// MinHook wrapper with ownership: every hook belongs to an owner (a feature's Name(), or kFrameworkOwner),
// so a broken feature can be switched off by disabling exactly its hooks (features::Disable). Disabled hooks
// pass straight through to the original; hook memory is never freed while the process runs, so a thread that
// is inside a detour while it gets disabled finishes normally.
//
// Hooks are created disabled. EnableOwner / EnableAll switch them on (once the owner installed successfully).
// Never hook ws2_32!WSAStartup (Mod Engine's network block lives there) or anything in Mod Engine itself.
#pragma once
#include <cstdint>
#include <initializer_list>

namespace kindred::game {
enum class Sym : uint16_t;
}

namespace kindred::hooks {

constexpr char kFrameworkOwner[] = "framework";  // the game-thread pump; never disabled by a feature

bool Init();
// Process detach (FreeLibrary only): disables and removes every hook. Never at runtime.
void Uninit();

// Hooks an exported function, trying each module in order. Returns false if none worked.
// Logs the module, address and owner; notes when the target already starts with a jump (another mod's
// hook: MinHook chains on top of it) and dumps the prologue if hooking fails.
bool HookExport(std::initializer_list<const wchar_t*> modules, const char* proc, void* detour, void** original,
                const char* owner);

template <typename T>
bool HookExportT(std::initializer_list<const wchar_t*> modules, const char* proc, T detour, T* original,
                 const char* owner) {
    return HookExport(modules, proc, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), owner);
}

// Hooks a function inside the game by address. Prefer HookVerified.
bool HookAddress(void* target, void* detour, void** original, const char* name, const char* owner);

template <typename T>
bool HookAddressT(void* target, T detour, T* original, const char* name, const char* owner) {
    return HookAddress(target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name, owner);
}

// Hooks the game function `sym` (game::Resolve); refuses (false, logged) if the symbol didn't verify.
// Implemented in game/symbols.cpp so platform/ doesn't depend on game/.
bool HookVerified(game::Sym sym, void* detour, void** original, const char* owner);

template <typename T>
bool HookVerifiedT(game::Sym sym, T detour, T* original, const char* owner) {
    return HookVerified(sym, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), owner);
}

// Enables every created hook of `owner`. False if any failed (those stay disabled) or the owner was disabled.
bool EnableOwner(const char* owner);
// Disables every hook of `owner` for the rest of the run (later EnableOwner calls are refused). Idempotent.
void DisableOwner(const char* owner);
bool IsOwnerDisabled(const char* owner);

// Enables the hooks of every owner that wasn't disabled. False if any hook failed to enable.
bool EnableAll();

// Tests / diagnostics.
int CountHooks(const char* owner, bool enabledOnly);

}  // namespace kindred::hooks
