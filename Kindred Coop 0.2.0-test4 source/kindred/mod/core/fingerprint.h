// Content fingerprint: do two players run byte-identical mod content (e.g. Seeker of Fire)?
// Pure: no file IO. mod/features/mod_compat does the IO and feeds Entry lists in here.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/sha256.h"

namespace kindred::core {

struct Entry {
    std::string path;   // relative; Fingerprint() normalizes it
    uint64_t size = 0;
    Digest digest{};    // see SamplingRanges for what the digest covers
};

// Lower-case ASCII, '\' -> '/', collapses '//' and '.' segments, strips leading/trailing '/'. ".." is kept verbatim.
std::string NormalizePath(const std::string& path);

// Order-independent, platform-independent. SHA-256 over:
//   "kindred-content-v1\0" | u32 len + salt | u32 count | per entry sorted by (path,size,digest):
//   u32 len + normalized path | u64 size | digest        (all integers little-endian)
// `salt` carries content-relevant settings that are not files (see ModEngineFingerprintSalt). Empty list +
// empty salt is the valid "vanilla" fingerprint.
Digest Fingerprint(const std::vector<Entry>& entries, const std::string& salt = std::string());

struct DiffResult {
    size_t total = 0;                 // total number of differing paths
    std::vector<std::string> lines;   // first `maxLines`, sorted by path, user-facing
};
// What differs between `local` and `remote`. Lines: "missing on your side: p", "only on your side: p",
// "different: p (size A vs B)" / "different: p (contents)".
DiffResult Diff(const std::vector<Entry>& local, const std::vector<Entry>& remote, size_t maxLines = 5);

// ---- hashing policy ----
struct Range { uint64_t offset; uint64_t length; };
inline constexpr uint64_t kFullHashLimit = 8ull << 20;  // 8 MiB
// Files <= 8 MiB: hashed fully (one range; none for an empty file).
// Larger: first 1 MiB, last 1 MiB, and 6 samples of 256 KiB evenly spaced between them (8 ranges, ~3.5 MiB),
// in ascending offset order, non-overlapping. The per-file digest is SHA-256( u64 LE size | bytes of each range
// in order ), so the size is always covered.
// Tradeoff: SoF is ~1 GB; full hashing costs seconds to tens of seconds on HDDs on the first run. Sampling makes
// first runs fast (and cached after) and catches replaced/patched files because patches change size, headers,
// footers or large spans; a same-size edit confined to an unsampled gap in a >8 MiB file is NOT detected.
std::vector<Range> SamplingRanges(uint64_t size);

// ---- Mod Engine (modengine.ini) ----
struct ModEngineInfo {
    bool useOverride = true;               // useModOverrideDirectory (default true when absent)
    std::optional<std::string> overrideDir;  // normalized relative dir, or absolute path as written (see `absolute`)
    bool absolute = false;
    bool loadLooseParams = false;          // [files] loadLooseParams
    bool blockNetworkAccess = false;       // [online] blockNetworkAccess: breaks DS2 online/Steam, session layer must warn
    std::string reason;                    // why overrideDir is empty / notes
};
// Understands DS2 Mod Engine 1 (katalash): [files] useModOverrideDirectory, modOverrideDirectory="\SeekerOfFire",
// loadLooseParams; [online] blockNetworkAccess. Falls back to any key containing "override" and ("dir"), then any
// "directory" key under [files]. useModOverrideDirectory=0 => no override directory ("no override").
ModEngineInfo ParseModEngineIni(const std::string& text);

// Fingerprint salt from the content-relevant Mod Engine settings: normalized override directory NAME (not an
// absolute location) and loadLooseParams. blockNetworkAccess and chain DLL paths are local and excluded.
std::string ModEngineFingerprintSalt(const ModEngineInfo& info);

}  // namespace kindred::core
