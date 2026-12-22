// Stand-in for DarkSoulsII.exe used only to test the launcher + DLL end to end (e.g. under Wine).
// Build it as "DarkSoulsII.exe" in a scratch folder; it does what the real game does with saves and
// servers, and writes what it observed to fake_game_result.txt.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>

int wmain() {
    FILE* out = _wfopen(L"fake_game_result.txt", L"w");
    if (!out) return 2;

    // 1) Write a save the way the game would: vanilla name, .sl2.
    CreateDirectoryW(L"saves", nullptr);
    HANDLE h = CreateFileW(L"saves\\DS2SOFS0001.sl2", GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    const BOOL wrote = h != INVALID_HANDLE_VALUE && WriteFile(h, "coop-progress", 13, &written, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    fprintf(out, "write_save=%d\n", wrote ? 1 : 0);

    // 2) The game should still "see" its save under the vanilla name.
    fprintf(out, "attr_vanilla_name=%d\n", GetFileAttributesW(L"saves\\DS2SOFS0001.sl2") != INVALID_FILE_ATTRIBUTES);

    // 3) Official server lookups must fail; everything else must work.
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    addrinfo* res = nullptr;
    int r = getaddrinfo("frpg2-steam64-ope-login.fromsoftware-game.net", "50031", nullptr, &res);
    fprintf(out, "getaddrinfo_official=%d\n", r);
    if (res) freeaddrinfo(res);
    res = nullptr;
    r = getaddrinfo("localhost", "80", nullptr, &res);
    fprintf(out, "getaddrinfo_localhost=%d\n", r);
    if (res) freeaddrinfo(res);
    ADDRINFOW* resw = nullptr;
    r = GetAddrInfoW(L"FromSoftware-Game.net", nullptr, nullptr, &resw);
    fprintf(out, "GetAddrInfoW_official=%d\n", r);
    if (resw) FreeAddrInfoW(resw);
    hostent* he = gethostbyname("x.fromsoftware-game.net");
    fprintf(out, "gethostbyname_official=%s err=%d\n", he ? "resolved" : "null", WSAGetLastError());

    // 4) Kindred tells the player that this isn't the supported game (the window stays hidden behind other programs).
    wchar_t text[128] = L"";
    for (int i = 0; i < 50 && !text[0]; ++i) {
        DWORD pid = 0;
        const HWND notice = FindWindowW(L"KindredNotice", nullptr);
        GetWindowThreadProcessId(notice, &pid);
        if (notice && pid == GetCurrentProcessId()) GetWindowTextW(notice, text, 128);
        Sleep(100);
    }
    fprintf(out, "notice=%ls\n", text);

    fprintf(out, "done=1\n");
    fclose(out);
    return 0;
}
