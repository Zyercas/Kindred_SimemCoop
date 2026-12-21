// Addresses in DarkSoulsII.exe 1.03 (see docs/re-map.md). Only that build is supported.
#pragma once
#include <cstdint>

namespace kindred::game {

constexpr uint32_t kBuildTimestamp = 0x6322EF1D;  // PE timestamp of DarkSoulsII.exe 1.03

constexpr uintptr_t kNetHolder = 0x1616CF8;          // global; holder->[0] is the NetSessionManager
constexpr uintptr_t kCreateHostSession = 0x51F340;   // bool(NetSessionManager*, 0): create the host's session
constexpr uintptr_t kVtLobbyCreated = 0x11B0F70;     // CCallResult<SteamSessionLight, LobbyCreated_t> vtable
constexpr uintptr_t kVtLobbyEnter = 0x11B0F90;       // CCallResult<SteamSessionLight, LobbyEnter_t> vtable
constexpr uintptr_t kVtSteamSessionLight = 0x11B1058; // the session object; method 4 = get session key
constexpr uintptr_t kSearchResultCtor = 0xA3EFC0;    // session key (NRSessionSearchResult) constructor
constexpr uintptr_t kSearchResultDtor = 0xA3F0B0;
constexpr uintptr_t kSerializeKey = 0xA3FC20;        // bool(session info, stream)
constexpr uintptr_t kReadSessionInfo = 0x2511B0;     // bool(session info, {begin, end}, offset)
constexpr uintptr_t kStreamCtor = 0x84AE30;          // DLMemoryOutputStream(stream, buffer, size)
constexpr uintptr_t kStreamWrite = 0x84AF50;         // size_t(stream, src, n)
constexpr uintptr_t kGuestValues = 0x2AAA60;         // builds the guest's seven values (out, sign type, flag, flag)
constexpr uintptr_t kGuestFactory = 0x2C6330;        // creates the guest controller (mgr, session info, values, extra)
constexpr uintptr_t kHostFactory = 0x2C5F30;         // creates the host controller (mgr, guest ID, summon, position)
constexpr uintptr_t kLeaveSession = 0x5205D0;        // void(NetSessionManager*): ends the current session
constexpr uintptr_t kJoinWithKey = 0x520450;         // bool(NetSessionManager*, session info): start joining
constexpr uintptr_t kGuestEndRequest = 0x2C2820;     // NetSummonJoinMultiplayCtrl method 6 (ctrl, reason)
constexpr uintptr_t kGuestEvent = 0x2C2A80;          // NetSummonJoinMultiplayCtrl method 5 (ctrl, data): state 2 -> 3
constexpr uintptr_t kVtCbLobbyChatUpdate = 0x11B0FD0; // CCallback<SteamSessionLight, LobbyChatUpdate_t>
constexpr uintptr_t kVtCbP2PRequest = 0x11B0FF0;      // CCallback<SteamSessionLight, P2PSessionRequest_t>
constexpr uintptr_t kVtCbP2PFail = 0x11B1010;         // CCallback<SteamSessionLight, P2PSessionConnectFail_t>
constexpr uintptr_t kVtJoinCtrl = 0x10D7BD8;         // NetSummonJoinMultiplayCtrl (guest)
constexpr uintptr_t kVtAcceptCtrl = 0x10D7998;       // NetSummonAcceptMultiplayCtrl (host)

// Area event conditions about multiplayer: evaluate methods (vtable slot 1), bool(condition*).
constexpr uintptr_t kEvIsMultiPlay = 0x46FE70;       // EventConditionNet_IsMultiPlay: want at +0x10
constexpr uintptr_t kEvIsHost = 0x46FDC0;            // EventConditionNet_IsHost: want +0x10, mode +0x11
constexpr uintptr_t kEvIsHostDead = 0x46FE10;        // EventConditionNet_IsHostDead: want +0x10
constexpr uintptr_t kEvIsOffline = 0x46FF20;         // EventConditionNet_IsOffline: want +0x10
constexpr uintptr_t kEvInsideZone = 0x46FB80;        // EventConditionMap_IsPlayerInsideMultiPlayZone: zone +0x10, want +0x14
constexpr uintptr_t kEvPlayerCount = 0x46FCB0;       // EventConditionNet_CompareMultiPlayNum: +0x10..+0x1C

// Public RE for 1.03 (community tables; .pdata function starts checked against the exe, behaviour unverified in game).
constexpr uintptr_t kGameManager = 0x16148F0;        // global GameManagerImp*
constexpr uintptr_t kSendEveryoneHome = 0x2C9220;    // guest "everyone go home" (mgr, reason)
constexpr uintptr_t kPhantomReturnAfterBoss = 0x191BB0;
constexpr uintptr_t kEventFlagSet = 0x4750B0;        // (flag manager, id, value)

bool IsSupportedBuild();
uintptr_t Addr(uintptr_t rva);

}  // namespace kindred::game
