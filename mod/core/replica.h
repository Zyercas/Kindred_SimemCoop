// Host-authoritative world facts (docs/architecture.md, "World state").
//
// A fact is {scope, domain, id} -> i32. Scope 0 is global; any other scope is a map ID. The host is the only
// writer: guests propose, the host validates and commits. Every commit bumps its scope's revision by exactly one,
// so a guest can tell "next", "already have it" and "missed something" apart. A guest holds only the global scope
// and the map it has loaded; it gets a full snapshot of a scope when it enters it, and after any gap.
//
// These classes are pure state machines: no transport, no clock of their own. core::HostSession / GuestSession
// carry their messages; tests can also drive them directly.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "core/protocol.h"

namespace kindred::core {

struct ReplicaLimits {
    size_t maxFactsPerScope = kMaxFactsPerScope;  // also the most a snapshot can carry
    size_t maxScopes = 4096;                      // host: distinct scopes ever written
    size_t maxTotalFacts = 262144;                // host: across all scopes (~16 MB worst case)
};

class ReplicaHost {
public:
    // Decides whether a guest's proposal may be committed. Default: accept everything.
    using Validator = std::function<bool(PeerId proposer, const Fact& fact)>;

    explicit ReplicaHost(const ReplicaLimits& limits = ReplicaLimits{});

    void SetValidator(Validator v) { validator_ = std::move(v); }

    // The host's own write. Returns the commit to broadcast; nullopt if the value is unchanged or a limit is hit.
    std::optional<CommitMsg> Set(const Fact& fact);
    // A guest's proposal: the validator decides, then it is committed like Set.
    std::optional<CommitMsg> Propose(PeerId proposer, const Fact& fact);

    // The scope's facts at its current revision, cut into frame-sized chunks (always at least one chunk).
    std::vector<SnapshotChunkMsg> Snapshot(uint32_t scope) const;

    uint64_t Revision(uint32_t scope) const;  // 0 = never written
    std::optional<int32_t> Get(const FactKey& key) const;
    std::vector<Fact> Facts(uint32_t scope) const;  // sorted by (domain, id)
    size_t TotalFacts() const { return total_; }

private:
    using Local = std::pair<uint16_t, uint32_t>;  // (domain, id) within a scope
    struct Scope {
        uint64_t revision = 0;
        std::map<Local, int32_t> facts;
    };

    ReplicaLimits limits_;
    Validator validator_;
    std::map<uint32_t, Scope> scopes_;
    size_t total_ = 0;
};

class ReplicaGuest {
public:
    enum class Result {
        Ignored,   // nothing to do: old revision, scope not held, or waiting for a snapshot
        Applied,   // a commit was applied (apply the fact to the game)
        Gap,       // a revision was skipped: the scope now waits for a snapshot (see DueRequests)
        Progress,  // a snapshot chunk was stored; more to come
        Synced,    // a snapshot completed and replaced the scope (re-apply Facts(scope) to the game)
        Bad,       // the host sent something inconsistent; the scope will be re-requested
    };

    explicit ReplicaGuest(const ReplicaLimits& limits = ReplicaLimits{}, uint64_t retryMs = 5000);

    // Drop everything (session over).
    void Reset();
    // Session started: hold the global scope, waiting for the snapshot the host sends on Welcome.
    void Begin(uint64_t nowMs);
    // The map the player has loaded (0 = none / loading). Drops the previous map's facts; the new map waits for
    // the snapshot the host sends when it hears CurrentMap.
    void SetMap(uint32_t mapId, uint64_t nowMs);
    uint32_t Map() const { return mapId_; }

    Result OnCommit(const CommitMsg& c, uint64_t nowMs);
    Result OnChunk(const SnapshotChunkMsg& c, uint64_t nowMs);

    // Scopes that should send a SnapshotRequest now: after a gap or a bad snapshot immediately, otherwise when a
    // snapshot hasn't arrived/progressed for retryMs. Marks them as requested.
    std::vector<uint32_t> DueRequests(uint64_t nowMs);

    bool Holds(uint32_t scope) const { return Find(scope) != nullptr; }
    bool Synced(uint32_t scope) const;
    uint64_t Revision(uint32_t scope) const;
    std::optional<int32_t> Get(const FactKey& key) const;
    std::vector<Fact> Facts(uint32_t scope) const;  // sorted by (domain, id); empty if not held

private:
    using Local = std::pair<uint16_t, uint32_t>;
    struct Scope {
        uint32_t id = 0;
        bool held = false;
        bool synced = false;
        uint64_t revision = 0;
        std::map<Local, int32_t> facts;
        // Snapshot being assembled (chunks arrive in order over the reliable transport).
        bool assembling = false;
        uint64_t asmRevision = 0;
        uint16_t asmCount = 0;
        uint16_t asmNext = 0;
        std::map<Local, int32_t> asmFacts;
        bool requestNow = false;    // ask immediately (gap, bad snapshot)
        uint64_t waitingSince = 0;  // last request or snapshot progress
    };

    Scope* Find(uint32_t scope);
    const Scope* Find(uint32_t scope) const;
    static void Hold(Scope& s, uint32_t id, uint64_t nowMs);
    static void Abandon(Scope& s);  // stop assembling; keep current facts until a snapshot replaces them

    ReplicaLimits limits_;
    uint64_t retryMs_;
    uint32_t mapId_ = 0;
    Scope global_;  // scope 0
    Scope map_;     // scope mapId_ when mapId_ != 0
};

}  // namespace kindred::core
