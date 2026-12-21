// The game's area events decide fog walls, lock-in and boss rooms with event condition objects. Six of them
// ask about multiplayer (EventConditionNet_* and EventConditionMap_IsPlayerInsideMultiPlayZone); each has an
// evaluate method (vtable slot 1) taking the condition object and returning bool. These hooks log the first
// answer of every condition object and every change, so a test shows which checks drive what players see.
#include "events.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "game.h"
#include "hooks.h"
#include "log.h"

namespace kindred::events {
namespace {

using Check_t = bool(__fastcall*)(void* cond);

template <typename T>
T At(const void* cond, size_t off) {
    T v;
    std::memcpy(&v, static_cast<const uint8_t*>(cond) + off, sizeof v);
    return v;
}

std::mutex g_mutex;
std::unordered_map<const void*, bool> g_last;
int g_lines = 0;
constexpr int kMaxLines = 3000;
std::atomic<bool> g_solo{false};

// True for a condition object's first answer and every later change (until the line limit).
bool Changed(const void* cond, bool result, bool& fresh) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto [it, inserted] = g_last.try_emplace(cond, result);
    fresh = inserted;
    if (!inserted && it->second == result) return false;
    it->second = result;
    if (g_lines >= kMaxLines) return false;
    if (++g_lines == kMaxLines) KLOG_INFO("event: line limit reached, no more event checks logged");
    return true;
}

#define KINDRED_NOTE(cond, r, fmt, ...)                                                                      \
    do {                                                                                                     \
        bool fresh_;                                                                                         \
        if (Changed(cond, r, fresh_))                                                                        \
            KLOG_INFO("event: " fmt " @%p -> %s%s", __VA_ARGS__, cond, (r) ? "true" : "false",              \
                      fresh_ ? "" : " (changed)");                                                           \
    } while (0)

Check_t oIsMultiPlay, oIsHost, oIsHostDead, oIsOffline, oInsideZone, oPlayerCount;

bool __fastcall hkIsMultiPlay(void* cond) {
    const unsigned want = At<uint8_t>(cond, 0x10);
    const bool solo = g_solo.load();
    // Solo rules: answer as if there were no session (the original compares "in a session" with want).
    const bool r = solo ? want == 0 : oIsMultiPlay(cond);
    KINDRED_NOTE(cond, r, "IsMultiPlay(want %u)%s", want, solo ? " [solo rules]" : "");
    return r;
}

bool __fastcall hkIsHost(void* cond) {
    const bool r = oIsHost(cond);
    KINDRED_NOTE(cond, r, "IsHost(want %u, mode %u)", unsigned(At<uint8_t>(cond, 0x10)), unsigned(At<uint8_t>(cond, 0x11)));
    return r;
}

bool __fastcall hkIsHostDead(void* cond) {
    const bool r = oIsHostDead(cond);
    KINDRED_NOTE(cond, r, "IsHostDead(want %u)", unsigned(At<uint8_t>(cond, 0x10)));
    return r;
}

bool __fastcall hkIsOffline(void* cond) {
    const bool r = oIsOffline(cond);
    KINDRED_NOTE(cond, r, "IsOffline(want %u)", unsigned(At<uint8_t>(cond, 0x10)));
    return r;
}

bool __fastcall hkInsideZone(void* cond) {
    const bool r = oInsideZone(cond);
    KINDRED_NOTE(cond, r, "IsPlayerInsideMultiPlayZone(zone %d, want %u)", At<int32_t>(cond, 0x10),
                 unsigned(At<uint8_t>(cond, 0x14)));
    return r;
}

bool __fastcall hkPlayerCount(void* cond) {
    const bool r = oPlayerCount(cond);
    KINDRED_NOTE(cond, r, "CompareMultiPlayNum(%d, %d, %d, %u)", At<int32_t>(cond, 0x10), At<int32_t>(cond, 0x14),
                 At<int32_t>(cond, 0x18), unsigned(At<uint8_t>(cond, 0x1C)));
    return r;
}

bool Hook(uintptr_t rva, void* detour, Check_t* original, const char* name) {
    return hooks::HookAddress(reinterpret_cast<void*>(game::Addr(rva)), detour, reinterpret_cast<void**>(original), name);
}

}  // namespace

bool Install() {
    bool ok = Hook(game::kEvIsMultiPlay, reinterpret_cast<void*>(&hkIsMultiPlay), &oIsMultiPlay, "event IsMultiPlay");
    ok = Hook(game::kEvIsHost, reinterpret_cast<void*>(&hkIsHost), &oIsHost, "event IsHost") && ok;
    ok = Hook(game::kEvIsHostDead, reinterpret_cast<void*>(&hkIsHostDead), &oIsHostDead, "event IsHostDead") && ok;
    ok = Hook(game::kEvIsOffline, reinterpret_cast<void*>(&hkIsOffline), &oIsOffline, "event IsOffline") && ok;
    ok = Hook(game::kEvInsideZone, reinterpret_cast<void*>(&hkInsideZone), &oInsideZone, "event IsPlayerInsideMultiPlayZone") && ok;
    ok = Hook(game::kEvPlayerCount, reinterpret_cast<void*>(&hkPlayerCount), &oPlayerCount, "event CompareMultiPlayNum") && ok;
    return ok;
}

void ToggleSoloRules() {
    const bool on = !g_solo.load();
    g_solo = on;
    {
        // Log every condition's next answer again, so the log shows what the switch changed.
        std::lock_guard<std::mutex> lock(g_mutex);
        g_last.clear();
    }
    KLOG_INFO("F11: solo rules %s (area events %s a multiplayer session)", on ? "ON" : "OFF", on ? "no longer see" : "see");
    MessageBeep(on ? MB_OK : MB_ICONHAND);
}

}  // namespace kindred::events
