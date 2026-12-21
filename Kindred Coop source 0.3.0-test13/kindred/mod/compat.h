// Mod Engine / Seeker of Fire compatibility: a fingerprint of the mod files (so both players can check they run the
// same content), Mod Engine's network block, and DS2 Seamless Co-op loaded in the same game.
#pragma once
#include <string>

namespace kindred::compat {

// Reads Game\modengine.ini and fingerprints its override folder on a background thread.
void Start(const std::wstring& gameDir);

bool Ready();               // fingerprint finished
std::string Fingerprint();  // 16 hex digits of the override folder's file names and sizes; "none" without one
bool NetworkBlocked();      // modengine.ini blockNetworkAccess=1: Steam lobbies can't work
std::string Conflict();     // "" or what conflicts (DS2 Seamless Co-op loaded in this game)

}  // namespace kindred::compat
