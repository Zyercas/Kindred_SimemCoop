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
constexpr uintptr_t kVtJoinCtrl = 0x10D7BD8;         // NetSummonJoinMultiplayCtrl (guest)
constexpr uintptr_t kVtAcceptCtrl = 0x10D7998;       // NetSummonAcceptMultiplayCtrl (host)

bool IsSupportedBuild();
uintptr_t Addr(uintptr_t rva);

}  // namespace kindred::game
