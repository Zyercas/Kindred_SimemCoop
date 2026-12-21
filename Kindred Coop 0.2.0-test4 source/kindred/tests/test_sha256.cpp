#include <string>

#include "check.h"
#include "core/sha256.h"

using namespace kindred::core;

TEST(Sha256KnownVectors) {
    CHECK_EQ(ToHex(Sha256::Of("")), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(ToHex(Sha256::Of("abc")), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK_EQ(ToHex(Sha256::Of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    Sha256 s;  // a million 'a', fed in odd-sized pieces
    const std::string chunk(997, 'a');
    size_t left = 1000000;
    while (left) { const size_t n = left < chunk.size() ? left : chunk.size(); s.Update(chunk.data(), n); left -= n; }
    CHECK_EQ(ToHex(s.Final()), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}
