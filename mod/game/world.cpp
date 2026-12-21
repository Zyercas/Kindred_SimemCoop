// Read-only world accessors. See world.h. Offsets are public RE for 1.0.3 (steam-and-re notes), unverified here.
#include "game/world.h"

#include "game/symbols.h"
#include "platform/guard.h"

namespace kindred::game::world {

namespace {

// GameManagerImp
constexpr size_t kGmState = 0x24AC;
constexpr size_t kGmLoadingObj = 0x80;     // -> object; +0x8 -> object; +0xBB4 flag
constexpr size_t kGmLoadingInner = 0x08;
constexpr size_t kGmLoadingFlag = 0xBB4;
constexpr size_t kGmPlayerCtrl = 0xD0;     // PlayerCtrl*
constexpr size_t kGmEventManager = 0x70;   // EventManager*
constexpr size_t kPcNetworkInfo = 0xB0;    // [PC+0xB0] -> struct with phantom id
constexpr size_t kPhantomId = 0x3C;
constexpr size_t kEmFlagManager = 0x20;    // [EM+0x20] -> event flag manager
// Net holder
constexpr size_t kHolderMapRoot = 0x20;
constexpr size_t kMapRootCurrent = 0x5B8;
constexpr size_t kMapId = 0x0C;
constexpr size_t kHolderConnection = 0x38;
constexpr size_t kConnectionType = 0x08;
// Event flag manager: buckets at +0x20, 8 bytes each; node {+0 bits*, +8 u32 byteCount, +0xC u32 category, +0x10 next*}
constexpr size_t kFlagBuckets = 0x20;
constexpr size_t kNodeBits = 0x00, kNodeBytes = 0x08, kNodeCategory = 0x0C, kNodeNext = 0x10;
constexpr int kMaxNodeChain = 32;
constexpr uint32_t kMaxBytesPerCategory = 10000 / 8 + 8;

void* GlobalValue(Sym s) {
    const uintptr_t g = Resolve(s);
    if (!g) return nullptr;
    void* v = nullptr;
    if (!guard::Read(reinterpret_cast<const void*>(g), 0, v)) return nullptr;
    return v;
}

}  // namespace

void* GameManager() { return GlobalValue(Sym::GameManager); }
void* NetHolderObject() { return GlobalValue(Sym::NetHolder); }

std::optional<int> GameState() {
    void* gm = GameManager();
    int32_t v = 0;
    if (!gm || !guard::Read(gm, kGmState, v) || v < 0 || v > 100) return std::nullopt;
    return v;
}

std::optional<bool> IsLoading() {
    void* gm = GameManager();
    if (!gm) return std::nullopt;
    void* obj = guard::Chase(gm, {kGmLoadingObj, kGmLoadingInner});
    uint8_t v = 0;
    if (!obj || !guard::Read(obj, kGmLoadingFlag, v) || v > 1) return std::nullopt;
    return v == 1;
}

std::optional<uint32_t> CurrentMapId() {
    void* holder = NetHolderObject();
    if (!holder) return std::nullopt;
    void* cur = guard::Chase(holder, {kHolderMapRoot, kMapRootCurrent});
    uint32_t id = 0;
    if (!cur || !guard::Read(cur, kMapId, id) || !worldmath::MapIdPlausible(id)) return std::nullopt;
    return id;
}

std::optional<int> PlayerPhantomId() {
    void* gm = GameManager();
    if (!gm) return std::nullopt;
    void* net = guard::Chase(gm, {kGmPlayerCtrl, kPcNetworkInfo});
    uint8_t v = 0;
    if (!net || !guard::Read(net, kPhantomId, v) || v > 15) return std::nullopt;
    return static_cast<int>(v);
}

std::optional<int> ConnectionType() {
    void* holder = NetHolderObject();
    if (!holder) return std::nullopt;
    void* conn = guard::Chase(holder, {kHolderConnection});
    int32_t v = 0;
    if (!conn || !guard::Read(conn, kConnectionType, v) || v < 0 || v > 15) return std::nullopt;
    return v;
}

std::optional<bool> ReadEventFlag(uint32_t id) {
    void* gm = GameManager();
    if (!gm) return std::nullopt;
    void* mgr = guard::Chase(gm, {kGmEventManager, kEmFlagManager});
    if (!mgr) return std::nullopt;
    const uint32_t cat = worldmath::FlagCategory(id);
    const size_t bucket = kFlagBuckets + 8u * worldmath::FlagBucket(cat);
    void* node = nullptr;
    if (!guard::Read(mgr, bucket, node)) return std::nullopt;
    for (int i = 0; node && i < kMaxNodeChain; ++i) {
        uint32_t nodeCat = 0, bytes = 0;
        void* bits = nullptr;
        if (!guard::Read(node, kNodeCategory, nodeCat) || !guard::Read(node, kNodeBytes, bytes) ||
            !guard::Read(node, kNodeBits, bits))
            return std::nullopt;
        if (nodeCat == cat) {
            const uint32_t byte = worldmath::FlagByteIndex(id);
            if (!bits || bytes == 0 || bytes > kMaxBytesPerCategory || byte >= bytes) return std::nullopt;
            uint8_t b = 0;
            if (!guard::Read(bits, byte, b)) return std::nullopt;
            return (b & worldmath::FlagMask(id)) != 0;
        }
        if (!guard::Read(node, kNodeNext, node)) return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace kindred::game::world
