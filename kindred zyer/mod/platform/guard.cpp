// Fault containment. See guard.h for the contract.
//
// HOW CONTAINMENT WORKS
//
// MSVC / clang-cl: a plain __try/__except around fn(ctx), with a filter that accepts only the hardware
// fault codes listed in IsContained().
//
// MinGW-w64 x64 (GCC has no __try): kindred_guard_seh_call below is a tiny hand-written assembly function
// that registers a real SEH frame for itself: `.seh_handler __C_specific_handler, @except` plus a one-entry
// scope table { begin, end, filter, landing }. That is byte-for-byte what MSVC emits for __try/__except, and
// the OS treats it the same way:
//   1. A fault inside fn is dispatched by RtlDispatchException, which walks the frames from the fault upward.
//      Handlers of inner frames (the game's own __try/__except, kernelbase's OutputDebugString handler, ...)
//      are asked first, so exceptions the code inside handles itself keep working.
//   2. When the search reaches our frame, __C_specific_handler calls kindred_guard_seh_filter. It returns
//      EXECUTE_HANDLER only for the contained fault codes; everything else continues the search untouched.
//   3. __C_specific_handler then calls RtlUnwindEx(our frame, landing): the OS unwinds every frame in
//      between using their .pdata (restoring non-volatile registers, running their termination handlers),
//      and resumes at the landing label with our stack pointer and rax = exception code.
//
// Why not a vectored exception handler (VEH) + setjmp/longjmp or CONTEXT redirection, as first considered:
//   - VEHs run BEFORE frame-based handlers. A VEH would steal faults that game/Steam/system code inside fn
//     expects to handle with its own __try (e.g. probing reads, OutputDebugString's DBG_PRINTEXCEPTION).
//   - Longjmp-ing out of a VEH abandons RtlDispatchException mid-way (vectored-handler list reference and,
//     on older Windows, its lock), and skips the unwind of intermediate frames entirely.
//   - Redirecting the CONTEXT (Rip/Rsp) restores only what we saved ourselves; non-volatile registers
//     changed by the intermediate frames are not restored unless we save all of them, and still no unwind.
//   - A VEH is process-global state that must be removed before the DLL unloads; an SEH frame exists only
//     while the call runs, so there is no global state to leak and nesting falls out naturally.
// GCC-compiled frames between our frame and the fault are transparent: libgcc's _GCC_specific_handler
// returns ExceptionContinueSearch for non-GCC exception codes in both phases (gcc/libgcc/unwind-seh.c), so
// no std::terminate from noexcept frames, but also no C++ destructors for those frames (documented in guard.h).
//
// The filter runs on the faulting thread's (possibly exhausted, after a stack overflow) stack, so it does the
// bare minimum: no logging, no allocation, no TLS (MinGW's thread_local is emutls, which can malloc). It
// writes the fault into a record whose address the asm frame keeps at [establisher frame + 32]. Logging
// happens in CallEx after the unwind, on the normal stack.
//
// Stack overflow: after the unwind, _resetstkoflw() (msvcrt.dll / UCRT, available to both toolchains)
// re-arms the thread's guard page. If that fails the overflow was still contained, but the next overflow on
// that thread would end the process; that is logged as an error.
#include "platform/guard.h"

#include <windows.h>
#include <malloc.h>  // _resetstkoflw

#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

#include "platform/log.h"

namespace kindred::guard {

namespace {

// Filled by the filter; read after the unwind. Plain data only.
struct FaultRecord {
    uint32_t code;
    uint32_t access;
    uintptr_t address;
    uintptr_t dataAddress;
};

std::atomic<uint64_t> g_faultCount{0};

bool IsContained(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_GUARD_PAGE:  // only reaches us for non-stack guard pages, i.e. a bad read
        case EXCEPTION_DATATYPE_MISALIGNMENT:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_STACK_OVERFLOW:
            return true;
        default:
            // Not ours: C++ exceptions (0xE06D7363, GCC 0x20474343), breakpoints, single steps,
            // DBG_PRINTEXCEPTION_C / thread-naming (debugger), custom codes, FP exceptions.
            return false;
    }
}

// Shared by both toolchains' filters. Must stay leaf-like: tiny stack, no calls that can fault or allocate.
LONG Filter(const EXCEPTION_POINTERS* ep, FaultRecord* rec) {
    if (!ep || !ep->ExceptionRecord || !rec) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    if (!IsContained(er->ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;
    rec->code = er->ExceptionCode;
    rec->address = reinterpret_cast<uintptr_t>(er->ExceptionAddress);
    rec->access = 0;
    rec->dataAddress = 0;
    if ((er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || er->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        er->NumberParameters >= 2) {
        rec->access = static_cast<uint32_t>(er->ExceptionInformation[0]);
        rec->dataAddress = static_cast<uintptr_t>(er->ExceptionInformation[1]);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace
}  // namespace kindred::guard

#if defined(_MSC_VER)

namespace kindred::guard {
namespace {
// No C++ objects with destructors in here (C2712).
bool RawCall(void (*fn)(void*), void* ctx, FaultRecord* rec) {
    __try {
        fn(ctx);
        return true;
    } __except (Filter(GetExceptionInformation(), rec)) {
        return false;
    }
}
}  // namespace
}  // namespace kindred::guard

#elif defined(__MINGW64__) && defined(__x86_64__)

// Called by __C_specific_handler as the scope's filter: LONG filter(EXCEPTION_POINTERS*, establisher frame).
extern "C" LONG kindred_guard_seh_filter(EXCEPTION_POINTERS* ep, void* establisherFrame) {
    // The asm frame stores the record pointer at [rsp+32] after its prologue; rsp after the prologue is the
    // establisher frame (no frame register).
    auto* rec = *reinterpret_cast<kindred::guard::FaultRecord**>(static_cast<char*>(establisherFrame) + 32);
    return kindred::guard::Filter(ep, rec);
}

// int kindred_guard_seh_call(void (*fn)(void*) /*rcx*/, void* ctx /*rdx*/, FaultRecord* rec /*r8*/)
// Returns 1 if fn returned, 0 if a contained fault unwound to the landing label.
//   entry: rsp = 8 mod 16; sub 40 -> 16-aligned for the call, [rsp..rsp+31] = callee shadow space,
//   [rsp+32] = rec (read by the filter). Both epilogues are in the canonical "add rsp, imm; ret" form the
//   x64 unwinder expects. The nop after the call keeps the return address inside [begin, end).
extern "C" int kindred_guard_seh_call(void (*fn)(void*), void* ctx, kindred::guard::FaultRecord* rec);
__asm__(
    "\t.text\n"
    "\t.p2align 4\n"
    "\t.globl kindred_guard_seh_call\n"
    "\t.def kindred_guard_seh_call; .scl 2; .type 32; .endef\n"
    "\t.seh_proc kindred_guard_seh_call\n"
    "kindred_guard_seh_call:\n"
    "\tsubq $40, %rsp\n"
    "\t.seh_stackalloc 40\n"
    "\t.seh_endprologue\n"
    "\tmovq %r8, 32(%rsp)\n"
    "\tmovq %rcx, %rax\n"
    "\tmovq %rdx, %rcx\n"
    ".Lkindred_guard_begin:\n"
    "\tcallq *%rax\n"
    "\tnop\n"
    ".Lkindred_guard_end:\n"
    "\tmovl $1, %eax\n"
    "\taddq $40, %rsp\n"
    "\tret\n"
    ".Lkindred_guard_landing:\n"
    "\txorl %eax, %eax\n"
    "\taddq $40, %rsp\n"
    "\tret\n"
    "\t.seh_handler __C_specific_handler, @except\n"
    "\t.seh_handlerdata\n"
    "\t.long 1\n"
    "\t.rva .Lkindred_guard_begin, .Lkindred_guard_end, kindred_guard_seh_filter, .Lkindred_guard_landing\n"
    "\t.text\n"
    "\t.seh_endproc\n");

namespace kindred::guard {
namespace {
bool RawCall(void (*fn)(void*), void* ctx, FaultRecord* rec) { return kindred_guard_seh_call(fn, ctx, rec) != 0; }
}  // namespace
}  // namespace kindred::guard

#else
#error "guard: fault containment needs MSVC/clang-cl SEH or MinGW-w64 x86_64"
#endif

namespace kindred::guard {

namespace {

// Log each distinct (what, fault address) once. Fixed table, no allocation; when full, keep logging
// (rate-limited by the caller disabling the feature anyway).
constexpr size_t kSeenMax = 128;
struct Seen {
    char what[48];
    uintptr_t address;
};
SRWLOCK g_seenLock = SRWLOCK_INIT;
Seen g_seen[kSeenMax];
size_t g_seenCount = 0;

bool FirstTime(const char* what, uintptr_t address) {
    bool first = true;
    AcquireSRWLockExclusive(&g_seenLock);
    for (size_t i = 0; i < g_seenCount; ++i) {
        if (g_seen[i].address == address && !strncmp(g_seen[i].what, what, sizeof(g_seen[i].what) - 1)) {
            first = false;
            break;
        }
    }
    if (first && g_seenCount < kSeenMax) {
        Seen& s = g_seen[g_seenCount++];
        snprintf(s.what, sizeof(s.what), "%s", what);
        s.address = address;
    }
    ReleaseSRWLockExclusive(&g_seenLock);
    return first;
}

void Report(const char* what, const FaultRecord& rec) {
    if (!FirstTime(what, rec.address)) return;
    char where[512];
    log::DescribeAddress(reinterpret_cast<const void*>(rec.address), where, sizeof(where));
    if (rec.code == EXCEPTION_ACCESS_VIOLATION || rec.code == EXCEPTION_IN_PAGE_ERROR) {
        const char* kind = rec.access == 1 ? "writing" : rec.access == 8 ? "executing" : "reading";
        KLOG_ERROR("guard: %s: %s (0x%08lX) at %s, %s 0x%llx", what, CodeName(rec.code),
                   static_cast<unsigned long>(rec.code), where, kind,
                   static_cast<unsigned long long>(rec.dataAddress));
    } else {
        KLOG_ERROR("guard: %s: %s (0x%08lX) at %s", what, CodeName(rec.code), static_cast<unsigned long>(rec.code),
                   where);
    }
}

bool ProtectionReadable(DWORD protect) {
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = protect & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool ProtectionWritable(DWORD protect) {
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = protect & 0xFF;
    return base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

// Walks every region [p, p+size) touches.
template <typename Pred>
bool RangeOk(const void* p, size_t size, Pred ok) {
    if (!p) return false;
    const uintptr_t begin = reinterpret_cast<uintptr_t>(p);
    if (size == 0) size = 1;
    const uintptr_t last = begin + (size - 1);
    if (last < begin) return false;  // wraps around
    uintptr_t cur = begin;
    for (;;) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT || !ok(mbi.Protect)) return false;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;  // exclusive
        if (regionEnd == 0 || regionEnd - 1 >= last) return true;  // regionEnd == 0: top of address space
        if (regionEnd <= cur) return false;                        // no progress: refuse
        cur = regionEnd;
    }
}

struct CopyArgs {
    void* dst;
    const void* src;
    size_t n;
};

void CopyFn(void* c) {
    const auto* a = static_cast<const CopyArgs*>(c);
    // volatile byte loop for tiny sizes is not needed: memcpy faults the same way and is contained.
    memcpy(a->dst, a->src, a->n);
}

}  // namespace

const char* CodeName(uint32_t code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        case EXCEPTION_GUARD_PAGE: return "guard page violation";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "datatype misalignment";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
        case EXCEPTION_INT_OVERFLOW: return "integer overflow";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
        case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "noncontinuable exception";
        case EXCEPTION_INVALID_DISPOSITION: return "invalid disposition";
        case EXCEPTION_BREAKPOINT: return "breakpoint";
        case 0xC0000409: return "stack buffer overrun / fast fail";
        case 0xC0000374: return "heap corruption";
        case 0xE06D7363: return "C++ exception (MSVC)";
        case 0x20474343: return "C++ exception (GCC)";
        default: return "exception";
    }
}

bool IsReadable(const void* p, size_t size) { return RangeOk(p, size, ProtectionReadable); }
bool IsWritable(void* p, size_t size) { return RangeOk(p, size, ProtectionWritable); }

bool CallEx(const char* what, void (*fn)(void* ctx), void* ctx, Fault* fault) {
    if (!fn) return false;
    if (!what) what = "?";
    FaultRecord rec = {};
    if (RawCall(fn, ctx, &rec)) return true;

    g_faultCount.fetch_add(1, std::memory_order_relaxed);
    Report(what, rec);
    if (rec.code == EXCEPTION_STACK_OVERFLOW) {
        // We're back in our own frame, far above the exhausted region: re-arm the guard page.
        if (_resetstkoflw()) {
            KLOG_WARN("guard: %s: stack guard page restored after the overflow", what);
        } else {
            KLOG_ERROR("guard: %s: could not restore the stack guard page; another stack overflow on this thread "
                       "(%lu) would end the process", what, GetCurrentThreadId());
        }
    }
    if (fault) {
        fault->code = rec.code;
        fault->address = rec.address;
        fault->dataAddress = rec.dataAddress;
        fault->access = rec.access;
    }
    return false;
}

bool Call(const char* what, void (*fn)(void* ctx), void* ctx) { return CallEx(what, fn, ctx, nullptr); }

uint64_t FaultCount() { return g_faultCount.load(std::memory_order_relaxed); }

bool ReadBytes(const void* src, void* out, size_t size) {
    if (size == 0) return src != nullptr;
    if (!out || !IsReadable(src, size)) return false;
    // Copy into a scratch buffer first so `out` is untouched if the copy faults half-way.
    alignas(16) unsigned char stack[512];
    unsigned char* tmp = stack;
    unsigned char* heap = nullptr;
    if (size > sizeof(stack)) {
        heap = new (std::nothrow) unsigned char[size];
        if (!heap) return false;
        tmp = heap;
    }
    CopyArgs args{tmp, src, size};
    const bool ok = Call("guarded read", &CopyFn, &args);
    if (ok) memcpy(out, tmp, size);
    delete[] heap;
    return ok;
}

bool WriteBytes(void* dst, const void* src, size_t size) {
    if (size == 0) return dst != nullptr;
    if (!src || !IsWritable(dst, size)) return false;
    CopyArgs args{dst, src, size};
    return Call("guarded write", &CopyFn, &args);
}

void* Chase(const void* base, std::initializer_list<size_t> offsets) {
    const void* p = base;
    for (size_t o : offsets) {
        if (!p) return nullptr;
        void* next = nullptr;
        if (!Read(p, o, next)) return nullptr;
        p = next;
    }
    return const_cast<void*>(p);
}

}  // namespace kindred::guard
