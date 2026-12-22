#include "protocol.h"

namespace kindred::protocol {

uint32_t Hash32(const std::string& text) {
    uint32_t hash = 2166136261u;
    for (unsigned char byte : text)
        hash = (hash ^ byte) * 16777619u;
    return hash;
}

// Channel 7 also carries password proofs. Keep packet lengths distinct.
static size_t Size(Type type) {
    switch (type) {
    case Type::Hello:   return 20;
    case Type::Welcome: return 12;
    case Type::State:   return 56;
    case Type::Rest:    return 8;
    }
    return 0;
}

std::vector<uint8_t> Encode(const Message& m) {
    const size_t size = Size(m.type);
    if (!size || (!m.epoch && m.type != Type::Hello) ||
        (m.type == Type::Welcome && m.result > Result::OtherFiles) ||
        (m.type == Type::State && !m.player.id))
        return {};

    std::vector<uint8_t> bytes(size, 0);  // Includes zero padding.
    auto put = [&](size_t offset, uint64_t value, size_t count) {
        for (size_t i = 0; i < count; ++i)
            bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    bytes[0] = 'K';
    bytes[1] = 'C';
    bytes[2] = 1;
    bytes[3] = static_cast<uint8_t>(m.type);
    put(4, m.epoch, 4);
    switch (m.type) {
    case Type::Hello:
        put(8, m.hello.versionHash, 4);
        put(12, m.hello.contentHash, 8);
        break;
    case Type::Welcome:
        bytes[8] = static_cast<uint8_t>(m.result);
        break;
    case Type::State:
        put(8, m.player.id, 8);
        put(16, m.player.area, 4);
        for (size_t i = 0; i < 8; ++i)
            put(20 + 4 * i, m.player.active[i], 4);
        bytes[52] = m.player.settled;
        break;
    case Type::Rest:
        break;
    }
    return bytes;
}

bool Decode(const uint8_t* data, size_t size, Message& out) {
    if (!data || size < 8 || data[0] != 'K' || data[1] != 'C' || data[2] != 1)
        return false;

    Message m;
    m.type = static_cast<Type>(data[3]);
    if (size != Size(m.type))
        return false;

    auto get = [&](size_t offset, size_t count) {
        uint64_t value = 0;
        for (size_t i = 0; i < count; ++i)
            value |= uint64_t(data[offset + i]) << (8 * i);
        return value;
    };
    m.epoch = static_cast<uint32_t>(get(4, 4));
    if (!m.epoch && m.type != Type::Hello)
        return false;

    switch (m.type) {
    case Type::Hello:
        m.hello.versionHash = static_cast<uint32_t>(get(8, 4));
        m.hello.contentHash = get(12, 8);
        break;
    case Type::Welcome:
        if (data[8] > 2 || data[9] || data[10] || data[11])
            return false;
        m.result = static_cast<Result>(data[8]);
        break;
    case Type::State:
        m.player.id = get(8, 8);
        if (!m.player.id || data[52] > 1 || data[53] || data[54] || data[55])
            return false;
        m.player.area = static_cast<uint32_t>(get(16, 4));
        for (size_t i = 0; i < 8; ++i)
            m.player.active[i] = static_cast<uint32_t>(get(20 + 4 * i, 4));
        m.player.settled = data[52] != 0;
        break;
    case Type::Rest:
        break;
    }
    out = m;
    return true;
}

}  // namespace kindred::protocol
