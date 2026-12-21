// core::replica on its own (no transport): commit order, limits, snapshots, gaps, scoping, and a seeded
// property test with message loss that checks the guest never holds a state the host didn't have.
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "core/replica.h"

using namespace kindred::core;

namespace {

Fact F(uint32_t scope, uint16_t domain, uint32_t id, int32_t value) {
    Fact f;
    f.key = FactKey{scope, domain, id};
    f.value = value;
    return f;
}

// splitmix64: deterministic on every compiler (std:: distributions are not).
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    uint64_t Next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint32_t Below(uint32_t n) { return n ? static_cast<uint32_t>(Next() % n) : 0; }
    bool Chance(uint32_t percent) { return Below(100) < percent; }
};

bool SameFacts(const std::vector<Fact>& a, const std::vector<Fact>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

// Feeds a whole snapshot to a guest; returns the last result.
ReplicaGuest::Result Feed(ReplicaGuest& g, const std::vector<SnapshotChunkMsg>& chunks, uint64_t now) {
    ReplicaGuest::Result r = ReplicaGuest::Result::Ignored;
    for (const SnapshotChunkMsg& c : chunks) r = g.OnChunk(c, now);
    return r;
}

}  // namespace

TEST(ReplicaHostCommitsInOrder) {
    ReplicaHost h;
    auto c1 = h.Set(F(0, 1, 10, 1));
    auto c2 = h.Set(F(0, 1, 11, 1));
    auto c3 = h.Set(F(5, 1, 10, 1));
    CHECK(c1 && c2 && c3);
    CHECK_EQ(c1->revision, 1ull);
    CHECK_EQ(c2->revision, 2ull);
    CHECK_EQ(c3->revision, 1ull);  // revisions are per scope
    CHECK(!h.Set(F(0, 1, 10, 1)));  // unchanged: no commit, no revision
    CHECK_EQ(h.Revision(0), 2ull);
    auto c4 = h.Set(F(0, 1, 10, -7));
    CHECK(c4 && c4->revision == 3);
    CHECK(h.Get(FactKey{0, 1, 10}) == std::optional<int32_t>(-7));
    CHECK(!h.Get(FactKey{0, 1, 99}));
    CHECK(!h.Get(FactKey{9, 1, 10}));
    CHECK_EQ(h.Facts(0).size(), size_t(2));
    CHECK_EQ(h.TotalFacts(), size_t(3));
    CHECK_EQ(h.Revision(1234), 0ull);

    // Validator decides proposals; the host's own Set bypasses it.
    h.SetValidator([](PeerId who, const Fact& f) { return who == 7 && f.key.domain != 3; });
    CHECK(!h.Propose(8, F(0, 1, 1, 1)));
    CHECK(!h.Propose(7, F(0, 3, 1, 1)));
    auto c5 = h.Propose(7, F(0, 1, 1, 1));
    CHECK(c5 && c5->revision == 4);
    CHECK(h.Set(F(0, 3, 1, 1)));
}

TEST(ReplicaHostLimits) {
    ReplicaLimits l;
    l.maxFactsPerScope = 3;
    l.maxScopes = 2;
    l.maxTotalFacts = 5;
    ReplicaHost h(l);
    CHECK(h.Set(F(0, 1, 1, 1)));
    CHECK(h.Set(F(0, 1, 2, 1)));
    CHECK(h.Set(F(0, 1, 3, 1)));
    CHECK(!h.Set(F(0, 1, 4, 1)));  // scope full
    CHECK(h.Set(F(0, 1, 3, 2)));   // updating an existing fact is fine
    CHECK(h.Set(F(1, 1, 1, 1)));
    CHECK(!h.Set(F(2, 1, 1, 1)));  // too many scopes
    CHECK(h.Set(F(1, 1, 2, 1)));
    CHECK(!h.Set(F(1, 1, 3, 1)));  // total reached
    CHECK_EQ(h.TotalFacts(), size_t(5));

    ReplicaLimits big;
    big.maxFactsPerScope = kMaxFactsPerScope * 4;  // clamped: a scope must fit one snapshot
    big.maxTotalFacts = kMaxFactsPerScope * 4;
    ReplicaHost h2(big);
    for (uint32_t i = 0; i < kMaxFactsPerScope; ++i) h2.Set(F(3, 1, i, 1));
    CHECK(!h2.Set(F(3, 2, 0, 1)));
    const auto chunks = h2.Snapshot(3);
    CHECK_EQ(chunks.size(), kMaxSnapshotChunks);
    for (const auto& c : chunks) CHECK(!Encode(1, 1, c).empty());  // every chunk fits a frame
}

TEST(ReplicaSnapshotChunking) {
    ReplicaHost h;
    const auto empty = h.Snapshot(42);
    CHECK_EQ(empty.size(), size_t(1));
    CHECK_EQ(empty[0].count, uint16_t(1));
    CHECK_EQ(empty[0].revision, 0ull);
    CHECK(empty[0].facts.empty());

    for (uint32_t i = 0; i < 250; ++i) h.Set(F(42, static_cast<uint16_t>(i % 3), i, static_cast<int32_t>(i)));
    const auto chunks = h.Snapshot(42);
    CHECK_EQ(chunks.size(), size_t(3));
    size_t total = 0;
    for (size_t i = 0; i < chunks.size(); ++i) {
        CHECK_EQ(chunks[i].index, uint16_t(i));
        CHECK_EQ(chunks[i].count, uint16_t(3));
        CHECK_EQ(chunks[i].revision, 250ull);
        total += chunks[i].facts.size();
    }
    CHECK_EQ(total, size_t(250));

    ReplicaGuest g;
    g.Begin(0);
    g.SetMap(42, 0);
    CHECK(!g.Synced(42));
    CHECK(g.OnChunk(chunks[0], 1) == ReplicaGuest::Result::Progress);
    CHECK(g.OnChunk(chunks[1], 1) == ReplicaGuest::Result::Progress);
    CHECK(!g.Synced(42));
    CHECK(g.OnChunk(chunks[2], 1) == ReplicaGuest::Result::Synced);
    CHECK(g.Synced(42));
    CHECK_EQ(g.Revision(42), 250ull);
    CHECK(SameFacts(g.Facts(42), h.Facts(42)));
}

TEST(ReplicaGuestAppliesInOrder) {
    ReplicaHost h;
    ReplicaGuest g;
    g.Begin(0);
    CHECK(g.Holds(0));
    CHECK(!g.Synced(0));
    // Commits before the first snapshot are ignored: the snapshot will include them.
    auto c1 = h.Set(F(0, 1, 1, 5));
    CHECK(g.OnCommit(*c1, 0) == ReplicaGuest::Result::Ignored);
    CHECK(Feed(g, h.Snapshot(0), 0) == ReplicaGuest::Result::Synced);
    CHECK(g.Get(FactKey{0, 1, 1}) == std::optional<int32_t>(5));

    auto c2 = h.Set(F(0, 1, 2, 6));
    auto c3 = h.Set(F(0, 1, 1, 7));
    CHECK(g.OnCommit(*c2, 0) == ReplicaGuest::Result::Applied);
    CHECK(g.OnCommit(*c2, 0) == ReplicaGuest::Result::Ignored);  // re-delivery
    CHECK(g.OnCommit(*c1, 0) == ReplicaGuest::Result::Ignored);  // old
    CHECK(g.OnCommit(*c3, 0) == ReplicaGuest::Result::Applied);
    CHECK_EQ(g.Revision(0), 3ull);
    CHECK(SameFacts(g.Facts(0), h.Facts(0)));
    CHECK(g.DueRequests(100000).empty());  // synced: nothing to ask
}

TEST(ReplicaGapTriggersResync) {
    ReplicaHost h;
    ReplicaGuest g(ReplicaLimits{}, 5000);
    g.Begin(0);
    Feed(g, h.Snapshot(0), 0);
    auto c1 = h.Set(F(0, 1, 1, 1));
    auto c2 = h.Set(F(0, 1, 2, 2));
    auto c3 = h.Set(F(0, 1, 3, 3));
    CHECK(g.OnCommit(*c1, 10) == ReplicaGuest::Result::Applied);
    CHECK(g.OnCommit(*c3, 10) == ReplicaGuest::Result::Gap);  // c2 missing
    CHECK(!g.Synced(0));
    CHECK(g.Get(FactKey{0, 1, 1}).has_value());  // old facts kept until the snapshot replaces them
    CHECK(g.OnCommit(*c2, 10) == ReplicaGuest::Result::Ignored);  // waiting for the snapshot now
    const auto due = g.DueRequests(10);
    CHECK_EQ(due.size(), size_t(1));
    CHECK_EQ(due[0], 0u);
    CHECK(g.DueRequests(11).empty());  // asked; wait for the retry period
    CHECK_EQ(g.DueRequests(5010).size(), size_t(1));  // retry
    CHECK(Feed(g, h.Snapshot(0), 20) == ReplicaGuest::Result::Synced);
    CHECK(SameFacts(g.Facts(0), h.Facts(0)));
    CHECK_EQ(g.Revision(0), 3ull);
    auto c4 = h.Set(F(0, 1, 4, 4));
    CHECK(g.OnCommit(*c4, 30) == ReplicaGuest::Result::Applied);
}

TEST(ReplicaMapScoping) {
    ReplicaHost h;
    ReplicaGuest g;
    g.Begin(0);
    Feed(g, h.Snapshot(0), 0);
    h.Set(F(100, 1, 1, 1));
    h.Set(F(200, 1, 1, 2));

    g.SetMap(100, 0);
    CHECK(g.Holds(100));
    CHECK(!g.Holds(200));
    CHECK(Feed(g, h.Snapshot(200), 0) == ReplicaGuest::Result::Ignored);  // not our map
    auto c200 = h.Set(F(200, 1, 2, 3));
    CHECK(g.OnCommit(*c200, 0) == ReplicaGuest::Result::Ignored);
    CHECK(Feed(g, h.Snapshot(100), 0) == ReplicaGuest::Result::Synced);
    CHECK(g.Get(FactKey{100, 1, 1}) == std::optional<int32_t>(1));
    CHECK(!g.Get(FactKey{200, 1, 1}));

    // Leaving drops the map's facts; coming back waits for a fresh snapshot.
    g.SetMap(200, 0);
    CHECK(!g.Holds(100));
    CHECK(!g.Get(FactKey{100, 1, 1}));
    CHECK(g.Facts(100).empty());
    auto c100 = h.Set(F(100, 1, 9, 9));
    CHECK(g.OnCommit(*c100, 0) == ReplicaGuest::Result::Ignored);
    Feed(g, h.Snapshot(200), 0);
    CHECK(SameFacts(g.Facts(200), h.Facts(200)));
    g.SetMap(0, 0);
    CHECK(!g.Holds(200));
    CHECK(g.Holds(0));  // global stays
    g.SetMap(100, 0);
    Feed(g, h.Snapshot(100), 0);
    CHECK(SameFacts(g.Facts(100), h.Facts(100)));
    CHECK_EQ(g.Revision(100), h.Revision(100));
}

TEST(ReplicaBadSnapshots) {
    ReplicaHost h;
    for (uint32_t i = 0; i < 250; ++i) h.Set(F(7, 1, i, 1));
    auto chunks = h.Snapshot(7);
    ReplicaGuest g;
    g.Begin(0);
    g.SetMap(7, 0);

    // A chunk from the middle without a start is ignored.
    CHECK(g.OnChunk(chunks[1], 0) == ReplicaGuest::Result::Ignored);
    // Out of order: abandon and ask again right away.
    CHECK(g.OnChunk(chunks[0], 0) == ReplicaGuest::Result::Progress);
    CHECK(g.OnChunk(chunks[2], 0) == ReplicaGuest::Result::Bad);
    CHECK_EQ(g.DueRequests(1).size(), size_t(1));
    // Mismatched revision mid-snapshot.
    CHECK(g.OnChunk(chunks[0], 0) == ReplicaGuest::Result::Progress);
    SnapshotChunkMsg odd = chunks[1];
    odd.revision += 1;
    CHECK(g.OnChunk(odd, 0) == ReplicaGuest::Result::Bad);
    // Keys not increasing across chunks.
    CHECK(g.OnChunk(chunks[0], 0) == ReplicaGuest::Result::Progress);
    SnapshotChunkMsg back = chunks[1];
    back.facts[0].key.id = 0;  // already in chunk 0
    CHECK(g.OnChunk(back, 0) == ReplicaGuest::Result::Bad);
    CHECK(!g.Synced(7));
    // A clean snapshot still works afterwards.
    CHECK(Feed(g, chunks, 0) == ReplicaGuest::Result::Synced);

    // A snapshot older than what we have is ignored entirely.
    const auto old = h.Snapshot(7);
    h.Set(F(7, 1, 0, 5));
    CHECK(Feed(g, h.Snapshot(7), 0) == ReplicaGuest::Result::Synced);
    CHECK(Feed(g, old, 0) == ReplicaGuest::Result::Ignored);
    CHECK(g.Get(FactKey{7, 1, 0}) == std::optional<int32_t>(5));
    CHECK(g.Synced(7));

    // A snapshot bigger than the guest's limit is refused, not stored.
    ReplicaLimits tiny;
    tiny.maxFactsPerScope = 10;
    ReplicaGuest small(tiny);
    small.Begin(0);
    small.SetMap(7, 0);
    CHECK(small.OnChunk(chunks[0], 0) == ReplicaGuest::Result::Bad);
    CHECK(small.Facts(7).empty());
}

TEST(ReplicaPropertyLossyConvergence) {
    // Host and one guest exchange messages over a FIFO that randomly loses some (worse than the real transport).
    // Invariants: whenever the guest applies or syncs, its scope equals the host's at that revision; once the
    // loss stops and requests are served, the guest equals the host.
    for (uint64_t seed = 1; seed <= 40; ++seed) {
        Rng rng(seed);
        ReplicaHost h;
        ReplicaGuest g(ReplicaLimits{}, 50);
        std::map<std::pair<uint32_t, uint64_t>, std::vector<Fact>> history;  // (scope, revision) -> facts
        history[{0, 0}] = {};
        std::deque<Message> toGuest;
        uint64_t now = 0;
        g.Begin(now);
        for (const auto& c : h.Snapshot(0)) toGuest.push_back(c);
        bool ok = true;

        auto record = [&](const CommitMsg& c) { history[{c.fact.key.scope, c.revision}] = h.Facts(c.fact.key.scope); };
        auto matchesHistory = [&](uint32_t scope) {
            const auto it = history.find({scope, g.Revision(scope)});
            if (it == history.end()) return g.Revision(scope) == 0 && g.Facts(scope).empty();
            return SameFacts(it->second, g.Facts(scope));
        };

        const uint32_t maps[] = {0, 11, 22, 33};
        for (int step = 0; step < 600 && ok; ++step) {
            now += 1 + rng.Below(20);
            const uint32_t op = rng.Below(10);
            if (op < 5) {  // host writes somewhere
                const uint32_t scope = maps[rng.Below(4)];
                auto c = h.Set(F(scope, static_cast<uint16_t>(1 + rng.Below(2)), rng.Below(30),
                                 static_cast<int32_t>(rng.Below(4))));
                if (c) {
                    record(*c);
                    if (scope == 0 || scope == g.Map()) toGuest.push_back(*c);
                }
            } else if (op < 7) {  // guest proposal, delivered directly (host side of the link)
                const uint32_t scope = rng.Chance(50) ? 0 : g.Map();
                auto c = h.Propose(9, F(scope, 1, rng.Below(30), static_cast<int32_t>(rng.Below(4))));
                if (c) {
                    record(*c);
                    toGuest.push_back(*c);
                }
            } else if (op == 7) {  // map change: host sends that map's snapshot
                const uint32_t m = maps[rng.Below(4)];
                if (m != g.Map()) {
                    g.SetMap(m, now);
                    if (m) for (const auto& c : h.Snapshot(m)) toGuest.push_back(c);
                }
            } else {  // deliver some, losing ~10%
                const uint32_t n = rng.Below(8);
                for (uint32_t i = 0; i < n && !toGuest.empty(); ++i) {
                    Message m = toGuest.front();
                    toGuest.pop_front();
                    if (rng.Chance(10)) continue;
                    if (const CommitMsg* c = std::get_if<CommitMsg>(&m)) {
                        if (g.OnCommit(*c, now) == ReplicaGuest::Result::Applied) ok = ok && matchesHistory(c->fact.key.scope);
                    } else if (const SnapshotChunkMsg* s = std::get_if<SnapshotChunkMsg>(&m)) {
                        if (g.OnChunk(*s, now) == ReplicaGuest::Result::Synced) ok = ok && matchesHistory(s->scope);
                    }
                }
            }
            for (uint32_t scope : g.DueRequests(now))
                for (const auto& c : h.Snapshot(scope)) toGuest.push_back(c);
        }
        CHECK(ok);

        // Quiesce without loss.
        for (int round = 0; round < 20; ++round) {
            now += 100;
            for (uint32_t scope : g.DueRequests(now))
                for (const auto& c : h.Snapshot(scope)) toGuest.push_back(c);
            while (!toGuest.empty()) {
                Message m = toGuest.front();
                toGuest.pop_front();
                if (const CommitMsg* c = std::get_if<CommitMsg>(&m)) g.OnCommit(*c, now);
                else if (const SnapshotChunkMsg* s = std::get_if<SnapshotChunkMsg>(&m)) g.OnChunk(*s, now);
            }
        }
        // A lost *last* commit is invisible to the guest by design (the real transport doesn't lose messages,
        // and the host resyncs a guest whose send failed); one more host write exposes the gap and heals it.
        auto c = h.Set(F(0, 99, 0, static_cast<int32_t>(seed)));
        if (c) g.OnCommit(*c, now);
        if (g.Map()) {
            auto cm = h.Set(F(g.Map(), 99, 0, static_cast<int32_t>(seed)));
            if (cm) g.OnCommit(*cm, now);
        }
        for (int round = 0; round < 3; ++round) {
            now += 100;
            for (uint32_t scope : g.DueRequests(now)) Feed(g, h.Snapshot(scope), now);
        }
        CHECK(g.Synced(0));
        CHECK(SameFacts(g.Facts(0), h.Facts(0)));
        CHECK_EQ(g.Revision(0), h.Revision(0));
        if (g.Map()) {
            CHECK(g.Synced(g.Map()));
            CHECK(SameFacts(g.Facts(g.Map()), h.Facts(g.Map())));
        }
    }
}
