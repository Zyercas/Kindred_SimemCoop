// Pure logic with no Windows dependencies, so it can be unit-tested on any OS.
#pragma once
#include <string>

namespace kindred::rules {

// Rewrites a save path from one extension to another. Only the file-name part is touched.
//   C:\...\DS2SOFS0000.sl2      -> C:\...\DS2SOFS0000.kc2
//   C:\...\DS2SOFS0000.sl2.bak  -> C:\...\DS2SOFS0000.kc2.bak
// Returns true and fills `out` if the path was changed.
bool RewriteSavePath(const std::wstring& in, const std::wstring& fromExt, const std::wstring& toExt,
                     std::wstring& out);

// True if `host` is `domain` or a subdomain of it. Case-insensitive, ignores a trailing dot.
bool HostIsUnder(const std::string& host, const std::string& domain);

// "F1".."F12" (any case) -> the Windows virtual-key code (0x70..0x7B); 0 if not a function key.
int KeyFromName(const std::string& name);

// A usable co-op save extension without the dot: 2..8 ASCII letters/digits, not sl2 (vanilla) or co2 (Seamless Co-op).
bool IsValidSaveExtension(const std::wstring& ext);

// The lobby id after "+connect_lobby" in a command line (Steam adds it when a friend's invite starts the game);
// 0 if absent or not a Steam lobby id.
unsigned long long ParseConnectLobby(const std::wstring& commandLine);

// What Kindred needs from modengine.ini (keys matched in any section, case-insensitive).
struct ModEngine {
    std::wstring overrideDir;   // relative to the Game folder unless absolute; empty = none
    bool blockNetwork = false;  // blockNetworkAccess=1: Steam lobbies can't work
    bool looseParams = false;   // loadLooseParams=1: part of the content fingerprint
};
ModEngine ParseModEngine(const std::string& iniText);

}  // namespace kindred::rules
