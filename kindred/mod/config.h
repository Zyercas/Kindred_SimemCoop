// kindred.ini, read once at start (the guest's join line is read again on every join key press).
#pragma once
#include <string>

namespace kindred::config {

inline constexpr char kVersion[] = "0.3.0-test24";

struct Config {
    std::string password;         // empty = join-line mode (no lobby search, no password check)
    int maxGuests = 3;            // 1..5 guests; over 3 raises the game's limit. Only 2 players have been tested.
    int hostKey = 0x78, joinKey = 0x79, leaveKey = 0x76;  // F9, F10, F7
    std::wstring saveExt = L".kc2";
    bool realMultiplayerAnswer = false;  // test switch, see events.cpp
    bool requireSameContent = true;  // password mode: refuse a host whose mod files differ
};

// Reads `iniPath` (missing file = defaults) and logs every value used and every value replaced by its default.
void Load(const std::wstring& iniPath);
const Config& Get();

// [session] join, read now. "" if missing. Spaces removed (pasted lines often end with one).
std::string ReadJoinLine();

}  // namespace kindred::config
