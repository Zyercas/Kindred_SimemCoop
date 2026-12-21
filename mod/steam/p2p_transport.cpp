#include "steam/p2p_transport.h"

#include "steam/steam.h"

namespace kindred::steam {

bool P2pTransport::Send(core::PeerId to, const uint8_t* data, size_t size) {
    if (to == 0 || !data || size == 0 || size > kMaxDatagram || !Available()) {
        ++stats_.sendFailures;
        return false;
    }
    if (!SendP2P(to, data, static_cast<uint32_t>(size), P2PSend::Reliable)) {
        ++stats_.sendFailures;
        return false;
    }
    ++stats_.sent;
    return true;
}

size_t P2pTransport::Receive(std::vector<core::Datagram>& out, size_t max) {
    if (!Available()) return 0;
    // One byte more than the largest datagram we accept: a packet that fills it is oversize. Steam truncates
    // (and consumes) a packet bigger than the buffer, so an oversize packet never blocks the channel.
    uint8_t buffer[kMaxDatagram + 1];
    size_t delivered = 0;
    for (size_t reads = 0; reads < kMaxReadsPerPoll && delivered < max; ++reads) {
        uint32_t available = 0;
        if (!IsP2PPacketAvailable(&available)) break;
        uint32_t size = 0;
        SteamId from = 0;
        if (!ReadP2P(buffer, static_cast<uint32_t>(sizeof(buffer)), &size, &from)) {
            ++stats_.readFailures;
            break;
        }
        if (available > kMaxDatagram || size > kMaxDatagram || size == 0) {
            ++stats_.droppedOversize;
            continue;
        }
        if (from == 0 || (filter_ && !filter_(from))) {
            ++stats_.droppedSender;
            continue;
        }
        core::Datagram d;
        d.from = from;
        d.bytes.assign(buffer, buffer + size);
        out.push_back(std::move(d));
        ++stats_.received;
        ++delivered;
    }
    return delivered;
}

void P2pTransport::Close(core::PeerId peer) {
    if (peer != 0 && Available()) CloseP2PChannel(peer);
}

}  // namespace kindred::steam
