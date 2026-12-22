#include "config.h"

#include <windows.h>

#include "log.h"
#include "rules.h"

namespace kindred::config {

namespace {

Config g_config;
std::wstring g_ini;

std::wstring ReadW(const wchar_t* section, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[512] = {};
    GetPrivateProfileStringW(section, key, def, buf, 512, g_ini.c_str());
    return buf;
}

int Key(const wchar_t* key, int def) {
    const std::string name = log::Utf8(ReadW(L"session", key, L""));
    if (name.empty()) return def;
    const int vk = rules::KeyFromName(name);
    if (!vk) KLOG_INFO("kindred.ini: %s = %s isn't F1-F12; using the default", log::Utf8(key).c_str(), name.c_str());
    return vk ? vk : def;
}

}  // namespace

void Load(const std::wstring& iniPath) {
    g_ini = iniPath;
    Config& c = g_config;
    c.password = log::Utf8(ReadW(L"session", L"password", L""));
    if (c.password.size() > 64) c.password.resize(64);
    const int guests = GetPrivateProfileIntW(L"session", L"max_guests", 3, g_ini.c_str());
    c.maxGuests = rules::ClampGuests(guests);
    c.hostKey = Key(L"host_key", 0x78);
    c.joinKey = Key(L"join_key", 0x79);
    c.leaveKey = Key(L"leave_key", 0x76);
    const std::wstring ext = ReadW(L"save", L"extension", L"kc2");
    if (rules::IsValidSaveExtension(ext)) c.saveExt = L"." + ext;
    else KLOG_INFO("kindred.ini: save extension '%s' isn't usable (2-8 letters/digits, not sl2 or co2); using kc2",
                   log::Utf8(ext).c_str());
    c.realMultiplayerAnswer = GetPrivateProfileIntW(L"test", L"real_multiplayer_answer", 0, g_ini.c_str()) != 0;
    if (c.realMultiplayerAnswer) KLOG_INFO("config: TEST real_multiplayer_answer is on");
    c.requireSameContent = GetPrivateProfileIntW(L"compat", L"require_same_content", 1, g_ini.c_str()) != 0;
    KLOG_INFO("config: password %s, max guests %d, keys host F%d / join F%d / leave F%d, saves %s, same mod files %s",
              c.password.empty() ? "not set (join-line mode)" : "set (password lobbies)", c.maxGuests, c.hostKey - 0x6F,
              c.joinKey - 0x6F, c.leaveKey - 0x6F, log::Utf8(c.saveExt).c_str(), c.requireSameContent ? "required" : "not required");
}

const Config& Get() { return g_config; }

std::string ReadJoinLine() {
    std::string line;
    for (char ch : log::Utf8(ReadW(L"session", L"join", L"")))
        if (ch != ' ' && ch != '\t') line += ch;
    return line;
}

}  // namespace kindred::config
