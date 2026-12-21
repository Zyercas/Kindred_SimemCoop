# Kindred Co-op: progress so far

*Last updated 21 December 2026. Current build: 0.3.0-test13.*

Kindred Co-op is an original co-op mod for **Dark Souls II: Scholar of the First Sin** (PC, 64-bit, game
version 1.03), written from scratch. It runs next to Mod Engine mods such as Seeker of Fire and doesn't touch
their files.

## Where it stands

- **Two players can play together.** The guest joins the host's world through the game's own summon code.
  Kindred replaces FromSoftware's servers with a Steam lobby and Steam peer-to-peer traffic. In test 11 a guest
  stayed in the host's world for about 11 minutes, with game traffic flowing both ways the whole time.
- **The guest is still a normal phantom,** so the game's phantom limits apply. The guest can't pass a fog
  until the host has, a black fog locks both players in the current area, and some enemies past a fog are
  frozen. Removing these limits is the "seamless" part, and it's the current work.
- **Two ways to join:** password lobbies (both players set the same password; F10 finds the host, invites work), or
  the join line from test 11 (no password).

## How it works

### Launcher (`kindred_launcher.exe`)

1. Starts `DarkSoulsII.exe` suspended, with `SteamAppId=335300` set.
2. Loads `kindred.dll` into it with `CreateRemoteThread` + `LoadLibraryW`.
3. Waits until the DLL signals that its hooks are active, then resumes the game.

### Mod (`kindred\kindred.dll`, hooks via MinHook)

| Part | What it does |
|---|---|
| Separate saves | Redirects every save file operation from `.sl2` to `.kc2` (create, attributes, delete, move, replace, copy). The vanilla save is never touched. |
| Server block | DNS lookups for `*.fromsoftware-game.net` fail, so the modded game never reaches the official servers. Steam itself is untouched. |
| Fail-safe | If either part above can't be set up, the game is closed instead of running half-protected. |
| Sessions | **F9** (host) and **F10** (join) drive the game's own session and summon code, using a Steam lobby and Steam P2P. |
| Online state | Clears the game's two "offline" flags (they turn on because the server login is blocked) and keeps them cleared for as long as a co-op session runs. |
| Event checks (test) | Logs the area events' multiplayer checks. **F11** toggles an experiment that hides the session from them, and **F8** writes a marker line in the log. |
| Log | `Game\kindred\kindred.log`, rewritten on every launch. |

### Hosting and joining

1. The host presses **F9**. Kindred calls the game's create-host-session function and the game opens a Steam
   lobby. Kindred then reads the game's session info (63 bytes: the session ID, `NXRV` header, host name, host
   Steam ID and lobby ID), and writes it to the log as a hex `join =` line.
2. The guest pastes the line into `kindred.ini` and presses **F10**. Kindred rebuilds the game's search
   result from it and starts the game's own join with it.
3. When the guest enters the lobby, the host's Kindred creates the game's host-side summon controller for
   that guest. From there the game's own netcode takes over: handshake, player data, then live game traffic.

## Test log

| Test | What changed | Result |
|---|---|---|
| 1 | Launcher, save redirect, server block | Pass: saves go to `.kc2`, official servers blocked |
| 2–3 | F9 alone | Pass: the game's session system is ready even offline, host session created, Steam lobby created, session info written and read back identically |
| 4 | First two-player join | Guest controller didn't advance. The log also reported "created" when the game had refused, which is fixed |
| 5 | Logging of end reasons | Guest ended with reason 19: the game's offline flag (multiplay manager `+0x08`), set about 16 s after the blocked login |
| 6 | Guest clears the flag | Guest entered the lobby and reached the "joined" state. The host, on the older build, dropped after about 7 s |
| 7 | Both clear the flag | Session held, but both sides stalled at state 2 |
| 9 | Extensive logging (P2P packets, Steam callbacks, field watches) | Handshake stopped after the first hello. Causes: F9 pressed twice left two sessions fighting over packets, and the join line carried zeros instead of the session ID. Also a "pure virtual function call" error on exit, likely from the orphaned session |
| 10 | F9 refused while hosting; join line carries the real session ID | Full handshake and player data exchanged, then both sides ended with reason 6 after about 6 s |
| 11 | Clear the second offline flag too, and keep both cleared | **First working co-op.** Guest in the host's world for about 11 minutes. The game turned the offline flags back on 4 times and Kindred cleared them each time |
| 12 | Event check logging, F11 experiment, F8 markers | Built, not run (folded into 13) |
| 13 | Pull request #1's features in minimal form (below) | Built, not run yet |

## Pull request #1 (Zyercas, merged 21 Dec 2026)

The pull request rewrote the test 4 code into a large layered architecture (about 11,000 lines plus 4,300 lines of
tests) before tests 5–11 found what makes co-op work. Test 12 stayed the main line and every feature of the pull
request was added to it in minimal form, about 960 lines in total:

| Feature | In 0.3.0-test13 |
|---|---|
| Password lobbies and handshake | lobby data with a password hash; guest search by it; a 16-byte password proof before the host lets a guest in |
| Steam invites, `+connect_lobby` | one Steam callback, same join path |
| Seeker of Fire / Mod Engine | fingerprint of the override folder (names, sizes), `blockNetworkAccess` and DS2 Seamless Co-op warnings |
| Settings | `kindred.ini` read with Windows' INI reader: password, join line, max guests, keys, save extension, same-mod check |
| Save profiles, leave key, crash dumps, log rotation, launcher version check | a few lines each |
| Observer | send-home, phantom-return and event-flag hooks, `world:` line (map, phantom id, loading) |
| Left out | layered framework, fault-containment wrappers, signature scanner, game-thread queue, framed protocol, world-state replica (did nothing yet), fuzz/platform test suites, rules settings (were only sent, not applied) |

## What we learned about the game

All addresses are `exe+RVA` in `DarkSoulsII.exe` 1.03 (PE timestamp `0x6322EF1D`). The full map with evidence is
in [docs/re-map.md](docs/re-map.md).

- **Session layer:** FromSoftware's DLNRD library. On Steam, a session is a public Steam lobby plus Steam P2P
  (`SteamSessionLight`, vtable `0x11B1058`). The game normally gets the lobby from its server; Kindred passes it
  from host to guest itself.
- **Session ID:** creating a host session generates a random 16-byte ID at session manager `+0x78`. The game's
  join function (`0x520450`) copies the guest's copy of it (session info `+0xA8`) to the same place, so both
  sides must carry the host's value.
- **Summon controllers:** guest `NetSummonJoinMultiplayCtrl` (vtable `0x10D7BD8`, state `+0xF8`, end reason
  `+0x120`), host `NetSummonAcceptMultiplayCtrl` (vtable `0x10D7998`, state `+0x150`, end reason `+0x198`).
  Both are created by factory functions (`0x2C6330` guest, `0x2C5F30` host) on the multiplay manager.
- **Offline flags:** multiplay manager bytes `+0x08` and `+0x09` turn on after the blocked login. The guest
  won't start while `+0x08` is on. The host's state-9 handler (`0x2BF440`) ends the session with reason 6 while
  `+0x09` is on, and sends that reason to the guest.
- **Area event checks:** fog walls and the multiplayer lock-in are driven by event condition objects, such
  as `IsMultiPlay` (`0x46FE70`), `IsHost`, `IsHostDead`, `IsOffline` (`0x46FF20`), `CompareMultiPlayNum` and
  `IsPlayerInsideMultiPlayZone` (`0x46FB80`). Test 12 logs which of these the areas actually use.

## Known issues

- Phantom limits: the guest can pass a fog only after the host, the black fog keeps both players in the
  current area, and you can't change area together yet.
- Enemies past a fog were frozen and couldn't be killed, on both screens. Cause unknown; test 12 looks for it.
- The game keeps turning its offline flags back on, and Kindred clears them every frame during a session. That
  works, but it's a workaround.
- Two values in the host's summon data are still guesses (sign type 1, two numbers set to 0).
- The test builds write large logs and include test hotkeys (F8, F11); both go before a release.

## Next steps

1. Run test 12: see which event checks draw the black fog and freeze the enemies, and whether F11 removes
   the lock-in.
2. Move between areas together: the guest's game has to follow the host through loading screens.
3. Guest as a full player instead of a phantom, so the phantom limits no longer apply.
4. Seamless rules: guest never sent home (boss kills, deaths), respawn at bonfires, shared progress.
5. In-game feedback (beeps only for now).
6. Release cleanup: remove the test logging and hotkeys, refresh the README.

## Notes

- Built from scratch. It shares no code with other co-op mods.
- Requires owning Dark Souls II: SotFS on Steam. No game files are included in this repository.
- Uses [MinHook](https://github.com/TsudaKageyu/minhook) (BSD-2-Clause); its license ships as
  `kindred\MinHook-LICENSE.txt`.
- Not affiliated with FromSoftware or Bandai Namco.
