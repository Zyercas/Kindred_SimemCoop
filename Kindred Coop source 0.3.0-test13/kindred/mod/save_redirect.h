// Keeps co-op progress in its own save file so the vanilla .sl2 is never read or written while modded.
#pragma once
#include <string>

namespace kindred::save {

inline constexpr wchar_t kVanillaExt[] = L".sl2";

// coopExt: e.g. L".kc2" ([save] extension). Returns false if any hook failed; the caller then closes the game.
bool Install(const std::wstring& coopExt);

}  // namespace kindred::save
