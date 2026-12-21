// Thin wrapper over MinHook.
#pragma once
#include <initializer_list>

namespace kindred::hooks {

bool Init();

// Hooks an exported function, trying each module in order. Returns false if none worked.
bool HookExport(std::initializer_list<const wchar_t*> modules, const char* proc, void* detour, void** original);

template <typename T>
bool HookExportT(std::initializer_list<const wchar_t*> modules, const char* proc, T detour, T* original) {
    return HookExport(modules, proc, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

// Hooks a function inside the game by address.
bool HookAddress(void* target, void* detour, void** original, const char* name);

bool EnableAll();

}  // namespace kindred::hooks
