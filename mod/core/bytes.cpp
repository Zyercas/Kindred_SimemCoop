#include "core/bytes.h"

#include <cstring>

namespace kindred::core {

// --- ByteWriter ---

void ByteWriter::U8(uint8_t v) { buf_.push_back(v); }

void ByteWriter::U16(uint16_t v) {
    U8(static_cast<uint8_t>(v));
    U8(static_cast<uint8_t>(v >> 8));
}

void ByteWriter::U32(uint32_t v) {
    for (int i = 0; i < 4; ++i) U8(static_cast<uint8_t>(v >> (8 * i)));
}

void ByteWriter::U64(uint64_t v) {
    for (int i = 0; i < 8; ++i) U8(static_cast<uint8_t>(v >> (8 * i)));
}

void ByteWriter::Bytes(const uint8_t* data, size_t size) {
    if (size == 0) return;
    if (!data) { failed_ = true; return; }
    buf_.insert(buf_.end(), data, data + size);
}

void ByteWriter::String(const std::string& s, size_t maxLen) {
    if (maxLen > 255) maxLen = 255;
    if (s.size() > maxLen) { failed_ = true; return; }
    U8(static_cast<uint8_t>(s.size()));
    Bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

void ByteWriter::Blob(const std::vector<uint8_t>& b, size_t maxLen) {
    if (maxLen > 65535) maxLen = 65535;
    if (b.size() > maxLen) { failed_ = true; return; }
    U16(static_cast<uint16_t>(b.size()));
    Bytes(b.data(), b.size());
}

void ByteWriter::PatchU16(size_t offset, uint16_t v) {
    if (offset > buf_.size() || buf_.size() - offset < 2) { failed_ = true; return; }
    buf_[offset] = static_cast<uint8_t>(v);
    buf_[offset + 1] = static_cast<uint8_t>(v >> 8);
}

// --- ByteReader ---

const uint8_t* ByteReader::Take(size_t n) {
    if (failed_ || n > size_ - pos_) {
        failed_ = true;
        return nullptr;
    }
    const uint8_t* p = data_ + pos_;
    pos_ += n;
    return p;
}

uint8_t ByteReader::U8() {
    const uint8_t* p = Take(1);
    return p ? p[0] : 0;
}

uint16_t ByteReader::U16() {
    const uint8_t* p = Take(2);
    return p ? static_cast<uint16_t>(p[0] | (p[1] << 8)) : 0;
}

uint32_t ByteReader::U32() {
    const uint8_t* p = Take(4);
    if (!p) return 0;
    uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

uint64_t ByteReader::U64() {
    const uint8_t* p = Take(8);
    if (!p) return 0;
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

bool ByteReader::Bytes(uint8_t* out, size_t size) {
    const uint8_t* p = Take(size);
    if (!p) {
        if (out && size) std::memset(out, 0, size);
        return false;
    }
    if (size) std::memcpy(out, p, size);
    return true;
}

std::string ByteReader::String(size_t maxLen) {
    const size_t n = U8();
    if (n > maxLen) { failed_ = true; return {}; }
    const uint8_t* p = Take(n);
    return p ? std::string(reinterpret_cast<const char*>(p), n) : std::string();
}

std::vector<uint8_t> ByteReader::Blob(size_t maxLen) {
    const size_t n = U16();
    if (n > maxLen) { failed_ = true; return {}; }
    const uint8_t* p = Take(n);
    return p ? std::vector<uint8_t>(p, p + n) : std::vector<uint8_t>();
}

bool ByteReader::expectEnd() {
    if (!failed_ && pos_ != size_) failed_ = true;
    return ok();
}

// --- Hex ---

std::string HexEncode(const uint8_t* data, size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    if (!data) return s;
    s.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        s.push_back(digits[data[i] >> 4]);
        s.push_back(digits[data[i] & 15]);
    }
    return s;
}

namespace {

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

bool HexDecode(const std::string& hex, std::vector<uint8_t>& out) {
    out.clear();
    if (hex.size() % 2) return false;
    std::vector<uint8_t> bytes;
    bytes.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int hi = HexValue(hex[i]), lo = HexValue(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    out = std::move(bytes);
    return true;
}

// --- CRC-32 ---

uint32_t Crc32(const uint8_t* data, size_t size) {
    // Bitwise, no table: frames are at most ~1 KB, and this keeps the core free of static state.
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; data && i < size; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

// --- UTF-8 ---

namespace {

// Length of the valid UTF-8 sequence at s[i] (1..4), or 0 if it is invalid, truncated or a NUL.
size_t Utf8SeqLen(const std::string& s, size_t i) {
    const size_t n = s.size();
    const uint8_t c = static_cast<uint8_t>(s[i]);
    if (c == 0) return 0;
    if (c < 0x80) return 1;
    size_t len;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1Fu; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0Fu; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07u; }
    else return 0;  // continuation byte, overlong 2-byte lead (C0/C1) or > U+10FFFF lead
    if (n - i < len) return 0;
    for (size_t k = 1; k < len; ++k) {
        const uint8_t cc = static_cast<uint8_t>(s[i + k]);
        if ((cc & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (cc & 0x3Fu);
    }
    if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;
    if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
    return len;
}

}  // namespace

bool IsValidUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const size_t len = Utf8SeqLen(s, i);
        if (!len) return false;
        i += len;
    }
    return true;
}

std::string TruncateUtf8(const std::string& s, size_t maxBytes) {
    size_t end = 0;
    while (end < s.size()) {
        const size_t len = Utf8SeqLen(s, end);
        if (!len || end + len > maxBytes) break;
        end += len;
    }
    return s.substr(0, end);
}

}  // namespace kindred::core
