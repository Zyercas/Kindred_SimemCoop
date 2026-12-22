#include <cstdio>
#include <random>

#include "progress.h"

using namespace kindred::progress;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

static void TestFormat() {
    const uint8_t digits[] = "123456789";
    CHECK(Crc32(digits, 9) == 0xcbf43926u);
    CHECK(Crc32(nullptr, 0) == 0);
    const Record r{0x04030201, 0x08070605, Kind::Boss, 0x0c0b0a09,
                   0x100f0e0d, 0x14131211, 0x18171615};
    const std::vector<uint8_t> golden{
        0x4b, 0x50, 1, 2, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
        13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 0, 0, 0, 0,
        0xb3, 0xcc, 0xa0, 0x04};
    CHECK(Encode(r) == golden);
    const Log log = Decode(golden.data(), golden.size());
    CHECK(log.records.size() == 1 && Encode(log.records[0]) == golden);
    CHECK(log.validBytes == 36 && !log.torn && !log.corrupt);

    for (size_t bit = 0; bit < golden.size() * 8; ++bit) {
        auto bytes = golden;
        bytes[bit / 8] ^= 1u << (bit % 8);
        const Log bad = Decode(bytes.data(), bytes.size());
        CHECK(bad.records.empty() && bad.validBytes == 0 && bad.torn && !bad.corrupt);
    }

    // Invalid fields must fail even with a matching CRC.
    for (int pos : {0, 1, 2, 3, 4, 24, 31}) {
        auto bytes = Encode({1, 0, Kind::Flag, 0, 0, 0, 1});
        bytes[pos] ^= 1;
        const uint32_t crc = Crc32(bytes.data(), 32);
        for (int i = 0; i < 4; ++i)
            bytes[32 + i] = static_cast<uint8_t>(crc >> (8 * i));
        CHECK(Decode(bytes.data(), bytes.size()).torn);
    }
    const auto unknown = Encode({1, 0, static_cast<Kind>(5), 0, 0, 0, 1});
    CHECK(Decode(unknown.data(), unknown.size()).torn);
}

static void TestRecovery() {
    const Log empty = Decode(nullptr, 0);
    CHECK(empty.records.empty() && !empty.validBytes && !empty.torn && !empty.corrupt);
    std::vector<uint8_t> bytes;
    for (uint32_t i = 0; i < 3; ++i) {
        const auto record = Encode({1, i, static_cast<Kind>(2 + i), 4, 5, 6, 7});
        bytes.insert(bytes.end(), record.begin(), record.end());
    }
    CHECK(bytes.size() == 108);
    if (bytes.size() != 108)
        return;
    for (size_t n = 0; n <= 108; ++n) {
        const Log log = Decode(bytes.data(), n);
        CHECK(log.records.size() == n / 36);
        CHECK(log.validBytes == n - n % 36);
        CHECK(log.torn == (n % 36 != 0));
        CHECK(!log.corrupt);
        for (size_t i = 0; i < log.records.size(); ++i)
            CHECK(log.records[i].index == i && log.records[i].kind == static_cast<Kind>(2 + i));
    }
    bytes[36 + 16] ^= 1;
    for (size_t n : {72, 73, 108}) {
        const Log log = Decode(bytes.data(), n);
        CHECK(log.records.size() == 1 && log.records[0].index == 0);
        CHECK(log.validBytes == 36 && log.torn == (n == 72) && log.corrupt == (n > 72));
    }
}

static void TestPending() {
    const std::vector<Record> records{
        {1, 0, Kind::Boss, 1, 2, 1, 8},
        {1, 0, Kind::Boss, 1, 2, 1, 7},
        {1, 0, Kind::Object, 1, 9, 1, 7},
        {2, 1, Kind::Boss, 1, 2, 1, 7},
        {2, 0, Kind::Bonfire, 1, 2, 1, 7},
        {2, 2, Kind::Boss, 2, 2, 1, 7},
        {2, 3, Kind::Boss, 1, 3, 1, 7},
        {2, 4, Kind::Boss, 1, 2, 0, 7}};
    const auto pending = Pending(records, 7);
    CHECK(pending.size() == 5);
    const size_t expected[] = {1, 4, 5, 6, 7};
    for (size_t i = 0; i < 5 && i < pending.size(); ++i)
        CHECK(Encode(pending[i]) == Encode(records[expected[i]]));
    CHECK(Pending({{1, 0, Kind::Boss, 1, 2, 1, 7}, {1, 0, Kind::Flag, 1, 9, 1, 7}, {1, 1, Kind::Flag, 1, 9, 1, 7}}, 7).size() == 2);
    CHECK(Pending(records, 8).size() == 1);
    CHECK(Pending(records, 9).empty());
}

static void TestCharacter() {
    const uint32_t key = CharacterKey("Ash", 2, 3);
    CHECK(key != 0 && CharacterKey("", 0, 0) != 0);
    CHECK(key == CharacterKey("Ash", 2, 3));
    CHECK(key != CharacterKey("Ashe", 2, 3));
    CHECK(key != CharacterKey("Ash", 1, 3));
    CHECK(key != CharacterKey("Ash", 2, 4));
}

static void TestRandom() {
    std::mt19937 rng(12345);
    uint8_t bytes[256];
    for (int trial = 0; trial < 100000; ++trial) {
        const size_t n = rng() % (sizeof bytes + 1);
        for (size_t i = 0; i < n; ++i)
            bytes[i] = static_cast<uint8_t>(rng());
        const Log log = Decode(bytes, n);
        CHECK(log.validBytes <= n && log.validBytes == log.records.size() * kRecordBytes);
        CHECK(!(log.torn && log.corrupt));
    }
}

int main() {
    TestFormat();
    TestRecovery();
    TestPending();
    TestCharacter();
    TestRandom();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
