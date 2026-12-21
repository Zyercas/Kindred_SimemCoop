// SHA-256 (FIPS 180-4). Used for the content fingerprint and the session password proof.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace kindred::core {

using Digest = std::array<uint8_t, 32>;

class Sha256 {
public:
    Sha256();
    void Update(const void* data, size_t size);
    void Update(const std::string& s) { Update(s.data(), s.size()); }
    Digest Final();  // the object must not be used again afterwards

    static Digest Of(const void* data, size_t size);
    static Digest Of(const std::string& s) { return Of(s.data(), s.size()); }

private:
    void Block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t used_ = 0;
    uint64_t total_ = 0;
};

std::string ToHex(const uint8_t* data, size_t size);
inline std::string ToHex(const Digest& d) { return ToHex(d.data(), d.size()); }

}  // namespace kindred::core
