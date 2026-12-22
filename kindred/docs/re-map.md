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
| Most-used global (2,591 functions); likely the game manager singleton, unconfirmed | `exe+0x16148F0` | located |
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
| Player IDs in the network library are SteamID64 formatted as 16 lowercase hex digits (wide `%016I64x`), e.g. `0110000100000001` | `exe+0xA6AF60` | confirmed |
| **Seven guest values** (0x1A bytes): sign type, an ID from the server manager, 1, a character property, a global setting, two flags | `exe+0x2AAA60` (out, type, flag, flag) | confirmed |
| Valid sign types: 1, 2, 3, 4, 7, 9, 13, 14, 15 (table `exe+0x10D64A0` → rows at `exe+0x10D64F8`). Types 1 and 3 are the non-hostile "phantom kind 1" group; **type 1 is the best guess for a normal white sign** | | likely |
| `ISteamMatchmaking::GetLobbyMemberByIndex` returns the CSteamID through a hidden pointer (rdx), lobby in r8, index in r9 | game's calls at `exe+0xA741D1` | confirmed |

## Two-player tests (0.2.0-test4 to test7, 21 Dec 2026)

| Finding | Evidence |
|---|---|
| **Offline flag:** byte at multiplay manager (`holder+0x18`) `+0x08` turns on ~16 s after the blocked server login. Guest state 0 ends with reason 19 while it is on; the host also drops its session. Clearing it lets both proceed | test5 (reason 19), test6/7 logs |
| With the flag cleared: the guest's join starts (host/join 3), Steam reports **lobby entered, OK, 2 members**, the host sees the guest and creates its host controller, and the session holds | test7 logs |
| Both controllers then stop at state 2 and wait: guest state 2 → 3 only via guest controller method 5 (`exe+0x2C2A80`, an event handler); host `+0x150` 2 → 3 only in `exe+0x2BEDF0` (reached by a jump at the end of the host update, method 5), which needs bit 0 of host `+0x1B8` plus further checks (`exe+0x2AAC80` vs `+0x44`, `exe+0x2AB4B0`) | static, test7 |
| Host steps each ask a list of sub-components "still busy?" (slots 11/12/13 = `+0x58/+0x60/+0x68`) before moving 1→2, 3→4, 6→7 | `exe+0x2BE310/0x2BE290/0x2BE390` |
| Clocks: compare the two logs by events; the PCs' clocks can differ by minutes | test7 |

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

## Tools

`re-tools/` holds the scripts used to make this map (Python 3, `pip install pefile capstone angr`).
Run them with `DS2_EXE` pointing at your own `DarkSoulsII.exe`; the exe is never included in this project.

- `pe_index.py`: function ranges, RTTI classes → vtables, code references (cached next to the exe)
- `classes.py "<RTTI name>"`: vtable, methods and constructors of a class
- `decomp.py <rva>`: decompile a function with angr, vtable references annotated with class names
- `makesig.py <rva>`: shortest unique signature for an address
- `up.py <rva>` / `up2.py <rva>`: walk callers upward (up2 also follows functions passed as callbacks) until a named class method

## Test 10 findings (two players, real session values in the join line)

- The full handshake completes: 9-byte NXRV hello/ack, 247-byte player data both ways, then game traffic
  (`00 02 81 ..` packets). Guest reaches state 2 and host/join 4; host controller goes 0,1,2,3,5,6,8,9.
- Host controller +0x188 = multiplay manager (set in the ctor from holder+0x18). Its state-9 handler
  exe+0x2BF440 checks byte mgr+9 (`cmp byte [rax+9],0` at 0x2BF46D): if set, end reason 6 (+0x198), state 18
  (0x12), elapsed time copied from +0x08 to +0x1B0, and the reason is sent to the guest (exe+0x2CE5F0 with
  +0xB0), which ends with the same reason 6.
- mgr+8 and mgr+9 are both set ~16 s after the blocked login (dword 01000000 -> 01000101). Test 11 clears
  both and keeps them clear while a controller exists.

## Test 11: first working co-op; area events (test 12)

- Test 11: guest states 0..7, host controller 0..16; session held 11 minutes. The game set mgr+8/+9 again
  four times during it (cleared each time by KeepOnline).
- Vanilla phantom rules seen: white fog passable for the guest only after the host; black fog (multiplayer
  lock-in) blocks both; enemies past the fog idle and unkillable on both screens (cause unknown).
- Area event conditions (vtable slot 1 = evaluate, bool(cond*)); network object = [exe+0x16148F0]+0x22F0:
  IsMultiPlay 0x46FE70 (0x513580: [net+0x3B8] -> 0x25F690), IsHost 0x46FDC0 (0x513440 / 0x5135F0),
  IsHostDead 0x46FE10, IsOffline 0x46FF20 (byte net+0x3A == 0), CompareMultiPlayNum 0x46FCB0,
  IsPlayerInsideMultiPlayZone 0x46FB80 (zone id via 0x2AAB40, a lookup in [exe+0x16148F0]+0x38 +0x28).
  Class MapAreaMultiPlayZoneCtrl (vtable 0x10C7C40), EventPhantomReturn (0x10C33F8).
- mgr+9 = 1 is written by 0x2DEBF0 / 0x2DEDF0 / 0x2DEF80 (they show a network message first; no direct
  callers, so reached through a table).

## Public RE and Steam ABI (from pull request #1, used by 0.3.0-test13)

Community tables for 1.0.3 (DS2S-META, Bob Edition's Cheat Table, SoulSplitter) and the Steamworks SDK headers.
Function starts were checked against this exe's `.pdata`; behaviour is **verify in game** (observer lines).

| What | Where | Used by |
|---|---|---|
| `GameManagerImp*` | global `exe+0x16148F0` | observe |
| Current map | `[[holder+0x20]+0x5B8]+0xC` (u32, `mAA_BB_CC_DD`), holder = `*(exe+0x1616CF8)` | observe `world:` |
| Player phantom id | `[[GM+0xD0]+0xB0]+0x3C` (u8: 0 host, 1 white, ...) | observe `world:` |
| Loading flag | `[[GM+0x80]+0x8]+0xBB4` (u8) | observe `world:` |
| Connection type | `[holder+0x38]+0x8` (0 offline, 1 online, >1 in a session) | not used |
| Game state | `GM+0x24AC` (30 in game, 10 main menu) | not used |
| Event flag set | `exe+0x4750B0 (mgr, id, value)`, no multiplayer checks | observe |
| Event flag set, session-gated | `exe+0x474A60` (also sends the flag over the game's network) | not used |
| Event flag get | `exe+0x474230`; manager `[[GM+0x70]+0x20]`, buckets `+0x20 + 8*((id/10000*0x89)%31)` | not used |
| Guest "everyone go home" | `exe+0x2C9220 (mgr, reason)` | observe |
| ~~Phantom return after boss~~ | `exe+0x191BB0` | wrong name: its only caller (`exe+0x44EF30`) is the event manager's start-up, which allocates the "event result" objects here. Hook removed 22 Dec 2026 |
| World reset on rest | `exe+0x17FD70` | not used |

RTTI names confirmed in the 1.03 exe (21 Dec 2026): `CCallResult<SteamSessionLight, LobbyCreated_t / LobbyEnter_t>` at
`0x11B0F70 / 0x11B0F90`; `CCallback<SteamSessionLight, LobbyChatUpdate_t / P2PSessionRequest_t / P2PSessionConnectFail_t>`
at `0x11B0FD0 / 0x11B0FF0 / 0x11B1010`; `EventConditionNet_IsMultiPlay / IsHost / CompareMultiPlayNum / IsHostDead /
IsOffline` at `0x10EFA60 / 0x10EFA78 / 0x10EFAF0 / 0x10EFB20 / 0x10EFB50`, `EventConditionMap_IsPlayerInsideMultiPlayZone`
at `0x10EF9D0` (slot 1 = evaluate in all six).

**Steam slots** (SDK of the game's `steam_api64.dll`): ISteamMatchmaking 4 RequestLobbyList, 5 AddRequestLobbyListStringFilter,
9 distance filter, 10 result count, 12 GetLobbyByIndex (CSteamID via hidden pointer), 17/18 members, 19 GetLobbyData,
20 SetLobbyData, 28 RequestLobbyData, 31 SetLobbyMemberLimit, 35 GetLobbyOwner. ISteamNetworking 0 Send, 1 IsP2PPacketAvailable,
2 Read, 3 Accept, 4 Close, 6 GetP2PSessionState. ISteamUtils 3 server time, 9 app id, 11 IsAPICallCompleted, 13 GetAPICallResult.

**Callbacks**: `CCallbackBase` is `{vptr, u8 flags @8, int id @0xC}`; MSVC vtable order `[0] Run(p, ioFailure, call)`,
`[1] Run(p)`, `[2] GetCallbackSizeBytes()`; register with `SteamAPI_RegisterCallback(obj, id)`. Ids: GameLobbyJoinRequested 333,
LobbyEnter 504, LobbyDataUpdate 505, LobbyChatUpdate 506, LobbyMatchList 510, LobbyCreated 513, P2PSessionRequest 1202,
P2PSessionConnectFail 1203.

**P2P**: `ReadP2PPacket` on channel N only returns channel-N packets. Kindred's password proof uses channel 7; the
game uses channel 0. Never `CloseP2PSessionWithUser` the game's peers.

## Test 13: sessions across areas; why they end (21 Dec 2026)

- Join-line session (the guest's password proof was sent but unused: the host had no password). Guest controller
  states 0..7, host 0..16; the guest followed the host Things Betwixt -> Majula (m10_04) -> Forest (m10_10) -> Majula.
- Both games set the offline flags again at the same moment after an area change (~every 33 s while it lasts);
  Kindred clears them. The session ended when the guest killed themselves to test the fog: `SendEveryoneHome
  reason 2` from `exe+0x190989` 12 s later (death screen). **Reason 2 = the phantom died.**
- Go-home path: dispatcher `exe+0x18FFCF (player, reason)`, leaf, no `.pdata`; reason 0 = nothing; phantom type
  `player+0xE0` indexes the 20-entry table `exe+0x10C0050` (16 bytes each, byte 1 = "send home"). White phantom ->
  `exe+0x190950` -> `SendEveryoneHome(mgr, reason)` (each controller in mgr+0x48 gets vtable +0xE8, the active one
  +0xA0), then `player+0xCE = 1`. Host (type 0) -> `exe+0x190920` -> `exe+0x44FDE0([GM+0x70])`, then `player+0xCE = 1`.
  Return values unused. Test 15 logs every order with the phantom type (test 14 ignored reason 2: withdrawn, it
  would have kept a dead guest in the host's world).
- Host crash 17 s after the guest left, while running up to the black fog: write to `0x10010` in `exe+0x2F1B40`,
  releasing a `MapFlverModelCtrl` whose +0xE0 resource pointer was garbage, called from `MapObjBackreadComponent` ->
  `MapEntity` -> `MapModelComponent`: a map object's model, almost certainly the black fog wall being torn down after
  the session ended. No Kindred frame on the stack.
- Area checks: `IsMultiPlay(want 0)` conditions created at each map load answer false during a session and flip
  to true when it ends (the black fog candidates). Guests can't rest at bonfires (vanilla phantom rule).

## Test 16: world rules (black fog, guest limits)

| What | Where | Status |
|---|---|---|
| "In a session" answer behind `IsMultiPlay` conditions and EzState function 130603: `bool(net)`, net = `GameManagerImp+0x22F0` | `exe+0x513580` | confirmed (static) |
| "Visitor in a session" answer, EzState function 130602 (the scripts' "am I a guest"): `bool(net)`; true when (net `+0x38` or players > 0) and the visitor flag | `exe+0x513440` | confirmed (static) |
| Visitor flag: `GameManagerImp` method 11 = bit 6 of `GM+0x24B1`, set after a warp requested with the "remote" bit (GM method 8, `r8b` = 1: the guest's warp into the host's world, from `exe+0x2C2E45`) | thunk `exe+0x5135F0` | confirmed (static) |
| EzState env dispatcher (map event and talk scripts; Chr/Obj/Point controllers fall back to it); function ID from args vtable `+0x8` | `exe+0x45C6A0` (`EventEzStateCtrl`, subobject `+0x8`, method 1) | confirmed (emulated) |
| EzState command dispatcher; command ID from args vtable `+0x10`. Commands 131711-131714, 131721, 131722, 132261 do nothing for visitors (generator commands) | `exe+0x461F20` | confirmed (emulated) |
| Command 130001 = end the event (state byte `+0x2D` = 5); talk scripts run `if 130602() then 130001` first, so guests can't talk | `exe+0x196A20` | confirmed |
| Key guide types 13/14 = "Light bonfire"/"Rest at bonfire" (type → `keyguide.fmg` ID table `exe+0x10EF2A0`), hidden for visitors | `exe+0x453DD1` | confirmed |
| Bonfire flame display for visitors | `MapObjBonfireComponent` subobject `+0x30` method 1, `exe+0x1CB750` | located |
| ~80 visitor checks: generators (`0x40D000-0x41F000`), save data (enemy/event/object/generator), item pickup, treasure boxes, white doors, bonfire manager, EzState commands | callers of `exe+0x5135F0` | located |

The black fog: `IsMultiPlay` conditions come in pairs per fog event. Created outside a session they answer
"not multiplayer" and the event waits; when a session starts the `want 1` ones turn true and the fog is built.
When the session ends the `want 0` ones turn true and it is removed. Test 13 crashed twice 2-17 s after that
removal (first run: `MapFlverModelCtrl` release; second run: area unload calling a null vtable entry at
`exe+0x3BA0BE`), and once in the AMD driver after area changes during a session (third run).

Loose EzState files: Seeker of Fire ships `ezstate/event_*.esd` and `talk_*.esd` (64-bit `fsSL` format).
`event_m10_04_00_00.esd` (Majula) checks 130602 20 times, `talk_m10_04_00_00.esd` 13 times.

## Test 16 results

- The go-home dispatcher (`exe+0x18FFCF`: `test rdx,rdx` / `je`) is also entered at `+3` (`exe+0x18FFD2`) through
  an indirect call (`exe+0x18F770`, `call [rbx+0x18]`, job with function at `+0x18`, arguments at `+0x20`/`+0x28`).
  A 5-byte hook at `+0` breaks that entry: privileged-instruction crash at `exe+0x18FFD2`, twice. Not hooked any more.
- Host crash when lighting a new bonfire with a guest present: the guest left the lobby, 0.3 s later
  `SaveDataObj` method 2 (`exe+0x2E5A10`) walked a `MapEntity`'s component list (`+0x18`, next at `+0x10`;
  lookup `exe+0x1E5C10`) and hit a freed component (its memory already reused). Areas come from
  `GameManagerImp+0x38` → `+0x200` → up to 3 area IDs at `+0x18/+0x28/+0x38`; area object by ID `exe+0x3BCE40`.
- Same family: test 13 run 2 crashed in `MapEntity` method 2 (`exe+0x3BA070`) on a freed child. All three came
  right after the guest left a session in which they had moved between areas with the host.
- Key guide manager "show" (`exe+0x4554E0`, manager, info: `+0x0` type, `+0x10` text ID or 0) logged from test 17.

## Test 17 results: bonfire rest

- Bonfire "use" check `exe+0x1CB950` (`MapObjBonfireComponent`, subobject `+0x30` method 2 via thunk `exe+0x1CB940`):
  only for the local player, only when `exe+0x25F690(net+0x3B8)` says no session (session state not 1 or 2), and
  `exe+0x1CB3D0(this)`; then `exe+0x17DC40` (bonfire manager `+0x58` of `GM+0x70`) starts resting. Otherwise
  "Cannot use bonfire" (`mapevent.fmg` 1107, `exe+0x1CBA4A`). Afterwards, for a non-visitor, `exe+0x44FE30`.
- `exe+0x25F690` callers: the bonfire check, `exe+0xA4E50`, `exe+0x199A70`, and the IsMultiPlay helper's tail jump.
- Other texts: 1108 "Cannot use bonfire while phantom is present", 1112 "Bonfire dormant while foes lurk nearby",
  `ingamesystem.fmg` 1223001 "World master %s has lit a bonfire."

## Test 18 results: resting

- Resting state machine `exe+0x199A70` (state at `+0x54`, jump table `exe+0x199C80` for states 1-14). State 10
  (`exe+0x199C09`): if `exe+0x25F690` says "in a session" it calls `exe+0x1994E0`, which moves state 10 to 6 or 0
  (stand up) through `exe+0x199E40`. Also called from `exe+0x17EEAE`.
- Visitor event flags: `exe+0x474A60` (wrapper of EventFlagSet `exe+0x4750B0`) lets a visitor set only the flags
  that `exe+0x25CDB0(id)` allows.
- Guest's visitor checks seen in test 18 (call sites): 47b01a 1f688c 17e8ac 4742ec 44f35b 47a1f2 2c9b33 41e977
  1e757f 1d088e 1cf1c2 1d21c3 1f31e8 180452 41a6d9 1f6f63 40ed8e 1e75f2 187a5a 1bf094 41bca8 17e6ac 2408bc 18130c
  195cfb 474a8b 184158 41e9ef 1cb781 1e272f 24032a 1f3aba 1e7717 40db6d 1cbace 2e5a6d 1f2ee6 2e3b47 2e35e2;
  "client" helper (`exe+0x513440`): 2542d5 3cbfc9 1f60c4 356393 (character creation, `exe+0x3560A0`).
  `exe+0x4742D0` is an obfuscated thunk.

## Test 19: bonfire menu and the rest's world reset

- Bonfire manager (`[[GM+0x70]+0x58]`, update `exe+0x17ED90`): state `+0x38` (0 idle, 1 sitting down, 2 resting,
  3 leaving), timer `+0x48`, pending menu action `+0x40` (1-4, from flags `+0x63..+0x67`). `exe+0x17DC40` starts
  resting (state 1, then `exe+0x17F610`: heal, sound, flag 106020 via `exe+0x452240` = SetEventFlag(id, value)).
  After the delay at `+0x4C` it enters state 2 and tail-jumps to `exe+0x17FD70`, the world reset: enemy generators
  (`exe+0x417210` on `GM+0x40`), map objects (`exe+0x3C1B50`), area events (`exe+0x44F880` on `GM+0x70`).
- State 2 closes the menu during multiplayer: `exe+0x25EA40(session)` (= `[[session+0x10]+0x68]`) not 0 ->
  `exe+0x1994E0`. The bonfire menu state machine (`exe+0x199A70`, `[[GM+0x70]+0x50]`) does the same in its state 10.
- Boss fight in progress: `[[GM+0x70]+0x88]+0x14 > 0` (`EventConditionEvent_IsBossBattle`, `exe+0x46F6D0`).
- Kindred P2P channel 7 world message: 5 bytes `KCW1` + type (1 = guest rested).

## Test 19 results and test 20: the "bit 16" crashes

- Five crash dumps (test 13 21:26 and 21:43, test 16 22:18, test 18 23:10, test 19 23:30) show one bug: a stray
  write set bit 16 (`0x10000`) in an object inside a map area's heap. Victims: the inline `MapModelComponent` at
  `MapEntity+0xD0` (vtable `exe+0x10EB558` read as `exe+0x10FB558`, twice; `MapEntity` method 2 `exe+0x3BA070`
  then calls `[vt+0x18]` = 0), a `MapObjPhysicsComponent` subobject vtable at `+0x30` (the `SaveDataObj` crash),
  `MapFlverModelCtrl+0xE0` (null -> `0x10000`) and a resource pointer `0x10000`. Every victim was a 16-aligned dword
  inside an area heap. The earlier "freed component" readings were this corruption, not freed memory.
- Area heaps: map manager (`GM+0x38`) `+0x08` -> owner list at `+0x38` (int16 count at `+0x1B6`, up to 42),
  `MapAreaCtrlOwner` (vtable `exe+0x10E87F0`; area id `+0x08`, heap `+0x88`, state byte `+0x1E0`, 3 while
  unloading, enemy lists `+0x160`/`+0x168`, load state machine `+0x1E8`, `exe+0x3CC450`). Lookup by id
  `exe+0x3BCE40`. Heap: `HeapAllocator<DLDynamicHeap...>` (vtable `exe+0x10D2F78`), arena `[+0x18, +0x20)`,
  `0xD7FE30` bytes. `MapEntity` `+0x20` = that heap, `+0x28` = its owner, children `+0x98` (count int16 `+0xA0`).
- Player characters are not in area heaps: `exe+0x3572E0` (CharacterManager) takes them from per-slot player
  heaps at `[GM+0x650]+0x5D0+slot*0xA90` (6 slots, `CharacterManager+0x2D0`).
- Code that sets bit 16 with an immediate (`tools/bit16.py`, 50 sites) did not match all victims' layouts
  (`NetEnemyManager` `exe+0x518D98` `or byte [rbx+0x7A],1` would also have written positions next to it).
- Guest crash (test 19, 23:31 guest clock): `NetEnemyManager` (`exe+0x518920`, enemy sync from the host) ->
  `exe+0x5177C0` read the area owner's enemy list `+0x168` = null for `m10_02` (that area not loaded on the
  guest's game). Test 20 skips those entries.
- Test 20 heap watch (`mod/heapwatch.cpp`): RTTI vtable index from `.rdata` (5513 vtables), scan of the loaded
  area heaps (4 MB per frame) for "vtable + 0x10000", repair of map classes, hardware write watchpoint (DR0-3 on
  every thread, set from a helper thread) on each repaired address to name the writer if it writes again.
- Travel crash (test 19 23:14, test 21 00:30): entity update lists (`GM+0x78`, update `exe+0x40D2E0`(manager, arg,
  first, count), 32 circular doubly linked lists, sentinel `manager+0x08+16*i`, node `+0x00` prev / `+0x08` next,
  object = node - `0x20`, Update = vtable `+0x30`; `manager+0x208` = list being updated). After the host travelled,
  list 11 still held a node inside the area heap of the area just unloaded; its object's vtable read `0x7FF700000000`.
  Both times the guest had rested shortly before (the host's world reset) and the host had rested before travelling.
  `MapEntity+0x10` points at this manager. Test 23 checks every node before the update and unlinks dead ones.
- Area owners' `+0x1E0` byte read 0 for loaded areas in test 20; the three active areas share one heap.
## Static findings, 22 Dec 2026 (decompiled exe, not tested in game)

- **Correction: `GM+0x38 -> +0x200` is not the list of loaded areas.** It is a cache of three area snapshots that a
  visitor's game never updates. Loaded = area owner byte `+0x1E8` == 5 (`exe+0x3BCF30`). There is no limit of three.
- Each game loads areas around its own local player only; the host does not load areas for guests. All areas share one heap.
- Area teardown (`exe+0x3CC3A0`) neither sweeps the entity update lists nor tells `NetEnemyManager`.
- Update list 9 is run by `exe+0x40D390` on worker threads, which the test 23 guard did not cover. Now hooked too.
- The game's rest reset runs inside the event update (`exe+0x4503E0`); Kindred now runs a guest's rest reset there as well.
- Host factory `exe+0x2C5F30` returns 1 even if the controller's constructor rejected the guest: controller state `+0x150` = 18,
  reason `+0x198`. Free slot test: `exe+0x2C0700`(manager `+0x18`, sign type).
- Guest limit for sign type 1: 3, or 2 in area mode 3, none in modes 2 and 12 (tables from `exe+0x10D81F0`, rules in `.data`).
  Health and damage scaling clamp at 3 and 2 guests (`exe+0x1649B0`, `exe+0x31F370`); the co-op HP bars have room for 5.
- `exe+0x191BB0` is not "phantom return after boss".
- Journeys: all loads go through `GameManagerImp` method 8 (`exe+0x1C2A80`), also joins, going home and death, so nothing is refused
  there. The local queue `[[GM+0x70]+0x70]` (state `+0x40`) is filled by `exe+0x184830`(queue, request; type at `+0x04`: 1 death, 2 bonfire,
  3 script, 4 online, 5 item or spell, 6 New Game+). Refusal points: `exe+0xD5170`, `exe+0x1A48A0`, `exe+0xD81E0`.
- `IsMultiPlay` (script command 140601) is asked by 33 of vanilla's event machines, 27 of them journeys that it refuses during a session;
  none builds a fog wall. Our "always no" answer therefore also allows those journeys. Whether the fog depends on it: **verify in game**.
- **The bit-16 writer:** `exe+0x517E70`, run on the host by `exe+0x517080` when the last guest leaves or the session ends. For each of
  `NetEnemyManager`'s 255 entries it sets bit 0 of byte `record+0x42` through a saved pointer (records are 0xA0 bytes, 16-aligned, so: bit 16
  of a dword). The table is built once, at the first update with two members (`exe+0x517BF0`), from the area the host is in. Leaving that area
  frees the records (`exe+0x40DB30`) into the shared area heap and the table keeps the pointers. AiData and AiGroup packets (`exe+0x516C60`,
  `exe+0x516E30`) write 8 bytes at `record+0x3C` and `+0x44` through them too, which can give test 21's vtable `0x00007FF700000000`.
  Code read in the exe; that it caused the crashes of tests 13-21 is very likely, not shown in a log yet. Fix: `hkFreeRecords`
  (heapwatch.cpp) drops the entries first. **Verify in game:** the log line "their network links were dropped", then no stray bits.
- The heap scan only reports now: its repair could have changed healthy pointers (19 "Map vtable + 0x10000" addresses are texts the exe uses),
  and the watchpoints have done their job. `exe+0x291C30` (multiplayer penalty) and `exe+0x2C6460` are asked before a host controller is made:
  a controller refused in its constructor is removed later, and removing the last one closes the session (`exe+0x2C9BD0`).
- Start-up crash `exe+0xAF429B` (three dumps, 22 Dec 2026): the input device's message handler `exe+0xAF0380` uses its mouse object
  (`+0x60`) without a null test on `WM_NCMOUSEMOVE` and `0x200`-`0x20A`. It is null until later in start-up, so any message loop run
  before then (a message box, a shell call) crashes if the mouse is over the window. Fix: `hkInputMessage` (heapwatch.cpp).
- Enemies outside the area where the session started are not in that table, so `NetEnemyManager` does not sync them. Needs its own design.
