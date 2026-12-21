// Writes Game\kindred\crash-<date>-<time>.dmp if the game crashes, then lets the game's own handling continue.
#pragma once
#include <string>

namespace kindred::crash {

void Install(const std::wstring& modDir);
// The game or Steam may install their own filter later; call again once the game runs to stay in front (chained).
void Relink();

}  // namespace kindred::crash
