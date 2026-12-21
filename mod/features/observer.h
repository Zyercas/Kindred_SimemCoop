// Passive observer: produces the evidence the next in-game test needs (who ends sessions and why, which event
// flags change, what the world state looks like) without changing anything. Hooks only log and call the original
// with the arguments they got; the tick only reads through game/world.h. Enabled by [debug] observers.
#pragma once
#include <memory>

#include "core/config.h"
#include "features/feature.h"

namespace kindred::features {

inline constexpr char kObserverName[] = "observer";

std::unique_ptr<Feature> MakeObserver(const core::Config& config);

}  // namespace kindred::features
