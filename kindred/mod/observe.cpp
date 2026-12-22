#include "observe.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>

#include "game.h"
#include "hooks.h"
#include "log.h"
#include "session.h"

#if defined(_MSC_VER)
#include <intrin.h>
#define KINDRED_CALLER() _ReturnAddress()
#else
#define KINDRED_CALLER() __builtin_return_address(0)
#endif

// The hooked functions' argument types aren't all known: a float argument would travel in an SSE register, so the
// detours and the recorder must not touch those (GCC would otherwise use them to copy the record).
#if defined(__GNUC__) && !defined(__clang__)
#define KINDRED_NO_SSE __attribute__((target("general-regs-only")))
#define KINDRED_LOCK(x) while (__atomic_exchange_n(&(x), 1, __ATOMIC_ACQUIRE)) {}
#define KINDRED_UNLOCK(x) __atomic_store_n(&(x), 0, __ATOMIC_RELEASE)
#else
#define KINDRED_NO_SSE
#define KINDRED_LOCK(x) while (InterlockedExchange(&(x), 1)) {}
#define KINDRED_UNLOCK(x) InterlockedExchange(&(x), 0)
#endif

namespace kindred::observe {

namespace {

// Signatures aren't fully known: every detour passes 8 integer arguments through unchanged (4 registers + 4 stack
// slots, which always exist in the caller's frame) and returns the original's rax. Detours only record (integer
// registers only, see KINDRED_NO_SSE); Tick writes the log lines.
using Fn8 = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
Fn8 oSendHome, oFlagSet, oKeyGuide;


struct Record {
    const char* what;
    uintptr_t a1, a2, caller;
};
constexpr int kRing = 256;
constexpr int kMaxFlagLines = 500;
long g_lock = 0;  // spinlock: integer instructions only, held for a few stores
Record g_ring[kRing];
int g_count = 0, g_dropped = 0, g_flags = 0;

KINDRED_NO_SSE void Note(const char* what, uintptr_t a1, uintptr_t a2, const void* caller) {
    KINDRED_LOCK(g_lock);
    if (g_count < kRing) {
        Record& r = g_ring[g_count++];
        r.what = what;
        r.a1 = a1;
        r.a2 = a2;
        r.caller = reinterpret_cast<uintptr_t>(caller);
    } else {
        ++g_dropped;
    }
    KINDRED_UNLOCK(g_lock);
}

#define KINDRED_ARGS uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7
#define KINDRED_PASS a0, a1, a2, a3, a4, a5, a6, a7
KINDRED_NO_SSE uintptr_t hkSendHome(KINDRED_ARGS) {
    Note("SendEveryoneHome reason", a1, 0, KINDRED_CALLER());
    return oSendHome(KINDRED_PASS);
}
KINDRED_NO_SSE uintptr_t hkFlagSet(KINDRED_ARGS) {
    Note("EventFlagSet", a1, a2 & 0xFF, KINDRED_CALLER());
    return oFlagSet(KINDRED_PASS);
}
// Key guide manager "show" (manager, info): info +0x0 = type, +0x10 = text ID if set (else the type's table entry).
KINDRED_NO_SSE uintptr_t hkKeyGuide(KINDRED_ARGS) {
    const int32_t* info = reinterpret_cast<const int32_t*>(a1);
    if (info) Note("prompt", static_cast<uint32_t>(info[0]), static_cast<uint32_t>(info[4]), KINDRED_CALLER());
    return oKeyGuide(KINDRED_PASS);
}

// Unverified pointer chains are only followed through committed, readable memory.
bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    return n <= mbi.RegionSize - (reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(mbi.BaseAddress));
}
template <typename T>
bool SafeRead(const void* base, size_t off, T& out) {
    const char* p = static_cast<const char*>(base) + off;
    if (!base || !Readable(p, sizeof(T))) return false;
    std::memcpy(&out, p, sizeof(T));
    return true;
}
const void* Chase(uintptr_t globalRva, std::initializer_list<size_t> offsets) {
    const void* p = nullptr;
    if (!SafeRead(reinterpret_cast<const void*>(game::Addr(globalRva)), 0, p)) return nullptr;
    for (size_t o : offsets)
        if (!SafeRead(p, o, p)) return nullptr;
    return p;
}

// Loaded areas (see kAreaState in game.h) into ids[max]; returns how many.
size_t LoadedAreas(uint32_t* ids, size_t max) {
    const void* list = Chase(game::kGameManager, {0x38, 0x08});
    int16_t count = 0;
    if (!SafeRead(list, 0x1B6, count)) return 0;
    size_t n = 0;
    for (int i = 0; i < count && i < 42 && n < max; ++i) {
        const void* owner = nullptr;
        uint8_t state = 0;
        if (SafeRead(list, 0x38 + 8 * static_cast<size_t>(i), owner) && SafeRead(owner, game::kAreaState, state) &&
            state == game::kAreaLoaded && SafeRead(owner, 0x08, ids[n])) ++n;
    }
    return n;
}

std::string WorldLine() {
    char map[32] = "?", phantom[8] = "?", loading[8] = "?";
    uint32_t id = 0;
    if (const void* cur = Chase(game::kNetHolder, {0x20, 0x5B8}); cur && SafeRead(cur, 0xC, id))
        snprintf(map, sizeof(map), "m%02u_%02u_%02u_%02u", id >> 24, (id >> 16) & 255, (id >> 8) & 255, id & 255);
    uint8_t v = 0;
    if (const void* net = Chase(game::kGameManager, {0xD0, 0xB0}); net && SafeRead(net, 0x3C, v)) snprintf(phantom, sizeof(phantom), "%u", v);
    if (const void* obj = Chase(game::kGameManager, {0x80, 0x08}); obj && SafeRead(obj, 0xBB4, v)) snprintf(loading, sizeof(loading), "%u", v);
    std::string areas;
    uint32_t loaded[8] = {};
    const size_t n = LoadedAreas(loaded, 8);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t a = loaded[i];
        char buf[24];
        snprintf(buf, sizeof(buf), " m%02u_%02u_%02u_%02u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
        areas += buf;
    }
    return std::string("map ") + map + " phantom " + phantom + " loading " + loading + " areas" + (areas.empty() ? " ?" : areas);
}

}  // namespace

bool WorldSettled() {
    uint8_t loading = 1;
    uint32_t state = 0;  // 30 = in game
    const void* gm = Chase(game::kGameManager, {});
    const void* obj = Chase(game::kGameManager, {0x80, 0x08});
    return gm && obj && SafeRead(obj, 0xBB4, loading) && SafeRead(gm, 0x24AC, state) && loading == 0 && state == 30;
}

protocol::Player Here() {
    protocol::Player p;
    if (const void* cur = Chase(game::kNetHolder, {0x20, 0x5B8})) SafeRead(cur, 0xC, p.area);
    LoadedAreas(p.active, 8);
    p.settled = WorldSettled();
    return p;
}

bool Install() {
    bool ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kSendEveryoneHome)), reinterpret_cast<void*>(&hkSendHome),
                                 reinterpret_cast<void**>(&oSendHome), "send everyone home");
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kEventFlagSet)), reinterpret_cast<void*>(&hkFlagSet),
                            reinterpret_cast<void**>(&oFlagSet), "event flag set") && ok;
    ok = hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kKeyGuideShow)), reinterpret_cast<void*>(&hkKeyGuide),
                            reinterpret_cast<void**>(&oKeyGuide), "key guide show") && ok;
    return ok;
}

void Tick(uint64_t now) {
    Record batch[kRing];
    int n = 0, dropped = 0;
    KINDRED_LOCK(g_lock);
    n = g_count;
    std::memcpy(batch, g_ring, sizeof(Record) * static_cast<size_t>(n));
    dropped = g_dropped;
    g_count = g_dropped = 0;
    KINDRED_UNLOCK(g_lock);
    const uintptr_t base = game::Addr(0);
    for (int i = 0; i < n; ++i) {
        const Record& r = batch[i];
        const bool flag = std::strcmp(r.what, "EventFlagSet") == 0;
        if (flag && ++g_flags > kMaxFlagLines) {
            if (g_flags == kMaxFlagLines + 1) KLOG_INFO("observe: more event flag changes are not logged");
            continue;
        }
        if (flag) KLOG_INFO("observe: EventFlagSet id %llu = %llu from exe+0x%llx", static_cast<unsigned long long>(r.a1),
                            static_cast<unsigned long long>(r.a2), static_cast<unsigned long long>(r.caller - base));
        else if (std::strcmp(r.what, "prompt") == 0)
            KLOG_INFO("observe: prompt shown, key guide type %llu, text %llu (keyguide.fmg; 0 = the type's default) from exe+0x%llx",
                      static_cast<unsigned long long>(r.a1), static_cast<unsigned long long>(r.a2),
                      static_cast<unsigned long long>(r.caller - base));
        else KLOG_INFO("observe: %s %lld from exe+0x%llx", r.what, static_cast<long long>(static_cast<int32_t>(r.a1)),
                       static_cast<unsigned long long>(r.caller - base));
    }
    if (dropped) KLOG_INFO("observe: %d calls not recorded (too many in one frame)", dropped);
    static uint64_t next = 0;
    static std::string last;
    if (now < next) return;
    next = now + 500;
    const std::string line = WorldLine();
    if (line != last) KLOG_INFO("world: %s", line.c_str());
    last = line;
}

}  // namespace kindred::observe
