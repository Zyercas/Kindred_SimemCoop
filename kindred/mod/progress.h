// Crash-safe log of co-op progress a guest applies to their own save once home. Only in the tests so far.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace kindred::progress {

inline constexpr size_t kRecordBytes = 36;
enum class Kind : uint8_t { Flag = 1, Boss = 2, Bonfire = 3, Object = 4 };

struct Record {
    uint32_t epoch = 0;
    uint32_t index = 0;
    Kind kind = Kind::Flag;
    uint32_t map = 0;
    uint32_t id = 0;
    uint32_t value = 0;
    uint32_t character = 0;
};

// IEEE CRC-32 over the supplied bytes.
uint32_t Crc32(const uint8_t* data, size_t size);
// Stable nonzero key for a guest's save slot.
uint32_t CharacterKey(const std::string& nameUtf8, uint8_t startingClass, uint8_t slot);
// One little-endian record with a trailing CRC.
std::vector<uint8_t> Encode(const Record& r);

struct Log {
    std::vector<Record> records;
    size_t validBytes = 0;  // Truncate here before appending.
    bool torn = false;     // Only the last record was lost.
    bool corrupt = false;  // Back up before truncating.
};

// Stop at the first incomplete or invalid record.
Log Decode(const uint8_t* data, size_t size);
// Keep the first occurrence of each sequence number and event for this character.
std::vector<Record> Pending(const std::vector<Record>& records, uint32_t character);

}  // namespace kindred::progress
