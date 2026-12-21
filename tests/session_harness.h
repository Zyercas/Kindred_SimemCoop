// Shared setup for the session tests: one host and some guests on a FakeNetwork, with a simulated clock.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/session.h"
#include "fake_transport.h"

namespace kt {

// Deterministic "random" bytes (splitmix64).
inline kindred::core::RandomSource SeededRandom(uint64_t seed) {
    return [seed](uint8_t* out, size_t size) mutable {
        for (size_t i = 0; i < size; ++i) {
            uint64_t z = (seed += 0x9E3779B97F4A7C15ull);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            out[i] = static_cast<uint8_t>(z ^ (z >> 31));
        }
    };
}

inline kindred::core::SessionConfig BaseConfig(kindred::core::PeerId self, const std::string& name) {
    kindred::core::SessionConfig c;
    c.self = self;
    c.password = "praise the sun";
    c.modVersion = "0.3.0";
    c.gameBuild = 0x103;
    c.contentFingerprint.fill(0x5F);
    c.playerName = name;
    c.rules = {1, 2, 3, 4};
    c.random = SeededRandom(self * 1000 + 7);
    return c;
}

constexpr kindred::core::PeerId kHostId = 1000;

struct Sim {
    FakeNetwork net;
    uint64_t now = 100000;
    std::unique_ptr<kindred::core::HostSession> host;
    std::vector<kindred::core::Event> hostEvents;
    struct G {
        kindred::core::PeerId id;
        std::unique_ptr<kindred::core::GuestSession> s;
        std::vector<kindred::core::Event> events;
    };
    std::vector<G> guests;

    explicit Sim(kindred::core::SessionConfig hostConfig = BaseConfig(kHostId, "Host")) {
        host = std::make_unique<kindred::core::HostSession>(net.Add(kHostId), std::move(hostConfig));
    }

    // Adds a guest (not joined yet). Returns its index.
    size_t AddGuest(kindred::core::PeerId id, kindred::core::SessionConfig cfg) {
        FakeEndpoint* ep = net.Get(id);
        if (!ep) ep = &net.Add(id);
        guests.push_back(G{id, std::make_unique<kindred::core::GuestSession>(*ep, std::move(cfg)), {}});
        return guests.size() - 1;
    }
    size_t AddGuest(kindred::core::PeerId id) { return AddGuest(id, BaseConfig(id, "Guest" + std::to_string(id))); }

    kindred::core::GuestSession& guest(size_t i) { return *guests[i].s; }

    void Drain() {
        kindred::core::Event e;
        while (host->PopEvent(e)) hostEvents.push_back(e);
        for (G& g : guests)
            while (g.s->PopEvent(e)) g.events.push_back(e);
    }

    // Advances the clock in frame-sized steps, updating everyone each frame.
    void Run(uint64_t ms, uint64_t frame = 16) {
        for (uint64_t t = 0; t < ms; t += frame) {
            now += frame;
            host->Update(now);
            for (G& g : guests) g.s->Update(now);
            Drain();
        }
    }

    bool Join(size_t i) {
        const bool ok = guests[i].s->Join(kHostId, now);
        Run(200);
        return ok;
    }

    static size_t Count(const std::vector<kindred::core::Event>& evs, kindred::core::EventType type,
                        kindred::core::PeerId peer = 0) {
        size_t n = 0;
        for (const auto& e : evs) n += (e.type == type && (peer == 0 || e.peer == peer)) ? 1 : 0;
        return n;
    }
    static const kindred::core::Event* Find(const std::vector<kindred::core::Event>& evs,
                                            kindred::core::EventType type, kindred::core::PeerId peer = 0) {
        for (const auto& e : evs)
            if (e.type == type && (peer == 0 || e.peer == peer)) return &e;
        return nullptr;
    }
};

}  // namespace kt
