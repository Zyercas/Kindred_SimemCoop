#include "crash.h"

#include <windows.h>

#include <dbghelp.h>

#include <cstdio>

#include "log.h"

namespace kindred::crash {

namespace {

wchar_t g_dir[MAX_PATH];
LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
LONG g_written = 0;
LONG g_inside = 0;  // a filter that chains back to us (after Relink) must not loop

using MiniDumpWriteDump_t = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                          PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

LONG WINAPI OnCrash(EXCEPTION_POINTERS* ep) {
    if (InterlockedExchange(&g_inside, 1)) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedExchange(&g_written, 1) == 0) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t path[MAX_PATH + 64];
        swprintf(path, MAX_PATH + 64, L"%ls\\crash-%04u%02u%02u-%02u%02u%02u.dmp", g_dir, t.wYear, t.wMonth, t.wDay,
                 t.wHour, t.wMinute, t.wSecond);
        HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
        auto write = dbghelp ? reinterpret_cast<MiniDumpWriteDump_t>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")))
                             : nullptr;
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        bool ok = false;
        if (write && file != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), ep, FALSE};
            ok = write(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpWithIndirectlyReferencedMemory, &info,
                       nullptr, nullptr);
        }
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        KLOG_ERROR("CRASH: exception %08lx at %p; dump %s", ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0,
                   ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr,
                   ok ? log::Utf8(path).c_str() : "not written");
    }
    const LONG r = g_previous ? g_previous(ep) : EXCEPTION_CONTINUE_SEARCH;
    InterlockedExchange(&g_inside, 0);
    return r;
}

}  // namespace

void Install(const std::wstring& modDir) {
    wcsncpy(g_dir, modDir.c_str(), MAX_PATH - 1);
    g_previous = SetUnhandledExceptionFilter(&OnCrash);
}

void Relink() {
    LPTOP_LEVEL_EXCEPTION_FILTER current = SetUnhandledExceptionFilter(&OnCrash);
    if (current != &OnCrash) {
        g_previous = current;
        KLOG_INFO("crash: dump handler back in front of the game's (chained)");
    }
}

}  // namespace kindred::crash
