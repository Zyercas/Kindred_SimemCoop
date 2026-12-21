// Contract between the co-op core (pure, unit-tested) and whatever carries its bytes.
// In game: steam/p2p_transport (ISteamNetworking on Kindred's own channel). In tests: an in-memory fake.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kindred::core {

using PeerId = uint64_t;  // SteamID64 in game; any non-zero number in tests. 0 = nobody.

struct Datagram {
    PeerId from = 0;
    std::vector<uint8_t> bytes;
};

// Guarantees the core relies on (Steam's k_EP2PSendReliable gives all three):
//   - per-peer delivery is reliable and in order, or the peer is reported lost
//   - a datagram arrives whole or not at all, never truncated or merged
//   - Send never blocks and never calls back into the core
// The core still validates every byte it receives: a peer can run a different build or be hostile.
class Transport {
public:
    virtual ~Transport() = default;

    static constexpr size_t kMaxDatagram = 1100;  // safely under every Steam P2P send type's limit

    // Queues bytes for `to`. Returns false if the bytes can't be sent (too big, peer unknown, transport down).
    virtual bool Send(PeerId to, const uint8_t* data, size_t size) = 0;

    // Moves at most `max` received datagrams into `out` (appended). Returns how many were moved.
    virtual size_t Receive(std::vector<Datagram>& out, size_t max) = 0;

    // Forget a peer: drop its queued traffic and close the underlying connection.
    virtual void Close(PeerId peer) = 0;
};

}  // namespace kindred::core
