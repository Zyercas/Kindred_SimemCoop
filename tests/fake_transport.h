// In-memory network of core::Transport endpoints for session tests.
//
//   FakeNetwork net;
//   FakeEndpoint& host = net.Add(1);
//   FakeEndpoint& guest = net.Add(2);
//   net.SetLink(1, 2, false);     // partition (both directions); traffic is dropped while down
//   net.Inject(2, 1, bytes);      // arbitrary bytes "from" 2 into 1's inbox
//
// Delivery is immediate and in order per pair (each endpoint has one FIFO inbox), like Steam's reliable send.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "core/transport.h"

namespace kt {

class FakeNetwork;

class FakeEndpoint : public kindred::core::Transport {
public:
    FakeEndpoint(FakeNetwork& net, kindred::core::PeerId id) : net_(net), id_(id) {}

    bool Send(kindred::core::PeerId to, const uint8_t* data, size_t size) override;

    size_t Receive(std::vector<kindred::core::Datagram>& out, size_t max) override {
        size_t n = 0;
        while (n < max && !inbox_.empty()) {
            out.push_back(std::move(inbox_.front()));
            inbox_.pop_front();
            ++n;
        }
        return n;
    }

    void Close(kindred::core::PeerId peer) override {
        ++closes_[peer];
        for (auto it = inbox_.begin(); it != inbox_.end();) {
            if (it->from == peer) it = inbox_.erase(it);
            else ++it;
        }
    }

    kindred::core::PeerId id() const { return id_; }
    size_t Queued() const { return inbox_.size(); }
    int Closes(kindred::core::PeerId peer) const {
        const auto it = closes_.find(peer);
        return it == closes_.end() ? 0 : it->second;
    }
    size_t sent = 0;
    bool failSends = false;  // makes every Send return false (transport down)

    void Deliver(kindred::core::PeerId from, std::vector<uint8_t> bytes) {
        kindred::core::Datagram d;
        d.from = from;
        d.bytes = std::move(bytes);
        inbox_.push_back(std::move(d));
    }

    // Frames this endpoint sent, by destination (only recorded when the network's `record` is on).
    std::vector<std::pair<kindred::core::PeerId, std::vector<uint8_t>>> log;

private:
    FakeNetwork& net_;
    kindred::core::PeerId id_;
    std::deque<kindred::core::Datagram> inbox_;
    std::map<kindred::core::PeerId, int> closes_;
};

class FakeNetwork {
public:
    FakeEndpoint& Add(kindred::core::PeerId id) {
        auto ep = std::make_unique<FakeEndpoint>(*this, id);
        FakeEndpoint& ref = *ep;
        endpoints_[id] = std::move(ep);
        return ref;
    }
    FakeEndpoint* Get(kindred::core::PeerId id) {
        const auto it = endpoints_.find(id);
        return it == endpoints_.end() ? nullptr : it->second.get();
    }

    void SetLink(kindred::core::PeerId a, kindred::core::PeerId b, bool up) {
        const auto key = Key(a, b);
        if (up) down_.erase(key);
        else down_.insert(key);
    }
    // Cuts a peer off from everyone (its process "vanished").
    void Disconnect(kindred::core::PeerId id) { gone_.insert(id); }
    void Reconnect(kindred::core::PeerId id) { gone_.erase(id); }
    bool LinkUp(kindred::core::PeerId a, kindred::core::PeerId b) const {
        return !gone_.count(a) && !gone_.count(b) && !down_.count(Key(a, b));
    }

    void Inject(kindred::core::PeerId from, kindred::core::PeerId to, std::vector<uint8_t> bytes) {
        if (FakeEndpoint* ep = Get(to)) ep->Deliver(from, std::move(bytes));
    }

    bool record = false;
    size_t dropped = 0;

private:
    static std::pair<kindred::core::PeerId, kindred::core::PeerId> Key(kindred::core::PeerId a,
                                                                       kindred::core::PeerId b) {
        return a < b ? std::make_pair(a, b) : std::make_pair(b, a);
    }
    std::map<kindred::core::PeerId, std::unique_ptr<FakeEndpoint>> endpoints_;
    std::set<std::pair<kindred::core::PeerId, kindred::core::PeerId>> down_;
    std::set<kindred::core::PeerId> gone_;
};

inline bool FakeEndpoint::Send(kindred::core::PeerId to, const uint8_t* data, size_t size) {
    if (failSends || !data || size == 0 || size > kMaxDatagram) return false;
    ++sent;
    if (net_.record) log.emplace_back(to, std::vector<uint8_t>(data, data + size));
    FakeEndpoint* dst = net_.Get(to);
    if (!dst || !net_.LinkUp(id_, to)) {  // like Steam: accepted, then lost with the peer
        ++net_.dropped;
        return true;
    }
    dst->Deliver(id_, std::vector<uint8_t>(data, data + size));
    return true;
}

}  // namespace kt
