// Seeker of Fire / Mod Engine compatibility: content fingerprint of the mod override folder (background thread,
// cached) and detection of conflicting mods (DS2 Seamless Co-op) loaded into the same process.
#pragma once
#include <memory>
#include <string>

#include "core/sha256.h"
#include "features/feature.h"

namespace kindred::features {

// gameDir = the Game folder (contains modengine.ini); modDir = Game\kindred (kindred.ini, fingerprint-cache.bin).
std::unique_ptr<Feature> MakeModCompat(const std::wstring& gameDir, const std::wstring& modDir);

// Thread-safe, never block.
bool ContentReady();                 // fingerprint finished (set on the game thread)
core::Digest ContentFingerprint();   // valid only if ContentReady(); all-zero otherwise
std::string ContentSummary();        // "N files, X MB, fp abcd1234 (override: dir)" or "not ready"
bool ConflictDetected(std::string* why = nullptr);  // conflicting mod in this process
bool NetworkBlockedByModEngine();    // modengine.ini blockNetworkAccess=1: sessions must tell the user to set it to 0
bool RequireSameContent();           // [compat] require_same_content from kindred.ini (default true)

}  // namespace kindred::features
