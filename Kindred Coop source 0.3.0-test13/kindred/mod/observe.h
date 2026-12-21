// Passive logging for the next reverse-engineering steps (send-home rules, world progress, changing areas):
// the game's send-home and phantom-return functions, event flag changes, and a "world:" line when the map,
// the player's phantom id or the loading state changes. Addresses are public RE for 1.03, unverified in game.
#pragma once
#include <cstdint>

namespace kindred::observe {

bool Install();             // hooks (not fatal if one fails)
void Tick(uint64_t nowMs);  // game thread: writes what the hooks recorded, checks the world line

}  // namespace kindred::observe
