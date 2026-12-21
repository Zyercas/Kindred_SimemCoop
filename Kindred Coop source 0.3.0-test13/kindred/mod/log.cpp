#include "log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace kindred::log {

namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
}  // namespace

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void Init(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) return;
    // Keep the previous run's log (a crash often needs it): kindred.log -> kindred.prev.log.
    const size_t dot = path.find_last_of(L'.');
    MoveFileExW(path.c_str(), (path.substr(0, dot) + L".prev.log").c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfopen(path.c_str(), L"w");
}

void Write(const char* level, const char* fmt, ...) {
    char msg[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    SYSTEMTIME t;
    GetLocalTime(&t);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file) return;
    fprintf(g_file, "[%02u:%02u:%02u.%03u] %s %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, level, msg);
    fflush(g_file);
}

}  // namespace kindred::log
