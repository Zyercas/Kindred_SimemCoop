#include "hooks.h"

#include <windows.h>

#include "MinHook.h"
#include "log.h"

namespace kindred::hooks {

bool Init() {
    const MH_STATUS s = MH_Initialize();
    if (s != MH_OK) KLOG_ERROR("MinHook init failed: %s", MH_StatusToString(s));
    return s == MH_OK;
}

bool HookExport(std::initializer_list<const wchar_t*> modules, const char* proc, void* detour, void** original) {
    for (const wchar_t* mod : modules) {
        HMODULE h = GetModuleHandleW(mod);
        if (!h || !GetProcAddress(h, proc)) continue;
        const MH_STATUS s = MH_CreateHookApi(mod, proc, detour, original);
        if (s == MH_OK) {
            KLOG_INFO("hooked %s!%s", log::Utf8(mod).c_str(), proc);
            return true;
        }
        KLOG_ERROR("could not hook %s!%s: %s", log::Utf8(mod).c_str(), proc, MH_StatusToString(s));
    }
    KLOG_ERROR("%s not hooked", proc);
    return false;
}

bool HookAddress(void* target, void* detour, void** original, const char* name) {
    const MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s == MH_OK) KLOG_INFO("hooked %s at %p", name, target);
    else KLOG_ERROR("could not hook %s at %p: %s", name, target, MH_StatusToString(s));
    return s == MH_OK;
}

bool EnableAll() {
    const MH_STATUS s = MH_EnableHook(MH_ALL_HOOKS);
    if (s != MH_OK) KLOG_ERROR("enabling hooks failed: %s", MH_StatusToString(s));
    return s == MH_OK;
}

}  // namespace kindred::hooks
