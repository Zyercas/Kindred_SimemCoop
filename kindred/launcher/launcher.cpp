// kindred_launcher.exe - starts Dark Souls II with Kindred Co-op loaded.
// Place it in the Game folder next to DarkSoulsII.exe, with the DLL in Game\kindred\kindred.dll.
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kTitle[] = L"Kindred Co-op";

constexpr DWORD kBuildTimestamp = 0x6322EF1D;  // DarkSoulsII.exe 1.03
FILE* g_log = nullptr;                          // Game\kindred\launcher.log, rewritten every start

void Log(const std::wstring& msg) {
    if (g_log) fwprintf(g_log, L"%ls\n", msg.c_str()), fflush(g_log);
}

void Error(const std::wstring& msg) {
    Log(L"ERROR " + msg);
    MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONERROR | MB_OK);
}

// PE timestamp of an exe on disk, 0 if unreadable.
DWORD ExeTimestamp(const std::wstring& path) {
    DWORD stamp = 0;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 0;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    DWORD n = 0;
    if (ReadFile(f, &dos, sizeof(dos), &n, nullptr) && n == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        SetFilePointer(f, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
        ReadFile(f, &nt, sizeof(nt), &n, nullptr) && n == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE)
        stamp = nt.FileHeader.TimeDateStamp;
    CloseHandle(f);
    return stamp;
}

std::wstring ExeDir() {
    wchar_t buf[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    std::wstring s = buf;
    return s.substr(0, s.find_last_of(L"\\/"));
}

bool Inject(HANDLE process, const std::wstring& dllPath) {
    const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) return false;

    bool ok = false;
    if (WriteProcessMemory(process, remote, dllPath.c_str(), bytes, nullptr)) {
        // kernel32 is mapped at the same address in every process of a boot session.
        auto loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
        if (HANDLE thread = CreateRemoteThread(process, nullptr, 0, loadLibrary, remote, 0, nullptr)) {
            DWORD code = 0;
            const DWORD wait = WaitForSingleObject(thread, 30000);
            ok = wait == WAIT_OBJECT_0 && GetExitCodeThread(thread, &code) && code != 0;
            CloseHandle(thread);
            // The loader may still need the path until the caller closes the game.
            if (wait != WAIT_OBJECT_0) return false;
        }
    }
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    return ok;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    const std::wstring dir = ExeDir();
    const std::wstring game = dir + L"\\DarkSoulsII.exe";
    const std::wstring dll = dir + L"\\kindred\\kindred.dll";
    g_log = _wfopen((dir + L"\\kindred\\launcher.log").c_str(), L"w");
    Log(L"kindred_launcher in " + dir);

    // Co-op only works with 1.03; saves and the server block work with any build, so ask instead of refusing.
    const DWORD stamp = ExeTimestamp(game);
    Log(L"DarkSoulsII.exe timestamp " + std::to_wstring(stamp));
    if (stamp && stamp != kBuildTimestamp &&
        MessageBoxW(nullptr, L"This DarkSoulsII.exe isn't version 1.03 (Steam, Scholar of the First Sin), so co-op "
                             L"sessions will be off.\n\nPress OK to start anyway.", kTitle, MB_ICONWARNING | MB_OKCANCEL) != IDOK)
        return 1;

    // Steam isn't starting the game, so tell the Steam library which game this is.
    SetEnvironmentVariableW(L"SteamAppId", L"335300");

    std::wstring cmd = L"\"" + game + L"\"";
    if (cmdLine && *cmdLine) cmd += L" " + std::wstring(cmdLine);
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(game.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        dir.c_str(), &si, &pi)) {
        Error(L"Could not start DarkSoulsII.exe (error " + std::to_wstring(GetLastError()) +
              L").\n\nPut kindred_launcher.exe in the Game folder, next to DarkSoulsII.exe.");
        return 1;
    }

    const std::wstring eventName = L"Local\\KindredReady_" + std::to_wstring(pi.dwProcessId);
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());
    const DWORD eventError = GetLastError();

    int result = 1;
    if (!ready || eventError == ERROR_ALREADY_EXISTS) {
        TerminateProcess(pi.hProcess, 1);
        Error(L"Could not create the Kindred ready event (error " + std::to_wstring(eventError) + L").");
    } else if (!Inject(pi.hProcess, dll)) {
        TerminateProcess(pi.hProcess, 1);
        Error(L"Could not load kindred\\kindred.dll into the game. It's missing, or antivirus blocked it.");
    } else {
        // The DLL sets the event once saves are redirected and the official servers are blocked.
        HANDLE waits[2] = {ready, pi.hProcess};
        const DWORD r = WaitForMultipleObjects(2, waits, FALSE, 120000);
        if (r == WAIT_OBJECT_0) {
            if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
                const DWORD error = GetLastError();
                TerminateProcess(pi.hProcess, 1);
                Error(L"Could not resume DarkSoulsII.exe (error " + std::to_wstring(error) + L").");
            } else {
                Log(L"Kindred is active; game resumed (pid " + std::to_wstring(pi.dwProcessId) + L")");
                result = 0;
            }
        } else {
            if (r != WAIT_OBJECT_0 + 1) TerminateProcess(pi.hProcess, 1);
            Error(L"Kindred did not finish starting, so the game was closed.\n\nDetails are in Game\\kindred\\kindred.log.");
        }
    }

    if (ready) CloseHandle(ready);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (g_log) fclose(g_log);
    return result;
}
