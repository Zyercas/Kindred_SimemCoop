#include "core/replica.h"

#include <algorithm>
#include <limits>

namespace kindred::core {

namespace {

ReplicaLimits Clamp(ReplicaLimits l) {
    // A scope must always fit in one snapshot, whatever the caller configured.
    l.maxFactsPerScope = std::min(l.maxFactsPerScope, kMaxFactsPerScope);
    return l;
}

uint64_t Elapsed(uint64_t now, uint64_t since) { return now >= since ? now - since : 0; }

}  // namespace

// --- ReplicaHost ---

ReplicaHost::ReplicaHost(const ReplicaLimits& limits) : limits_(Clamp(limits)) {}

std::optional<CommitMsg> ReplicaHost::Set(const Fact& fact) {
    auto it = scopes_.find(fact.key.scope);
    if (it == scopes_.end()) {
        if (scopes_.size() >= limits_.maxScopes || total_ >= limits_.maxTotalFacts || limits_.maxFactsPerScope == 0)
            return std::nullopt;
        it = scopes_.emplace(fact.key.scope, Scope{}).first;
    }
    Scope& s = it->second;
    if (s.revision == std::numeric_limits<uint64_t>::max()) return std::nullopt;  // unreachable in practice

    const Local local(fact.key.domain, fact.key.id);
    auto f = s.facts.find(local);
    if (f != s.facts.end()) {
        if (f->second == fact.value) return std::nullopt;  // no change, no revision: keeps traffic down
        f->second = fact.value;
    } else {
        if (s.facts.size() >= limits_.maxFactsPerScope || total_ >= limits_.maxTotalFacts) return std::nullopt;
        s.facts.emplace(local, fact.value);
        ++total_;
    }
    CommitMsg c;
    c.revision = ++s.revision;
    c.fact = fact;
    return c;
}

std::optional<CommitMsg> ReplicaHost::Propose(PeerId proposer, const Fact& fact) {
    if (validator_ && !validator_(proposer, fact)) return std::nullopt;
    return Set(fact);
}

std::vector<SnapshotChunkMsg> ReplicaHost::Snapshot(uint32_t scope) const {
    std::vector<SnapshotChunkMsg> chunks;
    const auto it = scopes_.find(scope);
    const size_t n = it == scopes_.end() ? 0 : it->second.facts.size();
    const size_t count = n == 0 ? 1 : (n + kMaxFactsPerChunk - 1) / kMaxFactsPerChunk;
    chunks.resize(count);
    for (size_t i = 0; i < count; ++i) {
        chunks[i].scope = scope;
        chunks[i].revision = it == scopes_.end() ? 0 : it->second.revision;
        chunks[i].index = static_cast<uint16_t>(i);
        chunks[i].count = static_cast<uint16_t>(count);
    }
    if (it != scopes_.end()) {
        size_t i = 0;
        for (const auto& kv : it->second.facts) {
            Fact f;
            f.key.scope = scope;
            f.key.domain = kv.first.first;
            f.key.id = kv.first.second;
            f.value = kv.second;
            chunks[i / kMaxFactsPerChunk].facts.push_back(f);
            ++i;
        }
    }
    return chunks;
}

uint64_t ReplicaHost::Revision(uint32_t scope) const {
    const auto it = scopes_.find(scope);
    return it == scopes_.end() ? 0 : it->second.revision;
}

std::optional<int32_t> ReplicaHost::Get(const FactKey& key) const {
    const auto it = scopes_.find(key.scope);
    if (it == scopes_.end()) return std::nullopt;
    const auto f = it->second.facts.find(Local(key.domain, key.id));
    if (f == it->second.facts.end()) return std::nullopt;
    return f->second;
}

std::vector<Fact> ReplicaHost::Facts(uint32_t scope) const {
    std::vector<Fact> out;
    const auto it = scopes_.find(scope);
    if (it == scopes_.end()) return out;
    out.reserve(it->second.facts.size());
    for (const auto& kv : it->second.facts) {
        Fact f;
        f.key.scope = scope;
        f.key.domain = kv.first.first;
        f.key.id = kv.first.second;
        f.value = kv.second;
        out.push_back(f);
    }
    return out;
}

// --- ReplicaGuest ---

ReplicaGuest::ReplicaGuest(const ReplicaLimits& limits, uint64_t retryMs) : limits_(Clamp(limits)), retryMs_(retryMs) {}

void ReplicaGuest::Reset() {
    mapId_ = 0;
    global_ = Scope{};
    map_ = Scope{};
}

void ReplicaGuest::Hold(Scope& s, uint32_t id, uint64_t nowMs) {
    s = Scope{};
    s.id = id;
    s.held = true;
    s.waitingSince = nowMs;  // the host sends this snapshot unasked; only re-request if it doesn't come
}

void ReplicaGuest::Abandon(Scope& s) {
    s.assembling = false;
    s.asmFacts.clear();
    s.asmCount = s.asmNext = 0;
    s.asmRevision = 0;
}

void ReplicaGuest::Begin(uint64_t nowMs) {
    Reset();
    Hold(global_, 0, nowMs);
}

void ReplicaGuest::SetMap(uint32_t mapId, uint64_t nowMs) {
    if (mapId == mapId_) return;
    map_ = Scope{};  // facts of a map we left are dropped; we resync when we come back
    mapId_ = mapId;
    if (mapId != 0) Hold(map_, mapId, nowMs);
}

ReplicaGuest::Scope* ReplicaGuest::Find(uint32_t scope) {
    if (scope == 0) return global_.held ? &global_ : nullptr;
    return (scope == mapId_ && map_.held) ? &map_ : nullptr;
}

const ReplicaGuest::Scope* ReplicaGuest::Find(uint32_t scope) const {
    if (scope == 0) return global_.held ? &global_ : nullptr;
    return (scope == mapId_ && map_.held) ? &map_ : nullptr;
}

ReplicaGuest::Result ReplicaGuest::OnCommit(const CommitMsg& c, uint64_t nowMs) {
    Scope* s = Find(c.fact.key.scope);
    if (!s) return Result::Ignored;  // a scope we don't hold (e.g. we just left that map)
    // Waiting for a snapshot: it will include this commit (the host sent it earlier on the same ordered link).
    if (!s->synced || s->assembling) return Result::Ignored;
    if (c.revision <= s->revision) return Result::Ignored;  // re-delivery: applying is idempotent anyway
    if (c.revision != s->revision + 1) {
        s->synced = false;
        s->requestNow = true;
        s->waitingSince = nowMs;
        return Result::Gap;
    }
    const Local local(c.fact.key.domain, c.fact.key.id);
    auto f = s->facts.find(local);
    if (f == s->facts.end()) {
        if (s->facts.size() >= limits_.maxFactsPerScope) {  // the host doesn't do this; resync rather than grow
            s->synced = false;
            s->requestNow = true;
            s->waitingSince = nowMs;
            return Result::Bad;
        }
        s->facts.emplace(local, c.fact.value);
    } else {
        f->second = c.fact.value;
    }
    s->revision = c.revision;
    return Result::Applied;
}

ReplicaGuest::Result ReplicaGuest::OnChunk(const SnapshotChunkMsg& c, uint64_t nowMs) {
    Scope* s = Find(c.scope);
    if (!s) return Result::Ignored;

    if (c.index == 0) {
        // A snapshot older than what we already have can't come from a correct host; skip all of it
        // (its later chunks are then ignored as "not assembling").
        if (s->synced && c.revision < s->revision) {
            Abandon(*s);
            return Result::Ignored;
        }
        Abandon(*s);
        s->assembling = true;
        s->asmRevision = c.revision;
        s->asmCount = c.count;
    } else if (!s->assembling) {
        return Result::Ignored;  // the rest of a snapshot we didn't start (we re-entered the scope meanwhile)
    } else if (c.revision != s->asmRevision || c.count != s->asmCount || c.index != s->asmNext) {
        Abandon(*s);
        s->requestNow = true;
        s->waitingSince = nowMs;
        return Result::Bad;
    }

    for (const Fact& f : c.facts) {
        const Local local(f.key.domain, f.key.id);
        const bool ordered = s->asmFacts.empty() || s->asmFacts.rbegin()->first < local;
        if (f.key.scope != c.scope || !ordered || s->asmFacts.size() >= limits_.maxFactsPerScope) {
            Abandon(*s);
            s->requestNow = true;
            s->waitingSince = nowMs;
            return Result::Bad;
        }
        s->asmFacts.emplace_hint(s->asmFacts.end(), local, f.value);
    }
    ++s->asmNext;
    s->waitingSince = nowMs;
    if (s->asmNext < s->asmCount) return Result::Progress;

    // Complete: replace the scope atomically.
    s->facts = std::move(s->asmFacts);
    s->revision = s->asmRevision;
    s->synced = true;
    s->requestNow = false;
    Abandon(*s);
    return Result::Synced;
}

std::vector<uint32_t> ReplicaGuest::DueRequests(uint64_t nowMs) {
    std::vector<uint32_t> out;
    Scope* scopes[2] = {&global_, &map_};
    for (Scope* s : scopes) {
        if (!s->held) continue;
        if (s->synced && !s->assembling) continue;
        if (s->requestNow || Elapsed(nowMs, s->waitingSince) >= retryMs_) {
            out.push_back(s->id);
            s->requestNow = false;
            s->waitingSince = nowMs;
        }
    }
    return out;
}

bool ReplicaGuest::Synced(uint32_t scope) const {
    const Scope* s = Find(scope);
    return s && s->synced && !s->assembling;
}

uint64_t ReplicaGuest::Revision(uint32_t scope) const {
    const Scope* s = Find(scope);
    return s ? s->revision : 0;
}

std::optional<int32_t> ReplicaGuest::Get(const FactKey& key) const {
    const Scope* s = Find(key.scope);
    if (!s) return std::nullopt;
    const auto f = s->facts.find(Local(key.domain, key.id));
    if (f == s->facts.end()) return std::nullopt;
    return f->second;
}

std::vector<Fact> ReplicaGuest::Facts(uint32_t scope) const {
    std::vector<Fact> out;
    const Scope* s = Find(scope);
    if (!s) return out;
    out.reserve(s->facts.size());
    for (const auto& kv : s->facts) {
        Fact f;
        f.key.scope = scope;
        f.key.domain = kv.first.first;
        f.key.id = kv.first.second;
        f.value = kv.second;
        out.push_back(f);
    }
    return out;
}

}  // namespace kindred::core
