// Co-op sessions without FromSoftware's servers. Test stage: F9 hosts, F10 joins with the host's
// session info from kindred.ini, and the log records what the game and Steam did.
// Non-critical feature: if it can't be set up (wrong build, a symbol fails verification), the game runs without it.
#pragma once
#include <memory>
#include <string>

#include "features/feature.h"

namespace kindred::session {

// modDir = Game\kindred (kindred.ini lives there).
std::unique_ptr<features::Feature> MakeSession(const std::wstring& modDir);

}  // namespace kindred::session
