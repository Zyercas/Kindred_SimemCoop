// World rules: the area events' multiplayer checks (fog walls, lock-in, boss rooms) and the guest's visitor checks.
#pragma once

namespace kindred::events {

// Hooks the multiplayer event checks and the game's answers behind them. Returns false if any hook failed.
bool Install();

// From the pump: logs each call site whose visitor check answered yes (once).
void Tick();

// Guest: true once after this game rested at a bonfire during a session (the host must be told).
bool TakeRestNotice();

// The session is over: forget a rest that was not passed on or not carried out yet.
void SessionOver();

// Host: a guest rested. The rest's world reset runs after the game's event update once this world is settled.
void WorldResetFromGuest();

}  // namespace kindred::events
