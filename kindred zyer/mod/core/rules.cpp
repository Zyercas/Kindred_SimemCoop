#include "core/rules.h"

namespace kindred::rules {

namespace {

template <typename S>
S Lower(S s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<typename S::value_type>(c - 'A' + 'a');
    return s;
}

}  // namespace

bool RewriteSavePath(const std::wstring& in, const std::wstring& fromExt, const std::wstring& toExt,
                     std::wstring& out) {
    if (in.empty() || fromExt.empty() || toExt.empty()) return false;
    // Defense in depth: never map onto a vanilla (.sl2) or Seamless Co-op (.co2) save, whatever the caller says.
    {
        const std::wstring to = Lower(toExt);
        if (to == L".sl2" || to == L"sl2" || to == L".co2" || to == L"co2") return false;
    }

    size_t nameStart = in.find_last_of(L"\\/");
    nameStart = (nameStart == std::wstring::npos) ? 0 : nameStart + 1;

    const std::wstring name = Lower(in.substr(nameStart));
    const std::wstring ext = Lower(fromExt);

    size_t pos = name.rfind(ext);
    while (pos != std::wstring::npos) {
        const size_t end = pos + ext.size();
        // Must be a whole extension: followed by end of name or another extension (".bak", ".tmp").
        if (pos > 0 && (end == name.size() || name[end] == L'.')) {
            out = in.substr(0, nameStart + pos) + toExt + in.substr(nameStart + end);
            return true;
        }
        if (pos == 0) break;
        pos = name.rfind(ext, pos - 1);
    }
    return false;
}

bool HostIsUnder(const std::string& host, const std::string& domain) {
    std::string h = Lower(host);
    while (!h.empty() && h.back() == '.') h.pop_back();
    const std::string d = Lower(domain);
    if (h.empty() || d.empty()) return false;
    if (h == d) return true;
    return h.size() > d.size() && h[h.size() - d.size() - 1] == '.' &&
           h.compare(h.size() - d.size(), d.size(), d) == 0;
}

}  // namespace kindred::rules
