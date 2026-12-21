// Pure logic with no Windows dependencies, so it can be unit-tested on any OS.
#pragma once
#include <string>

namespace kindred::rules {

// Rewrites a save path from one extension to another. Only the file-name part is touched.
//   C:\...\DS2SOFS0000.sl2      -> C:\...\DS2SOFS0000.kc2
//   C:\...\DS2SOFS0000.sl2.bak  -> C:\...\DS2SOFS0000.kc2.bak
// Returns true and fills `out` if the path was changed.
bool RewriteSavePath(const std::wstring& in, const std::wstring& fromExt, const std::wstring& toExt,
                     std::wstring& out);

// True if `host` is `domain` or a subdomain of it. Case-insensitive, ignores a trailing dot.
bool HostIsUnder(const std::string& host, const std::string& domain);

}  // namespace kindred::rules
