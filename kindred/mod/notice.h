// Short messages to the player in a small click-through window over the game, on its own thread: no game code or
// game memory involved. It can't be seen in exclusive fullscreen; use borderless or windowed. (verify in game)
#pragma once
#include <string>

namespace kindred::notice {

void Show(const std::string& textUtf8);     // any thread; also logged. The newest message replaces the last one.
void Refused(const std::string& textUtf8);  // the same with the error beep

}  // namespace kindred::notice
