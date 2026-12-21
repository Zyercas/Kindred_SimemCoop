// The area events' multiplayer checks (fog walls, lock-in, boss rooms): logged, with one experiment switch.
#pragma once

namespace kindred::events {

// Hooks the six multiplayer event checks. Returns false if any hook failed.
bool Install();

// F11 experiment: the area events see no multiplayer session (IsMultiPlay answers "no").
void ToggleSoloRules();

}  // namespace kindred::events
