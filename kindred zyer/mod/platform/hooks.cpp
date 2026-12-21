#include "platform/hooks.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "MinHook.h"
#include "platform/guard.h"
#include "platform/log.h"

namespace kindred::hooks {

namespace {

struct Record {
    void* target;
    std::string owner;
    std::string name;
    bool enabled;
    bool queued = false;  // transient, EnableOwner only
};

// SRW lock: no exceptions from locking. Never held while calling into features.
SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<Record> g_records;
std::vector<std::string> g_disabledOwners;
bool g_initialized = false;

const char* SafeOwner(const char* owner) { return (owner && *owner) ? owner : "unowned"; }

bool OwnerDisabledLocked(const char* owner) {
    for (const auto& o : g_disabledOwners)
        if (o == owner) return true;
    return false;
}

// Where a leading jump in a prologue goes, if there is one (another mod's or the OS's hook).
uintptr_t LeadingJumpTarget(const uint8_t* code, uintptr_t at) {
    if (code[0] == 0xE9) {  // jmp rel32
        int32_t rel;
        memcpy(&rel, code + 1, 4);
        return at + 5 + static_cast<intptr_t>(rel);
    }
    if (code[0] == 0xEB) return at + 2 + static_cast<int8_t>(code[1]);  // jmp rel8
    if (code[0] == 0xFF && code[1] == 0x25) {                             // jmp [rip+disp32]
        int32_t rel;
        memcpy(&rel, code + 2, 4);
        uintptr_t dest = 0;
        if (guard::Read(reinterpret_cast<const void*>(at + 6 + static_cast<intptr_t>(rel)), 0, dest)) return dest;
        return 1;
    }
    if (code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0) {  // mov rax, imm64; jmp rax
        uintptr_t dest;
        memcpy(&dest, code + 2, 8);
        return dest;
    }
    return 0;
}

void Hex(const uint8_t* p, size_t n, char* out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 4 < cap; ++i) o += static_cast<size_t>(snprintf(out + o, cap - o, "%02X ", p[i]));
    if (o > 0) out[o - 1] = '\0';
    else if (cap) out[0] = '\0';
}

// Reports what's at a target before (pre-patched?) and after a failed hook (prologue bytes).
void DescribeTarget(const char* label, void* target, bool failed) {
    uint8_t code[16] = {};
    if (!guard::ReadBytes(target, code, sizeof(code))) {
        KLOG_ERROR("hooks: %s: target %p is not readable", label, target);
        return;
    }
    const uintptr_t jump = LeadingJumpTarget(code, reinterpret_cast<uintptr_t>(target));
    if (jump) {
        char where[512];
        log::DescribeAddress(reinterpret_cast<const void*>(jump), where, sizeof(where));
        KLOG_INFO("hooks: %s already starts with a jump to %s (another mod's hook?); chaining on top of it", label,
                  where);
    }
    if (failed) {
        char hex[64];
        Hex(code, sizeof(code), hex, sizeof(hex));
        KLOG_ERROR("hooks: %s prologue: %s", label, hex);
    }
}

bool Remember(void* target, const char* name, const char* owner) {
    try {
        AcquireSRWLockExclusive(&g_lock);
        g_records.push_back(Record{target, owner, name ? name : "?", false, false});
        ReleaseSRWLockExclusive(&g_lock);
        return true;
    } catch (...) {
        ReleaseSRWLockExclusive(&g_lock);
        MH_RemoveHook(target);
        KLOG_ERROR("hooks: out of memory recording %s", name ? name : "?");
        return false;
    }
}

}  // namespace

bool Init() {
    AcquireSRWLockExclusive(&g_lock);
    MH_STATUS s = MH_OK;
    if (!g_initialized) {
        s = MH_Initialize();
        g_initialized = s == MH_OK;
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (s != MH_OK) KLOG_ERROR("hooks: MinHook init failed: %s", MH_StatusToString(s));
    return s == MH_OK;
}

void Uninit() {
    AcquireSRWLockExclusive(&g_lock);
    if (g_initialized) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_initialized = false;
    }
    g_records.clear();
    ReleaseSRWLockExclusive(&g_lock);
}

bool HookExport(std::initializer_list<const wchar_t*> modules, const char* proc, void* detour, void** original,
                const char* owner) {
    owner = SafeOwner(owner);
    if (!proc || !detour || !original) return false;
    for (const wchar_t* mod : modules) {
        HMODULE h = GetModuleHandleW(mod);
        void* target = h ? reinterpret_cast<void*>(GetProcAddress(h, proc)) : nullptr;
        if (!target) continue;
        char label[256];
        snprintf(label, sizeof(label), "%s!%s", log::Utf8(mod).c_str(), proc);
        DescribeTarget(label, target, false);
        void* resolved = nullptr;
        const MH_STATUS s = MH_CreateHookApiEx(mod, proc, detour, original, &resolved);
        if (s == MH_OK) {
            if (!Remember(resolved ? resolved : target, label, owner)) return false;
            KLOG_INFO("hooks: hooked %s at %p (owner %s)", label, resolved ? resolved : target, owner);
            return true;
        }
        KLOG_ERROR("hooks: could not hook %s at %p (owner %s): %s", label, target, owner, MH_StatusToString(s));
        DescribeTarget(label, target, true);
    }
    KLOG_ERROR("hooks: %s not hooked (owner %s)", proc, owner);
    return false;
}

bool HookAddress(void* target, void* detour, void** original, const char* name, const char* owner) {
    owner = SafeOwner(owner);
    if (!name) name = "?";
    if (!target || !detour || !original) {
        KLOG_ERROR("hooks: refusing to hook %s at %p (owner %s)", name, target, owner);
        return false;
    }
    if (!guard::IsReadable(target, 16)) {
        KLOG_ERROR("hooks: refusing to hook %s: %p is not readable code (owner %s)", name, target, owner);
        return false;
    }
    DescribeTarget(name, target, false);
    const MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s != MH_OK) {
        KLOG_ERROR("hooks: could not hook %s at %p (owner %s): %s", name, target, owner, MH_StatusToString(s));
        DescribeTarget(name, target, true);
        return false;
    }
    if (!Remember(target, name, owner)) return false;
    KLOG_INFO("hooks: hooked %s at %p (owner %s)", name, target, owner);
    return true;
}

bool EnableOwner(const char* owner) {
    owner = SafeOwner(owner);
    bool ok = true;
    int n = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (OwnerDisabledLocked(owner)) {
        ReleaseSRWLockExclusive(&g_lock);
        KLOG_WARN("hooks: not enabling hooks of %s: it was disabled", owner);
        return false;
    }
    // One thread freeze for all of the owner's hooks (MH_ApplyQueued only touches hooks whose queued state
    // differs, i.e. exactly the ones queued here: MinHook resets the queue flag of every hook it enables or
    // disables). If the batch fails, fall back to one by one to find and report the culprit.
    int queued = 0;
    for (auto& r : g_records) {
        r.queued = !r.enabled && r.owner == owner && MH_QueueEnableHook(r.target) == MH_OK;
        queued += r.queued ? 1 : 0;
    }
    const bool batched = queued > 0 && MH_ApplyQueued() == MH_OK;
    for (auto& r : g_records) {
        if (r.enabled || r.owner != owner) continue;
        const MH_STATUS s = (batched && r.queued) ? MH_OK : MH_EnableHook(r.target);
        if (s == MH_OK || s == MH_ERROR_ENABLED) {
            r.enabled = true;
            ++n;
        } else {
            ok = false;
            MH_QueueDisableHook(r.target);  // don't leave it queued for someone else's batch
            KLOG_ERROR("hooks: could not enable %s (owner %s): %s", r.name.c_str(), owner, MH_StatusToString(s));
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (n) KLOG_DEBUG("hooks: enabled %d hook(s) of %s", n, owner);
    return ok;
}

void DisableOwner(const char* owner) {
    owner = SafeOwner(owner);
    int n = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (!OwnerDisabledLocked(owner)) {
        try {
            g_disabledOwners.emplace_back(owner);
        } catch (...) {
        }
    }
    for (auto& r : g_records) {
        if (!r.enabled || r.owner != owner) continue;
        const MH_STATUS s = MH_DisableHook(r.target);
        if (s == MH_OK || s == MH_ERROR_DISABLED) {
            r.enabled = false;
            ++n;
        } else {
            KLOG_ERROR("hooks: could not disable %s (owner %s): %s", r.name.c_str(), owner, MH_StatusToString(s));
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (n) KLOG_INFO("hooks: disabled %d hook(s) of %s; they pass straight through now", n, owner);
}

bool IsOwnerDisabled(const char* owner) {
    owner = SafeOwner(owner);
    AcquireSRWLockShared(&g_lock);
    const bool d = OwnerDisabledLocked(owner);
    ReleaseSRWLockShared(&g_lock);
    return d;
}

bool EnableAll() {
    std::vector<std::string> owners;
    try {
        AcquireSRWLockShared(&g_lock);
        for (const auto& r : g_records) {
            bool seen = false;
            for (const auto& o : owners) seen = seen || o == r.owner;
            if (!seen && !OwnerDisabledLocked(r.owner.c_str())) owners.push_back(r.owner);
        }
        ReleaseSRWLockShared(&g_lock);
    } catch (...) {
        ReleaseSRWLockShared(&g_lock);
        return false;
    }
    bool ok = true;
    for (const auto& o : owners) ok = EnableOwner(o.c_str()) && ok;
    return ok;
}

int CountHooks(const char* owner, bool enabledOnly) {
    owner = SafeOwner(owner);
    int n = 0;
    AcquireSRWLockShared(&g_lock);
    for (const auto& r : g_records)
        if (r.owner == owner && (!enabledOnly || r.enabled)) ++n;
    ReleaseSRWLockShared(&g_lock);
    return n;
}

}  // namespace kindred::hooks
