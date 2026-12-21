#include "features/mod_compat.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/fingerprint.h"
#include "platform/game_thread.h"
#include "platform/log.h"

namespace kindred::features {
namespace {

using core::Digest;
using core::Entry;

constexpr size_t kMaxFiles = 200000;
constexpr size_t kMaxPathChars = 1000;
constexpr int kMaxDepth = 64;
constexpr uint32_t kCacheMagic = 0x4350464B;  // "KFPC"
constexpr uint32_t kCacheVersion = 1;
constexpr uint64_t kMaxCacheBytes = 96ull << 20;

// ---- shared state: leaked on purpose so a detached worker can never touch freed memory ----
struct Shared {
    std::mutex mu;
    bool ready = false;
    Digest fp{};
    std::string summary = "not ready";
    std::string conflict;
    bool networkBlocked = false;
    bool requireSame = true;
    std::atomic<bool> stop{false};
    std::atomic<bool> workerDone{true};
};
Shared& S() {
    static Shared* s = new Shared();
    return *s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

bool ReadWholeFile(const std::wstring& path, std::string& out, uint64_t cap) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && static_cast<uint64_t>(sz.QuadPart) <= cap;
    if (ok) {
        out.resize(static_cast<size_t>(sz.QuadPart));
        size_t got = 0;
        while (ok && got < out.size()) {
            DWORD n = 0;
            ok = ReadFile(h, &out[got], static_cast<DWORD>(std::min<size_t>(out.size() - got, 1u << 24)), &n, nullptr) && n > 0;
            got += n;
        }
        if (got != out.size()) ok = false;
    }
    CloseHandle(h);
    return ok;
}

// \\?\ prefix for long absolute paths so deep SoF trees don't hit MAX_PATH.
std::wstring Ext(const std::wstring& p) {
    if (p.size() < 240 || p.rfind(L"\\\\", 0) == 0) return p;
    return L"\\\\?\\" + p;
}

// ---- cache ----
struct CacheKey { uint64_t size, mtime; Digest digest; };
using Cache = std::unordered_map<std::string, CacheKey>;

struct Reader {
    const std::string& d;
    size_t p = 0;
    bool bad = false;
    uint64_t U(int bytes) {
        if (bad || d.size() - p < static_cast<size_t>(bytes)) { bad = true; return 0; }
        uint64_t v = 0;
        for (int i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(static_cast<uint8_t>(d[p + i])) << (8 * i);
        p += bytes;
        return v;
    }
};

Cache LoadCache(const std::wstring& path) {
    Cache c;
    std::string data;
    if (!ReadWholeFile(path, data, kMaxCacheBytes)) return c;
    Reader r{data};
    if (r.U(4) != kCacheMagic || r.U(4) != kCacheVersion) return {};
    const uint64_t n = r.U(4);
    for (uint64_t i = 0; i < n && !r.bad; ++i) {
        const uint64_t len = r.U(4);
        if (r.bad || len > kMaxPathChars * 4 || data.size() - r.p < len) return {};
        std::string key = data.substr(r.p, static_cast<size_t>(len));
        r.p += static_cast<size_t>(len);
        CacheKey k;
        k.size = r.U(8);
        k.mtime = r.U(8);
        if (r.bad || data.size() - r.p < 32) return {};
        std::memcpy(k.digest.data(), data.data() + r.p, 32);
        r.p += 32;
        c.emplace(std::move(key), k);
    }
    if (r.bad || r.p != data.size()) return {};  // corrupt cache = ignored
    return c;
}

void PutLE(std::string& s, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) s += static_cast<char>((v >> (8 * i)) & 0xFF);
}

void SaveCache(const std::wstring& path, const Cache& c) {
    std::string out;
    PutLE(out, kCacheMagic, 4);
    PutLE(out, kCacheVersion, 4);
    PutLE(out, c.size(), 4);
    for (const auto& kv : c) {
        PutLE(out, kv.first.size(), 4);
        out += kv.first;
        PutLE(out, kv.second.size, 8);
        PutLE(out, kv.second.mtime, 8);
        out.append(reinterpret_cast<const char*>(kv.second.digest.data()), 32);
    }
    const std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    bool ok = true;
    size_t put = 0;
    while (ok && put < out.size()) {
        DWORD n = 0;
        ok = WriteFile(h, out.data() + put, static_cast<DWORD>(std::min<size_t>(out.size() - put, 1u << 24)), &n, nullptr) && n > 0;
        put += n;
    }
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
}

// ---- enumeration ----
struct Found { std::wstring full; std::string key; uint64_t size; uint64_t mtime; };

uint64_t FtU64(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

struct Walk { std::vector<Found> files; size_t skipped = 0; bool capped = false; };

void WalkTree(const std::wstring& root, const std::string& keyPrefix, Walk& w, const std::atomic<bool>& stop) {
    struct Item { std::wstring dir; std::string key; int depth; };
    std::vector<Item> todo{{root, keyPrefix, 0}};
    while (!todo.empty() && !stop.load()) {
        Item it = std::move(todo.back());
        todo.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(Ext(it.dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) { ++w.skipped; continue; }
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            if (it.dir.size() + 1 + name.size() > kMaxPathChars) { ++w.skipped; continue; }
            const std::wstring full = it.dir + L"\\" + name;
            const std::string key = it.key + "/" + log::Utf8(name);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || it.depth >= kMaxDepth) { ++w.skipped; continue; }
                todo.push_back({full, key, it.depth + 1});
            } else {
                if (w.files.size() >= kMaxFiles) { w.capped = true; break; }
                w.files.push_back({full, key, (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow,
                                   FtU64(fd.ftLastWriteTime)});
            }
        } while (!stop.load() && FindNextFileW(h, &fd));
        FindClose(h);
        if (w.capped) break;
    }
}

// digest = SHA-256(u64 LE size | bytes of each sampling range)  (see core/fingerprint.h)
bool HashFile(const Found& f, Digest& out, const std::atomic<bool>& stop) {
    HANDLE h = CreateFileW(Ext(f.full).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) { CloseHandle(h); return false; }
    const uint64_t size = static_cast<uint64_t>(sz.QuadPart);
    core::Sha256 sha;
    uint8_t sb[8];
    for (int i = 0; i < 8; ++i) sb[i] = static_cast<uint8_t>(size >> (8 * i));
    sha.Update(sb, 8);
    std::vector<uint8_t> buf(1u << 20);
    bool ok = true;
    for (const core::Range& r : core::SamplingRanges(size)) {
        LARGE_INTEGER pos;
        pos.QuadPart = static_cast<LONGLONG>(r.offset);
        if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) { ok = false; break; }
        uint64_t left = r.length;
        while (left > 0) {
            if (stop.load()) { ok = false; break; }
            DWORD n = 0;
            if (!ReadFile(h, buf.data(), static_cast<DWORD>(std::min<uint64_t>(left, buf.size())), &n, nullptr) || n == 0) {
                ok = false;
                break;
            }
            sha.Update(buf.data(), n);
            left -= n;
        }
        if (!ok) break;
    }
    CloseHandle(h);
    if (ok) out = sha.Final();
    return ok;
}

struct Job {
    std::wstring cachePath;
    std::wstring overrideAbs;  // empty = none
    std::string overrideName;
    std::vector<std::string> extra;  // relative to gameDir
    std::wstring gameDir;
    std::string salt;
};

void Run(Job job) {
    Shared& s = S();
    const auto t0 = std::chrono::steady_clock::now();
    Walk w;
    if (!job.overrideAbs.empty()) WalkTree(job.overrideAbs, "@override", w, s.stop);
    for (const std::string& p : job.extra) {
        std::wstring full = job.gameDir + L"\\" + Widen(p);
        for (wchar_t& c : full) if (c == L'/') c = L'\\';
        while (!full.empty() && full.back() == L'\\') full.pop_back();
        const DWORD attr = GetFileAttributesW(Ext(full).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) { KLOG_INFO("content: extra path '%s' not found, skipped", p.c_str()); continue; }
        const std::string key = "extra/" + core::NormalizePath(p);
        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) WalkTree(full, key, w, s.stop);
        } else {
            WIN32_FILE_ATTRIBUTE_DATA d;
            if (GetFileAttributesExW(Ext(full).c_str(), GetFileExInfoStandard, &d) && w.files.size() < kMaxFiles)
                w.files.push_back({full, key, (static_cast<uint64_t>(d.nFileSizeHigh) << 32) | d.nFileSizeLow, FtU64(d.ftLastWriteTime)});
        }
    }
    if (s.stop.load()) { s.workerDone = true; return; }

    const Cache old = LoadCache(job.cachePath);
    Cache fresh;
    std::vector<Entry> entries;
    entries.reserve(w.files.size());
    uint64_t bytes = 0;
    size_t unreadable = 0, hashed = 0;
    for (const Found& f : w.files) {
        if (s.stop.load()) { s.workerDone = true; return; }
        const std::string nk = core::NormalizePath(f.key);
        Entry e;
        e.path = nk;
        e.size = f.size;
        bytes += f.size;
        auto it = old.find(nk);
        if (it != old.end() && it->second.size == f.size && it->second.mtime == f.mtime) {
            e.digest = it->second.digest;
            fresh.emplace(nk, it->second);
        } else if (HashFile(f, e.digest, s.stop)) {
            ++hashed;
            fresh.emplace(nk, CacheKey{f.size, f.mtime, e.digest});
        } else {
            if (s.stop.load()) { s.workerDone = true; return; }
            ++unreadable;
            e.digest.fill(0xFF);  // unreadable files get a sentinel, so a peer who can read them mismatches visibly
        }
        entries.push_back(e);
    }
    if (hashed > 0 || fresh.size() != old.size()) SaveCache(job.cachePath, fresh);

    const Digest fp = core::Fingerprint(entries, job.salt);
    char buf[512];
    std::snprintf(buf, sizeof buf, "%zu files, %.1f MB, fp %.8s (override: %s)", entries.size(),
                  static_cast<double>(bytes) / (1024.0 * 1024.0), core::ToHex(fp).c_str(),
                  job.overrideName.empty() ? "none" : job.overrideName.c_str());
    const std::string summary = buf;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.fp = fp;
        s.summary = summary;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::string extra;
    if (unreadable) extra += ", " + std::to_string(unreadable) + " unreadable";
    if (w.skipped) extra += ", " + std::to_string(w.skipped) + " skipped";
    if (w.capped) extra += ", FILE CAP REACHED";
    const std::string line = "content: " + summary + extra + ", hashed " + std::to_string(hashed) + " in " + std::to_string(ms) + " ms";
    game_thread::Post([line]() {
        KLOG_INFO("%s", line.c_str());
        std::lock_guard<std::mutex> lk(S().mu);
        S().ready = true;
    });
    s.workerDone = true;
}

// ---- conflicts ----
// Modules that mean another co-op mod is running in this process. Matching is on the lower-case file name.
bool IsConflictName(const std::string& n) {
    static const char* kExact[] = {
        "ds2sc.dll",            // DS2 Seamless Co-op (SeamlessCoop\ds2sc.dll)
        "ds2sc_launcher.exe",   // its launcher (only if it ever injects into the game process)
        "ds2seamlesscoop.dll",
        "seamlesscoop.dll",
    };
    for (const char* e : kExact) if (n == e) return true;
    return n.find("seamless") != std::string::npos;  // any other build/rename of a Seamless Co-op DLL
}

std::string FindConflict() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return {};
    std::string found;
    MODULEENTRY32W m;
    m.dwSize = sizeof m;
    if (Module32FirstW(snap, &m)) {
        do {
            const std::string n = core::ToLowerAscii(log::Utf8(m.szModule));
            if (IsConflictName(n)) { found = n; break; }
        } while (Module32NextW(snap, &m));
    }
    CloseHandle(snap);
    return found;
}

class ModCompat : public Feature {
public:
    ModCompat(std::wstring gameDir, std::wstring modDir) : gameDir_(std::move(gameDir)), modDir_(std::move(modDir)) {}
    const char* Name() const override { return "mod_compat"; }

    bool Install() override {
        Shared& s = S();
        CheckConflict();
        core::Config cfg = core::ParseConfig(ReadText(modDir_ + L"\\kindred.ini")).config;
        { std::lock_guard<std::mutex> lk(s.mu); s.requireSame = cfg.compat.requireSameContent; }

        core::ModEngineInfo me;
        std::string iniText;
        const bool haveIni = ReadText2(gameDir_ + L"\\modengine.ini", iniText);
        if (haveIni) me = core::ParseModEngineIni(iniText);
        { std::lock_guard<std::mutex> lk(s.mu); s.networkBlocked = me.blockNetworkAccess; }
        if (me.blockNetworkAccess)
            KLOG_ERROR("modengine.ini has blockNetworkAccess=1: online play (and Steam lobbies) is blocked. Set it to 0 to use Kindred sessions.");
        if (haveIni && !me.overrideDir) KLOG_INFO("modengine.ini: %s", me.reason.c_str());

        Job job;
        job.gameDir = gameDir_;
        job.cachePath = modDir_ + L"\\fingerprint-cache.bin";
        job.extra = cfg.compat.extraContentPaths;
        job.salt = core::ModEngineFingerprintSalt(me);
        if (me.overrideDir) {
            std::wstring dir = Widen(*me.overrideDir);
            for (wchar_t& c : dir) if (c == L'/') c = L'\\';
            job.overrideAbs = me.absolute ? dir : gameDir_ + L"\\" + dir;
            const size_t slash = job.overrideAbs.find_last_of(L'\\');
            job.overrideName = log::Utf8(job.overrideAbs.substr(slash == std::wstring::npos ? 0 : slash + 1));
        }
        s.stop = false;
        s.workerDone = false;
        try {
            worker_ = std::thread([job]() mutable {
                try { Run(std::move(job)); } catch (...) { KLOG_ERROR("content: fingerprint worker failed"); }
                S().workerDone = true;
            });
        } catch (...) {
            s.workerDone = true;
            KLOG_ERROR("content: could not start fingerprint thread");
            return false;  // feature turns off; sessions see ContentReady()==false
        }
        return true;
    }

    void Tick(uint64_t nowMs) override {
        // DLLs may be loaded after startup: look again once, a few seconds in (cheap, once).
        if (!rechecked_ && nowMs > 5000) { rechecked_ = true; CheckConflict(); }
    }

    void Shutdown() override {
        Shared& s = S();
        s.stop = true;
        for (int i = 0; i < 200 && !s.workerDone.load(); ++i) Sleep(10);  // bounded: 2 s
        if (worker_.joinable()) {
            if (s.workerDone.load()) worker_.join();
            else worker_.detach();  // safe: the worker only touches leaked shared state and its own copies
        }
    }

private:
    static std::string ReadText(const std::wstring& p) { std::string t; ReadText2(p, t); return t; }
    static bool ReadText2(const std::wstring& p, std::string& t) { return ReadWholeFile(p, t, 1u << 20); }

    void CheckConflict() {
        const std::string c = FindConflict();
        if (c.empty()) return;
        std::lock_guard<std::mutex> lk(S().mu);
        if (!S().conflict.empty()) return;
        S().conflict = "DS2 Seamless Co-op (" + c + ") is loaded in this game. Remove it; Kindred replaces it.";
        KLOG_ERROR("conflict: %s", S().conflict.c_str());
    }

    std::wstring gameDir_, modDir_;
    std::thread worker_;
    bool rechecked_ = false;
};

}  // namespace

std::unique_ptr<Feature> MakeModCompat(const std::wstring& gameDir, const std::wstring& modDir) {
    return std::unique_ptr<Feature>(new ModCompat(gameDir, modDir));
}

bool ContentReady() { std::lock_guard<std::mutex> lk(S().mu); return S().ready; }
Digest ContentFingerprint() {
    std::lock_guard<std::mutex> lk(S().mu);
    return S().ready ? S().fp : Digest{};
}
std::string ContentSummary() { std::lock_guard<std::mutex> lk(S().mu); return S().ready ? S().summary : "not ready"; }
bool ConflictDetected(std::string* why) {
    std::lock_guard<std::mutex> lk(S().mu);
    if (why) *why = S().conflict;
    return !S().conflict.empty();
}
bool NetworkBlockedByModEngine() { std::lock_guard<std::mutex> lk(S().mu); return S().networkBlocked; }
bool RequireSameContent() { std::lock_guard<std::mutex> lk(S().mu); return S().requireSame; }

}  // namespace kindred::features
