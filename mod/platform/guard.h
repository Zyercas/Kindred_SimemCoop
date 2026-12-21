// Fault containment for everything that touches the game's memory or calls the game's code.
//
// Rule (docs/architecture.md): mod code never dereferences a game pointer directly and never calls a
// game function directly. It goes through this header, so a wrong offset or a game state we didn't
// expect costs one feature, not the player's session.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <type_traits>

namespace kindred::guard {

// True if [p, p+size) is committed, readable memory right now (VirtualQuery over every region the range
// spans; PAGE_NOACCESS and PAGE_GUARD pages count as unreadable). Safe on any thread. Uncached: memory can
// change protection at any time, and a syscall per check is cheap at the rate the mod reads game memory.
bool IsReadable(const void* p, size_t size);
bool IsWritable(void* p, size_t size);

// Copies `size` bytes from game memory. Returns false (and leaves `out` untouched) on any fault.
// The range is validated first, and the copy itself additionally runs fault-contained (the memory can be
// freed by another thread between the check and the copy).
bool ReadBytes(const void* src, void* out, size_t size);
bool WriteBytes(void* dst, const void* src, size_t size);

template <typename T>
bool Read(const void* base, size_t offset, T& out) {
    if (!base) return false;
    return ReadBytes(static_cast<const char*>(base) + offset, &out, sizeof(T));
}

// Follows a pointer chain: base -> [base+o0] -> [..+o1] ... Returns nullptr on a null link or any fault.
void* Chase(const void* base, std::initializer_list<size_t> offsets);

// What a contained fault was.
struct Fault {
    uint32_t code = 0;          // EXCEPTION_ACCESS_VIOLATION, ...
    uintptr_t address = 0;      // instruction that faulted
    uintptr_t dataAddress = 0;  // access violation / in-page error: the address that was accessed
    uint32_t access = 0;        // access violation: 0 read, 1 write, 8 execute (DEP)
};

// Runs `fn(ctx)` and contains any access violation / illegal instruction / stack fault raised by it.
// Returns false if the call faulted; the fault, its address and `what` are logged once, and the
// caller must treat the feature that made the call as broken (see features::Disable).
//
// Contained: access violation, in-page error, guard-page violation, misalignment, illegal or privileged
// instruction, integer divide by zero, stack overflow. Everything else (C++ exceptions, breakpoints,
// debugger events, custom codes) passes through untouched, and so does any exception that a handler
// *inside* fn handles itself (the game's own __try/__except keep working: containment is an ordinary SEH
// frame, searched after the inner ones, exactly like __except).
//
// Implemented with __try/__except on MSVC/clang-cl, and with an assembly SEH frame using
// __C_specific_handler and a scope table on MinGW x64 (see guard.cpp for why not a vectored handler).
// Nesting is safe: the innermost Call catches. Calls are fine on any thread; game code only on the game thread.
// Limits: frames between Call and the fault are unwound, not returned from: their C++ destructors don't run
// (GCC) or may not run (MSVC /EHsc), and game locks they held stay held. That is why the calling feature must
// be disabled after a fault, not retried.
bool Call(const char* what, void (*fn)(void* ctx), void* ctx);

// Same as Call, and reports what was contained (`fault` untouched if fn returned normally).
bool CallEx(const char* what, void (*fn)(void* ctx), void* ctx, Fault* fault);

// Convenience wrapper for lambdas: guard::Invoke("create host session", [&] { result = create(nsm, 0); });
// Works with temporaries and with named (even const) callables.
template <typename F>
bool Invoke(const char* what, F&& f) {
    using Fn = std::remove_reference_t<F>;
    void* ctx = const_cast<void*>(static_cast<const volatile void*>(std::addressof(f)));
    return Call(what, [](void* c) { (*static_cast<Fn*>(c))(); }, ctx);
}

// Number of faults contained since start (all threads).
uint64_t FaultCount();

// "access violation", "stack overflow", ... ("exception" for anything unknown).
const char* CodeName(uint32_t code);

}  // namespace kindred::guard
