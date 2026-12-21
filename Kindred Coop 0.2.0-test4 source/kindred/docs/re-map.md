# Phase 1 map: DarkSoulsII.exe 1.03

Everything here was found by static analysis of the 64-bit Scholar of the First Sin exe, before any in-game testing.
Addresses are `exe+RVA` (image base `0x140000000`).

| | |
|---|---|
| File version | 1.0.3.0 |
| PE timestamp | `0x6322EF1D` |
| SHA-256 | `71a432ffb04178fb1c8b4a042f2189a38817ed6f3dedff37414d43917e11f537` |
| Code | main `.text` is stored unencrypted, so static analysis works directly. The exe also carries Steam's `.bind` wrapper section; the mod never touches it. |
| RTTI | 5,266 class names, 5,413 vtables, which is why the network code can be mapped by name. |

Confidence: **confirmed** = decompiled and the behaviour matches; **located** = class and vtable known, behaviour still to read.

Nothing in this file is trusted blindly at runtime: `game/symbols.cpp` verifies every address Kindred uses on first use
(signature, `.pdata` function start, RTTI vtable name or RIP-relative global) and logs `symbol <Name>: verified (...)`
or `FAILED`. A symbol that doesn't verify is simply off, and so is the feature that needs it.

## Sessions

| What | Where | Confidence |
|---|---|---|
| `NetSessionManager` vtable (22 methods) | `exe+0x10FB878`, constructor `exe+0x51EFC0` | confirmed |
| Net manager holder; field `+0x0` is the `NetSessionManager*` | global `exe+0x1616CF8` | confirmed |
| **Leave session**: closes the current session | `exe+0x5205D0` | confirmed |

The leave-session function is the one place every multiplayer session gets ended. Its 13 call sites:

| Caller | Class |
|---|---|
| `exe+0x2BDDB0` → `exe+0x2BE090` | `NetSummonAcceptMultiplayCtrl` method 5 (**host side of co-op**) |
| `exe+0x2C2820` | `NetSummonJoinMultiplayCtrl` method 6 (**guest side of co-op**, see below) |
| `exe+0x2C3630` → `exe+0x2C3900`, `exe+0x2C45B0` | `NetSummonJoinMultiplayCtrl` method 4 (guest update) |
| `exe+0x2B4380` | `LeaveSession` job |
| `exe+0x290880`, `exe+0x290040` → `exe+0x291390` | `NetSvrManager` methods 13 and 12 (official-server paths) |
| `exe+0x2B3B30`, `exe+0x2B90E0`, `exe+0x2B94B0`, `exe+0x2BA160` → `exe+0x2BB2E0` / `exe+0x2BA8D0` | arena duel controllers (not co-op) |
| `exe+0x514020` → `exe+0x2C9540` | not classified yet |

## Co-op controllers

| What | Where | Confidence |
|---|---|---|
| Host side: `NetSummonAcceptMultiplayCtrl` | vtable `exe+0x10D7998` (40 methods), constructor `exe+0x2BC3F0` | located |
| Guest side: `NetSummonJoinMultiplayCtrl` | vtable `exe+0x10D7BD8` (35 methods), constructor `exe+0x2C1620` | located |
| **Guest end request (reason code)** | `NetSummonJoinMultiplayCtrl` method 6, `exe+0x2C2820` | confirmed |

The guest end request takes a reason code and decides what happens to the phantom based on the controller's
state (field `+0xF8`). It stores the reason at `+0x120`:

- state 0–2 (still joining): store the reason, send a report, set state 11, leave the session
- state 3–6: any reason except 16 and 17 stores the reason and leaves the session
- state 7: reasons 8–11 are ignored; 13, 16, 17 and 20 go to controller method 20 with argument 3
  (a separate exit path); any other reason is stored

**This is the main hook for "never sent home":** intercept the reasons that mean boss killed, host died or
phantom died, and keep the session. What each reason number means is still open: it needs the call sites
that pass each code.

## Other pieces

| What | Where | Confidence |
|---|---|---|
| Host-dead check used by the event system (`EventConditionNet_IsHostDead`) | evaluate `exe+0x46FE10`, vtable `exe+0x10EFB20` | confirmed |
| Multiplay terminate effect (`SpEffectActionImpl_MultiplayTerminateRequest`): asks its owner whether it's in multiplay, then terminates it | `exe+0x21BC80`, vtable `exe+0x10CD188` | confirmed |
| Return to own world (`ReturnMyWorld` job start) | `exe+0x2B4490`, vtable `exe+0x10D7378` | confirmed |
| Phantom-return event action (`EventPhantomReturn`) | vtable `exe+0x10C33F8` | located |
| Event flags (`EventFlagManager`) | vtable `exe+0x10EFF58`, constructor `exe+0x474150` | located |
| Event flags already synced peer-to-peer in vanilla (`NetP2pPacketEventFlag`) | vtable `exe+0x10FB688` | located |
| Bonfires (`EventBonfireManager`) | vtable `exe+0x10C2D40` | located |
| Death handling (`ChrDeadActionCtrl`) | vtable `exe+0x10BF308` | located |
| `PlayerCtrl` | vtable `exe+0x10E4BB8` | located |
| `GameManagerImp` | vtable `exe+0x10C4C68`, constructor `exe+0x1C03C0` | located |
| `GameManagerImp` global (most-used global, 2,591 functions); public AOB agrees, see "Public RE" | `exe+0x16148F0` | located; verified at runtime as `Sym::GameManager` |
| Arena duel sequence builder (not co-op; uses `GoDuelField`, `WaitDuelEnd`, `ReturnMyWorld`) | `exe+0x2B4940` | confirmed |

## Signatures

Each matches exactly once in `.text` of 1.03 (`??` = operands that differ between builds).

```
leave_session          48 89 5C 24 08 57 48 83 EC 20 48 8B 79 08 48 8B D9 83 CA FF 48 8B 07 48 8B CF FF 50 10 48 8D 4B 10 E8 ?? ?? ?? ?? 48 8B 07 48 8B CF 48 8B 5C 24 30 48 83 C4 20 5F 48 FF 60 20 90
guest_end_request      48 89 5C 24 18 48 89 7C 24 20 55 48 8D 6C 24 A9 48 81 EC F0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 47 83 B9 20
leave_session_job      40 53 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 48 8B D9 48 85 C0 74 15 48 8B 08
                       (bytes 6-12 load the net manager holder: resolve with RIP, disp at +3, length 7)
return_my_world_start  40 53 48 83 EC 60 44 8B
host_dead_check        40 53 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 48 8B D9 48 8B 88 F0 22 00 00 48 85 C9 75 08 32 C0 48 83 C4 20 5B C3 E8 ?? ?? ?? ?? 48 85 C0 74 EE BA
terminate_effect       40 53 48 83 EC 20 48 8B D9 48 8B 49 40 48 8B
```

## Steam

The game imports `SteamMatchmaking` and `SteamNetworking`, and its session classes are
`DLNRD::SteamSessionLight` / `SteamSessionMemberLight`. So co-op sessions are Steam lobbies with Steam
peer-to-peer traffic. FromSoftware's servers handle summon signs and pass along which session to join
(`RequestStatusForGetConnectSessionKey`, summon sign messages).

## How the game creates and joins Steam sessions

The Steam side lives in FromSoftware's network library (`DLNRD`) around `exe+0xA6E000–0xA7B000`.
The vtable offsets the game uses match the Steamworks `ISteamMatchmaking` and `ISteamNetworking` layouts:
`CreateLobby` slot 13, `JoinLobby` 14, `LeaveLobby` 15, `GetNumLobbyMembers` 17, `GetLobbyMemberByIndex` 18,
`GetLobbyOwner` 35; `ReadP2PPacket` 2, `AcceptP2PSessionWithUser` 3, `CloseP2PSessionWithUser` 4.
So the mod can call the same Steam interfaces through the game's own `steam_api64.dll`.

| What | Where | Confidence |
|---|---|---|
| `DLNRD::SteamSessionLight` vtable (73 methods) | `exe+0x11B1058` | confirmed |
| **Create session**: method 18 → task `exe+0xA74430` → `exe+0xA742C0` → `CreateLobby(type 2 = public, max members)` | `exe+0xA745F0`, Steam call at `exe+0xA72D72` | confirmed |
| **Join session**: method 19 reads an 8-byte session key, stores it at `+0x3F0` (copy at `+0x3F8`), sets `+0xE8 = 1` → task `exe+0xA74A10` → `exe+0xA74D50` → `JoinLobby([+0x3F0])` | `exe+0xA74BD0`, Steam call at `exe+0xA731D9` | confirmed |
| Where the join method reads the key from | 8 bytes at `[[this+0x8]+0x10]+0xA0` | confirmed |
| **Leave session**: method 23 → `LeaveLobby`, clears `+0x3F0` | `exe+0xA751E0` | confirmed |
| Lobby created / lobby entered results (Steam call results) | `+0x458` / `+0x488` | confirmed |
| `DLNRD::SteamMatchingSystem` (method 9 accepts incoming P2P sessions) | vtable `exe+0x11ACB08` | located |

**The session key the server passes from host to guest is the host's Steam lobby ID** (8 bytes). The guest's
join only needs that number, so a lobby ID the mod shares itself should work the same way. That's the
basis for host/join without FromSoftware's servers; it still has to be confirmed in game.

```
session_create   40 56 48 83 EC 30 8B 91
session_join     40 57 48 83 EC 20 8B 91
session_leave2   40 53 48 83 EC 20 8B 91 20 03 00 00 48 8B D9 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D
```

Still open for host/join:

1. Who writes the session-key buffer, and which part of the summon flow does it (guest side).
2. When the host creates its session, and how the host's summon controller learns a guest is coming.
3. Whether the game's own handshake after `JoinLobby` (`NetSummonPacketCtrl`) runs on its own once both
   controllers are in the right state, or also waits for server messages.

## Starting co-op without the server

| What | Where | Confidence |
|---|---|---|
| **Create host session**: takes the `NetSessionManager`; needs session-system state `+0xA0 == 5`, sets `+0xA4 = 1` and calls the library's create | `exe+0x51F340` | confirmed |
| Its only entry from game code: `NetSvrCreateHostJob` (and invasions) → `exe+0x2C6630` → create host session, no other input | `exe+0x2C6630` | confirmed |
| **Guest factory**: creates `NetSummonJoinMultiplayCtrl` from (session-key buffer + two 64-bit values, seven 32-bit values, one 32-bit value) | `exe+0x2C6330`, called by `NetSvrSummonSignManager` method 0 on the server's push | confirmed |
| **Host factory**: creates `NetSummonAcceptMultiplayCtrl` | `exe+0x2C5F30`, called by `NetSvrSummonSignSummonJob` method 11 on the server's reply | confirmed |
| **Join with key**: stores the two 64-bit values at `+0x78/+0x80`, sets `+0xA4 = 3`, joins with the key buffer | `exe+0x520450` | confirmed |
| Guest controller update: 12-state machine, jump table at `exe+0x2C3770`; state 0 joins (→ state 1 on success); the server is only told on failure | method 4, `exe+0x2C3630` | confirmed |
| Host controller update | method 5, `exe+0x2BDDB0`; method 4 is its failure report | located |
| Steam's lobby-created / lobby-entered results: dispatch stubs (slot 0 = `Run(param, ioFailure, call)`, slot 1 = `Run(param)`) | `exe+0xA71F40/0xA71F20`, `exe+0xA71F80/0xA71F60` | confirmed |

**Confirmed in game (0.2.0-test2, 21 Dec 2026):** with FromSoftware's servers blocked, the session system is
still in state 5 ("ready"), the create-host-session call is accepted (host/join state 0 → 1), and Steam
answers *lobby created, result 1 (OK)* about 250 ms later, with the host as its only member. The game calls
`SteamAPI_RunCallbacks` from one thread, which is the thread the F9 test ran on.

The protobuf server messages keep only names, not full schemas. `session_info` belongs to the summon messages:
the host sends its session (lobby) with `RequestSummonSign`, the server forwards it to the guest in `PushRequestSummonSign`.

## Session info: what the guest needs from the host

| What | Where | Confidence |
|---|---|---|
| **Session-info block** (0xB8 bytes): a 0xA8-byte session search result (`NRSessionSearchResult`, the "session key") followed by two 64-bit values at `+0xA8/+0xB0` | built in the summon code, passed to the guest factory | confirmed |
| Search result: data pointer `+0x58`, size `+0x60`, lock `+0x70`; for a Steam session the data is the 8-byte lobby ID. It also carries a list of session attributes and member info | ctor `exe+0xA3EFC0`, dtor `exe+0xA3F0B0`, copy `exe+0xA3F1D0`, build from bytes `exe+0xA3EDD0` | confirmed |
| **Host: get my session key**: `SteamSessionLight` method 4 (session, out search result, flag); reads the lobby ID at `+0x3F0` and wraps it with the session's attributes | `exe+0xA71830` | confirmed |
| The session object is the first field of the handle at `NetSessionManager+0x10` (its `+0x320` session ID and `+0x380` lock match `SteamSessionLight`) | | likely, check at runtime |
| **Write session info to bytes** (host, for the server request): the two 64-bit values, then the search result through the library's serializer; at most 163 bytes | `exe+0x251240` → serializer `exe+0xA3FC20` | confirmed |
| **Read session info from bytes** (guest, from the server message): the reverse; takes a plain {begin, end} byte range | `exe+0x2511B0` (and `exe+0x251150` from a stream) → `exe+0xA3F760` | confirmed |
| Seven values for the guest factory: built from the guest's own sign type plus two flags, not from the server | `exe+0x2AAA60` | confirmed |
| `exe+0x520580` is **not** a session-info getter: it queues a library task (type 19) that sends a copy of a buffer | | confirmed |

**Confirmed in game (0.2.0-test3):** the host gets its key from `SteamSessionLight` method 4 (an 8-byte key
holding the lobby ID). The game's writer turns the session info into 63 bytes, the game's reader turns those
bytes back into an identical block, and writing that block again gives the same 63 bytes.

Serialized session info, as written for a lobby (no encryption):

| Bytes | Content |
|---|---|
| 16 | the two 64-bit values (`+0xA8`, `+0xB0`) |
| 4 | `NXRV` magic |
| 4 | `64 00 00 00` (100; version or type) |
| variable | the host's Steam name, UTF-16, zero-terminated |
| 8 | the host's SteamID64 (also the name of its save folder under `%APPDATA%\DarkSoulsII`) |
| 2 | key length (`08 00`) |
| 8 | the key: the lobby ID |

## Host controller inputs and the guest's seven values

| What | Where | Confidence |
|---|---|---|
| A host summon is queued; the server manager's update (`NetSvrManager` method 17 → `exe+0x2A14C0` → `exe+0x2A41B0` → `exe+0x2A2CA0`) turns it into a `NetSvrSummonSignSummonJob` (constructor `exe+0x2A5970`) | | confirmed |
| Summon slots: up to 5 records of 0x1C bytes at sign manager `+0x64` | `exe+0x2A2CA0` | confirmed |
| Job fields: `+0x28` the summoned player's ID as a C string (≤16 chars + terminator), `+0x3C` sign position, `+0x58` slot record, `+0x60` request context | | confirmed |
| **Host factory** (mgr, guest ID string, {sign type byte, slot `+0x08`, slot `+0x10`, 1}, optional position): converts the ID to a wide string, fills the params, creates `NetSummonAcceptMultiplayCtrl` (0x1C0 bytes, ctor `exe+0x2BC3F0`) and activates it; refuses if a controller is already active | `exe+0x2C5F30` | confirmed |
| Player IDs in the network library are SteamID64 formatted as 16 lowercase hex digits (wide `%016I64x`), e.g. `0110000105b752de` | `exe+0xA6AF60` | confirmed |
| **Seven guest values** (0x1A bytes): sign type, an ID from the server manager, 1, a character property, a global setting, two flags | `exe+0x2AAA60` (out, type, flag, flag) | confirmed |
| Valid sign types: 1, 2, 3, 4, 7, 9, 13, 14, 15 (table `exe+0x10D64A0` → rows at `exe+0x10D64F8`). Types 1 and 3 are the non-hostile "phantom kind 1" group; **type 1 is the best guess for a normal white sign** | | likely |
| `ISteamMatchmaking::GetLobbyMemberByIndex` returns the CSteamID through a hidden pointer (rdx), lobby in r8, index in r9 | game's calls at `exe+0xA741D1` | confirmed |

Still open: what the two 64-bit values are (server-assigned IDs or Steam IDs), the sign type value for a
normal co-op summon, the guest factory's last argument, and the host controller's inputs.

## What this means for the next steps

- **Vanilla summoning can't happen while the official servers are blocked,** so the "sent home" logic
  above can't be observed in game until the mod can create sessions itself. The critical path is phase 2.
- **Phase 2 target:** find where the game joins a session using the key it gets from the server, and feed
  it a Steam lobby the mod created instead. If that works, the game's own co-op netcode runs without
  FromSoftware's servers.
- Still to find: summon spawn, the meaning of each end-reason code, event flag get/set, bonfire rest,
  param lookup.

## Public RE (not yet verified on this build)

From community tables for 1.0.3 (DS2S-META, Bob Edition's Cheat Table, SoulSplitter, Restezzz/Seamless-DarkSouls2 notes)
and the Steamworks SDK headers. Nothing below was checked against this exe by us except where a symbol says so.
Everything is read through `guard::`, plausibility-checked, and logged (`game/world.cpp`, `features/observer.cpp`).

**Build**: `SizeOfImage` of 1.0.3 is `0x1D76000` (1.0.2 is `0x20B6000`).

**Globals (AOB, RIP-relative)**

| What | AOB | Result |
|---|---|---|
| `GameManagerImp*` (`Sym::GameManager`) | `48 8B 05 ?? ?? ?? ?? 48 8B 58 38 48 85 DB 74 ?? F6` (disp at +3, length 7) | `exe+0x16148F0`; verification requires the AOB to load exactly that global |
| NetSessionManager holder (`Sym::NetHolder`) | `48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? 48 8B 49 18 E8` | `exe+0x1616CF8` (already confirmed in game) |
| Load state | `48 89 05 ?? ?? ?? ?? B0 01 48 83 C4 28` | loading when `[ptr]+0x11C == 1` (not used) |

**Object chains** (`[x]` = read pointer at x; "holder" = the value of the `NetHolder` global)

| What | Chain | Values |
|---|---|---|
| Game state | `GMImp+0x24AC` (int) | 30 in game, 10 main menu |
| Loading flag | `[[GMImp+0x80]+0x8]+0xBB4` | 0 / 1 |
| Player phantom id | `[[GMImp+0xD0]+0xB0]+0x3C` (byte); team type at `+0x3D` | 0 host, 1 white, ... |
| Player HP / name | `[GMImp+0xD0]+0x168` / `[GMImp+0xA8]+0x114` (wchar) | not used |
| Connection type | `[holder+0x38]+0x8` | 0 offline, 1 online, >1 in a multiplayer session |
| Current map | `[[holder+0x20]+0x5B8]+0xC` (u32) | `(AA<<24)\|(BB<<16)\|(CC<<8)\|DD` for `mAA_BB_CC_DD` (inferred); `MapManager = [GMImp+0x38]` |
| Bonfire | `EventManager = [GMImp+0x70]`: last set bonfire area `+0x164`, last bonfire `+0x16C` (u16), `WarpManager = [EM+0x70]` | not used |

**Event flags.** Manager is `[[GMImp+0x70]+0x20]`. Reading is a version-independent data walk (`worldmath` in `game/world.h`):
`cat = id / 10000`; bucket slot at `mgr + 0x20 + 8 * ((cat * 0x89) % 31)` holds a node list; a node is
`{+0 u8* bits, +8 u32 byteCount, +0xC u32 cat, +0x10 next}`; the flag is bit `1 << (7 - ((id % 10000) & 7))` of byte
`(id % 10000) >> 3`. Example: id 1234567 is category 123, byte 570, mask `0x01`.

| Function | RVA | Notes |
|---|---|---|
| Set (`Sym::EventFlagSet`) | `exe+0x4750B0` `(mgr, id, value)` | no multiplayer checks; notifies listeners |
| Set, session-gated (not a symbol) | `exe+0x474A60` | also sends the flag over the game's own network |
| Get (`Sym::EventFlagGet`) | `exe+0x474230` | |
| `EventConditionNet_IsHost` | `exe+0x46FDC0` | |

**Co-op rules functions** (function starts only, no AOBs public; hooked passively by the observer)

| Function | RVA |
|---|---|
| Guest "everyone go home" `(mgr, reason)` (`Sym::SendEveryoneHome`) | `exe+0x2C9220` |
| Phantom return after boss (`Sym::PhantomReturnAfterBoss`) | `exe+0x191BB0` |
| World reset on rest (`Sym::WorldResetOnRest`) | `exe+0x17FD70` |

**Steam interfaces.** The game's `steam_api64.dll` is SDK 1.31 (PE timestamp `0x53FF9834`, no flat API) or 1.32 (`0x54C7D7F3`).
Request exact versions and check the returned vtables point into `steamclient64.dll`: `SteamMatchMaking009`,
`SteamNetworking005`, `SteamUtils007`, `SteamUser017`, `SteamFriends015`. `ISteamClient017` slots: 5 GetISteamUser,
8 GetISteamFriends, 9 GetISteamUtils, 10 GetISteamMatchmaking, 12 GetISteamGenericInterface, 16 GetISteamNetworking.
Matchmaking009 slots: 4 RequestLobbyList, 5 AddRequestLobbyListStringFilter, 12 GetLobbyByIndex, 13 CreateLobby, 14 JoinLobby,
15 LeaveLobby, 17 GetNumLobbyMembers, 19 GetLobbyData, 20 SetLobbyData, 28 RequestLobbyData, 34 SetLobbyJoinable, 35 GetLobbyOwner.
Networking005: 0 SendP2PPacket, 1 IsP2PPacketAvailable, 2 ReadP2PPacket, 3 AcceptP2PSessionWithUser, 5 CloseP2PChannelWithUser.
Utils007: 11 IsAPICallCompleted, 13 GetAPICallResult. No overloaded virtuals. A `CSteamID` return comes back through a hidden
pointer in RDX; arguments pass as `uint64`.

**Callback ABI** (Win64, pack 8): `CCallbackBase` is `{vptr@0, u8 flags@8, int callbackId@0xC}`; the MSVC vtable order is
`[0] Run(void*, bool, SteamAPICall_t)`, `[1] Run(void*)`, `[2] GetCallbackSizeBytes()`. Build the vtable by hand (MinGW
orders overloads differently), register with `SteamAPI_RegisterCallback(obj, id)`, unregister before unloading. IDs: LobbyEnter
504, LobbyDataUpdate 505, LobbyChatUpdate 506, LobbyMatchList 510, LobbyCreated 513, GameLobbyJoinRequested 333,
P2PSessionRequest 1202, P2PSessionConnectFail 1203.

**P2P channel rules.** `ReadP2PPacket` on channel N only returns channel-N packets; `IsP2PPacketAvailable` doesn't consume.
Reliable up to 1 MB, unreliable up to 1200 bytes. Accept a session only in answer to `P2PSessionRequest_t`. Never call
`CloseP2PSessionWithUser` for the game's peers (it closes every channel): close only Kindred's own channel. Kindred uses a high
channel number; which channels the game uses is **verify in game**.

## Verify in game: checklist for the next test

Read `Game\kindred\kindred.log` after one hosting attempt and one joining attempt.

1. **Symbols** (one line each, the first time they are used): `symbol GameManager: verified (global at rva 0x16148f0, loaded by primary code)`.
   Any `symbol <Name>: FAILED: ...` line says why (wrong rva, ambiguous AOB, not a function start). Expect also `EventFlagSet`,
   `EventFlagGet`, `SendEveryoneHome`, `PhantomReturnAfterBoss`, `WorldResetOnRest` as `verified (function start ...)`. A function-start
   check is weak: confirm by the observer lines below showing sensible callers and values.
2. **Observer install**: `observer: N hook(s) installed, M unavailable` and `observer: no hook for <Name>` for any that were skipped.
3. **Observer events** (format `<module>+0x<offset>` is the caller's return address, subtract the exe base to get an RVA):
   - `observer: GuestEndRequest reason=<n> ctrl_state=<n> ctrl=join (#k) from DarkSoulsII.exe+0x...` : every code the guest end path gets;
     fill in the meaning of each reason by the situation (boss kill, host death, own death, leaving).
   - `observer: LeaveSession (#k) from ...` and `observer: SendEveryoneHome reason=<n> (#k) from ...`
   - `observer: PhantomReturnAfterBoss (#k) from ...` after killing a boss as a guest or host.
   - `observer: EventFlagSet id=<n> value=<0|1> from ...`: boss kill, bonfire lit, door opened should each produce one. At most 200
     lines a minute; `EventFlagSet: N lines suppressed ...` lines summarise the rest.
4. **World lines** (one per change, every 500 ms at most): `world: map m10_04_00_00 state 30 loading 0 phantom 0 conn 1 (changed: map)`.
   Check: state 10 at the main menu and 30 in game; `map` follows the area you're in and `?` means that chain didn't read;
   `phantom` is 0 for the host and non-zero for a summoned guest; `conn` goes above 1 in a session. A `?` in a column
   means that accessor's offsets are wrong on this build (nothing else is affected).
5. **Event flag read**: not logged yet; `world::ReadEventFlag` is ready for the next step and should be checked against an
   `EventFlagSet` id seen above.
6. **Session state lines** from the session feature (`session: ...`): host/join/leave transitions, and that a peer's `GuestEndRequest`
   reason in the observer line matches what the session layer reported.
7. **Save**: `save: ...DS2SOFS0000.sl2 -> ...DS2SOFS0000.<ext>` with the extension from `[save] extension` (default `kc2`).

## Tools

`re-tools/` holds the scripts used to make this map (Python 3, `pip install pefile capstone angr`).
Run them with `DS2_EXE` pointing at your own `DarkSoulsII.exe`; the exe is never included in this project.

- `pe_index.py`: function ranges, RTTI classes → vtables, code references (cached next to the exe)
- `classes.py "<RTTI name>"`: vtable, methods and constructors of a class
- `decomp.py <rva>`: decompile a function with angr, vtable references annotated with class names
- `makesig.py <rva>`: shortest unique signature for an address
- `up.py <rva>` / `up2.py <rva>`: walk callers upward (up2 also follows functions passed as callbacks) until a named class method
