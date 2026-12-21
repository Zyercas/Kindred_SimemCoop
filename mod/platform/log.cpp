#include "platform/log.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace kindred::log {

namespace {

constexpr size_t kMaxBytes = 16u * 1024u * 1024u;  // stop writing after 16 MB (one final line says so)
constexpr size_t kLineMax = 2048;

// SRW lock instead of std::mutex: no allocation, no exceptions, and TryAcquire for the crash path.
SRWLOCK g_lock = SRWLOCK_INIT;
HANDLE g_file = INVALID_HANDLE_VALUE;
size_t g_bytes = 0;  // under g_lock
bool g_capped = false;
std::atomic<int> g_level{static_cast<int>(Level::Info)};

const char* Tag(Level l) {
    switch (l) {
        case Level::Debug: return "DEBUG";
        case Level::Info: return "INFO ";
        case Level::Warn: return "WARN ";
        case Level::Error: return "ERROR";
    }
    return "?????";
}

// Caller holds g_lock.
void WriteLocked(const char* data, size_t n) {
    if (g_file == INVALID_HANDLE_VALUE || g_capped || n == 0) return;
    if (g_bytes + n > kMaxBytes) {
        static const char kCap[] = "[--:--:--.---] WARN  log size limit (16 MB) reached; further lines are dropped\r\n";
        DWORD w = 0;
        WriteFile(g_file, kCap, sizeof(kCap) - 1, &w, nullptr);
        g_bytes += w;
        g_capped = true;
        return;
    }
    DWORD w = 0;
    if (WriteFile(g_file, data, static_cast<DWORD>(n), &w, nullptr)) g_bytes += w;
}

// "[hh:mm:ss.mmm] LEVEL " prefix into buf, returns length.
size_t Prefix(char* buf, size_t cap, const char* tag) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    const int n = snprintf(buf, cap, "[%02u:%02u:%02u.%03u] %s ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, tag);
    return n > 0 ? (static_cast<size_t>(n) < cap ? static_cast<size_t>(n) : cap - 1) : 0;
}

// Appends "\r\n", truncating so it always fits. Returns the final length.
size_t Terminate(char* buf, size_t len, size_t cap) {
    if (len > cap - 3) len = cap - 3;
    buf[len++] = '\r';
    buf[len++] = '\n';
    buf[len] = '\0';
    return len;
}

}  // namespace

void Init(const std::wstring& path) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_file == INVALID_HANDLE_VALUE && !path.empty()) {
        // Keep the previous run's log next to it: <dir>\kindred.prev.log.
        wchar_t prev[MAX_PATH * 2];
        const size_t dot = path.find_last_of(L'.');
        const size_t slash = path.find_last_of(L"\\/");
        const size_t stem = (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) ? dot : path.size();
        if (stem + 10 < MAX_PATH * 2) {
            wmemcpy(prev, path.c_str(), stem);
            wcscpy(prev + stem, L".prev.log");
            MoveFileExW(path.c_str(), prev, MOVEFILE_REPLACE_EXISTING);  // fails harmlessly on first run
        }
        g_file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        g_bytes = 0;
        g_capped = false;
        if (g_file != INVALID_HANDLE_VALUE) {
            static const char kBom[] = "\xEF\xBB\xBF";  // UTF-8, so non-ASCII names/paths show correctly
            WriteLocked(kBom, 3);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void Shutdown() {
    AcquireSRWLockExclusive(&g_lock);
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void SetLevel(Level level) { g_level.store(static_cast<int>(level), std::memory_order_relaxed); }
Level GetLevel() { return static_cast<Level>(g_level.load(std::memory_order_relaxed)); }
bool Enabled(Level level) { return static_cast<int>(level) >= g_level.load(std::memory_order_relaxed); }

bool ParseLevel(const char* text, Level& out) {
    if (!text) return false;
    char buf[16] = {};
    size_t n = 0;
    while (*text == ' ' || *text == '\t') ++text;
    for (; text[n] && n < sizeof(buf) - 1; ++n) {
        const char c = text[n];
        buf[n] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\t' || buf[n - 1] == '\r' || buf[n - 1] == '\n')) buf[--n] = '\0';
    if (!strcmp(buf, "debug")) out = Level::Debug;
    else if (!strcmp(buf, "info")) out = Level::Info;
    else if (!strcmp(buf, "warn") || !strcmp(buf, "warning")) out = Level::Warn;
    else if (!strcmp(buf, "error")) out = Level::Error;
    else return false;
    return true;
}

void Write(Level level, const char* fmt, ...) {
    if (!Enabled(level) || !fmt) return;
    char line[kLineMax];
    size_t len = Prefix(line, sizeof(line), Tag(level));
    va_list args;
    va_start(args, fmt);
    const int n = vsnprintf(line + len, sizeof(line) - len, fmt, args);
    va_end(args);
    if (n > 0) len += (static_cast<size_t>(n) < sizeof(line) - len) ? static_cast<size_t>(n) : sizeof(line) - len - 1;
    len = Terminate(line, len, sizeof(line));
    AcquireSRWLockExclusive(&g_lock);
    WriteLocked(line, len);
    ReleaseSRWLockExclusive(&g_lock);
}

void WriteUrgent(const char* text) {
    if (!text) return;
    char line[kLineMax];
    size_t len = Prefix(line, sizeof(line), "FATAL");
    const size_t room = sizeof(line) - len - 1;
    const size_t tl = strnlen(text, room);
    memcpy(line + len, text, tl);
    len = Terminate(line, len + tl, sizeof(line));
    for (int i = 0; i < 50; ++i) {  // ~250 ms
        if (TryAcquireSRWLockExclusive(&g_lock)) {
            WriteLocked(line, len);
            ReleaseSRWLockExclusive(&g_lock);
            return;
        }
        Sleep(5);
    }
}

size_t BytesWritten() {
    AcquireSRWLockShared(&g_lock);
    const size_t n = g_bytes;
    ReleaseSRWLockShared(&g_lock);
    return n;
}

void DescribeAddress(const void* address, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    HMODULE mod = nullptr;
    if (address && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      static_cast<LPCWSTR>(address), &mod) && mod) {
        wchar_t path[MAX_PATH];
        const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
        const wchar_t* name = path;
        if (n > 0 && n < MAX_PATH) {
            for (const wchar_t* p = path; *p; ++p)
                if (*p == L'\\' || *p == L'/') name = p + 1;
        } else {
            path[0] = L'?';
            path[1] = L'\0';
        }
        char name8[MAX_PATH * 3];
        if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, name8, sizeof(name8), nullptr, nullptr)) strcpy(name8, "?");
        snprintf(out, cap, "%s+0x%llx", name8,
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(mod)));
    } else {
        snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address)));
    }
}

std::string Utf8(const wchar_t* w) {
    if (!w || !*w) return {};
    try {
        const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) return {};
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
        s.resize(static_cast<size_t>(n - 1));
        return s;
    } catch (...) {
        return {};
    }
}

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    try {
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    } catch (...) {
        return {};
    }
}

}  // namespace kindred::log
