// Kindred Co-op for Dark Souls II: Scholar of the First Sin.
// Runs inside the game: loads kindred.ini, registers and installs the features, then lets the launcher resume the game.
//
// Start-up order (init thread, game still suspended by the launcher):
//   log -> kindred.ini (log level) -> crash reports -> MinHook -> features (critical first) -> framework pump hook
//   -> "ready" event.
// The SteamAPI_RunCallbacks hook that drives game_thread::Pump belongs to the framework (platform/game_thread),
// not to any feature, so disabling a feature never stops the per-frame pump of the others.
#include <windows.h>

#include <string>

#include "core/config.h"
#include "features/feature.h"
#include "features/mod_compat.h"
#include "features/net_block.h"
#include "features/observer.h"
#include "features/save_redirect.h"
#include "features/session.h"
#include "platform/crash.h"
#include "platform/game_thread.h"
#include "platform/hooks.h"
#include "platform/log.h"
#include "steam/steam.h"

using namespace kindred;

namespace {

constexpr char kVersion[] = "0.3.0-dev";

constexpr bool SameText(const char* a, const char* b) {
    return *a == *b && (*a == '\0' || SameText(a + 1, b + 1));
}
static_assert(SameText(kVersion, session::kModVersion), "keep session::kModVersion equal to kVersion");

constexpr DWORD kMaxIniBytes = 1u << 20;  // kindred.ini is a few KB; anything bigger is not a config file

HMODULE g_self = nullptr;

std::wstring DirOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring ModulePath(HMODULE m) {
    std::wstring buf(MAX_PATH, L'\0');
    for (int i = 0; i < 6; ++i) {  // long paths (non-ASCII folder names make them longer in UTF-8, not here)
        const DWORD n = GetModuleFileNameW(m, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
    return {};
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

// Reads the whole file. False if it doesn't exist / can't be read / is too big (`error` = the Win32 error).
bool ReadFileBytes(const std::wstring& path, std::string& out, DWORD& error) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return false;
    }
    bool ok = false;
    LARGE_INTEGER size;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart <= kMaxIniBytes) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, &out[0], static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size());
        if (!ok) error = GetLastError();
    } else {
        error = ERROR_FILE_TOO_LARGE;
    }
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

log::Level ToLogLevel(core::LogLevel l) {
    switch (l) {
        case core::LogLevel::Debug: return log::Level::Debug;
        case core::LogLevel::Warn: return log::Level::Warn;
        case core::LogLevel::Error: return log::Level::Error;
        default: return log::Level::Info;
    }
}

// kindred.ini, parsed once. Always returns a valid config (defaults on any problem), every warning logged.
core::Config LoadConfig(const std::wstring& path) {
    std::string text;
    DWORD error = 0;
    if (!ReadFileBytes(path, text, error)) {
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            KLOG_INFO("kindred.ini not found; using defaults (no password: sessions stay off)");
        else
            KLOG_WARN("kindred.ini could not be read (error %lu); using defaults", error);
        text.clear();
    }
    core::ConfigResult r = core::ParseConfig(text);
    log::SetLevel(ToLogLevel(r.config.log.level));
    for (const std::string& w : r.warnings) KLOG_WARN("kindred.ini: %s", w.c_str());
    return r.config;
}

// ".kc2" from config.save.extension ("kc2"). ParseConfig already validated it; checked again so a bad value can
// never reach the critical save redirect.
std::wstring CoopExtension(const core::Config& config) {
    std::string ext = config.save.extension;
    if (!core::IsValidSaveExtension(ext)) {
        KLOG_WARN("save extension '%s' is not usable; using kc2", ext.c_str());
        ext = "kc2";
    }
    return L"." + Widen(ext);
}

[[noreturn]] void Fatal(const wchar_t* what) {
    KLOG_ERROR("fatal: %s; closing the game", log::Utf8(what).c_str());
    std::wstring msg = std::wstring(what) + L", so the game was closed.\n\nDetails are in Game\\kindred\\kindred.log.";
    MessageBoxW(nullptr, msg.c_str(), L"Kindred Co-op", MB_ICONERROR | MB_OK | MB_TOPMOST);
    TerminateProcess(GetCurrentProcess(), 1);
    for (;;) Sleep(1000);
}

// After the game has been running for a while, put the crash reporter back in front of any filter the game or
// Steam installed meanwhile (crash::Relink still calls theirs). Re-posts itself each frame until then.
void RelinkCrashFilterLater() {
    if (game_thread::NowMs() < 20000) {
        game_thread::Post(&RelinkCrashFilterLater);
        return;
    }
    crash::Relink();
}

DWORD WINAPI InitThread(LPVOID) {
    const std::wstring modDir = DirOf(ModulePath(g_self));  // Game\kindred
    const std::wstring gameDir = DirOf(modDir);             // Game
    log::Init(modDir + L"\\kindred.log");
    KLOG_INFO("Kindred Co-op %s (pid %lu), folder %s", kVersion, GetCurrentProcessId(), log::Utf8(modDir).c_str());
    const core::Config config = LoadConfig(modDir + L"\\kindred.ini");
    crash::Install(modDir);

    if (!hooks::Init()) Fatal(L"Kindred could not set up its hooks");

    const std::wstring coopExt = CoopExtension(config);

    // Registration order = install and tick order. Critical features first: if one fails, nothing else matters.
    features::Register(save::MakeSaveRedirect(coopExt));  // critical
    features::Register(net::MakeNetBlock());              // critical
    // --- Non-critical features: each exposes std::unique_ptr<features::Feature> MakeXxx(...) in its header.
    features::Register(features::MakeModCompat(gameDir, modDir));
    features::Register(session::MakeSession(modDir, config));
    features::Register(features::MakeObserver(config));
    // (new non-critical features are registered here)

    if (!features::InstallAll()) Fatal(L"Kindred could not set up its save redirect and server block");

    // The per-frame pump is not a feature: without Steam (e.g. the end-to-end stand-in game) features just
    // never tick, which is harmless.
    if (!game_thread::InstallPump()) KLOG_WARN("no per-frame pump this run: co-op features stay idle");
    game_thread::Post(&RelinkCrashFilterLater);

    KLOG_INFO("active: saves use %s, official servers blocked", log::Utf8(coopExt).c_str());

    // The launcher keeps the game paused until this event is set.
    const std::wstring name = L"Local\\KindredReady_" + std::to_wstring(GetCurrentProcessId());
    if (HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())) {
        SetEvent(e);
        CloseHandle(e);
    } else {
        KLOG_INFO("no launcher handshake event (%lu); started without kindred_launcher.exe?", GetLastError());
    }
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        // No DisableThreadLibraryCalls: the CRT is linked statically and uses per-thread notifications.
        // Real work happens on its own thread; DllMain runs under the loader lock.
        if (HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr)) CloseHandle(t);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved != nullptr) return TRUE;  // process is exiting: other threads are gone, don't touch anything
        // FreeLibrary: our code is about to be unmapped, so every hook must go and nothing may call back into us.
        game_thread::Shutdown();
        features::ShutdownAll();
        steam::Shutdown();  // Steam callback objects live in our image: unregister before it goes (idempotent)
        hooks::Uninit();
        crash::Uninstall();
        log::Shutdown();
    }
    return TRUE;
}
