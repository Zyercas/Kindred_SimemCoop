// Structure offsets inside DarkSoulsII.exe 1.03 objects, and the Steamworks structs the game receives.
//
// Every number here comes from docs/re-map.md (static analysis of 1.03, plus the in-game tests noted there).
// Read these fields only through guard:: (guard::Read / guard::Chase), and check the object's type first
// with game::IsA when a vtable symbol exists. Entries marked "verify in game" are inferred, not observed.
#pragma once
#include <cstddef>
#include <cstdint>

namespace kindred::game::layout {

// --- Net manager holder: the global Sym::NetHolder (exe+0x1616CF8). re-map "Sessions".
constexpr size_t kHolderNetSessionManager = 0x00;  // NetSessionManager*            (confirmed)
constexpr size_t kHolderMultiplayManager = 0x18;   // multiplay (summon) manager*   (used by the factories; test4)

// --- NetSessionManager (vtable Sym::VtNetSessionManager). re-map "Starting co-op without the server".
constexpr size_t kNsmSessionHandle = 0x10;   // handle; its first field is the session object (SteamSessionLight).
                                             // "likely, check at runtime" -> verify in game (test3 used it OK)
constexpr size_t kNsmSystemState = 0xA0;     // session-system state
constexpr uint32_t kSystemStateReady = 5;    // CreateHostSession requires this (confirmed test2)
constexpr size_t kNsmHostJoinState = 0xA4;   // 0 idle, 1 hosting (CreateHostSession), 3 joining (JoinWithKey)
constexpr uint32_t kHostJoinIdle = 0;
constexpr uint32_t kHostJoinHosting = 1;
constexpr uint32_t kHostJoinJoining = 3;
constexpr size_t kNsmJoinValue0 = 0x78;      // JoinWithKey stores the session info's two 64-bit values here
constexpr size_t kNsmJoinValue1 = 0x80;

// --- Multiplay manager (holder +0x18).
constexpr size_t kMpmActiveController = 0x40;  // active NetSummon*MultiplayCtrl*, null if none (test4 log)

// --- NetSummonJoinMultiplayCtrl (guest; Sym::VtJoinCtrl). re-map "Co-op controllers".
constexpr size_t kJoinCtrlState = 0xF8;      // 12-state machine (method 4, jump table exe+0x2C3770)
constexpr size_t kJoinCtrlEndReason = 0x120; // reason stored by the guest end request (method 6)
constexpr int kJoinCtrlEndRequestSlot = 6;   // vtable slot of the guest end request (Sym::GuestEndRequest)
constexpr int kJoinCtrlUpdateSlot = 4;

// --- NetSummonAcceptMultiplayCtrl (host; Sym::VtAcceptCtrl).
constexpr size_t kAcceptCtrlSize = 0x1C0;    // allocation size in the host factory
constexpr int kAcceptCtrlUpdateSlot = 5;

// --- DLNRD::SteamSessionLight (Sym::VtSteamSessionLight). re-map "How the game creates and joins Steam sessions".
constexpr int kSslGetSessionKeySlot = 4;     // method 4: (session, out NRSessionSearchResult*, uint8 flag)
constexpr int kSslCreateSlot = 18;
constexpr int kSslJoinSlot = 19;
constexpr int kSslLeaveSlot = 23;
constexpr size_t kSslJoinPending = 0xE8;     // join sets this to 1
constexpr size_t kSslSessionId = 0x320;
constexpr size_t kSslLock = 0x380;
constexpr size_t kSslLobbyId = 0x3F0;        // uint64 Steam lobby ID (the "session key"); cleared on leave
constexpr size_t kSslLobbyIdCopy = 0x3F8;
constexpr size_t kSslLobbyCreatedResult = 0x458;  // CCallResult<SteamSessionLight, LobbyCreated_t>
constexpr size_t kSslLobbyEnterResult = 0x488;    // CCallResult<SteamSessionLight, LobbyEnter_t>

// --- Steamworks CCallResult<T, P> (Sym::VtLobbyCreated / Sym::VtLobbyEnter).
constexpr size_t kCallResultApiCall = 0x10;  // SteamAPICall_t the object is waiting for
constexpr int kCallResultRunWithCallSlot = 0;  // Run(param, ioFailure, call)
constexpr int kCallResultRunSlot = 1;          // Run(param)

// --- Steamworks callback structs (Steamworks SDK, 8-byte packing on Win64).
constexpr size_t kLobbyCreatedResult = 0;    // LobbyCreated_t::m_eResult (int32, 1 = k_EResultOK)
constexpr size_t kLobbyCreatedLobbyId = 8;   // LobbyCreated_t::m_ulSteamIDLobby (uint64)
constexpr size_t kLobbyEnterLobbyId = 0;     // LobbyEnter_t::m_ulSteamIDLobby (uint64)
constexpr size_t kLobbyEnterPermissions = 8; // LobbyEnter_t::m_rgfChatPermissions (uint32)
constexpr size_t kLobbyEnterLocked = 12;     // LobbyEnter_t::m_bLocked (bool)
constexpr size_t kLobbyEnterResponse = 16;   // LobbyEnter_t::m_EChatRoomEnterResponse (uint32, 1 = success)
constexpr int32_t kEResultOK = 1;
constexpr uint32_t kChatRoomEnterSuccess = 1;

// --- Session info: NRSessionSearchResult ("session key") + two 64-bit values. re-map "Session info".
constexpr size_t kSearchResultSize = 0xA8;
constexpr size_t kSearchResultData = 0x58;   // data pointer (Steam: the 8-byte lobby ID)
constexpr size_t kSearchResultDataSize = 0x60;
constexpr size_t kSearchResultLock = 0x70;
constexpr size_t kSessionInfoValues = 0xA8;  // the two 64-bit values (meaning unknown; Kindred writes 0)
constexpr size_t kSessionInfoSize = 0xB8;
constexpr size_t kSessionInfoMaxBytes = 163; // the game's serialized form is at most this long (63 for a lobby)
// Scratch sizes Kindred allocates for these game objects (larger than the real size, 16-aligned).
constexpr size_t kSessionInfoScratch = 0x100;

// --- DLMemoryOutputStream (Sym::StreamCtor / Sym::StreamWrite).
constexpr size_t kStreamBytesWritten = 0x30; // size_t: bytes written so far (test3)
constexpr size_t kStreamScratch = 0x100;     // scratch Kindred allocates for the stream object

// --- Guest factory inputs. re-map "Host controller inputs and the guest's seven values".
constexpr size_t kGuestValuesSize = 0x1A;    // seven values built by Sym::GuestValues
constexpr size_t kGuestValuesScratch = 0x40;
constexpr uint32_t kSignTypeWhite = 1;       // best guess for a normal white sign ("likely") -> verify in game

// --- Host factory inputs.
constexpr size_t kGuestIdChars = 16;         // SteamID64 as 16 lowercase hex digits (+ terminator)
struct HostSummon {                          // {sign type byte, slot +0x08, slot +0x10, 1}
    uint8_t signType;
    uint8_t pad[3];
    uint32_t slot8;   // summon slot record +0x08: unknown, 0 for now -> verify in game
    uint32_t slot10;  // summon slot record +0x10: unknown, 0 for now -> verify in game
    uint32_t flag;    // always 1 in the game
};
static_assert(sizeof(HostSummon) == 16, "HostSummon layout");

// --- Summon sign manager (server path; documented for later phases).
constexpr size_t kSignMgrSlots = 0x64;       // up to kSignMgrSlotCount records of kSignMgrSlotSize bytes
constexpr size_t kSignMgrSlotSize = 0x1C;
constexpr int kSignMgrSlotCount = 5;

}  // namespace kindred::game::layout
