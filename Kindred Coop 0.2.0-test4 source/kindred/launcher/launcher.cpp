// kindred_launcher.exe - starts Dark Souls II with Kindred Co-op loaded.
// Place it in the Game folder next to DarkSoulsII.exe, with the DLL in Game\kindred\kindred.dll.
//
// Steps: check files -> check the game version (warn, co-op needs 1.03) -> warn about setups that break co-op
// (DS2 Seamless Co-op in the same folder, Mod Engine's network block) -> start the game suspended -> load
// kindred.dll -> wait until it reports "saves redirected + servers blocked" -> resume. On any failure after the
// game was created it is terminated: a suspended or half-protected game is never left running.
//
// Everything is UTF-16 (paths with non-ASCII characters work); Game\kindred\launcher.log is UTF-8.
// Set KINDRED_NO_PROMPTS=1 to turn warnings into log lines only (automated tests); errors still show.
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cwctype>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kTitle[] = L"Kindred Co-op";
constexpr DWORD kBuildTimestamp = 0x6322EF1D;  // DarkSoulsII.exe 1.03 (docs/re-map.md)
constexpr DWORD kSizeOfImage = 0x1D76000;      // 1.03 as shipped on Steam (DS2S-META); informational

FILE* g_log = nullptr;
bool g_noPrompts = false;

// --- small RAII handle so every path closes what it opened
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ && h_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
        if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = h;
    }

private:
    HANDLE h_ = nullptr;
};

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void Log(const std::wstring& line) {
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "[%02u:%02u:%02u.%03u] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, Utf8(line).c_str());
    fflush(g_log);
}

void Error(const std::wstring& msg) {
    Log(L"ERROR " + msg);
    MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONERROR | MB_OK);
}

// Warning the user can acknowledge. Returns false if they chose not to continue (only with allowCancel).
bool Warn(const std::wstring& msg, bool allowCancel) {
    Log(L"WARN  " + msg);
    if (g_noPrompts) return true;
    const UINT type = MB_ICONWARNING | (allowCancel ? MB_OKCANCEL : MB_OK);
    const int r = MessageBoxW(nullptr, (msg + (allowCancel ? L"\n\nPress OK to start anyway." : L"")).c_str(), kTitle, type);
    return !allowCancel || r == IDOK;
}

std::wstring ExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (int i = 0; i < 6; ++i) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
    return {};
}

std::wstring DirOf(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? std::wstring(L".") : p.substr(0, s);
}

bool FileExists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool DirExists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring Hex(DWORD v) {
    wchar_t b[16];
    swprintf(b, 16, L"0x%08lX", static_cast<unsigned long>(v));
    return b;
}

// PE header fields read from the file on disk.
bool ReadPeInfo(const std::wstring& path, DWORD& timestamp, DWORD& sizeOfImage, bool& is64) {
    Handle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) return false;
    IMAGE_DOS_HEADER dos{};
    DWORD got = 0;
    if (!ReadFile(f.get(), &dos, sizeof(dos), &got, nullptr) || got != sizeof(dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew > 0x10000)
        return false;
    LARGE_INTEGER at;
    at.QuadPart = dos.e_lfanew;
    if (!SetFilePointerEx(f.get(), at, nullptr, FILE_BEGIN)) return false;
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadFile(f.get(), &nt, sizeof(nt), &got, nullptr) || got < offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + 2 ||
        nt.Signature != IMAGE_NT_SIGNATURE)
        return false;
    timestamp = nt.FileHeader.TimeDateStamp;
    is64 = nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    sizeOfImage = is64 ? nt.OptionalHeader.SizeOfImage : 0;
    return true;
}

// Co-op needs 1.03; saves and the server block work on any version. Returns false if the user cancels.
bool CheckGameVersion(const std::wstring& game) {
    DWORD stamp = 0, size = 0;
    bool is64 = false;
    if (!ReadPeInfo(game, stamp, size, is64)) {
        return Warn(L"Could not read the version of DarkSoulsII.exe. Co-op needs Dark Souls II: Scholar of the First "
                    L"Sin 1.03 (64-bit); separate saves and the server block will still work.",
                    true);
    }
    Log(L"INFO  DarkSoulsII.exe timestamp " + Hex(stamp) + L", image size " + Hex(size));
    if (!is64) {
        Error(L"This DarkSoulsII.exe is the 32-bit game. Kindred needs Scholar of the First Sin (64-bit).");
        return false;
    }
    if (stamp != kBuildTimestamp) {
        return Warn(L"This DarkSoulsII.exe is not version 1.03 (build " + Hex(stamp) +
                        L"). Kindred's co-op needs 1.03 and will stay off.\n\nSeparate saves (.kc2) and the "
                        L"official-server block still work.",
                    true);
    }
    if (size != kSizeOfImage)
        Log(L"INFO  image size differs from the Steam 1.03 exe (unpacked?); every game address is verified in game anyway");
    return true;
}

// DS2 Seamless Co-op in the same Game folder: fine on disk, but the two mods must never run together.
void CheckSeamlessCoop(const std::wstring& dir, const std::wstring& modDir) {
    const std::wstring found[] = {dir + L"\\SeamlessCoop\\ds2sc.dll", dir + L"\\SeamlessCoop\\ds2sc_settings.ini",
                                  dir + L"\\ds2sc_launcher.exe"};
    std::wstring list;
    if (DirExists(dir + L"\\SeamlessCoop")) list += L"\n  SeamlessCoop\\";
    for (const auto& f : found)
        if (FileExists(f)) list += L"\n  " + f.substr(dir.size() + 1);

    // Loaded through Mod Engine's dinput8 chain = loaded into the same process as Kindred: always warn.
    wchar_t chain[MAX_PATH] = {};
    GetPrivateProfileStringW(L"misc", L"chainDInput8DLLPath", L"", chain, MAX_PATH, (dir + L"\\modengine.ini").c_str());
    std::wstring lower = chain;
    for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
    if (lower.find(L"ds2sc") != std::wstring::npos || lower.find(L"seamless") != std::wstring::npos) {
        Warn(L"modengine.ini loads DS2 Seamless Co-op (chainDInput8DLLPath = " + std::wstring(chain) +
                 L").\n\nSeamless Co-op and Kindred must not run at the same time: Kindred's co-op will turn itself "
                 L"off while Seamless is loaded. Remove that line from modengine.ini to use Kindred.",
             false);
        return;
    }
    if (list.empty()) return;
    Log(L"INFO  DS2 Seamless Co-op files found:" + list);
    // Shown once per install; remembered in Game\kindred\launcher.ini. Nothing is deleted or changed.
    const std::wstring ini = modDir + L"\\launcher.ini";
    if (GetPrivateProfileIntW(L"warned", L"seamless_coop", 0, ini.c_str()) == 1) return;
    Warn(L"DS2 Seamless Co-op is installed in this Game folder:" + list +
             L"\n\nThat's fine, but never run both mods at the same time: start the game with kindred_launcher.exe "
             L"for Kindred, and with Seamless Co-op's launcher for Seamless. Kindred never touches Seamless Co-op's "
             L"files or its .co2 saves.\n\n(This message is shown once.)",
         false);
    WritePrivateProfileStringW(L"warned", L"seamless_coop", L"1", ini.c_str());
}

// Mod Engine (used by Seeker of Fire) can block all network access, which also blocks Steam lobbies.
void CheckModEngine(const std::wstring& dir) {
    const std::wstring ini = dir + L"\\modengine.ini";
    if (!FileExists(ini)) return;
    Log(L"INFO  Mod Engine found (modengine.ini)");
    if (GetPrivateProfileIntW(L"online", L"blockNetworkAccess", 0, ini.c_str()) == 1) {
        Warn(L"modengine.ini has blockNetworkAccess = 1 (in [online]). That blocks Steam lobbies too, so Kindred's "
             L"co-op can't work.\n\nSet it to 0: Kindred already keeps the game off FromSoftware's servers by itself.",
             false);
    }
}

bool Inject(HANDLE process, const std::wstring& dllPath) {
    const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        Log(L"ERROR VirtualAllocEx failed (" + std::to_wstring(GetLastError()) + L")");
        return false;
    }
    bool ok = false;
    bool threadStillRunning = false;
    if (WriteProcessMemory(process, remote, dllPath.c_str(), bytes, nullptr)) {
        // kernel32 is mapped at the same address in every process of a boot session.
        auto loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
        Handle thread(loadLibrary ? CreateRemoteThread(process, nullptr, 0, loadLibrary, remote, 0, nullptr) : nullptr);
        if (thread) {
            DWORD code = 0;
            const DWORD w = WaitForSingleObject(thread.get(), 30000);
            threadStillRunning = w != WAIT_OBJECT_0;
            ok = !threadStillRunning && GetExitCodeThread(thread.get(), &code) && code != 0;
            if (!ok) Log(L"ERROR LoadLibraryW in the game " + std::wstring(threadStillRunning ? L"timed out" : L"failed"));
        } else {
            Log(L"ERROR CreateRemoteThread failed (" + std::to_wstring(GetLastError()) + L")");
        }
    }
    // Never free the path while the loader thread might still read it (the game gets terminated then anyway).
    if (!threadStillRunning) VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    return ok;
}

void KillGame(const PROCESS_INFORMATION& pi) {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 10000);
}

int Run(PWSTR cmdLine) {
    const std::wstring dir = DirOf(ExePath());
    const std::wstring game = dir + L"\\DarkSoulsII.exe";
    const std::wstring modDir = dir + L"\\kindred";
    const std::wstring dll = modDir + L"\\kindred.dll";

    if (DirExists(modDir)) g_log = _wfopen((modDir + L"\\launcher.log").c_str(), L"w");
    if (g_log) fputs("\xEF\xBB\xBF", g_log);
    Log(L"INFO  kindred_launcher in " + dir);

    if (!FileExists(game)) {
        Error(L"DarkSoulsII.exe was not found next to kindred_launcher.exe.\n\nPut kindred_launcher.exe in the Game "
              L"folder of Dark Souls II: Scholar of the First Sin (next to DarkSoulsII.exe).");
        return 1;
    }
    if (!FileExists(dll)) {
        Error(L"kindred\\kindred.dll was not found.\n\nIt belongs in Game\\kindred\\kindred.dll. If it was there, "
              L"antivirus may have removed it.");
        return 1;
    }
    if (!CheckGameVersion(game)) return 1;
    CheckSeamlessCoop(dir, modDir);
    CheckModEngine(dir);

    // Steam isn't starting the game, so tell the Steam library which game this is.
    SetEnvironmentVariableW(L"SteamAppId", L"335300");

    std::wstring cmd = L"\"" + game + L"\"";
    if (cmdLine && *cmdLine) cmd += L" " + std::wstring(cmdLine);
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(game.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, dir.c_str(),
                        &si, &pi)) {
        Error(L"Could not start DarkSoulsII.exe (error " + std::to_wstring(GetLastError()) + L").");
        return 1;
    }
    Handle process(pi.hProcess), thread(pi.hThread);  // closed on every path below
    Log(L"INFO  game started suspended (pid " + std::to_wstring(pi.dwProcessId) + L")");

    const std::wstring eventName = L"Local\\KindredReady_" + std::to_wstring(pi.dwProcessId);
    Handle ready(CreateEventW(nullptr, TRUE, FALSE, eventName.c_str()));
    if (!ready) {
        KillGame(pi);
        Error(L"Could not create the start-up event (error " + std::to_wstring(GetLastError()) + L"), so the game was closed.");
        return 1;
    }
    if (!Inject(pi.hProcess, dll)) {
        KillGame(pi);
        Error(L"Could not load kindred\\kindred.dll into the game, so it was closed.\n\nThe file may be blocked by "
              L"antivirus. Details are in Game\\kindred\\launcher.log.");
        return 1;
    }

    // The DLL sets the event once saves are redirected and the official servers are blocked.
    HANDLE waits[2] = {ready.get(), pi.hProcess};
    const DWORD r = WaitForMultipleObjects(2, waits, FALSE, 120000);
    if (r != WAIT_OBJECT_0) {
        if (r != WAIT_OBJECT_0 + 1) KillGame(pi);
        Error(L"Kindred did not finish starting, so the game was closed.\n\nDetails are in Game\\kindred\\kindred.log.");
        return 1;
    }
    if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        KillGame(pi);
        Error(L"Could not resume the game (error " + std::to_wstring(GetLastError()) + L"), so it was closed.");
        return 1;
    }
    Log(L"INFO  Kindred is active; game resumed");
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    wchar_t v[8] = {};
    g_noPrompts = GetEnvironmentVariableW(L"KINDRED_NO_PROMPTS", v, 8) > 0 && v[0] == L'1';
    const int code = Run(cmdLine);
    if (g_log) fclose(g_log);
    return code;
}
