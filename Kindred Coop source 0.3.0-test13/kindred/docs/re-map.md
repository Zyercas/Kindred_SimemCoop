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
| Phantom return after boss | `exe+0x191BB0` | observe |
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
