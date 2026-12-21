// Byte-signature (AOB) matching and PE section lookup for a loaded module.
//
// Every read goes through guard:: (verified-readable ranges, fault-contained copies), so scanning a range
// that is partly unmapped or changes under us is safe. Nothing here scans on its own: callers (game::Resolve)
// scan only when a symbol is first requested and its expected address didn't verify.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kindred::sigscan {

struct Range {
    uintptr_t begin = 0;
    uintptr_t end = 0;  // exclusive
    size_t Size() const { return end > begin ? static_cast<size_t>(end - begin) : 0; }
    bool Contains(uintptr_t a, size_t n = 1) const { return a >= begin && n <= Size() && a - begin <= Size() - n; }
};

// "48 8B ?? 05" / "48 8b ? 05": hex bytes, "?" or "??" = any byte, separated by whitespace.
class Pattern {
public:
    Pattern() = default;
    // False (and the pattern empty) on malformed input, an empty pattern, a pattern of only wildcards,
    // or more than kMaxBytes bytes.
    bool Parse(const char* aob);
    size_t Size() const { return bytes_.size(); }
    bool Empty() const { return bytes_.empty(); }
    // Matches against `Size()` bytes the caller has already made safe to read.
    bool MatchRaw(const uint8_t* data) const;

    static constexpr size_t kMaxBytes = 256;

private:
    friend size_t Scan(const Range&, const Pattern&, uintptr_t*, size_t, size_t);
    std::vector<uint8_t> bytes_;
    std::vector<uint8_t> mask_;  // 1 = must match, 0 = wildcard
    size_t anchor_ = 0;          // index of the first non-wildcard byte
};

// True if the bytes at `address` match (reads via guard::; false if unreadable).
bool MatchAt(uintptr_t address, const Pattern& pattern);

// Counts matches of `pattern` inside `range`, stopping once `limit` matches were found (so callers that
// need uniqueness pass limit = 2 and check for 1). The first `maxOut` match addresses go to `out`.
// Unreadable parts of the range are skipped.
size_t Scan(const Range& range, const Pattern& pattern, uintptr_t* out, size_t maxOut, size_t limit = 2);

// --- PE helpers (all reads guarded). `moduleBase` is an HMODULE as an integer.

uintptr_t MainModule();  // GetModuleHandle(nullptr)

struct Section {
    char name[9] = {};  // NUL-terminated
    Range range;        // [base+VirtualAddress, +max(VirtualSize, SizeOfRawData))
    uint32_t characteristics = 0;
    bool Executable() const;
    bool Writable() const;
    bool Readable() const;
};

// The whole image: [base, base + SizeOfImage).
bool ImageRange(uintptr_t moduleBase, Range& out);
uint32_t TimeDateStamp(uintptr_t moduleBase);  // 0 if the headers can't be read
uint32_t SizeOfImage(uintptr_t moduleBase);    // 0 if the headers can't be read
bool FindSection(uintptr_t moduleBase, const char* name, Section& out);
bool SectionOf(uintptr_t moduleBase, uintptr_t address, Section& out);
// ".text" if present, otherwise the first executable section.
bool CodeRange(uintptr_t moduleBase, Range& out);

}  // namespace kindred::sigscan
