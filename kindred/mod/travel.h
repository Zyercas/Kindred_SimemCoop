// No loading screens during a co-op session: bonfire travel, homeward items and the like are refused with a message.
#pragma once

namespace kindred::travel {

bool Install();  // false if a hook failed: no co-op without this
bool Pending();  // this player chose to travel and the load hasn't finished: a guest must not be let in now

}  // namespace kindred::travel
