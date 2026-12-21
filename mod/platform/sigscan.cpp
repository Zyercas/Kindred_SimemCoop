#include "platform/sigscan.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>

#include "platform/guard.h"

namespace kindred::sigscan {

namespace {

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Reads the NT headers of a loaded module.
bool NtHeaders(uintptr_t base, IMAGE_NT_HEADERS64& nt, uintptr_t& ntAddress) {
    if (!base) return false;
    IMAGE_DOS_HEADER dos;
    if (!guard::ReadBytes(reinterpret_cast<const void*>(base), &dos, sizeof(dos))) return false;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x10000) return false;
    ntAddress = base + static_cast<uintptr_t>(dos.e_lfanew);
    if (!guard::ReadBytes(reinterpret_cast<const void*>(ntAddress), &nt, sizeof(nt))) return false;
    return nt.Signature == IMAGE_NT_SIGNATURE && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
}

// Calls fn(Section) for each section; stops when fn returns true. Returns whether fn returned true.
template <typename Fn>
bool ForEachSection(uintptr_t base, Fn fn) {
    IMAGE_NT_HEADERS64 nt;
    uintptr_t ntAddress = 0;
    if (!NtHeaders(base, nt, ntAddress)) return false;
    const uintptr_t first = ntAddress + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    const unsigned count = std::min<unsigned>(nt.FileHeader.NumberOfSections, 96);
    for (unsigned i = 0; i < count; ++i) {
        IMAGE_SECTION_HEADER sh;
        if (!guard::ReadBytes(reinterpret_cast<const void*>(first + i * sizeof(sh)), &sh, sizeof(sh))) return false;
        Section s;
        memcpy(s.name, sh.Name, 8);
        s.name[8] = '\0';
        const uint32_t size = std::max<uint32_t>(sh.Misc.VirtualSize, sh.SizeOfRawData);
        if (sh.VirtualAddress >= nt.OptionalHeader.SizeOfImage) continue;
        const uint32_t clamped = std::min<uint32_t>(size, nt.OptionalHeader.SizeOfImage - sh.VirtualAddress);
        s.range.begin = base + sh.VirtualAddress;
        s.range.end = s.range.begin + clamped;
        s.characteristics = sh.Characteristics;
        if (fn(s)) return true;
    }
    return false;
}

}  // namespace

bool Pattern::Parse(const char* aob) {
    bytes_.clear();
    mask_.clear();
    anchor_ = 0;
    if (!aob) return false;
    try {
        const char* p = aob;
        while (*p) {
            if (IsSpace(*p)) { ++p; continue; }
            if (*p == '?') {
                ++p;
                if (*p == '?') ++p;
                if (*p && !IsSpace(*p)) { bytes_.clear(); mask_.clear(); return false; }
                bytes_.push_back(0);
                mask_.push_back(0);
            } else {
                const int hi = HexValue(p[0]);
                const int lo = hi >= 0 ? HexValue(p[1]) : -1;
                if (hi < 0 || lo < 0 || (p[2] && !IsSpace(p[2]))) { bytes_.clear(); mask_.clear(); return false; }
                bytes_.push_back(static_cast<uint8_t>(hi * 16 + lo));
                mask_.push_back(1);
                p += 2;
            }
            if (bytes_.size() > kMaxBytes) { bytes_.clear(); mask_.clear(); return false; }
        }
    } catch (...) {
        bytes_.clear();
        mask_.clear();
        return false;
    }
    const auto it = std::find(mask_.begin(), mask_.end(), uint8_t{1});
    if (it == mask_.end()) {  // empty or only wildcards: would match everywhere
        bytes_.clear();
        mask_.clear();
        return false;
    }
    anchor_ = static_cast<size_t>(it - mask_.begin());
    return true;
}

bool Pattern::MatchRaw(const uint8_t* data) const {
    if (!data || bytes_.empty()) return false;
    for (size_t i = 0; i < bytes_.size(); ++i)
        if (mask_[i] && data[i] != bytes_[i]) return false;
    return true;
}

bool MatchAt(uintptr_t address, const Pattern& pattern) {
    if (pattern.Empty() || !address) return false;
    uint8_t buf[Pattern::kMaxBytes];
    if (!guard::ReadBytes(reinterpret_cast<const void*>(address), buf, pattern.Size())) return false;
    return pattern.MatchRaw(buf);
}

size_t Scan(const Range& range, const Pattern& pattern, uintptr_t* out, size_t maxOut, size_t limit) {
    const size_t psize = pattern.Size();
    if (psize == 0 || range.Size() < psize || limit == 0) return 0;
    constexpr size_t kChunk = 64 * 1024;
    uint8_t* buf = new (std::nothrow) uint8_t[kChunk + Pattern::kMaxBytes];
    if (!buf) return 0;

    const uint8_t anchorByte = pattern.bytes_[pattern.anchor_];
    size_t found = 0;
    // Positions [pos, pos + kChunk) are tested in this iteration; the buffer holds psize-1 extra bytes.
    for (uintptr_t pos = range.begin; pos + psize <= range.end && found < limit;) {
        const size_t candidates = std::min<size_t>(kChunk, range.end - pos - psize + 1);
        const size_t len = candidates + psize - 1;
        if (guard::ReadBytes(reinterpret_cast<const void*>(pos), buf, len)) {
            // memchr on the first fixed byte, then a full compare.
            const uint8_t* const base = buf + pattern.anchor_;
            size_t i = 0;
            while (i < candidates && found < limit) {
                const void* hit = memchr(base + i, anchorByte, candidates - i);
                if (!hit) break;
                i = static_cast<size_t>(static_cast<const uint8_t*>(hit) - base);
                if (pattern.MatchRaw(buf + i)) {
                    if (out && found < maxOut) out[found] = pos + i;
                    ++found;
                }
                ++i;
            }
        }
        pos += candidates;
    }
    delete[] buf;
    return found;
}

uintptr_t MainModule() { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }

bool Section::Executable() const { return (characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE)) != 0; }
bool Section::Writable() const { return (characteristics & IMAGE_SCN_MEM_WRITE) != 0; }
bool Section::Readable() const { return (characteristics & IMAGE_SCN_MEM_READ) != 0; }

bool ImageRange(uintptr_t base, Range& out) {
    IMAGE_NT_HEADERS64 nt;
    uintptr_t ntAddress = 0;
    if (!NtHeaders(base, nt, ntAddress)) return false;
    out.begin = base;
    out.end = base + nt.OptionalHeader.SizeOfImage;
    return true;
}

uint32_t TimeDateStamp(uintptr_t base) {
    IMAGE_NT_HEADERS64 nt;
    uintptr_t ntAddress = 0;
    return NtHeaders(base, nt, ntAddress) ? nt.FileHeader.TimeDateStamp : 0;
}

uint32_t SizeOfImage(uintptr_t base) {
    IMAGE_NT_HEADERS64 nt;
    uintptr_t ntAddress = 0;
    return NtHeaders(base, nt, ntAddress) ? nt.OptionalHeader.SizeOfImage : 0;
}

bool FindSection(uintptr_t base, const char* name, Section& out) {
    if (!name) return false;
    return ForEachSection(base, [&](const Section& s) {
        if (strncmp(s.name, name, 8) != 0) return false;
        out = s;
        return true;
    });
}

bool SectionOf(uintptr_t base, uintptr_t address, Section& out) {
    return ForEachSection(base, [&](const Section& s) {
        if (!s.range.Contains(address)) return false;
        out = s;
        return true;
    });
}

bool CodeRange(uintptr_t base, Range& out) {
    Section s;
    if (FindSection(base, ".text", s) && s.Executable()) {
        out = s.range;
        return true;
    }
    return ForEachSection(base, [&](const Section& sec) {
        if (!sec.Executable()) return false;
        out = sec.range;
        return true;
    });
}

}  // namespace kindred::sigscan
