// Configuration (Game\kindred\kindred.ini). Pure: parses text, never touches files.
// The result is ALWAYS valid: bad values fall back to defaults or are clamped, each with a warning string.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kindred::core {

// ---- generic INI reader (also used for modengine.ini) ----
struct IniEntry {
    std::string section;  // lower-case, "" before any [section]
    std::string key;      // lower-case
    std::string value;    // trimmed; surrounding double quotes removed; inline " ;" / " #" comments removed (unquoted only)
    int line = 0;
};
struct IniResult {
    std::vector<IniEntry> entries;  // file order, duplicates kept
    std::vector<std::string> warnings;
};
// Handles UTF-8 BOM, CRLF/LF/CR, ';' and '#' comment lines, whitespace, "quoted values" (no escapes; text after the
// closing quote is ignored). Never fails.
IniResult ParseIni(const std::string& text);

bool ParseBool(const std::string& s, bool& out);       // 1/0 true/false yes/no on/off, case-insensitive
bool ParseInt(const std::string& s, long long& out);   // optional sign + decimal digits, no overflow
std::string ToLowerAscii(std::string s);
std::string Trim(const std::string& s);

// ---- keys ----
// Case-insensitive. F1..F12, Insert, Home, PageUp, Delete, End, PageDown, Numpad0..Numpad9. Returns 0 if unknown.
int VirtualKeyFromName(const std::string& name);
// Canonical spelling ("f9" -> "F9"), or "" if unknown.
std::string CanonicalKeyName(const std::string& name);

// True if `ext` (no dot) is a usable co-op save extension: 2..8 ASCII letters/digits, and not "sl2" (vanilla) or
// "co2" (DS2 Seamless Co-op), case-insensitive.
bool IsValidSaveExtension(const std::string& ext);

enum class LogLevel { Debug, Info, Warn, Error };

struct Config {
    struct Session {
        // Lobby filter + proof secret. Empty = no password configured: the session layer must refuse to host/join
        // until one is set (an empty password would make every lobby on the same build joinable by anyone).
        std::string password;
        int maxGuests = 3;  // 1..3
        std::string hostKey = "F9", joinKey = "F10", leaveKey = "F11";  // canonical names
        bool HasPassword() const { return !password.empty(); }
    } session;

    // The host's rules; guests receive them in Welcome (EncodeRules) and ignore their own copy.
    struct Rules {
        bool syncWorldProgress = true;
        bool sendHomeOnBossKill = false;       // false = seamless
        bool sendHomeOnHostDeath = false;
        bool phantomRespawnAtBonfire = true;
        bool allowInvasions = false;
        bool operator==(const Rules& o) const {
            return syncWorldProgress == o.syncWorldProgress && sendHomeOnBossKill == o.sendHomeOnBossKill &&
                   sendHomeOnHostDeath == o.sendHomeOnHostDeath &&
                   phantomRespawnAtBonfire == o.phantomRespawnAtBonfire && allowInvasions == o.allowInvasions;
        }
        bool operator!=(const Rules& o) const { return !(*this == o); }
    } rules;

    struct Compat {
        bool requireSameContent = true;
        std::vector<std::string> extraContentPaths;  // relative to the Game folder, validated (no absolute, no "..")
    } compat;

    // Save file extension of the co-op profile (without the dot, lower-case). Keeps Kindred characters apart from
    // vanilla (.sl2) and Seamless Co-op (.co2) ones; use another value (e.g. "kc2sof") for a Seeker of Fire profile.
    struct Save {
        std::string extension = "kc2";
    } save;

    struct Log { LogLevel level = LogLevel::Info; } log;
    struct Debug { bool observers = true; } debug;
};

struct ConfigResult {
    Config config;
    std::vector<std::string> warnings;  // human-readable, include line numbers
};

// Never throws, never fails. Empty/garbage input -> defaults.
ConfigResult ParseConfig(const std::string& text);

// ---- Rules wire format ----
// [u8 version = 1][u16 LE bodyLen][body], total <= 512 bytes. Body v1: u32 LE flags
// (bit0 syncWorldProgress, bit1 sendHomeOnBossKill, bit2 sendHomeOnHostDeath, bit3 phantomRespawnAtBonfire,
// bit4 allowInvasions). Compatibility policy: the version byte is the MAJOR version; a different one is rejected.
// Newer MINOR versions may append bytes to the body and set new flag bits: both are ignored here (the host's
// rules still decide; gameplay-affecting additions must bump the major version or be gated by protocol version).
// Total size must equal 3 + bodyLen exactly (trailing garbage is rejected).
std::vector<uint8_t> EncodeRules(const Config::Rules& r);
bool DecodeRules(const uint8_t* data, size_t size, Config::Rules& out, std::string* error = nullptr);
inline bool DecodeRules(const std::vector<uint8_t>& v, Config::Rules& out, std::string* error = nullptr) {
    return DecodeRules(v.data(), v.size(), out, error);
}
constexpr size_t kMaxRulesBytes = 512;

}  // namespace kindred::core
