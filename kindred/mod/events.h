// World rules: the area events' multiplayer checks (fog walls, lock-in, boss rooms) and the guest's visitor checks.
#pragma once

namespace kindred::events {

// Hooks the multiplayer event checks and the game's answers behind them. Returns false if any hook failed.
bool Install();

// F11 (test only): solo rules on/off. On by default: area events see no session, so no black fog.
void ToggleSoloRules();

// From the pump: logs each call site whose visitor check answered yes (once).
void Tick();

// Guest: true once after this game rested at a bonfire during a session (the host must be told).
bool TakeRestNotice();

// Host, from the pump (game thread): the guest rested, so run the rest's world reset here. False if skipped.
bool WorldResetFromGuest();

}  // namespace kindred::events
