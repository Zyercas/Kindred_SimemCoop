#include "features/save_redirect.h"

#include <windows.h>

#include <mutex>
#include <set>
#include <string>

#include "core/rules.h"
#include "platform/hooks.h"
#include "platform/log.h"

namespace kindred::save {

namespace {

std::mutex g_mutex;
std::wstring g_coopExt = kCoopExt;  // set once in Install, before the hooks are enabled
std::set<std::wstring> g_logged;  // log each redirected path once

enum class Mapped { Unchanged, Redirected, Failed };

// Vanilla save paths become co-op paths; every other path passes through unchanged. Never throws: if the
// rewrite itself fails (out of memory), the result is Failed and the detour fails the call instead of letting
// it reach a possibly-vanilla path.
Mapped Map(LPCWSTR in, std::wstring& storage, LPCWSTR& out) {
    out = in;
    if (!in) return Mapped::Unchanged;
    try {
        if (!rules::RewriteSavePath(in, kVanillaExt, g_coopExt, storage)) return Mapped::Unchanged;
        out = storage.c_str();
        try {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_logged.insert(storage).second)
                KLOG_INFO("save: %s -> %s", log::Utf8(in).c_str(), log::Utf8(storage).c_str());
        } catch (...) {
            // logging is best effort
        }
        return Mapped::Redirected;
    } catch (...) {
        return Mapped::Failed;
    }
}

// Every call that can open, create, check, delete, move or overwrite a file goes through Map,
// so no path the game uses can reach the real .sl2.
using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using GetFileAttributesW_t = DWORD(WINAPI*)(LPCWSTR);
using GetFileAttributesExW_t = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using DeleteFileW_t = BOOL(WINAPI*)(LPCWSTR);
using MoveFileExW_t = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using MoveFileWithProgressW_t = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPPROGRESS_ROUTINE, LPVOID, DWORD);
using ReplaceFileW_t = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, DWORD, LPVOID, LPVOID);
using CopyFileExW_t = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPPROGRESS_ROUTINE, LPVOID, LPBOOL, DWORD);

CreateFileW_t oCreateFileW;
GetFileAttributesW_t oGetFileAttributesW;
GetFileAttributesExW_t oGetFileAttributesExW;
DeleteFileW_t oDeleteFileW;
MoveFileExW_t oMoveFileExW;
MoveFileWithProgressW_t oMoveFileWithProgressW;
ReplaceFileW_t oReplaceFileW;
CopyFileExW_t oCopyFileExW;

// Detours: exception-free, and they call the original on every path except a failed rewrite.
HANDLE WINAPI hkCreateFileW(LPCWSTR p, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t) {
    std::wstring m;
    LPCWSTR mp;
    if (Map(p, m, mp) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    return oCreateFileW(mp, a, s, sa, d, f, t);
}
DWORD WINAPI hkGetFileAttributesW(LPCWSTR p) {
    std::wstring m;
    LPCWSTR mp;
    if (Map(p, m, mp) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_FILE_ATTRIBUTES;
    }
    return oGetFileAttributesW(mp);
}
BOOL WINAPI hkGetFileAttributesExW(LPCWSTR p, GET_FILEEX_INFO_LEVELS l, LPVOID i) {
    std::wstring m;
    LPCWSTR mp;
    if (Map(p, m, mp) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return oGetFileAttributesExW(mp, l, i);
}
BOOL WINAPI hkDeleteFileW(LPCWSTR p) {
    std::wstring m;
    LPCWSTR mp;
    if (Map(p, m, mp) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return oDeleteFileW(mp);
}
BOOL WINAPI hkMoveFileExW(LPCWSTR a, LPCWSTR b, DWORD f) {
    std::wstring ma, mb;
    LPCWSTR pa, pb;
    if (Map(a, ma, pa) == Mapped::Failed || Map(b, mb, pb) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return oMoveFileExW(pa, pb, f);
}
BOOL WINAPI hkMoveFileWithProgressW(LPCWSTR a, LPCWSTR b, LPPROGRESS_ROUTINE r, LPVOID d, DWORD f) {
    std::wstring ma, mb;
    LPCWSTR pa, pb;
    if (Map(a, ma, pa) == Mapped::Failed || Map(b, mb, pb) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return oMoveFileWithProgressW(pa, pb, r, d, f);
}
BOOL WINAPI hkReplaceFileW(LPCWSTR a, LPCWSTR b, LPCWSTR c, DWORD f, LPVOID e, LPVOID r) {
    std::wstring ma, mb, mc;
    LPCWSTR pa, pb, pc;
    if (Map(a, ma, pa) == Mapped::Failed || Map(b, mb, pb) == Mapped::Failed || Map(c, mc, pc) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return oReplaceFileW(pa, pb, pc, f, e, r);
}
BOOL WINAPI hkCopyFileExW(LPCWSTR a, LPCWSTR b, LPPROGRESS_ROUTINE r, LPVOID d, LPBOOL c, DWORD f) {
    std::wstring ma, mb;
    LPCWSTR pa, pb;
    if (Map(a, ma, pa) == Mapped::Failed || Map(b, mb, pb) == Mapped::Failed) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return oCopyFileExW(pa, pb, r, d, c, f);
}

class SaveRedirect final : public features::Feature {
public:
    explicit SaveRedirect(std::wstring ext) : ext_(std::move(ext)) {}

    const char* Name() const override { return kFeatureName; }
    bool Critical() const override { return true; }

    bool Install() override {
        // Critical feature: a bad extension closes the game instead of risking the vanilla save.
        std::wstring probe;
        if (ext_.size() < 3 || ext_[0] != L'.' || !RewriteSavePath(L"x.sl2", ext_, probe)) {
            KLOG_ERROR("save: invalid co-op extension '%s'", log::Utf8(ext_).c_str());
            return false;
        }
        g_coopExt = ext_;
        using hooks::HookExportT;
        // kernelbase holds the real implementations, so hooking there also covers the A-variants and the
        // kernel32 wrappers that call into it. kernel32 is the fallback for older Windows.
        const auto mods = {L"kernelbase.dll", L"kernel32.dll"};
        const char* o = kFeatureName;
        bool ok = true;
        ok = HookExportT(mods, "CreateFileW", &hkCreateFileW, &oCreateFileW, o) && ok;
        ok = HookExportT(mods, "GetFileAttributesW", &hkGetFileAttributesW, &oGetFileAttributesW, o) && ok;
        ok = HookExportT(mods, "GetFileAttributesExW", &hkGetFileAttributesExW, &oGetFileAttributesExW, o) && ok;
        ok = HookExportT(mods, "DeleteFileW", &hkDeleteFileW, &oDeleteFileW, o) && ok;
        ok = HookExportT(mods, "MoveFileExW", &hkMoveFileExW, &oMoveFileExW, o) && ok;
        ok = HookExportT(mods, "MoveFileWithProgressW", &hkMoveFileWithProgressW, &oMoveFileWithProgressW, o) && ok;
        ok = HookExportT(mods, "ReplaceFileW", &hkReplaceFileW, &oReplaceFileW, o) && ok;
        ok = HookExportT(mods, "CopyFileExW", &hkCopyFileExW, &oCopyFileExW, o) && ok;
        return ok;
    }
    // No Shutdown: the redirect must stay active until the process is gone (the game saves while exiting).

private:
    static bool RewriteSavePath(const std::wstring& in, const std::wstring& to, std::wstring& out) {
        return rules::RewriteSavePath(in, kVanillaExt, to, out);
    }
    std::wstring ext_;
};

}  // namespace

std::unique_ptr<features::Feature> MakeSaveRedirect(const std::wstring& coopExt) {
    return std::make_unique<SaveRedirect>(coopExt);
}

}  // namespace kindred::save
