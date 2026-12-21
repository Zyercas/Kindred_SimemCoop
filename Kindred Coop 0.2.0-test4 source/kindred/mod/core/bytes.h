// Little-endian byte serialization for Kindred's wire formats, plus the small helpers every decoder needs
// (hex, CRC-32, UTF-8 checks). The reader never trusts its input: any overrun sets a sticky failure flag and
// returns zeros, so a decoder can read a whole message and check ok() once at the end.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace kindred::core {

class ByteWriter {
public:
    void U8(uint8_t v);
    void U16(uint16_t v);
    void U32(uint32_t v);
    void U64(uint64_t v);
    void I32(int32_t v) { U32(static_cast<uint32_t>(v)); }
    void Bytes(const uint8_t* data, size_t size);
    template <size_t N>
    void Fixed(const std::array<uint8_t, N>& a) { Bytes(a.data(), N); }

    // u8 length + bytes. maxLen is capped at 255. Too long: nothing is written and the writer fails.
    void String(const std::string& s, size_t maxLen);
    // u16 length + bytes. maxLen is capped at 65535. Too long: nothing is written and the writer fails.
    void Blob(const std::vector<uint8_t>& b, size_t maxLen);

    // Overwrites 2 bytes already written (used to fill in a length once it is known).
    void PatchU16(size_t offset, uint16_t v);

    void Fail() { failed_ = true; }
    bool ok() const { return !failed_; }
    size_t size() const { return buf_.size(); }
    const std::vector<uint8_t>& data() const { return buf_; }
    std::vector<uint8_t> Take() { return std::move(buf_); }

private:
    std::vector<uint8_t> buf_;
    bool failed_ = false;
};

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size) : data_(data), size_(data ? size : 0) {}
    explicit ByteReader(const std::vector<uint8_t>& v) : ByteReader(v.data(), v.size()) {}

    uint8_t U8();
    uint16_t U16();
    uint32_t U32();
    uint64_t U64();
    int32_t I32() { return static_cast<int32_t>(U32()); }
    bool Bytes(uint8_t* out, size_t size);  // zero-fills `out` on failure
    template <size_t N>
    std::array<uint8_t, N> Fixed() {
        std::array<uint8_t, N> a{};
        Bytes(a.data(), N);
        return a;
    }
    // Counterparts of ByteWriter::String / Blob. A declared length above maxLen fails the reader.
    std::string String(size_t maxLen);
    std::vector<uint8_t> Blob(size_t maxLen);

    void Fail() { failed_ = true; }
    bool ok() const { return !failed_; }
    size_t remaining() const { return failed_ ? 0 : size_ - pos_; }
    size_t position() const { return pos_; }
    // Fails the reader if any bytes are left. Returns ok().
    bool expectEnd();

private:
    const uint8_t* Take(size_t n);  // nullptr (and failed) if fewer than n bytes are left

    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
    bool failed_ = false;
};

// Lowercase hex.
std::string HexEncode(const uint8_t* data, size_t size);
inline std::string HexEncode(const std::vector<uint8_t>& v) { return HexEncode(v.data(), v.size()); }
// Accepts upper and lower case. Rejects odd length and non-hex characters (out is cleared then).
bool HexDecode(const std::string& hex, std::vector<uint8_t>& out);

// CRC-32/ISO-HDLC (zlib, PNG): reflected 0xEDB88320, init and xorout 0xFFFFFFFF. "123456789" -> 0xCBF43926.
uint32_t Crc32(const uint8_t* data, size_t size);

// Strict UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF, and no NUL bytes.
bool IsValidUtf8(const std::string& s);
// Longest prefix of `s` that is at most maxBytes long and doesn't split a UTF-8 sequence.
// (Invalid input is cut at its first invalid byte.)
std::string TruncateUtf8(const std::string& s, size_t maxBytes);

}  // namespace kindred::core
