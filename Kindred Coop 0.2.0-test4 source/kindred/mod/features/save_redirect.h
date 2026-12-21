// Keeps co-op progress in its own save file so the vanilla .sl2 is never read or written while modded.
// Critical feature: if it can't be installed the game is closed.
#pragma once
#include <memory>

#include "features/feature.h"

namespace kindred::save {

inline constexpr wchar_t kVanillaExt[] = L".sl2";
inline constexpr wchar_t kCoopExt[] = L".kc2";
inline constexpr char kFeatureName[] = "save_redirect";

std::unique_ptr<features::Feature> MakeSaveRedirect();

}  // namespace kindred::save
