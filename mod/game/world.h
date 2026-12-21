// Read-only, typed, fault-contained views of the game's world state (DarkSoulsII.exe 1.03).
//
// Everything here comes from public RE (docs/re-map.md "Public RE") and is NOT yet verified on this build:
// each accessor reads only through guard::, plausibility-checks what it got, and returns std::nullopt for
// anything unexpected. Nothing here writes game memory or calls game code. Game thread only (by convention:
// the data is the game's, and it changes under the game thread).
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>

namespace kindred::game {

// ---- Pure helpers (header-only, constexpr, unit-tested in tests/test_world.cpp) ----------------------------
namespace worldmath {

// Map id as the game stores it: (AA<<24)|(BB<<16)|(CC<<8)|DD for "mAA_BB_CC_DD" (public RE, "I" = inferred).
constexpr uint32_t kNoMap = 0xFFFFFFFFu;
constexpr uint32_t MapId(unsigned aa, unsigned bb, unsigned cc, unsigned dd) {
    return ((aa & 0xFFu) << 24) | ((bb & 0xFFu) << 16) | ((cc & 0xFFu) << 8) | (dd & 0xFFu);
}
// Plausible = every component is a two-digit decimal (0..99). Rejects 0 (not a map), kNoMap and garbage.
constexpr bool MapIdPlausible(uint32_t id) {
    if (id == 0 || id == kNoMap) return false;
    return (id >> 24) <= 99 && ((id >> 16) & 0xFF) <= 99 && ((id >> 8) & 0xFF) <= 99 && (id & 0xFF) <= 99;
}

struct MapName {
    char text[16] = {};  // "m10_04_00_00" + NUL
};
// "m10_04_00_00". Components above 99 are clamped to "99" (use MapIdPlausible first).
constexpr MapName FormatMapId(uint32_t id) {
    MapName n;
    const unsigned parts[4] = {id >> 24, (id >> 16) & 0xFF, (id >> 8) & 0xFF, id & 0xFF};
    size_t o = 0;
    n.text[o++] = 'm';
    for (int i = 0; i < 4; ++i) {
        const unsigned v = parts[i] > 99 ? 99 : parts[i];
        n.text[o++] = static_cast<char>('0' + v / 10);
        n.text[o++] = static_cast<char>('0' + v % 10);
        if (i < 3) n.text[o++] = '_';
    }
    n.text[o] = '\0';
    return n;
}

// Event flag storage (version independent data walk): category = id / 10000, hash bucket =
// (category * 0x89) % 31, then within the category's bit array: byte = (id % 10000) >> 3,
// mask = 1 << (7 - ((id % 10000) & 7)).
constexpr uint32_t kFlagCategorySize = 10000;
constexpr uint32_t kFlagBucketCount = 31;
constexpr uint32_t FlagCategory(uint32_t id) { return id / kFlagCategorySize; }
constexpr uint32_t FlagBucket(uint32_t category) { return (category * 0x89u) % kFlagBucketCount; }
constexpr uint32_t FlagByteIndex(uint32_t id) { return (id % kFlagCategorySize) >> 3; }
constexpr uint8_t FlagMask(uint32_t id) { return static_cast<uint8_t>(1u << (7 - ((id % kFlagCategorySize) & 7))); }

}  // namespace worldmath

// ---- Game accessors (Windows / game process only) ----------------------------------------------------------
namespace world {

// GameManagerImp* (the value of the verified global Sym::GameManager), or nullptr.
void* GameManager();
// Net holder object (the value of the global Sym::NetHolder), or nullptr.
void* NetHolderObject();

// GMImp+0x24AC: 30 in game, 10 main menu. Plausible: 0..100.
std::optional<int> GameState();
// [[GMImp+0x80]+0x8]+0xBB4 (a flag, 0 or 1).
std::optional<bool> IsLoading();
// *(*(*(holder+0x20)+0x5B8)+0xC), plausible per worldmath::MapIdPlausible. nullopt while unavailable.
std::optional<uint32_t> CurrentMapId();
// [[GMImp+0xD0]+0xB0]+0x3C: 0 host, 1 white phantom, ... Plausible: 0..15.
std::optional<int> PlayerPhantomId();
// [holder+0x38]+0x8: 0 offline, 1 online, >1 in a multiplayer session. Plausible: 0..15.
std::optional<int> ConnectionType();
// Event flag `id` via the data walk on [[GMImp+0x70]+0x20]; nullopt if the manager, category or byte isn't there.
// (A category that has no node reads as nullopt, not false: the caller can't tell "unset" from "not loaded".)
std::optional<bool> ReadEventFlag(uint32_t id);

}  // namespace world
}  // namespace kindred::game
