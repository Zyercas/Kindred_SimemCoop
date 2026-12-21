// Stops the modded game from reaching FromSoftware's official servers by failing their DNS lookups.
// Steam itself (needed for co-op) is not affected. Critical feature: if it can't be installed the game is closed.
// Compatible with Mod Engine's own network block, which hooks ws2_32!WSAStartup: Kindred never hooks that.
#pragma once
#include <memory>

#include "features/feature.h"

namespace kindred::net {

inline constexpr char kFeatureName[] = "net_block";

std::unique_ptr<features::Feature> MakeNetBlock();

}  // namespace kindred::net
