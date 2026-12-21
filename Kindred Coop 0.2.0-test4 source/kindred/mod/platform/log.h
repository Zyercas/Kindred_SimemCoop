// kindred.log: one UTF-8 text file in Game\kindred\, thread-safe, never throws, size-capped.
//
// Init() keeps the previous run's log as kindred.prev.log, so a crash report survives one relaunch.
// Lines below the runtime level (SetLevel, from [log] level in kindred.ini) are dropped cheaply.
// The file is written with WriteFile (no CRT buffering): a line that was logged is on disk even if the
// process dies right after.
#pragma once
#include <cstddef>
#include <string>

namespace kindred::log {

enum class Level : int { Debug = 0, Info = 1, Warn = 2, Error = 3 };

// Opens `path` for this run. The previous file at `path` is renamed to <name>.prev.log first.
// Calling it again while a log is open does nothing.
void Init(const std::wstring& path);

// Closes the file (process detach). Later writes are dropped.
void Shutdown();

void SetLevel(Level level);
Level GetLevel();
bool Enabled(Level level);
// "debug" / "info" / "warn" / "warning" / "error" (case-insensitive). False (and `out` untouched) otherwise.
bool ParseLevel(const char* text, Level& out);

// printf-style. Lines longer than ~2 KB are truncated. Never throws, never allocates.
void Write(Level level, const char* fmt, ...)
#if defined(__MINGW32__)
    __attribute__((format(gnu_printf, 2, 3)))  // MinGW's C++ stdio is the ANSI one (%zu, %llu work)
#elif defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

// For the crash filter: writes a pre-formatted line without blocking on the log lock for more than
// ~250 ms (the crashing thread may be the one holding it). Ignores the level. Never allocates.
void WriteUrgent(const char* line);

// Total bytes written this run (for tests / diagnostics).
size_t BytesWritten();

// "<module>+0x<offset>" for a code or data address, or "0x<address>" if it isn't inside a module.
// Writes into `out` (always NUL-terminated), no heap allocation: usable from the crash filter.
void DescribeAddress(const void* address, char* out, size_t cap);

// UTF-16 -> UTF-8. Returns an empty string on failure (including out-of-memory); never throws.
std::string Utf8(const std::wstring& w);
std::string Utf8(const wchar_t* w);

}  // namespace kindred::log

#define KLOG_AT(level, ...)                                                    \
    do {                                                                       \
        if (::kindred::log::Enabled(level)) ::kindred::log::Write(level, __VA_ARGS__); \
    } while (0)

#define KLOG_DEBUG(...) KLOG_AT(::kindred::log::Level::Debug, __VA_ARGS__)
#define KLOG_INFO(...) KLOG_AT(::kindred::log::Level::Info, __VA_ARGS__)
#define KLOG_WARN(...) KLOG_AT(::kindred::log::Level::Warn, __VA_ARGS__)
#define KLOG_ERROR(...) KLOG_AT(::kindred::log::Level::Error, __VA_ARGS__)
