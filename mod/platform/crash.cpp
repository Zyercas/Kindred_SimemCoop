// Crash report. See crash.h.
//
// The filter itself does almost nothing on the crashing thread (whose stack may be exhausted, or whose heap
// may be corrupt): it records the exception pointers and hands the work to a short-lived worker thread, which
// formats the log line (no heap: fixed buffers), loads dbghelp.dll from System32 and writes the minidump.
// Microsoft recommends writing a dump from another thread anyway. If the worker can't start or doesn't get to
// run within a few seconds (e.g. the crash happened while holding the loader lock, so the new thread blocks
// in DLL_THREAD_ATTACH), the crashing thread does the work itself, unless the crash is a stack overflow.
// Then the previous filter in the chain is called and its answer returned.
#include "platform/crash.h"

#include <windows.h>
#include <dbghelp.h>

#include <atomic>
#include <cstdio>
#include <cwchar>

#include "platform/guard.h"
#include "platform/log.h"

namespace kindred::crash {

namespace {

using MiniDumpWriteDump_t = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                          PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
// CreateFile2 (Windows 8+) doesn't go through the exported CreateFileW, which save_redirect hooks (its detour
// allocates); fall back to CreateFileW on Windows 7.
using CreateFile2_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD, void*);

wchar_t g_dir[MAX_PATH * 2];
HMODULE g_self = nullptr;
std::atomic<bool> g_installed{false};
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_prevAtInstall{nullptr};  // filter that was current at Install
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_prevRelinked{nullptr};   // filter installed later, chained by Relink
std::atomic<bool> g_relinked{false};
std::atomic<bool> g_inFilter{false};

// The one crash being reported (the first; later ones only chain).
struct Job {
    EXCEPTION_POINTERS* ep;
    DWORD threadId;
    std::atomic<bool> claimed;
    std::atomic<bool> done;
};
Job g_job;

LONG WINAPI Filter(EXCEPTION_POINTERS* ep);

HANDLE OpenDumpFile(const wchar_t* path) {
    if (HMODULE k = GetModuleHandleW(L"kernelbase.dll")) {
        if (auto cf2 = reinterpret_cast<CreateFile2_t>(reinterpret_cast<void*>(GetProcAddress(k, "CreateFile2"))))
            return cf2(path, GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
    }
    return CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool WriteDump(const wchar_t* path, EXCEPTION_POINTERS* ep, DWORD threadId) {
    wchar_t dll[MAX_PATH + 16];
    const UINT n = GetSystemDirectoryW(dll, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    wcscat(dll, L"\\dbghelp.dll");
    HMODULE dbghelp = LoadLibraryW(dll);  // never freed: we're crashing
    if (!dbghelp) return false;
    auto write = reinterpret_cast<MiniDumpWriteDump_t>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
    if (!write) return false;
    HANDLE file = OpenDumpFile(path);
    if (file == INVALID_HANDLE_VALUE) return false;
    MINIDUMP_EXCEPTION_INFORMATION mei;
    mei.ThreadId = threadId;
    mei.ExceptionPointers = ep;
    mei.ClientPointers = FALSE;
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory);
    const BOOL ok = write(GetCurrentProcess(), GetCurrentProcessId(), file, type, ep ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(file);
    return ok != FALSE;
}

void DumpPath(wchar_t* out, size_t cap) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    swprintf(out, cap, L"%ls\\crash-%04u%02u%02u-%02u%02u%02u.dmp", g_dir, t.wYear, t.wMonth, t.wDay, t.wHour,
             t.wMinute, t.wSecond);
}

// Formats + logs the crash and writes the dump. Fixed buffers only.
void Report() {
    const EXCEPTION_RECORD* er = (g_job.ep && g_job.ep->ExceptionRecord) ? g_job.ep->ExceptionRecord : nullptr;
    const DWORD code = er ? er->ExceptionCode : 0;
    void* addr = er ? er->ExceptionAddress : nullptr;
    char where[512];
    log::DescribeAddress(addr, where, sizeof(where));
    HMODULE mod = nullptr;
    const bool ours = addr && g_self &&
                      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                         static_cast<LPCWSTR>(addr), &mod) &&
                      mod == g_self;
    char line[1024];
    int len = snprintf(line, sizeof(line), "crash: %s (0x%08lX) at %s, thread %lu, %s", guard::CodeName(code),
                       static_cast<unsigned long>(code), where, static_cast<unsigned long>(g_job.threadId),
                       ours ? "INSIDE kindred.dll" : "outside kindred.dll");
    if (len > 0 && er && code == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 &&
        static_cast<size_t>(len) < sizeof(line)) {
        const ULONG_PTR kind = er->ExceptionInformation[0];
        snprintf(line + len, sizeof(line) - static_cast<size_t>(len), "; %s 0x%llx",
                 kind == 1 ? "writing" : kind == 8 ? "executing" : "reading",
                 static_cast<unsigned long long>(er->ExceptionInformation[1]));
    }
    log::WriteUrgent(line);

    wchar_t path[MAX_PATH * 2 + 64];
    DumpPath(path, sizeof(path) / sizeof(path[0]));
    const bool ok = WriteDump(path, g_job.ep, g_job.threadId);
    char path8[MAX_PATH * 6];
    if (!WideCharToMultiByte(CP_UTF8, 0, path, -1, path8, sizeof(path8), nullptr, nullptr)) path8[0] = '\0';
    snprintf(line, sizeof(line), ok ? "crash: minidump written to %s" : "crash: could not write minidump %s", path8);
    log::WriteUrgent(line);
}

DWORD WINAPI Worker(LPVOID) {
    if (!g_job.claimed.exchange(true)) {
        Report();
        g_job.done.store(true);
    }
    return 0;
}

LONG CallPrevious(EXCEPTION_POINTERS* ep, bool reentered) {
    // Reentered = a later filter we chained (Relink) called its own previous filter, which is us: continue with
    // the filter that preceded us at Install, never with the relinked one again (that would loop).
    LPTOP_LEVEL_EXCEPTION_FILTER next = reentered ? g_prevAtInstall.load() : g_prevRelinked.load();
    if (!next) next = g_prevAtInstall.load();
    if (!next || next == &Filter) return EXCEPTION_CONTINUE_SEARCH;
    return next(ep);
}

LONG WINAPI Filter(EXCEPTION_POINTERS* ep) {
    if (g_inFilter.exchange(true)) return CallPrevious(ep, true);
    g_job.ep = ep;
    g_job.threadId = GetCurrentThreadId();
    const bool stackOverflow = ep && ep->ExceptionRecord && ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW;

    HANDLE t = CreateThread(nullptr, 256 * 1024, Worker, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (t) {
        if (WaitForSingleObject(t, 5000) != WAIT_OBJECT_0 && !g_job.claimed.load()) {
            // Worker never ran (loader lock?). Do it here, unless our own stack is exhausted.
            if (!stackOverflow && !g_job.claimed.exchange(true)) {
                Report();
                g_job.done.store(true);
            }
        } else if (!g_job.done.load()) {
            WaitForSingleObject(t, 25000);  // claimed and still writing a large dump
        }
        CloseHandle(t);
    } else if (!stackOverflow && !g_job.claimed.exchange(true)) {
        Report();
        g_job.done.store(true);
    }
    const LONG r = CallPrevious(ep, false);
    g_inFilter.store(false);
    return r;
}

}  // namespace

bool Install(const std::wstring& dir) {
    if (g_installed.load()) return true;
    if (dir.size() >= MAX_PATH) {
        KLOG_WARN("crash: folder path too long; crash reports off");
        return false;
    }
    wcsncpy(g_dir, dir.c_str(), MAX_PATH * 2 - 1);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Install), &g_self);
    if (g_installed.exchange(true)) return true;
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(&Filter);
    if (prev == &Filter) prev = nullptr;
    g_prevAtInstall.store(prev);
    KLOG_INFO("crash: reports enabled (chained %s previous filter)", prev ? "after a" : "with no");
    return true;
}

void Relink() {
    if (!g_installed.load() || g_relinked.exchange(true)) return;
    LPTOP_LEVEL_EXCEPTION_FILTER cur = SetUnhandledExceptionFilter(&Filter);
    if (cur == &Filter || cur == nullptr) {
        if (cur == nullptr) {
            SetUnhandledExceptionFilter(nullptr);  // someone removed all filters: respect that
            KLOG_INFO("crash: the unhandled-exception filter was cleared by the game; leaving it cleared");
        }
        return;
    }
    if (cur == g_prevAtInstall.load()) {
        g_prevRelinked.store(nullptr);  // someone restored the old filter: we're simply back in front of it
        KLOG_INFO("crash: back in front of the original filter");
        return;
    }
    g_prevRelinked.store(cur);
    char where[512];
    log::DescribeAddress(reinterpret_cast<const void*>(cur), where, sizeof(where));
    KLOG_INFO("crash: the game installed its own crash filter (%s); Kindred reports first, then calls it", where);
}

void Uninstall() {
    if (!g_installed.exchange(false)) return;
    LPTOP_LEVEL_EXCEPTION_FILTER restore = g_prevRelinked.load() ? g_prevRelinked.load() : g_prevAtInstall.load();
    LPTOP_LEVEL_EXCEPTION_FILTER cur = SetUnhandledExceptionFilter(restore);
    if (cur != &Filter) SetUnhandledExceptionFilter(cur);  // someone else is in front now: leave theirs
}

bool WriteDumpForTest(const std::wstring& path) { return WriteDump(path.c_str(), nullptr, GetCurrentThreadId()); }

}  // namespace kindred::crash
