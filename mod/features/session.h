// Co-op sessions without FromSoftware's servers (docs/architecture.md "Sessions").
//
//   host key (F9):  the game creates its Steam lobby; Kindred publishes protocol, password tag, content fingerprint
//                   and the game's session info on it, and runs the Kindred handshake for every guest that enters.
//   join key (F10): Kindred lists lobbies with the same protocol + password tag, checks them without joining, feeds
//                   the first usable one to the game's guest factory, then runs the handshake with the lobby owner.
//   leave key (F11), Steam friend invites and "+connect_lobby <id>" are supported too.
//
// Decisions live in core/session_flow (pure, unit-tested); this feature is the glue to Steam (steam/) and the game
// (features/session_game). Non-critical: if anything can't be set up or a call faults, the feature switches off and
// the game runs without co-op.
#pragma once
#include <memory>
#include <string>

#include "core/config.h"
#include "features/feature.h"

namespace kindred::session {

inline constexpr char kFeatureName[] = "session";
// Sent in Hello (informational). Keep equal to kVersion in dllmain.cpp (checked there at compile time).
inline constexpr char kModVersion[] = "0.3.0-dev";

// modDir = Game\kindred. `config` = the parsed kindred.ini (copied).
std::unique_ptr<features::Feature> MakeSession(const std::wstring& modDir, const core::Config& config);

}  // namespace kindred::session
