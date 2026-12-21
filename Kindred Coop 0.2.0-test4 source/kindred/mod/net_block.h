// Stops the modded game from reaching FromSoftware's official servers by failing their DNS lookups.
// Steam itself (needed for co-op) is not affected.
#pragma once

namespace kindred::net {

// Returns false if any hook failed; the caller then closes the game.
bool Install();

}  // namespace kindred::net
