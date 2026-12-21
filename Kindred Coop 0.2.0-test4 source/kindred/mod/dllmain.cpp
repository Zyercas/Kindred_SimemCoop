// Kindred Co-op for Dark Souls II: Scholar of the First Sin.
// Runs inside the game: registers and installs the features, then lets the launcher resume the game.
//
// Start-up order (init thread, game still suspended by the launcher):
//   log -> crash reports -> MinHook -> features (critical first) -> framework pump hook -> "ready" event.
// The SteamAPI_RunCallbacks hook that drives game_thread::Pump belongs to the framework (platform/game_thread),
// not to any feature, so disabling a feature never stops the per-frame pump of the others.
#include <windows.h>

#include <string>

#include "features/feature.h"
#include "features/mod_compat.h"
#include "features/net_block.h"
#include "features/save_redirect.h"
#include "features/session.h"
#include "platform/crash.h"
#include "platform/game_thread.h"
#include "platform/hooks.h"
#include "platform/log.h"

using namespace kindred;

namespace {

constexpr char kVersion[] = "0.2.0-test4";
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

void ApplyLogLevel(const std::wstring& ini) {
    wchar_t value[32] = {};
    GetPrivateProfileStringW(L"log", L"level", L"info", value, 32, ini.c_str());
    log::Level level = log::Level::Info;
    if (log::ParseLevel(log::Utf8(value).c_str(), level)) log::SetLevel(level);
    else KLOG_WARN("kindred.ini: [log] level '%s' is not debug/info/warn/error; using info", log::Utf8(value).c_str());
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
    ApplyLogLevel(modDir + L"\\kindred.ini");
    KLOG_INFO("Kindred Co-op %s (pid %lu), folder %s", kVersion, GetCurrentProcessId(), log::Utf8(modDir).c_str());
    crash::Install(modDir);

    if (!hooks::Init()) Fatal(L"Kindred could not set up its hooks");

    // Registration order = install and tick order. Critical features first: if one fails, nothing else matters.
    features::Register(save::MakeSaveRedirect());  // critical
    features::Register(net::MakeNetBlock());       // critical
    // --- Non-critical features: each exposes std::unique_ptr<features::Feature> MakeXxx(...) in its header.
    features::Register(features::MakeModCompat(gameDir, modDir));
    features::Register(session::MakeSession(modDir));
    // (new non-critical features are registered here)

    if (!features::InstallAll()) Fatal(L"Kindred could not set up its save redirect and server block");

    // The per-frame pump is not a feature: without Steam (e.g. the end-to-end stand-in game) features just
    // never tick, which is harmless.
    if (!game_thread::InstallPump()) KLOG_WARN("no per-frame pump this run: co-op features stay idle");
    game_thread::Post(&RelinkCrashFilterLater);

    KLOG_INFO("active: saves use %s, official servers blocked", log::Utf8(save::kCoopExt).c_str());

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
        hooks::Uninit();
        crash::Uninstall();
        log::Shutdown();
    }
    return TRUE;
}
