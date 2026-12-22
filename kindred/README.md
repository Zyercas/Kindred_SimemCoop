# Kindred Co-op — Dark Souls II: Scholar of the First Sin

A seamless co-op mod for **Dark Souls II: SotFS on PC (64-bit, game version 1.03)**, built from scratch.

**Status: 0.3.0-test24.** Two players can play together through the game's own summon code (since test 11), across
areas (since test 13). Test 16 removes the black fog (area events never see the session) and lets the guest use
levers, doors, NPC talk and the bonfire prompt. See [PROGRESS.md](PROGRESS.md) for the full history.

## What it does

- `kindred_launcher.exe` starts the game paused, loads `kindred.dll` into it, and resumes the game once the save
  redirect and server block are active. It warns if `DarkSoulsII.exe` isn't 1.03 and writes `kindred\launcher.log`.
- **Separate saves:** every save file the game touches is redirected from `.sl2` to `.kc2` (or the `[save] extension`
  you set). Your vanilla `.sl2` and Seamless Co-op's `.co2` are never touched.
- **Off the official servers:** lookups for `*.fromsoftware-game.net` fail. Steam is untouched.
- If either can't be set up, the game is closed instead of running half-protected.
- **Co-op** in two modes (see below), Steam friend invites in password mode, and a leave key.
- **Seeker of Fire:** Mod Engine keeps loading your mod files. In password mode the guest checks that the host's
  Mod Engine override folder has the same files (names and sizes) before joining. Kindred warns if `modengine.ini`
  blocks network access or DS2 Seamless Co-op is loaded at the same time.
- `kindred.log` (previous run in `kindred.prev.log`) records what happened; a crash writes `crash-*.dmp` next to it.

To bring an existing character over, copy `DS2SOFS0000.sl2` (or `.co2`) in `%APPDATA%\DarkSoulsII\<id>\` and rename
the copy to `DS2SOFS0000.kc2`.

## Install

Copy into `...\steamapps\common\Dark Souls II Scholar of the First Sin\Game\`:

```
Game\
  kindred_launcher.exe
  kindred\
    kindred.dll
    kindred.ini
```

With Steam running, start the game with `kindred_launcher.exe`. To play unmodded, start it from Steam as usual.

## First test

1. Launch with `kindred_launcher.exe`. Seeker of Fire should still be there.
2. `Game\kindred\kindred.log` should show `active: saves use .kc2, official servers blocked`, and once the
   title screen tries to connect, `dns: <something>.fromsoftware-game.net BLOCKED`.
   If a FromSoftware host shows `allowed`, report it.
3. In game, the network connection should fail. That's the block working.
4. After saving, `DS2SOFS0000.kc2` exists in your save folder, and the `.sl2` and `.co2` modified dates haven't changed.

If the game closes and reopens through Steam with no `kindred.log` written, Steam restarted it without the mod.
In that case, create `steam_appid.txt` containing `335300` in the Game folder.

## Playing together (0.3.0-test24)

All players need this same build, Dark Souls II 1.03 and the same Seeker of Fire files. You can change
the keys in `kindred.ini`. **F9** hosts, **F10** joins and **F7** leaves or cancels a pending search or invite.
**F8** adds a log marker.
When the last guest leaves, the game closes the session, so the host presses **F9** again before anyone rejoins.
Messages appear in a small box near the top of the game window, for example why a join was refused. They can't be
seen in exclusive fullscreen, so play in borderless or windowed mode. Every message is also in `Game\kindred\kindred.log`.

In either mode, the host can set `[session] max_guests` to 1–5 (default 3), for up to six players including
the host. The game itself allows 3 guests; 4 or 5 raise its limit. **Only 2 players have been tested.**

**Password mode** (`[session] password` set, the same on all PCs):
1. Host: load your character, press **F9**.
2. Guest: load your character, press **F10**. Kindred finds the host's lobby by the password, checks the Kindred
   version and the mod files, and joins. The host lets the guest in after a password check.
3. Steam invites work too: the host invites the guest from the Steam overlay. If the guest's game isn't running,
   it must be started through `kindred_launcher.exe` (or the Steam launch options must point to it).

**Join-line mode** (no password; exactly the flow confirmed in test 11):
1. Host: load your character, press **F9** once. After a beep, open `Game\kindred\kindred.log`, find the line
   that starts with `join = ` and send it to the guest.
2. Guest: paste it into `Game\kindred\kindred.ini` under `[session]`, replacing `join =`, and press **F10** once.

A `join =` line in `kindred.ini` is always used first, also in password mode.

Still a guess in this build: the sign type (1) and two numbers in the host's summon data (0).
**Verify in game** with groups of three to six, leave and rejoin, automatic session cleanup, invites,
the messages, the "too far apart" warning and the observer's `world:` line.

## What the game can't do

Stability comes first: what can't be made safe is blocked or warned about.

| Limit | Why | Now |
|---|---|---|
| Players can't spread over the whole world | Each game loads only the areas around its own player, all in one small block of memory | Stay within two neighbouring areas, each loaded for the host and the guests. Kindred warns when the group is too far apart |
| No travel during a session | Host crashes came right after travelling with guests present | Bonfire travel, homeward items and spells, and New Game+ are refused with a message. Leave, travel, then host again |
| No story journeys during a session (memories, the ending, the primal bonfires) | They load another map, like travel | **Not blocked yet: please don't start one during a session.** Kindred warns when one starts |
| The host may be refused co-op after many lost connections | The game keeps a penalty per character | Kindred says so. A Bone of Order clears it |
| No more than 6 players | The game has 5 summon slots | The limit is 5 guests (3 unless you raise `max_guests`). Only 2 players have been tested |
| Everyone needs the same files | Different enemy or item data can crash the game | Password mode refuses the join. Join-line mode warns |

## Build

**Windows (Visual Studio 2022 with "Desktop development with C++"):**

```
cmake -B build -A x64
cmake --build build --config Release
cmake --install build --config Release --prefix out
```

`out\` then holds the `Game\` layout above.

**Linux cross-compile (mingw-w64):**

```
cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## Tests (not part of the mod)

- Unit tests: `ctest --test-dir build -C Release`, or on Linux
  `for t in rules protocol progress; do g++ -std=c++17 -Imod tests/test_$t.cpp mod/$t.cpp && ./a.out; done`
- End-to-end without the real game: run `build\e2e\kindred_launcher.exe`. It loads the mod into a stand-in
  `DarkSoulsII.exe` that writes a save and looks up the official servers. `build\e2e\fake_game_result.txt` should read:

  ```
  write_save=1
  attr_vanilla_name=1
  getaddrinfo_official=11001
  getaddrinfo_localhost=0
  GetAddrInfoW_official=11001
  gethostbyname_official=null err=11001
  notice=Co-op is off: this isn't Dark Souls II: Scholar of the First Sin 1.03.
  done=1
  ```

  and `build\e2e\saves\` should contain only `DS2SOFS0001.kc2`. (11001 = host not found.)

## Roadmap

| Phase | What |
|---|---|
| 0 ✅ | Launcher, separate saves, server block |
| 1 🔧 | Map the game: session, summon, death, boss-kill, event-flag and bonfire functions in `DarkSoulsII.exe` 1.03. In progress: see [docs/re-map.md](docs/re-map.md) |
| 2 🔧 | Own sessions on Steam: host and join work (join line, password lobbies, invites) |
| 3 | Seamless rules: no "sent home", respawn at bonfire, synced world progress and bonfire rests |
| 4 | Your changes compared with Seamless Co-op; enemy scaling tuned for Seeker of Fire |

## Layout

See [AGENTS.md](AGENTS.md) for what each file does and the rules for changing them.
