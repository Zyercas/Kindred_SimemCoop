// Keeps co-op progress in its own save file so the vanilla .sl2 is never read or written while modded.
// Critical feature: if it can't be installed the game is closed.
#pragma once
#include <memory>
#include <string>

#include "features/feature.h"

namespace kindred::save {

inline constexpr wchar_t kVanillaExt[] = L".sl2";
inline constexpr wchar_t kCoopExt[] = L".kc2";
inline constexpr char kFeatureName[] = "save_redirect";

// `coopExt` is the co-op save extension with its dot, e.g. L".kc2" (config [save] extension). Vanilla (.sl2)
// and Seamless (.co2) extensions are refused by the rewrite rule.
std::unique_ptr<features::Feature> MakeSaveRedirect(const std::wstring& coopExt);

}  // namespace kindred::save
