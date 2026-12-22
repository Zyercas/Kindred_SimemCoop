// Kindred's own messages on Steam P2P channel 7 (docs: AGENTS.md). Pure, tested in tests/test_protocol.cpp.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace kindred::protocol {

inline constexpr size_t kMaxBytes = 64;
enum class Type : uint8_t { Hello = 1, Welcome = 2, State = 3, Rest = 6 };
enum class Result : uint8_t { Ok = 0, OtherVersion = 1, OtherFiles = 2 };

struct Hello {
    uint32_t versionHash = 0;
    uint64_t contentHash = 0;
};

struct Player {
    uint64_t id = 0;
    uint32_t area = 0;
    uint32_t active[8] = {};  // areas loaded on this player's game, 0 = unused
    bool settled = false;
};

struct Message {
    Type type = Type::Rest;
    uint32_t epoch = 0;  // Only Hello may omit the epoch.
    Hello hello;
    Result result = Result::Ok;
    Player player;
};

uint32_t Hash32(const std::string& text);  // FNV-1a 32
std::vector<uint8_t> Encode(const Message& m);  // Empty for invalid fields.
bool Decode(const uint8_t* data, size_t size, Message& out);  // Failure leaves out unchanged.

}  // namespace kindred::protocol
