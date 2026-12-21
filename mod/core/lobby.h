// What Kindred publishes on / reads from a Steam lobby so guests can find and pre-check a session without joining.
// Everything read from a lobby is attacker-controlled: every parser here is strict and bounded.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "core/sha256.h"

namespace kindred::core::lobby {

inline constexpr uint32_t kProtocolVersion = 1;

inline constexpr char kKeyProto[] = "kindred_proto";  // decimal protocol version
inline constexpr char kKeyTag[] = "kindred_tag";      // 32 hex chars: PasswordTag
inline constexpr char kKeyFingerprint[] = "kindred_fp";  // 64 hex chars: content fingerprint
inline constexpr char kKeySessionInfo[] = "kindred_si";  // hex of the game's session info bytes (1..kMaxSessionInfoBytes)
inline constexpr char kKeyMod[] = "kindred_mod";         // short printable summary of the content, for messages only

inline constexpr size_t kTagHexLen = 32;
inline constexpr size_t kMaxSessionInfoBytes = 2048;
inline constexpr size_t kMaxModSummary = 64;

// First 16 bytes (32 hex chars) of SHA-256("kindred-lobby-v1\0" + password).
// This is a LOBBY FILTER so guests only see sessions made with the same password. It is not security: anyone
// can read it from the lobby and brute-force weak passwords offline. The real authentication is the in-session
// proof (SHA-256 of nonce + password) during the handshake.
std::string PasswordTag(const std::string& password);

bool IsHex(const std::string& s, size_t exactLen = 0);  // exactLen 0 = any non-empty even length
bool HexDecode(const std::string& hex, std::vector<uint8_t>& out);  // false on odd length / non-hex
bool ParseProtocol(const std::string& s, uint32_t& out);            // decimal, <= 10 digits, fits u32
bool ParseDigestHex(const std::string& s, Digest& out);             // exactly 64 hex chars
std::string SanitizeSummary(const std::string& s);                  // printable ASCII only, <= kMaxModSummary

struct LobbyInfo {
    uint32_t protocol = kProtocolVersion;
    std::string tag;                     // lower-case hex, kTagHexLen
    Digest fingerprint{};
    std::vector<uint8_t> sessionInfo;
    std::string modSummary;              // sanitized
};

// Key/value pairs to publish.
std::vector<std::pair<std::string, std::string>> FormatLobbyData(const LobbyInfo& info);

// Strict parse of a lobby's data. False + reason when anything required is missing or malformed.
// Does not check protocol equality (caller compares against kProtocolVersion).
bool ParseLobbyData(const std::map<std::string, std::string>& data, LobbyInfo& out, std::string* error = nullptr);

}  // namespace kindred::core::lobby
