#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "net_block.h"

#include <mutex>
#include <set>
#include <string>

#include "hooks.h"
#include "log.h"
#include "rules.h"

namespace kindred::net {

namespace {

constexpr char kOfficialDomain[] = "fromsoftware-game.net";

std::mutex g_mutex;
std::set<std::string> g_seen;

// Logs each host once, so the log shows which servers the game tried and that the block worked.
bool ShouldBlock(const char* host) {
    if (!host) return false;
    const bool blocked = rules::HostIsUnder(host, kOfficialDomain);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_seen.insert(host).second) KLOG_INFO("dns: %s %s", host, blocked ? "BLOCKED" : "allowed");
    return blocked;
}

using getaddrinfo_t = INT(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using GetAddrInfoW_t = INT(WSAAPI*)(PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*);
using gethostbyname_t = hostent*(WSAAPI*)(const char*);

getaddrinfo_t o_getaddrinfo;
GetAddrInfoW_t oGetAddrInfoW;
gethostbyname_t o_gethostbyname;

INT WSAAPI hk_getaddrinfo(PCSTR node, PCSTR svc, const ADDRINFOA* hints, PADDRINFOA* res) {
    if (ShouldBlock(node)) {
        if (res) *res = nullptr;
        WSASetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    return o_getaddrinfo(node, svc, hints, res);
}

INT WSAAPI hkGetAddrInfoW(PCWSTR node, PCWSTR svc, const ADDRINFOW* hints, PADDRINFOW* res) {
    if (node && ShouldBlock(log::Utf8(node).c_str())) {
        if (res) *res = nullptr;
        WSASetLastError(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    return oGetAddrInfoW(node, svc, hints, res);
}

hostent* WSAAPI hk_gethostbyname(const char* name) {
    if (ShouldBlock(name)) {
        WSASetLastError(WSAHOST_NOT_FOUND);
        return nullptr;
    }
    return o_gethostbyname(name);
}

}  // namespace

bool Install() {
    if (!LoadLibraryW(L"ws2_32.dll")) {
        KLOG_ERROR("could not load ws2_32.dll (%lu)", GetLastError());
        return false;
    }
    using hooks::HookExportT;
    const auto mods = {L"ws2_32.dll"};
    bool ok = true;
    ok = HookExportT(mods, "getaddrinfo", &hk_getaddrinfo, &o_getaddrinfo) && ok;
    ok = HookExportT(mods, "GetAddrInfoW", &hkGetAddrInfoW, &oGetAddrInfoW) && ok;
    ok = HookExportT(mods, "gethostbyname", &hk_gethostbyname, &o_gethostbyname) && ok;
    return ok;
}

}  // namespace kindred::net
