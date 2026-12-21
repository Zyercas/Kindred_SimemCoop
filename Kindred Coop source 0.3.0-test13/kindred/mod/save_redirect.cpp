#include "save_redirect.h"

#include <windows.h>

#include <mutex>
#include <set>
#include <string>

#include "hooks.h"
#include "log.h"
#include "rules.h"

namespace kindred::save {

namespace {

std::mutex g_mutex;
std::set<std::wstring> g_logged;  // log each redirected path once
std::wstring g_coopExt = L".kc2"; // set once in Install, before the hooks are enabled

// Vanilla save paths become co-op paths; every other path passes through unchanged.
LPCWSTR Map(LPCWSTR in, std::wstring& storage) {
    if (!in || !rules::RewriteSavePath(in, kVanillaExt, g_coopExt, storage)) return in;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_logged.insert(storage).second)
        KLOG_INFO("save: %s -> %s", log::Utf8(in).c_str(), log::Utf8(storage).c_str());
    return storage.c_str();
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

HANDLE WINAPI hkCreateFileW(LPCWSTR p, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t) {
    std::wstring m;
    return oCreateFileW(Map(p, m), a, s, sa, d, f, t);
}
DWORD WINAPI hkGetFileAttributesW(LPCWSTR p) {
    std::wstring m;
    return oGetFileAttributesW(Map(p, m));
}
BOOL WINAPI hkGetFileAttributesExW(LPCWSTR p, GET_FILEEX_INFO_LEVELS l, LPVOID i) {
    std::wstring m;
    return oGetFileAttributesExW(Map(p, m), l, i);
}
BOOL WINAPI hkDeleteFileW(LPCWSTR p) {
    std::wstring m;
    return oDeleteFileW(Map(p, m));
}
BOOL WINAPI hkMoveFileExW(LPCWSTR a, LPCWSTR b, DWORD f) {
    std::wstring ma, mb;
    return oMoveFileExW(Map(a, ma), Map(b, mb), f);
}
BOOL WINAPI hkMoveFileWithProgressW(LPCWSTR a, LPCWSTR b, LPPROGRESS_ROUTINE r, LPVOID d, DWORD f) {
    std::wstring ma, mb;
    return oMoveFileWithProgressW(Map(a, ma), Map(b, mb), r, d, f);
}
BOOL WINAPI hkReplaceFileW(LPCWSTR a, LPCWSTR b, LPCWSTR c, DWORD f, LPVOID e, LPVOID r) {
    std::wstring ma, mb, mc;
    return oReplaceFileW(Map(a, ma), Map(b, mb), Map(c, mc), f, e, r);
}
BOOL WINAPI hkCopyFileExW(LPCWSTR a, LPCWSTR b, LPPROGRESS_ROUTINE r, LPVOID d, LPBOOL c, DWORD f) {
    std::wstring ma, mb;
    return oCopyFileExW(Map(a, ma), Map(b, mb), r, d, c, f);
}

}  // namespace

bool Install(const std::wstring& coopExt) {
    g_coopExt = coopExt;
    using hooks::HookExportT;
    // kernelbase holds the real implementations, so hooking there also covers the A-variants and the
    // kernel32 wrappers that call into it. kernel32 is the fallback for older Windows.
    const auto mods = {L"kernelbase.dll", L"kernel32.dll"};
    bool ok = true;
    ok = HookExportT(mods, "CreateFileW", &hkCreateFileW, &oCreateFileW) && ok;
    ok = HookExportT(mods, "GetFileAttributesW", &hkGetFileAttributesW, &oGetFileAttributesW) && ok;
    ok = HookExportT(mods, "GetFileAttributesExW", &hkGetFileAttributesExW, &oGetFileAttributesExW) && ok;
    ok = HookExportT(mods, "DeleteFileW", &hkDeleteFileW, &oDeleteFileW) && ok;
    ok = HookExportT(mods, "MoveFileExW", &hkMoveFileExW, &oMoveFileExW) && ok;
    ok = HookExportT(mods, "MoveFileWithProgressW", &hkMoveFileWithProgressW, &oMoveFileWithProgressW) && ok;
    ok = HookExportT(mods, "ReplaceFileW", &hkReplaceFileW, &oReplaceFileW) && ok;
    ok = HookExportT(mods, "CopyFileExW", &hkCopyFileExW, &oCopyFileExW) && ok;
    return ok;
}

}  // namespace kindred::save
