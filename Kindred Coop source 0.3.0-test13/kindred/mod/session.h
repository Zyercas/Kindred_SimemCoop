// Co-op sessions without FromSoftware's servers. Test stage: F9 hosts, F10 joins with the host's
// session info from kindred.ini, and the log records what the game and Steam did.
#pragma once
#include <string>

namespace kindred::session {

// Creates the hooks (config::Load first); returns false if the game build isn't supported or a hook failed (not fatal).
bool Install();

}  // namespace kindred::session
