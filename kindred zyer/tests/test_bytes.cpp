// ByteWriter/ByteReader, hex, CRC-32 and UTF-8 helpers.
#include <string>
#include <vector>

#include "check.h"
#include "core/bytes.h"

using namespace kindred::core;

TEST(BytesRoundTrip) {
    ByteWriter w;
    w.U8(0xAB);
    w.U16(0x1234);
    w.U32(0xDEADBEEF);
    w.U64(0x0102030405060708ull);
    w.I32(-2);
    w.String("hi", 10);
    w.Blob(std::vector<uint8_t>{1, 2, 3}, 10);
    std::array<uint8_t, 4> fixed = {9, 8, 7, 6};
    w.Fixed(fixed);
    CHECK(w.ok());
    const std::vector<uint8_t>& d = w.data();
    CHECK_EQ(d[1], uint8_t(0x34));  // little-endian
    CHECK_EQ(d[2], uint8_t(0x12));

    ByteReader r(d);
    CHECK_EQ(r.U8(), uint8_t(0xAB));
    CHECK_EQ(r.U16(), uint16_t(0x1234));
    CHECK_EQ(r.U32(), 0xDEADBEEFu);
    CHECK_EQ(r.U64(), 0x0102030405060708ull);
    CHECK_EQ(r.I32(), -2);
    CHECK_EQ(r.String(10), std::string("hi"));
    CHECK(r.Blob(10) == (std::vector<uint8_t>{1, 2, 3}));
    CHECK(r.Fixed<4>() == fixed);
    CHECK(r.ok());
    CHECK_EQ(r.remaining(), size_t(0));
    CHECK(r.expectEnd());
}

TEST(BytesReaderOverrunIsSticky) {
    const uint8_t d[3] = {1, 2, 3};
    ByteReader r(d, sizeof(d));
    CHECK_EQ(r.U16(), uint16_t(0x0201));
    CHECK_EQ(r.U32(), 0u);  // overrun: zero, failed
    CHECK(!r.ok());
    CHECK_EQ(r.U8(), uint8_t(0));  // stays failed even though a byte is left
    CHECK_EQ(r.remaining(), size_t(0));
    uint8_t out[2] = {7, 7};
    CHECK(!r.Bytes(out, 2));
    CHECK_EQ(out[0], uint8_t(0));

    ByteReader e(nullptr, 5);  // null data is an empty buffer
    CHECK_EQ(e.U8(), uint8_t(0));
    CHECK(!e.ok());

    ByteReader z(d, sizeof(d));
    z.U8();
    CHECK(!z.expectEnd());  // trailing bytes
    CHECK(!z.ok());
}

TEST(BytesStringLimits) {
    ByteWriter w;
    w.String("abcdef", 5);  // too long: nothing written
    CHECK(!w.ok());
    CHECK_EQ(w.size(), size_t(0));

    ByteWriter w2;
    w2.String(std::string(300, 'x'), 1000);  // capped at 255
    CHECK(!w2.ok());

    ByteWriter w3;
    w3.String("abcdef", 10);
    ByteReader r(w3.data());
    CHECK_EQ(r.String(5), std::string());  // declared 6 > 5
    CHECK(!r.ok());

    const uint8_t lying[2] = {10, 'a'};  // declares 10 bytes, has 1
    ByteReader r2(lying, sizeof(lying));
    r2.String(64);
    CHECK(!r2.ok());

    ByteWriter w4;
    w4.Blob(std::vector<uint8_t>(20), 10);
    CHECK(!w4.ok());
    const uint8_t blob[3] = {0xFF, 0xFF, 0};  // declares 65535
    ByteReader r3(blob, sizeof(blob));
    CHECK(r3.Blob(512).empty());
    CHECK(!r3.ok());
}

TEST(BytesPatch) {
    ByteWriter w;
    w.U16(0);
    w.U8(5);
    w.PatchU16(0, 0xBEEF);
    CHECK(w.ok());
    CHECK_EQ(w.data()[0], uint8_t(0xEF));
    w.PatchU16(2, 1);  // only one byte there
    CHECK(!w.ok());
}

TEST(BytesHex) {
    const uint8_t d[4] = {0x00, 0x7F, 0xAB, 0xFF};
    CHECK_EQ(HexEncode(d, 4), std::string("007fabff"));
    std::vector<uint8_t> out;
    CHECK(HexDecode("007FabfF", out));
    CHECK(out == (std::vector<uint8_t>{0x00, 0x7F, 0xAB, 0xFF}));
    CHECK(HexDecode("", out));
    CHECK(out.empty());
    out = {1};
    CHECK(!HexDecode("abc", out));  // odd
    CHECK(out.empty());
    CHECK(!HexDecode("zz", out));
    CHECK(!HexDecode("0g", out));
    CHECK(!HexDecode(" 0", out));
}

TEST(BytesCrc32) {
    const std::string v = "123456789";
    CHECK_EQ(Crc32(reinterpret_cast<const uint8_t*>(v.data()), v.size()), 0xCBF43926u);
    CHECK_EQ(Crc32(nullptr, 0), 0u);
    const std::string fox = "The quick brown fox jumps over the lazy dog";
    CHECK_EQ(Crc32(reinterpret_cast<const uint8_t*>(fox.data()), fox.size()), 0x414FA339u);
}

TEST(BytesUtf8) {
    CHECK(IsValidUtf8(""));
    CHECK(IsValidUtf8("Solaire"));
    CHECK(IsValidUtf8("\xC3\xA9t\xC3\xA9"));          // été
    CHECK(IsValidUtf8("\xE6\x97\xA5\xE6\x9C\xAC"));   // 日本
    CHECK(IsValidUtf8("\xF0\x9F\x94\xA5"));           // U+1F525
    CHECK(!IsValidUtf8(std::string("a\0b", 3)));      // NUL
    CHECK(!IsValidUtf8("\xC0\xAF"));                  // overlong '/'
    CHECK(!IsValidUtf8("\xE0\x80\xAF"));              // overlong 3-byte
    CHECK(!IsValidUtf8("\xED\xA0\x80"));              // surrogate
    CHECK(!IsValidUtf8("\xF4\x90\x80\x80"));          // > U+10FFFF
    CHECK(!IsValidUtf8("\x80"));                      // stray continuation
    CHECK(!IsValidUtf8("\xC3"));                      // truncated
    CHECK(!IsValidUtf8("\xFF"));

    CHECK_EQ(TruncateUtf8("abcdef", 3), std::string("abc"));
    CHECK_EQ(TruncateUtf8("\xC3\xA9\xC3\xA9", 3), std::string("\xC3\xA9"));  // doesn't split é
    CHECK_EQ(TruncateUtf8("ab\xFF" "cd", 10), std::string("ab"));            // stops at invalid byte
    CHECK_EQ(TruncateUtf8("abc", 10), std::string("abc"));
    CHECK(IsValidUtf8(TruncateUtf8("\xF0\x9F\x94\xA5\xF0\x9F\x94\xA5", 7)));
}
