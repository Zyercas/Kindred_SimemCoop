// Protocol tests. Runs on any OS.
#include <algorithm>
#include <cstdio>
#include <random>

#include "protocol.h"

using namespace kindred::protocol;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

using Bytes = std::vector<uint8_t>;
static const Message sentinel{Type::State, 99, {11, 12}, Result::OtherVersion,
                              {13, 14, {15, 16, 17, 18, 19, 20, 21, 22}, true}};

static bool Same(const Message& a, const Message& b) {
    return a.type == b.type && a.epoch == b.epoch && a.result == b.result &&
           a.hello.versionHash == b.hello.versionHash && a.hello.contentHash == b.hello.contentHash &&
           a.player.id == b.player.id && a.player.area == b.player.area &&
           std::equal(a.player.active, a.player.active + 8, b.player.active) &&
           a.player.settled == b.player.settled;
}

static void Reject(const uint8_t* data, size_t size) {
    Message out = sentinel;
    CHECK(!Decode(data, size, out));
    CHECK(Same(out, sentinel));
}

static void Golden(const Message& m, const Bytes& wire) {
    const Bytes encoded = Encode(m);
    CHECK(encoded == wire);
    CHECK(encoded.size() != 16 && encoded.size() != 5 && encoded.size() <= kMaxBytes);
    Message out = sentinel;
    CHECK(Decode(wire.data(), wire.size(), out));
    CHECK(Same(out, m));
    CHECK(Encode(out) == wire);

    for (size_t size = 0; size <= 80; ++size) {
        if (size == wire.size())
            continue;
        Bytes bad = wire;
        bad.resize(size);
        Reject(bad.data(), size);
    }
    for (size_t i = 0; i < 4; ++i) {
        Bytes bad = wire;
        bad[i] = 0;
        Reject(bad.data(), bad.size());
    }
    if (m.type != Type::Hello) {
        Bytes bad = wire;
        for (size_t i = 4; i < 8 && i < bad.size(); ++i) bad[i] = 0;
        Reject(bad.data(), bad.size());
    }
    if (m.type == Type::Welcome || m.type == Type::State) {
        for (size_t i = wire.size() - 3; i < wire.size(); ++i) {
            Bytes bad = wire;
            bad[i] = 1;
            Reject(bad.data(), bad.size());
        }
    }
}

static void TestPackets() {
    Reject(nullptr, 8);
    Message m;
    CHECK(Encode(m).empty());
    m.type = Type::Hello;
    m.hello = {0x89abcdef, 0xfedcba9876543210ULL};
    Golden(m, {'K','C',1,1, 0,0,0,0, 0xef,0xcd,0xab,0x89,
               0x10,0x32,0x54,0x76,0x98,0xba,0xdc,0xfe});
    m.epoch = 1;
    Golden(m, {'K','C',1,1, 1,0,0,0, 0xef,0xcd,0xab,0x89,
               0x10,0x32,0x54,0x76,0x98,0xba,0xdc,0xfe});

    m = Message{};
    m.epoch = 0x84130201;
    Golden(m, {'K','C',1,6, 1,2,0x13,0x84});
    m.type = static_cast<Type>(5);
    CHECK(Encode(m).empty());

    m.type = Type::Welcome;
    Bytes welcome = {'K','C',1,2, 1,2,0x13,0x84, 0,0,0,0};
    for (int i = 0; i <= 2; ++i) {
        welcome[8] = static_cast<uint8_t>(i);
        m.result = static_cast<Result>(i);
        Golden(m, welcome);
    }
    welcome[8] = 3;
    Reject(welcome.data(), welcome.size());
    m.result = static_cast<Result>(3);
    CHECK(Encode(m).empty());

    m.result = Result::Ok;
    m.type = Type::State;
    CHECK(Encode(m).empty());
    m.player = {0x8877665544332211ULL, 0x04030201, {0, 0x08070605, 0xffffffff, 0, 0, 0, 0, 0x0c0b0a09}, true};
    Bytes state = {'K','C',1,3, 1,2,0x13,0x84, 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,
                   1,2,3,4, 0,0,0,0, 5,6,7,8, 255,255,255,255, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 9,10,11,12, 1,0,0,0};
    Golden(m, state);
    m.player.settled = false;
    state[52] = 0;
    Golden(m, state);
    state[52] = 2;
    Reject(state.data(), state.size());
    state[52] = 0;
    std::fill_n(state.begin() + 8, 8, 0);
    Reject(state.data(), state.size());
}

static void TestRandom() {
    std::mt19937 rng(12345);
    const uint8_t types[] = {1, 2, 3, 6};
    const size_t sizes[] = {20, 12, 56, 8};
    for (int i = 0; i < 100000; ++i) {
        const size_t index = rng() % 4;
        Bytes bytes(i % 2 ? rng() % 81 : sizes[index]);
        for (auto& byte : bytes)
            byte = static_cast<uint8_t>(rng());
        // Give half the buffers a valid header to exercise payload checks.
        if (i % 2 == 0) {
            bytes[0] = 'K';
            bytes[1] = 'C';
            bytes[2] = 1;
            bytes[3] = types[index];
        }
        Message out = sentinel;
        if (Decode(bytes.data(), bytes.size(), out))
            CHECK(Encode(out) == bytes);
        else
            CHECK(Same(out, sentinel));
    }
}

int main() {
    CHECK(Hash32("") == 0x811c9dc5u);
    CHECK(Hash32("hello") == 0x4f9f2cabu);
    TestPackets();
    TestRandom();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
