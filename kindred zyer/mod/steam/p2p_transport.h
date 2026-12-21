// core::Transport over ISteamNetworking on Kindred's own channel (steam::kKindredChannel), reliable sends.
// Game thread only (it calls Steam). Received datagrams are bounded per poll; anything over kMaxDatagram, from
// sender 0, or from a peer the owner doesn't allow (filter) is read off the channel and dropped.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "core/transport.h"

namespace kindred::steam {

class P2pTransport final : public core::Transport {
public:
    // Optional: only datagrams from peers for which `allow(peer)` is true are delivered (others are dropped and
    // counted). Without a filter every non-zero sender is delivered (the core still validates everything).
    using Filter = std::function<bool(core::PeerId)>;
    void SetFilter(Filter f) { filter_ = std::move(f); }

    bool Send(core::PeerId to, const uint8_t* data, size_t size) override;
    size_t Receive(std::vector<core::Datagram>& out, size_t max) override;
    // CloseP2PChannelWithUser on our channel only (never the whole P2P session: the game shares it).
    void Close(core::PeerId peer) override;

    struct Stats {
        uint64_t sent = 0, sendFailures = 0, received = 0, droppedOversize = 0, droppedSender = 0, readFailures = 0;
    };
    const Stats& stats() const { return stats_; }

    // Hard cap on packets read per Receive, whatever `max` says (bounds one frame's work).
    static constexpr size_t kMaxReadsPerPoll = 64;

private:
    Filter filter_;
    Stats stats_;
};

}  // namespace kindred::steam
