# Kindred Co-op: progress so far

*Last updated 22 December 2026. Current build: 0.3.0-test24 (starts and loads a character in the game; co-op not tested yet).*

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
| World rules | Area events and event scripts never see a multiplayer session, so the black fog walls are never created. In a session the guest's event and talk scripts and bonfire prompt treat the guest as a host. Every other "visitor" check that fires on the guest is logged once per call site. **F8** writes a marker line in the log. |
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
| 13 | Pull request #1's features in minimal form (below) | Co-op across areas (Things Betwixt, Majula, Forest) for 6 minutes; enemies move and take damage. Ended when the guest killed themselves to test the fog (go home, reason 2); the host crashed running up to the black fog as the game tore it down |
| 14 | Reason-2 "go home" orders ignored | Withdrawn: reason 2 is the phantom's death |
| 15 | Go-home orders logged with the phantom type | Not run (test 13 was played instead, twice: two more crashes, see below) |
| 16 | No black fog; guest uses levers, doors, NPC talk and bonfires | Host crashed 3 times. Twice inside the go-home logging hook (the game also enters that function 3 bytes in, inside the hook's patch). Once 0.3 s after the guest was sent home when the host lit a new bonfire: saving map objects hit a freed component, the same pattern as both test 13 crashes after the guest left. The guest still can't rest at bonfires the host lit |
| 17 | Go-home hook removed; prompts and active areas logged | No crash. The guest lit a bonfire. Neither player could rest: "Cannot use bonfire" (the game refuses resting during any session) |
| 18 | Both players can rest at bonfires during a session | Both sat down and stood up at once, no bonfire menu: two more session checks close it. The host's rest brought enemies back, the guest's didn't. The guest's log lists every visitor check his game makes |
| 19 | Bonfire menu during a session; a guest's rest resets the host's world too (Seamless rule), except during a boss fight | Bonfire menu works for both; the guest's rest reached the host and reset its world. Host crashed after travelling to Majula while the guest travelled elsewhere; the guest's Travel list showed only his own bonfires. Later the guest crashed on the host's enemy data for an area his game hadn't loaded, and the host crashed 2 s after he rejoined. The dumps show one bug behind five host crashes since test 13: a stray write sets bit 16 in map objects (docs/re-map.md) |
| 20 | Guest: skip enemy data for areas not loaded. Both: heap watch (find, repair and trace the bit-16 writes) | The guest's weak PC lagged: the scan read 4 MB every frame (about 17 full passes a second). The three active areas share one 14 MB heap. 60 false finds, all one value (exe+0x10C5200, static data, not a map class, so not touched). Two Firekeepers for the guest |
| 21 | Heap watch capped at 1 MB and 0.25 ms per frame, scan time logged; repeated false finds counted instead of logged | Still 5 ms a frame on the guest's PC (stalls up to 255 ms), about 1 ms on the host. Joining failed at first: unzipping the release replaced the host's kindred.ini, so the host ran without a password while the guest searched for password lobbies. Played again: the host travelled to Things Betwixt while the guest stayed in Majula, the guest rested (the host's world reset), the host rested and travelled back to Majula and crashed in the entity update lists (exe+0x40D33B), like test 19's 23:14 crash: an object of the unloaded area was still listed. For the guest the black fog between areas is still there, and a big door blocks the next area |
| 22 | Heap watch only on the host, 16 KB steps, pauses after a slow frame. The release shipped kindred.example.ini instead of kindred.ini (undone in test 23) | Not run (test 21 was played) |
| 23 | Update-list guard: listed objects that are gone are unlinked before the game updates them (the travel crash). The release ships kindred.ini again | Built, not run yet |
| 24 | Stability and groundwork, below | Built with no warnings, unit tests and the stand-in game pass. Not run in the game yet |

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

- Crashes after the players were in different areas or the host travelled. Two kinds so far:
  - The host travels and the game updates an object of the area it just unloaded (tests 19 and 21). Test 23 unlinks
    such objects before the update and logs them.
  - A stray write sets bit 16 in a map object; the game crashes later when it uses it (five crashes, tests 13-19).
    The writer was found in the exe (`0x517E70`, see `docs/re-map.md`) and test 24 has a fix. **Verify in game.**
- Story journeys (memories, the ending, the primal bonfires) can still start during a session: Kindred only warns.
- Enemies outside the area where the session started are not kept in sync by the game.
- The guest still meets the black fog between areas, and a big door blocks the next area for him. The host doesn't.
- The guest sees NPCs now, but the Firekeeper twice.
- The game keeps turning its offline flags back on, and Kindred clears them every frame during a session. That
  works, but it's a workaround.
- Two values in the host's summon data are still guesses (sign type 1, two numbers set to 0).
- The test builds write large logs and include a test hotkey (F8); both go before a release.

## What was done in tests 19-23 (21-22 Dec 2026)

- **Test 19, bonfires.** The game refuses to let anyone rest while a session is on, and closes the bonfire menu.
  Kindred answers "no session" to those three checks during a Kindred session, so both players sit, get the menu
  and rest. When the guest rests, his Kindred tells the host's Kindred (5-byte message on channel 7), and the host's
  game runs the same world reset as its own rest (enemies come back), unless a boss fight is on.
- **Crash analysis.** All the crash dumps since test 13 were compared. Five host crashes have one cause: something
  sets one bit (`0x10000`) inside a map object, and the game crashes later when it uses that object. Every one came
  after the players had been in different areas or the host had travelled. Two other crashes (tests 19 and 21)
  came right after the host travelled: the game updated an object of the area it had just unloaded.
- **Test 20.** The guest's game crashed reading the host's enemy data for an area it hadn't loaded; Kindred now
  skips that data. The heap watch was added: it searches the loaded areas' memory for the one-bit damage, logs it,
  repairs map objects and watches the spot to catch the code that did it.
- **Tests 21-22.** The heap watch made the guest's weak PC lag (5 ms a frame, freezes over 100 ms). It now runs only
  on the host, in small steps, and pauses after a slow frame.
- **Test 23.** Before the game updates its object lists, Kindred checks every entry and removes objects that are
  gone, with a log line. That should turn the travel crash into a log line. The release ships `kindred.ini` again.

- **Test 24** (**verify in game**, nothing here has run in it):
  - A guest's rest resets the host's world only after it has been settled for 2 seconds, never while loading. The reset
    used to run at once, and both travel crashes came shortly after a guest's rest.
  - F11 is gone: bringing the black fog back and removing it is a known crash. The enemy lookup guard also checks for
    a missing map manager.
  - Co-op is refused when a hook it needs is missing, or the exe isn't 1.03.
  - 1 to 5 guests, rejoining, retry when the game refuses a guest, one place that clears a session, and the leave key
    cancels a pending search or invite. Only 2 players have been tested.
  - Messages to the player in a small window: why something was refused, who joined, when the session ended.
  - Channel 7 now carries framed messages (`mod/protocol.*`), and guests read it too. Hello/Welcome compare the Kindred
    version and mod files, also in join-line mode. Once a second State shares each player's area and loaded areas.
  - From that, a warning when the group is spread over more areas than the game can keep loaded. Only a warning until a
    test shows the readings are right.
  - The file format for a guest's shared progress (`mod/progress.*`), in the tests only.
  - The bit-16 writer: when a session ends, the host's game writes to the enemy records of the area where the session
    started, even if that area was unloaded and its memory reused. Kindred now drops those links when the area unloads.
    Very likely the cause of the five crashes, and probably of the two travel crashes.
  - Travel is refused during a session: bonfire travel, homeward items and spells, New Game+. A guest isn't let in while
    the host is loading or travelling.
  - The host asks the game's own checks before accepting a guest: a refused guest could close the whole session.
  - The update-list guard also covers the list that worker threads update, and keeps the live objects after a dead one.
  - The heap watch only reports now. Its repair and its watchpoints are gone.
  - First start in the real game (22 Dec 2026) crashed before the title (`exe+0xAF429B`): the mouse moved over the window
    before the game had made its mouse object. Such messages are now ignored until it exists.
  - `max_guests` defaults to 3, the game's own limit. 4 or 5 raises that limit.
  - `[test] real_multiplayer_answer = 1` gives scripts the true "multiplayer" answer (default off), to test if the black
    fog really depends on it.

## To do (agreed 22 Dec 2026)

Seamless rules, with where Kindred stands:

| Seamless rule | Kindred |
|---|---|
| No fog walls or limits | Host: done (test 16). Guest: not yet, black fog between areas and a big door still block him |
| Resting resets the world for everyone | Built (test 19): the host's world resets when the guest rests. Not yet seen on screen. Both travel crashes came soon after a guest's rest |
| Bonfire menu during co-op | Done (test 19) |
| Progress carries over (bonfires, bosses, doors) | Not yet. The guest's game records nothing in the host's world; his Travel list shows only his own bonfires |
| Each player travels on his own | Not yet. Travelling while apart crashes the host (test 23 guards one cause) |
| Death respawns you at your bonfire instead of sending you home | Not yet |
| NPCs visible and talks synced | Partly: the guest sees NPCs, the Firekeeper twice |

Order:

1. Stability: no crash when the host travels or the players are apart (tests 23+): run test 24, first alone, then
   with two players. Keep the party within two areas. No new features before three 2-hour sessions without a crash.
2. The guest's black fog and the door to the next area.
3. Shared bonfires, then bosses, doors and levers in both saves.
4. Travel as a group: the session ends, the host travels, the guests rejoin by themselves. Separate travel is out: the
   game can't keep that many areas loaded.
5. Death: respawn at your own last bonfire in the same world.
6. NPCs: one Firekeeper, talks synced.
7. Release cleanup: remove the test logging and hotkeys, refresh the README.

## Notes

- Built from scratch. It shares no code with other co-op mods.
- Requires owning Dark Souls II: SotFS on Steam. No game files are included in this repository.
- Uses [MinHook](https://github.com/TsudaKageyu/minhook) (BSD-2-Clause); its license ships as
  `kindred\MinHook-LICENSE.txt`.
- Not affiliated with FromSoftware or Bandai Namco.
