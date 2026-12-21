#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "features/net_block.h"

#include <mutex>
#include <set>
#include <string>

#include "core/rules.h"
#include "platform/hooks.h"
#include "platform/log.h"

namespace kindred::net {

namespace {

constexpr char kOfficialDomain[] = "fromsoftware-game.net";

std::mutex g_mutex;
std::set<std::string> g_seen;

// Logs each host once, so the log shows which servers the game tried and that the block worked.
// Fails closed: if the check itself fails (out of memory), the lookup is blocked.
bool ShouldBlock(const char* host) {
    if (!host) return false;
    bool blocked = true;
    try {
        blocked = rules::HostIsUnder(host, kOfficialDomain);
    } catch (...) {
        return true;
    }
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_seen.insert(host).second) KLOG_INFO("dns: %s %s", host, blocked ? "BLOCKED" : "allowed");
    } catch (...) {
    }
    return blocked;
}

// UTF-16 host name -> UTF-8 in a stack buffer. A name that doesn't fit isn't a valid DNS name: blocked.
bool ShouldBlockW(PCWSTR host) {
    if (!host) return false;
    char buf[1024];
    if (!WideCharToMultiByte(CP_UTF8, 0, host, -1, buf, sizeof(buf), nullptr, nullptr)) return true;
    return ShouldBlock(buf);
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
    if (ShouldBlockW(node)) {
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

class NetBlock final : public features::Feature {
public:
    const char* Name() const override { return kFeatureName; }
    bool Critical() const override { return true; }

    bool Install() override {
        if (!LoadLibraryW(L"ws2_32.dll")) {
            KLOG_ERROR("net_block: could not load ws2_32.dll (%lu)", GetLastError());
            return false;
        }
        using hooks::HookExportT;
        const auto mods = {L"ws2_32.dll"};
        const char* o = kFeatureName;
        bool ok = true;
        ok = HookExportT(mods, "getaddrinfo", &hk_getaddrinfo, &o_getaddrinfo, o) && ok;
        ok = HookExportT(mods, "GetAddrInfoW", &hkGetAddrInfoW, &oGetAddrInfoW, o) && ok;
        ok = HookExportT(mods, "gethostbyname", &hk_gethostbyname, &o_gethostbyname, o) && ok;
        return ok;
    }
};

}  // namespace

std::unique_ptr<features::Feature> MakeNetBlock() { return std::make_unique<NetBlock>(); }

}  // namespace kindred::net
