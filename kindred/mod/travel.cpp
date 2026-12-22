// Host crashes came right after travelling with guests present (tests 19 and 21). Every journey is refused where the
// game itself can refuse it, before anything has started. Never touched: the load function all journeys share
// (exe+0x1C2A80), because joining, going home and dying use it too. Static findings, 22 Dec 2026. (verify in game)
#include "travel.h"

#include <windows.h>

#include <cstdint>

#include "game.h"
#include "hooks.h"
#include "log.h"
#include "notice.h"
#include "session.h"

namespace kindred::travel {
namespace {

template <typename T>
T At(const void* p, size_t offset) { return *reinterpret_cast<const T*>(static_cast<const char*>(p) + offset); }

void Refuse(const char* what) {
    KLOG_INFO("travel: %s refused, a co-op session is on", what);
    notice::Refused("You can't travel during co-op. Leave the session first.");
}

// The travel list's "confirm". Returning without calling it is what the game does for a greyed-out row: the menu stays.
using Confirm_t = uintptr_t(__fastcall*)(void* list);
Confirm_t oBonfireTravel;
uintptr_t __fastcall hkBonfireTravel(void* list) {
    if (!session::CoopActive()) return oBonfireTravel(list);
    Refuse("bonfire travel");
    return 0;
}

// "May the homeward miracle be cast now?" No = the game's own failed cast, nothing is used up. The game already says no
// once a guest has arrived; this covers the time before.
using Castable_t = bool(__fastcall*)();
Castable_t oHomewardCastable;
bool __fastcall hkHomewardCastable() { return !session::CoopActive() && oHomewardCastable(); }

// "Offer New Game+ at this bonfire?"
using Offer_t = bool(__fastcall*)(void* menu);
Offer_t oOfferNewGamePlus;
bool __fastcall hkOfferNewGamePlus(void* menu) { return !session::CoopActive() && oOfferNewGamePlus(menu); }

// "Yes" in the New Game+ question, if a session started while it was open: answered with the game's own "No".
using Answer_t = void(__fastcall*)(void* menu);
Answer_t oNewGamePlusYes;
void __fastcall hkNewGamePlusYes(void* menu) {
    if (!session::CoopActive()) return oNewGamePlusYes(menu);
    Refuse("New Game+");
    reinterpret_cast<Answer_t>(game::Addr(game::kNewGamePlusNo))(menu);
}

// Queues a journey of this player. Request +0x04 = type: 2 bonfire (refused above), 3 story script, 5 item or spell.
using Warp_t = uintptr_t(__fastcall*)(void* queue, const void* request);
Warp_t oWarp;
uintptr_t __fastcall hkWarp(void* queue, const void* request) {
    const int type = At<int32_t>(request, 0x04);
    if (session::CoopActive()) {
        if (type == 5) {  // skipping is safe: during a session the game ignores these itself
            Refuse("an item or spell journey");
            return 0;
        }
        // Too late to refuse a story journey: the script may already have hidden the player or closed the way back.
        KLOG_INFO("travel: a journey of type %d starts DURING a co-op session (map %08x)", type, At<uint32_t>(request, 0x08));
        notice::Show("This journey can't be shared. The co-op session may end.");
    }
    return oWarp(queue, request);
}

}  // namespace

bool Install() {
    auto hook = [](uintptr_t rva, auto* detour, auto* original, const char* name) {
        return hooks::HookAddress(reinterpret_cast<void*>(game::Addr(rva)), reinterpret_cast<void*>(detour),
                                  reinterpret_cast<void**>(original), name);
    };
    bool ok = hook(game::kBonfireTravel, &hkBonfireTravel, &oBonfireTravel, "bonfire travel");
    ok = hook(game::kHomewardCastable, &hkHomewardCastable, &oHomewardCastable, "homeward castable") && ok;
    ok = hook(game::kOfferNewGamePlus, &hkOfferNewGamePlus, &oOfferNewGamePlus, "offer new game+") && ok;
    ok = hook(game::kNewGamePlusYes, &hkNewGamePlusYes, &oNewGamePlusYes, "New Game+ yes") && ok;
    ok = hook(game::kWarp, &hkWarp, &oWarp, "queue a journey") && ok;
    return ok;
}

bool Pending() {
    const auto* gm = *reinterpret_cast<const char* const*>(game::Addr(game::kGameManager));
    const auto* events = gm ? At<const char*>(gm, 0x70) : nullptr;
    if (!events) return false;
    const auto* bonfires = At<const char*>(events, 0x58);
    const auto* queue = At<const char*>(events, 0x70);
    return (bonfires && (At<uint8_t>(bonfires, 0x67) || At<int32_t>(bonfires, 0x40) == 4)) ||  // chosen; travelling
           (queue && At<int32_t>(queue, 0x40) != 0);                                           // queued or loading
}

}  // namespace kindred::travel
