// Keeps co-op progress in its own save file so the vanilla .sl2 is never read or written while modded.
#pragma once

namespace kindred::save {

inline constexpr wchar_t kVanillaExt[] = L".sl2";
inline constexpr wchar_t kCoopExt[] = L".kc2";

// Returns false if any hook failed; the caller then closes the game.
bool Install();

}  // namespace kindred::save
