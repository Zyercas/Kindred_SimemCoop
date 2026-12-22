#include "progress.h"

#include <set>
#include <tuple>
#include <utility>

namespace kindred::progress {

uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

uint32_t CharacterKey(const std::string& nameUtf8, uint8_t startingClass, uint8_t slot) {
    // FNV-1a over the name bytes followed by class and slot. Zero is reserved.
    uint32_t hash = 2166136261u;
    for (unsigned char byte : nameUtf8)
        hash = (hash ^ byte) * 16777619u;
    hash = (hash ^ startingClass) * 16777619u;
    hash = (hash ^ slot) * 16777619u;
    return hash ? hash : 1u;
}

static void Write32(uint8_t* p, uint32_t value) {
    for (int i = 0; i < 4; ++i)
        p[i] = static_cast<uint8_t>(value >> (8 * i));
}

static uint32_t Read32(const uint8_t* p) {
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i)
        value |= uint32_t(p[i]) << (8 * i);
    return value;
}

std::vector<uint8_t> Encode(const Record& r) {
    std::vector<uint8_t> bytes(kRecordBytes, 0);
    uint8_t* p = bytes.data();
    p[0] = 'K';
    p[1] = 'P';
    p[2] = 1;
    p[3] = static_cast<uint8_t>(r.kind);
    Write32(p + 4, r.epoch);
    Write32(p + 8, r.index);
    Write32(p + 12, r.map);
    Write32(p + 16, r.id);
    Write32(p + 20, r.value);
    Write32(p + 24, r.character);
    Write32(p + 32, Crc32(p, 32));
    return bytes;
}

Log Decode(const uint8_t* data, size_t size) {
    Log log;
    while (data && size - log.validBytes >= kRecordBytes) {
        const uint8_t* p = data + log.validBytes;
        if (p[0] != 'K' || p[1] != 'P' || p[2] != 1 || p[3] < 1 || p[3] > 4 ||
            Read32(p + 28) != 0 || Read32(p + 32) != Crc32(p, 32))
            break;

        Record r{Read32(p + 4), Read32(p + 8), static_cast<Kind>(p[3]), Read32(p + 12),
                 Read32(p + 16), Read32(p + 20), Read32(p + 24)};
        if (!r.epoch || !r.character)
            break;
        log.records.push_back(r);
        log.validBytes += kRecordBytes;
    }
    const size_t left = size - log.validBytes;
    log.torn = left > 0 && left <= kRecordBytes;
    log.corrupt = left > kRecordBytes;
    return log;
}

std::vector<Record> Pending(const std::vector<Record>& records, uint32_t character) {
    std::vector<Record> result;
    std::set<std::pair<uint32_t, uint32_t>> sequences;
    std::set<std::tuple<Kind, uint32_t, uint32_t, uint32_t>> events;
    for (const Record& r : records) {
        if (r.character != character)
            continue;
        // A repeated sequence number must not mark its event as seen: a later valid record would be lost.
        if (sequences.emplace(r.epoch, r.index).second && events.emplace(r.kind, r.map, r.id, r.value).second)
            result.push_back(r);
    }
    return result;
}

}  // namespace kindred::progress
