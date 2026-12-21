// Pure world helpers: map id encoding and the event flag index/mask math. Runs on any OS.
#include <cstring>

#include "check.h"
#include "game/world.h"

using namespace kindred::game::worldmath;

TEST(world_map_id) {
    CHECK_EQ(MapId(10, 4, 0, 0), 0x0A040000u);
    CHECK(std::strcmp(FormatMapId(0x0A040000u).text, "m10_04_00_00") == 0);
    CHECK(std::strcmp(FormatMapId(MapId(40, 3, 1, 2)).text, "m40_03_01_02") == 0);
    CHECK(std::strcmp(FormatMapId(MapId(99, 99, 99, 99)).text, "m99_99_99_99") == 0);
    CHECK(std::strcmp(FormatMapId(0xFF000000u).text, "m99_00_00_00") == 0);  // clamped, never overflows
    CHECK(MapIdPlausible(0x0A040000u));
    CHECK(!MapIdPlausible(0) && !MapIdPlausible(kNoMap) && !MapIdPlausible(0x64000000u) && !MapIdPlausible(0x0A04FF00u));
    static_assert(MapId(10, 4, 0, 0) == 0x0A040000u, "constexpr");
}

TEST(world_event_flag_math) {
    CHECK_EQ(FlagCategory(1234567u), 123u);
    CHECK_EQ(FlagByteIndex(1234567u), 4567u >> 3);
    CHECK_EQ(FlagMask(1234567u), 1u << (7 - (4567 & 7)));
    CHECK_EQ(FlagMask(1234567u), 1u);
    CHECK_EQ(FlagMask(1230000u), 0x80u);
    CHECK_EQ(FlagMask(1230001u), 0x40u);
    CHECK_EQ(FlagMask(1230007u), 0x01u);
    CHECK_EQ(FlagMask(1230008u), 0x80u);
    CHECK_EQ(FlagByteIndex(1230008u), 1u);
    CHECK_EQ(FlagCategory(0u), 0u);
    CHECK_EQ(FlagCategory(9999u), 0u);
    CHECK_EQ(FlagCategory(10000u), 1u);
    CHECK_EQ(FlagBucket(123u), (123u * 0x89u) % 31u);
    for (uint32_t c = 0; c < 2000; ++c) CHECK(FlagBucket(c) < kFlagBucketCount);
    CHECK(FlagByteIndex(1239999u) == 1249u);  // last byte of a category
}
