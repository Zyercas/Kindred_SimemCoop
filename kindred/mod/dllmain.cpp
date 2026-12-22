// Kindred Co-op for Dark Souls II: Scholar of the First Sin.
// Runs inside the game: installs the save redirect and the server block, then lets the launcher resume the game.
#include <windows.h>

#include <string>

#include "compat.h"
#include "config.h"
#include "crash.h"
#include "events.h"
#include "game.h"
#include "heapwatch.h"
#include "hooks.h"
#include "log.h"
#include "net_block.h"
#include "notice.h"
#include "observe.h"
#include "save_redirect.h"
#include "session.h"
#include "travel.h"

using namespace kindred;

namespace {

HMODULE g_self = nullptr;

std::wstring ModuleDir(HMODULE m) {
    wchar_t buf[MAX_PATH * 2];
    GetModuleFileNameW(m, buf, MAX_PATH * 2);
    std::wstring s = buf;
    return s.substr(0, s.find_last_of(L"\\/"));
}

DWORD WINAPI InitThread(LPVOID) {
    const std::wstring modDir = ModuleDir(g_self);  // Game\kindred
    log::Init(modDir + L"\\kindred.log");
    KLOG_INFO("Kindred Co-op %s (pid %lu)", config::kVersion, GetCurrentProcessId());
    config::Load(modDir + L"\\kindred.ini");
    crash::Install(modDir);
    compat::Start(modDir.substr(0, modDir.find_last_of(L"\\/")));  // the Game folder holds modengine.ini

    if (!hooks::Init() || !save::Install(config::Get().saveExt) || !net::Install()) {
        // Don't let the game run half-protected: close it instead.
        MessageBoxW(nullptr,
                    L"Kindred could not set up its save redirect and server block, so the game was closed.\n\n"
                    L"Details are in Game\\kindred\\kindred.log.",
                    L"Kindred Co-op", MB_ICONERROR | MB_OK | MB_TOPMOST);
        TerminateProcess(GetCurrentProcess(), 1);
    }
    if (game::IsSupportedBuild()) {
        // The event, heapwatch and travel hooks also prevent known crashes, so no co-op without them.
        const bool sessions = session::Install(), world = events::Install(), guard = heapwatch::Install(), noTravel = travel::Install();
        if (!sessions || !world || !guard || !noTravel) {
            session::Disable();
            notice::Refused("Kindred couldn't set up co-op, so it's off for this run. Details are in kindred.log.");
        }
        if (!observe::Install()) KLOG_INFO("some observer hooks are unavailable this run");
    } else {
        KLOG_INFO("unsupported game build; skipping session, event, observer and heapwatch hooks");
        notice::Refused("Co-op is off: this isn't Dark Souls II: Scholar of the First Sin 1.03.");
    }
    if (!hooks::EnableAll()) {
        MessageBoxW(nullptr, L"Kindred could not enable its hooks, so the game was closed.\n\nDetails are in Game\\kindred\\kindred.log.",
                    L"Kindred Co-op", MB_ICONERROR | MB_OK | MB_TOPMOST);
        TerminateProcess(GetCurrentProcess(), 1);
    }
    KLOG_INFO("active: saves use %s, official servers blocked", log::Utf8(config::Get().saveExt).c_str());

    // The launcher keeps the game paused until this event is set.
    const std::wstring name = L"Local\\KindredReady_" + std::to_wstring(GetCurrentProcessId());
    if (HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())) {
        SetEvent(e);
        CloseHandle(e);
    }
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        // Real work happens on its own thread; DllMain runs under the loader lock.
        if (HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
