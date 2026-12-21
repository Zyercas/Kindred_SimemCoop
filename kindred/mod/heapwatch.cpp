// Heap watch (test 20).
//
// Five crashes in tests 13-19 were one bug. Something set bit 16 (0x10000) in an object inside a map area's heap: a
// vtable pointer became "vtable + 0x10000" (map entity components, three crashes) or a null pointer became 0x10000
// (a map model's resource, two crashes). The game crashed later, when it used that object: unloading the area,
// releasing a model, walking the save data. Every one followed a session in which the players had been in different
// areas or the host had travelled, and most came right after the guest left.
//
// Each loaded area has its own 14 MB heap (MapAreaCtrlOwner +0x88, a DLDynamicHeap; its arena is [+0x18, +0x20)).
// This scans those heaps a few MB per frame for vtable pointers off by +0x10000 and logs each one when found, so the
// log shows what happened just before. A map class is repaired, and a hardware write watchpoint goes on it: if the
// stray write comes back, the log names the instruction that made it, with its registers and the call stack.
//
// Update-list guard (test 23): before the game updates its entity lists, every listed node is checked. A node that
// can't be read, or whose object has no vtable inside the exe, belongs to an object that is gone (the travel crashes
// of tests 19 and 21): it is unlinked, its successor found by walking the list backwards, and the log says so.
#include "heapwatch.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "game.h"
#include "hooks.h"
#include "log.h"

namespace kindred::heapwatch {
namespace {

// Cost: test 20 read 4 MB a frame and lagged the guest's weak PC; test 21's 0.25 ms cap still averaged 5 ms there,
// with stalls up to 255 ms (memory the game wasn't using had to come back from disk) and about 1 ms on the host.
// So only the host scans (every crash it watches for was on the host), in 16 KB steps, and a frame that went over
// 1 ms pauses the scan for 20 frames per millisecond.
constexpr size_t kBudget = 1u << 20;   // at most this many bytes per frame...
constexpr double kMaxMs = 0.25;         // ...and at most this much time
constexpr size_t kChunk = 16u << 10;   // the clock is checked after each step
constexpr uint64_t kBit = 0x10000;

uintptr_t g_base = 0, g_size = 0;
std::vector<uint32_t> g_vtables;  // RVAs of the exe's RTTI vtables, sorted
bool g_ready = false;

bool IsVtable(uintptr_t v) {
    return v - g_base < g_size && std::binary_search(g_vtables.begin(), g_vtables.end(), static_cast<uint32_t>(v - g_base));
}

// RTTI: vtable[-1] is the complete object locator; its +12 is the type descriptor's RVA; the name is at +16.
const char* ClassName(uintptr_t vt) {
    const uintptr_t col = *reinterpret_cast<const uintptr_t*>(vt - 8);
    return reinterpret_cast<const char*>(g_base + *reinterpret_cast<const uint32_t*>(col + 12) + 16);
}

void BuildIndex() {
    g_base = game::Addr(0);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_base + dos->e_lfanew);
    g_size = nt->OptionalHeader.SizeOfImage;
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
        if (std::memcmp(s->Name, ".rdata", 6) != 0) continue;
        const uintptr_t lo = g_base + s->VirtualAddress + 8, hi = g_base + s->VirtualAddress + s->Misc.VirtualSize;
        for (uintptr_t p = lo; p + 8 <= hi; p += 8) {
            const uintptr_t col = *reinterpret_cast<const uintptr_t*>(p - 8);
            if (col - g_base >= g_size - 32 || (col & 3)) continue;
            if (*reinterpret_cast<const uint32_t*>(col) != 1 || *reinterpret_cast<const uint32_t*>(col + 20) != col - g_base) continue;
            const uint32_t td = *reinterpret_cast<const uint32_t*>(col + 12);
            if (td == 0 || td >= g_size - 32 || std::memcmp(reinterpret_cast<const char*>(g_base + td + 16), ".?A", 3) != 0) continue;
            g_vtables.push_back(static_cast<uint32_t>(p - g_base));
        }
    }
    std::sort(g_vtables.begin(), g_vtables.end());
}

bool Readable(uintptr_t p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    return p + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

uintptr_t Ptr(uintptr_t p) { return Readable(p, 8) ? *reinterpret_cast<const uintptr_t*>(p) : 0; }

std::string AreaName(uint32_t id) {
    char b[24];
    snprintf(b, sizeof(b), "m%02u_%02u_%02u_%02u", id >> 24, (id >> 16) & 255, (id >> 8) & 255, id & 255);
    return b;
}

// --- Loaded areas and their heaps

struct Area {
    uint32_t id;
    uintptr_t lo, hi;
};
Area g_areas[16];
int g_nAreas = 0;

// GameManagerImp +0x38 (map manager) -> +0x08: area owners at +0x38 (count: int16 at +0x1B6), the list the game's
// area-by-id lookup (exe+0x3BCE40) walks. Only the map manager's active areas count (+0x200, ids at
// +0x18/+0x28/+0x38, the "areas" of the world line). In test 20 the three active areas shared one heap.
int ReadAreas(Area* out, int max) {
    const uintptr_t gm = Ptr(game::Addr(game::kGameManager));
    const uintptr_t mapman = gm ? Ptr(gm + 0x38) : 0;
    const uintptr_t list = mapman ? Ptr(mapman + 0x8) : 0;
    if (!list || !Readable(list + 0x1B6, 2)) return 0;
    uint32_t active[3] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
    if (const uintptr_t set = Ptr(mapman + 0x200); set && Readable(set + 0x18, 0x24))
        for (int k = 0; k < 3; ++k) active[k] = *reinterpret_cast<const uint32_t*>(set + 0x18 + 0x10 * k);
    const int count = *reinterpret_cast<const int16_t*>(list + 0x1B6);
    int n = 0;
    for (int i = 0; i < count && i < 42 && n < max; ++i) {
        const uintptr_t owner = Ptr(list + 0x38 + 8 * i);
        if (!owner || !Readable(owner, 0x1E8)) continue;
        const uint32_t id = *reinterpret_cast<const uint32_t*>(owner + 8);
        if (id != active[0] && id != active[1] && id != active[2]) continue;
        const uintptr_t heap = Ptr(owner + 0x88);
        if (!heap || !IsVtable(Ptr(heap))) continue;
        const uintptr_t lo = Ptr(heap + 0x18), hi = Ptr(heap + 0x20);
        if (lo >= hi || hi - lo > 0x4000000 || (lo & 0xF)) continue;
        bool dup = false;
        for (int k = 0; k < n; ++k) dup |= out[k].lo == lo;
        if (!dup) out[n++] = {id, lo, hi};
    }
    return n;
}

bool InLoadedArea(uintptr_t a) {
    for (int i = 0; i < g_nAreas; ++i)
        if (a >= g_areas[i].lo && a < g_areas[i].hi) return true;
    return false;
}

// --- Hardware write watchpoints (debug registers 0-3, set on every thread of the game)

struct Slot {
    std::atomic<uintptr_t> addr{0};
    uint32_t expect = 0;  // the repaired low dword
    std::atomic<int> hits{0};
};
Slot g_slot[4];

struct Hit {
    std::atomic<bool> ready{false};
    int slot;
    DWORD tid;
    uintptr_t addr, rip;
    uint32_t value;
    uint64_t regs[16];
    uintptr_t stack[12];
    int nstack;
};
constexpr int kMaxHits = 24;
Hit g_hits[kMaxHits];
std::atomic<int> g_hitWrite{0};
int g_hitRead = 0;

LONG CALLBACK OnException(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    bool ours = false;
    for (int n = 0; n < 4; ++n) {
        const uintptr_t a = g_slot[n].addr.load();
        if (!a || !(c->Dr6 & (1ull << n))) continue;
        ours = true;
        g_slot[n].hits.fetch_add(1);
        const int k = g_hitWrite.fetch_add(1);
        if (k >= kMaxHits) continue;
        Hit& h = g_hits[k];
        h.slot = n;
        h.tid = GetCurrentThreadId();
        h.addr = a;
        h.rip = c->Rip;  // a data breakpoint fires after the write: this is the next instruction
        h.value = *reinterpret_cast<const volatile uint32_t*>(a);
        const uint64_t r[16] = {c->Rax, c->Rcx, c->Rdx, c->Rbx, c->Rsp, c->Rbp, c->Rsi, c->Rdi,
                                c->R8,  c->R9,  c->R10, c->R11, c->R12, c->R13, c->R14, c->R15};
        std::memcpy(h.regs, r, sizeof(r));
        h.nstack = 0;
        const uintptr_t top = reinterpret_cast<uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
        for (uintptr_t p = c->Rsp; p + 8 <= top && p < c->Rsp + 0x800 && h.nstack < 12; p += 8) {
            const uintptr_t v = *reinterpret_cast<const uintptr_t*>(p);
            if (v - g_base < g_size) h.stack[h.nstack++] = v;
        }
        h.ready.store(true, std::memory_order_release);
    }
    if (!ours) return EXCEPTION_CONTINUE_SEARCH;
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

std::atomic<int> g_threadsSet{0};

DWORD WINAPI ApplyThread(LPVOID) {
    uint64_t dr[4], dr7 = 0;
    for (int n = 0; n < 4; ++n) {
        dr[n] = g_slot[n].addr.load();
        if (dr[n]) dr7 |= (1ull << (2 * n)) | (1ull << (16 + 4 * n)) | (3ull << (18 + 4 * n));  // local, write, 4 bytes
    }
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    int done = 0;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) != static_cast<DWORD>(-1)) {
            alignas(16) CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(t, &c)) {
                c.Dr0 = dr[0], c.Dr1 = dr[1], c.Dr2 = dr[2], c.Dr3 = dr[3], c.Dr7 = dr7;
                done += SetThreadContext(t, &c) ? 1 : 0;
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    g_threadsSet = done;
    return 0;
}

// Runs the setter on a helper thread, so it can also set the registers of this (the game's main) thread.
int ApplyDebugRegs() {
    g_threadsSet = 0;
    HANDLE t = CreateThread(nullptr, 0, ApplyThread, nullptr, 0, nullptr);
    if (!t) return 0;
    WaitForSingleObject(t, 3000);
    CloseHandle(t);
    return g_threadsSet.load();
}

void Arm(uintptr_t at, uint32_t expect) {
    int n = 0;
    while (n < 4 && g_slot[n].addr.load()) ++n;
    if (n == 4) {
        KLOG_INFO("heapwatch:   (all 4 debug registers in use: %p not watched)", reinterpret_cast<void*>(at));
        return;
    }
    g_slot[n].expect = expect;
    g_slot[n].hits = 0;
    g_slot[n].addr = at;
    KLOG_INFO("heapwatch:   watching %p for writes (debug register %d, set on %d threads)", reinterpret_cast<void*>(at), n,
              ApplyDebugRegs());
}

void Disarm(int n, const char* why) {
    const uintptr_t a = g_slot[n].addr.exchange(0);
    if (!a) return;
    KLOG_INFO("heapwatch: stopped watching %p (%s; %d writes seen; %d threads updated)", reinterpret_cast<void*>(a), why,
              g_slot[n].hits.load(), ApplyDebugRegs());
}

std::string Where(uintptr_t a) {
    char b[MAX_PATH + 32];
    if (a - g_base < g_size) {
        snprintf(b, sizeof(b), "exe+%llx", static_cast<unsigned long long>(a - g_base));
        return b;
    }
    HMODULE m = nullptr;
    wchar_t path[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(a), &m) && m) {
        GetModuleFileNameW(m, path, MAX_PATH);
        const wchar_t* name = wcsrchr(path, L'\\');
        snprintf(b, sizeof(b), "%ls+%llx", name ? name + 1 : path,
                 static_cast<unsigned long long>(a - reinterpret_cast<uintptr_t>(m)));
    } else {
        snprintf(b, sizeof(b), "%p", reinterpret_cast<void*>(a));
    }
    return b;
}

void DrainHits() {
    while (g_hitRead < kMaxHits && g_hitRead < g_hitWrite.load()) {
        Hit& h = g_hits[g_hitRead];
        if (!h.ready.load(std::memory_order_acquire)) return;
        ++g_hitRead;
        const bool stray = h.value == (g_slot[h.slot].expect | kBit);
        KLOG_INFO("heapwatch: WRITE to %p (debug register %d) by the instruction before %s, thread %lu: low dword now %08x%s",
                  reinterpret_cast<void*>(h.addr), h.slot, Where(h.rip).c_str(), h.tid, h.value,
                  stray ? " -> bit 16 set again: THIS IS THE STRAY WRITE" : " (another write; the object may be gone)");
        static const char* names[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                        "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
        std::string regs, stack;
        char b[48];
        for (int i = 0; i < 16; ++i) {
            snprintf(b, sizeof(b), " %s=%llx", names[i], static_cast<unsigned long long>(h.regs[i]));
            regs += b;
        }
        for (int i = 0; i < h.nstack; ++i) stack += " " + Where(h.stack[i]);
        KLOG_INFO("heapwatch:   registers%s", regs.c_str());
        KLOG_INFO("heapwatch:   stack%s", stack.empty() ? " (no exe addresses)" : stack.c_str());
    }
    if (g_hitRead == kMaxHits && g_hitWrite.load() > kMaxHits) {
        static bool said = false;
        if (!said) KLOG_INFO("heapwatch: more than %d watchpoint hits, no more logged", kMaxHits);
        said = true;
    }
}

// --- The scan

std::vector<std::pair<uintptr_t, uint64_t>> g_seen;
uint64_t g_passes = 0, g_bytes = 0, g_found = 0, g_quiet = 0;
std::vector<std::pair<uint64_t, int>> g_perValue;  // value -> times logged (non-map classes: 3 lines each)
double g_msTotal = 0, g_msMax = 0;
uint64_t g_frames = 0, g_pausedFrames = 0;
int g_pause = 0;
bool g_on = false;  // set once this game hosts a Kindred session
int g_cur = 0;
uintptr_t g_pos = 0;
std::string g_areaLine;

void Found(uintptr_t at, uint64_t v, const Area& a) {
    for (const auto& s : g_seen)
        if (s.first == at && s.second == v) return;
    if (g_seen.size() < 512) g_seen.emplace_back(at, v);
    ++g_found;
    const uintptr_t good = v - kBit;
    const char* name = ClassName(good);
    const bool map = std::strncmp(name, ".?AVMap", 7) == 0 || std::strncmp(name, ".?AV?$Map", 9) == 0;
    if (!map) {
        // Not repaired, so only worth a few lines: test 20 found exe+0x10C5200 (a pointer to static data that happens
        // to equal a job class's vtable + 0x10000) in 60 objects.
        auto it = std::find_if(g_perValue.begin(), g_perValue.end(), [v](const auto& e) { return e.first == v; });
        if (it == g_perValue.end() && g_perValue.size() < 64) it = g_perValue.insert(g_perValue.end(), {v, 0});
        if (it == g_perValue.end() || it->second >= 3) {
            ++g_quiet;
            return;
        }
        if (++it->second == 3) KLOG_INFO("heapwatch: (more %s + 0x10000 values are counted, not logged)", name);
    }
    KLOG_INFO("heapwatch: FOUND in the heap of area %s at %p (+0x%llx): %s vtable + 0x10000 (exe+%llx instead of exe+%llx), "
              "a stray write set bit 16 -> %s",
              AreaName(a.id).c_str(), reinterpret_cast<void*>(at), static_cast<unsigned long long>(at - a.lo), name,
              static_cast<unsigned long long>(v - g_base), static_cast<unsigned long long>(good - g_base),
              map ? "repaired" : "not a map class, left alone");
    std::string around;
    char b[40];
    for (int k = -4; k <= 5; ++k) {
        const uintptr_t p = at + 8 * k;
        if (p < a.lo || p + 8 > a.hi || !Readable(p, 8)) continue;
        snprintf(b, sizeof(b), " %+d:%llx", 8 * k, static_cast<unsigned long long>(*reinterpret_cast<const uint64_t*>(p)));
        around += b;
    }
    KLOG_INFO("heapwatch:   around it:%s", around.c_str());
    if (!map) return;
    *reinterpret_cast<uint64_t*>(at) = good;
    Arm(at, static_cast<uint32_t>(good));
}

void ScanRange(uintptr_t lo, uintptr_t hi, const Area& a) {
    const uintptr_t first = g_base + kBit;
    for (auto* p = reinterpret_cast<const uint64_t*>(lo); p < reinterpret_cast<const uint64_t*>(hi); ++p) {
        const uint64_t v = *p;
        if (v - first >= g_size) continue;
        if (IsVtable(v - kBit) && !IsVtable(v)) Found(reinterpret_cast<uintptr_t>(p), v, a);
    }
}

void StartPass() {
    if (g_nAreas) ++g_passes;
    g_nAreas = ReadAreas(g_areas, 16);
    g_cur = 0;
    g_pos = g_nAreas ? g_areas[0].lo : 0;
    std::string line;
    for (int i = 0; i < g_nAreas; ++i) {
        char b[96];
        snprintf(b, sizeof(b), " %s [%p, %u KB]", AreaName(g_areas[i].id).c_str(), reinterpret_cast<void*>(g_areas[i].lo),
                 static_cast<unsigned>((g_areas[i].hi - g_areas[i].lo) >> 10));
        line += b;
    }
    if (line != g_areaLine) {
        g_areaLine = line;
        KLOG_INFO("heapwatch: area heaps now:%s", line.empty() ? " none" : line.c_str());
    }
    for (int n = 0; n < 4; ++n) {
        const uintptr_t a = g_slot[n].addr.load();
        if (a && !InLoadedArea(a)) Disarm(n, "its area is no longer loaded");
        else if (a && g_slot[n].hits.load() >= 6) Disarm(n, "enough writes seen");
    }
}

void Scan() {
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    QueryPerformanceFrequency(&f);
    const LONGLONG maxTicks = static_cast<LONGLONG>(f.QuadPart * kMaxMs / 1000.0);
    size_t budget = kBudget;
    bool started = false;
    while (budget) {
        QueryPerformanceCounter(&t1);
        if (t1.QuadPart - t0.QuadPart > maxTicks) break;
        if (g_cur >= g_nAreas) {
            if (started) return;  // at most one new pass per frame
            started = true;
            StartPass();
            if (!g_nAreas) return;
        }
        const Area& a = g_areas[g_cur];
        if (g_pos >= a.hi) {
            if (++g_cur < g_nAreas) g_pos = g_areas[g_cur].lo;
            continue;
        }
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(reinterpret_cast<void*>(g_pos), &mbi, sizeof(mbi))) {
            g_pos = a.hi;
            continue;
        }
        const uintptr_t regionEnd = std::min(a.hi, reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize);
        const uintptr_t end = std::min(regionEnd, g_pos + std::min(budget, kChunk));
        const bool readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                              (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE |
                                              PAGE_EXECUTE_READ));
        if (readable) {
            ScanRange(g_pos, end, a);
            g_bytes += end - g_pos;
            budget -= std::min(budget, static_cast<size_t>(end - g_pos));
        } else {
            budget -= std::min(budget, size_t(4096));
        }
        g_pos = end;
    }
    QueryPerformanceCounter(&t1);
    const double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    g_msTotal += ms;
    g_msMax = std::max(g_msMax, ms);
    ++g_frames;
    if (ms > 1.0) g_pause = std::min(600, static_cast<int>(ms * 20));
}

// --- Update-list guard

using UpdateLists_t = void(__fastcall*)(uint8_t* manager, void* arg, uint32_t first, uint32_t count);
UpdateLists_t oUpdateLists;

struct Region {
    uintptr_t lo, hi;
};
Region g_ok[16];  // readable regions seen during this call (refilled every call: memory can be released between frames)
int g_okN = 0;
uint64_t g_unlinked = 0;

bool NodeReadable(uintptr_t n) {  // the node and its object: [n - 0x20, n + 0x10)
    const uintptr_t lo = n - 0x20, hi = n + 0x10;
    for (int i = 0; i < g_okN; ++i)
        if (lo >= g_ok[i].lo && hi <= g_ok[i].hi) return true;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(reinterpret_cast<void*>(lo), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
        !(mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE)))
        return false;
    const Region r{reinterpret_cast<uintptr_t>(mbi.BaseAddress), reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize};
    if (hi > r.hi) return false;
    g_ok[g_okN < 16 ? g_okN++ : 15] = r;
    return true;
}

bool BadNode(uintptr_t n) {
    if (!n || (n & 7) || !NodeReadable(n)) return true;
    return *reinterpret_cast<const uintptr_t*>(n - 0x20) - g_base >= g_size;  // the object's vtable is not in the exe
}

uintptr_t& Prev(uintptr_t n) { return *reinterpret_cast<uintptr_t*>(n); }
uintptr_t& Next(uintptr_t n) { return *reinterpret_cast<uintptr_t*>(n + 8); }

// `bad` follows `prev` in list `i`. Its successor is the node whose prev is still `bad`: found from the tail backwards.
uintptr_t Unlink(uintptr_t sent, uintptr_t prev, uintptr_t bad, uint32_t i) {
    uintptr_t m = sent, p = Prev(sent);
    for (int steps = 0; p != bad; ++steps) {
        if (p == sent || p == prev || BadNode(p) || steps > 200000) {
            m = 0;
            break;
        }
        m = p;
        p = Prev(p);
    }
    ++g_unlinked;
    const uintptr_t vt = NodeReadable(bad) ? *reinterpret_cast<const uintptr_t*>(bad - 0x20) : 0;
    if (m) {
        Next(prev) = m;
        Prev(m) = prev;
        KLOG_INFO("guard: update list %u held %p, an object that is gone (vtable %p): unlinked, the list goes on at %p",
                  i, reinterpret_cast<void*>(bad - 0x20), reinterpret_cast<void*>(vt), reinterpret_cast<void*>(m));
        return m;
    }
    Next(prev) = sent;
    Prev(sent) = prev;
    KLOG_INFO("guard: update list %u held %p, an object that is gone (vtable %p), and the rest of the list can't be "
              "followed: list ended there (objects after it stop updating)",
              i, reinterpret_cast<void*>(bad - 0x20), reinterpret_cast<void*>(vt));
    return sent;
}

void __fastcall hkUpdateLists(uint8_t* manager, void* arg, uint32_t first, uint32_t count) {
    g_okN = 0;
    for (uint32_t i = first; i < first + count && i < 32; ++i) {
        const uintptr_t sent = reinterpret_cast<uintptr_t>(manager) + 8 + 16 * i;
        uintptr_t prev = sent, n = Next(sent);
        for (int steps = 0; n != sent && steps < 200000; ++steps) {
            if (BadNode(n)) {
                n = Unlink(sent, prev, n, i);
                continue;
            }
            prev = n;
            n = Next(n);
        }
    }
    oUpdateLists(manager, arg, first, count);
}

}  // namespace

bool Install() {
    BuildIndex();
    if (g_vtables.size() < 1000) {
        KLOG_INFO("heapwatch: only %zu vtables found in the exe, not watching", g_vtables.size());
        return false;
    }
    if (!AddVectoredExceptionHandler(1, &OnException)) {
        KLOG_INFO("heapwatch: could not add the watchpoint handler, not watching");
        return false;
    }
    g_ready = true;
    if (hooks::HookAddress(reinterpret_cast<void*>(game::Addr(game::kUpdateLists)), reinterpret_cast<void*>(&hkUpdateLists),
                           reinterpret_cast<void**>(&oUpdateLists), "entity update lists"))
        KLOG_INFO("guard: the entity update lists are checked before each update (objects that are gone are unlinked)");
    KLOG_INFO("heapwatch: %zu vtables indexed; once this game hosts a session, it scans the loaded areas' heaps (up to %zu KB and %.2f ms per "
              "frame) for vtable pointers off by +0x10000 (the stray write behind the map object crashes)",
              g_vtables.size(), kBudget >> 10, kMaxMs);
    return true;
}

void Tick(bool hosting) {
    if (!g_ready) return;
    static uint64_t loggedUnlinks = 0;
    if (g_unlinked != loggedUnlinks && g_unlinked % 10 == 0) {  // each one is logged; a running total every 10
        loggedUnlinks = g_unlinked;
        KLOG_INFO("guard: %llu objects that were gone unlinked from the update lists so far", static_cast<unsigned long long>(g_unlinked));
    }
    if (!g_on) {
        if (!hosting) return;
        g_on = true;
        KLOG_INFO("heapwatch: this game hosts a session: scanning starts (a guest's game never scans)");
    }
    if (g_pause > 0) {
        --g_pause;
        ++g_pausedFrames;
    } else {
        Scan();
    }
    DrainHits();
    static uint64_t next = GetTickCount64() + 60000;
    if (GetTickCount64() >= next) {
        next = GetTickCount64() + 60000;
        KLOG_INFO("heapwatch: %llu passes, %llu MB scanned, %llu found so far (%llu not logged); scan time per frame: "
                  "average %.3f ms, longest %.3f ms, %llu frames paused", static_cast<unsigned long long>(g_passes),
                  static_cast<unsigned long long>(g_bytes >> 20), static_cast<unsigned long long>(g_found),
                  static_cast<unsigned long long>(g_quiet), g_frames ? g_msTotal / g_frames : 0.0, g_msMax,
                  static_cast<unsigned long long>(g_pausedFrames));
        g_msTotal = 0, g_msMax = 0, g_frames = 0, g_pausedFrames = 0;
    }
}

}  // namespace kindred::heapwatch
