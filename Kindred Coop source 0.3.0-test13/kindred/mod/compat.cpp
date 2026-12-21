#include "compat.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <utility>
#include <vector>

#include "log.h"
#include "rules.h"

namespace kindred::compat {

namespace {

constexpr size_t kMaxFiles = 200000;

std::atomic<bool> g_ready{false}, g_blocked{false};
std::mutex g_mutex;
std::string g_fingerprint = "none";
std::wstring g_gameDir;

using Entry = std::pair<std::wstring, unsigned long long>;  // lower-case relative path, size

void Walk(const std::wstring& root, const std::wstring& rel, std::vector<Entry>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + rel + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = rel + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) Walk(root, path, out);
        } else if (out.size() < kMaxFiles) {
            std::wstring lower = path;
            CharLowerBuffW(&lower[0], static_cast<DWORD>(lower.size()));
            out.emplace_back(lower, (static_cast<unsigned long long>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
        }
    } while (FindNextFileW(h, &fd) && out.size() < kMaxFiles);
    FindClose(h);
}

DWORD WINAPI Worker(LPVOID) {
    std::string ini;
    HANDLE f = CreateFileW((g_gameDir + L"\\modengine.ini").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char buf[65536];
        DWORD n = 0;
        if (ReadFile(f, buf, sizeof(buf), &n, nullptr)) ini.assign(buf, n);
        CloseHandle(f);
    }
    const rules::ModEngine me = rules::ParseModEngine(ini);
    g_blocked = me.blockNetwork;
    if (me.blockNetwork) KLOG_ERROR("compat: modengine.ini has blockNetworkAccess=1, which blocks Steam lobbies: set it to 0");
    std::string fp = "none";
    if (!me.overrideDir.empty()) {
        const bool absolute = me.overrideDir.size() > 1 && (me.overrideDir[1] == L':' || me.overrideDir[0] == L'\\');
        const std::wstring root = absolute ? me.overrideDir : g_gameDir + L"\\" + me.overrideDir;
        std::vector<Entry> files;
        Walk(root, L"", files);
        std::sort(files.begin(), files.end());
        unsigned long long h = 1469598103934665603ull, bytes = 0;  // FNV-1a 64
        auto mix = [&h](const void* p, size_t n) {
            for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const unsigned char*>(p)[i]) * 1099511628211ull;
        };
        mix(&me.looseParams, 1);
        for (const Entry& e : files) {
            mix(e.first.data(), e.first.size() * sizeof(wchar_t));
            mix(&e.second, sizeof(e.second));
            bytes += e.second;
        }
        char hex[17];
        snprintf(hex, sizeof(hex), "%016llx", h);
        fp = hex;
        KLOG_INFO("compat: mod files in %s: %zu files, %llu MB, fingerprint %s%s", log::Utf8(root).c_str(), files.size(),
                  bytes >> 20, hex, files.empty() ? " (folder empty or missing)" : "");
    } else {
        KLOG_INFO("compat: no Mod Engine override folder; fingerprint 'none'");
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_fingerprint = fp;
    }
    g_ready = true;
    return 0;
}

}  // namespace

void Start(const std::wstring& gameDir) {
    g_gameDir = gameDir;
    if (HANDLE t = CreateThread(nullptr, 0, &Worker, nullptr, 0, nullptr)) CloseHandle(t);
    else KLOG_ERROR("compat: could not start the fingerprint thread");
}

bool Ready() { return g_ready; }

std::string Fingerprint() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_fingerprint;
}

bool NetworkBlocked() { return g_blocked; }

std::string Conflict() {
    for (const wchar_t* dll : {L"ds2sc.dll", L"ds2seamlesscoop.dll"})
        if (GetModuleHandleW(dll)) return "DS2 Seamless Co-op (" + log::Utf8(dll) + ") is loaded in this game; remove it";
    return "";
}

}  // namespace kindred::compat
