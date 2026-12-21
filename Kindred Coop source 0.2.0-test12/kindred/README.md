# Kindred Co-op — Dark Souls II: Scholar of the First Sin

A seamless co-op mod for **Dark Souls II: SotFS on PC (64-bit, game version 1.03)**, built from scratch.

**Status: 0.2.0-test12.** Two players can play together through the game's own summon code (since test 11). The guest is
still a normal phantom with the game's phantom limits. See [PROGRESS.md](PROGRESS.md) for the full history.

## What it does

- `kindred_launcher.exe` starts the game paused, loads `kindred.dll` into it, and resumes the game
  once the two things below are active.
- **Separate saves:** while modded, every save file the game opens, checks, moves, copies or deletes is
  redirected from `.sl2` to `.kc2` (backups and temp files too). Your vanilla `.sl2` and Seamless Co-op's
  `.co2` are never touched.
- **Off the official servers:** lookups for `*.fromsoftware-game.net` fail, so the modded game can't reach
  FromSoftware's servers. Steam is untouched.
- If either can't be set up, the game is closed instead of running half-protected.

Mod Engine (`dinput8.dll` + `modengine.ini`) keeps loading your mod files, e.g. Seeker of Fire. Kindred doesn't touch them.

To bring an existing character over, copy `DS2SOFS0000.sl2` (or `.co2`) in
`%APPDATA%\DarkSoulsII\<id>\` and rename the copy to `DS2SOFS0000.kc2`.

## Install

Copy into `...\steamapps\common\Dark Souls II Scholar of the First Sin\Game\`:

```
Game\
  kindred_launcher.exe
  kindred\
    kindred.dll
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

## Two-player test (0.2.0-test12)

Checks whether a guest can join the host's world through the game's own co-op code, with Kindred passing the
session from host to guest instead of FromSoftware's servers. Both players need this same build, Dark Souls II 1.03 and the same Seeker of Fire files.

**Host**
1. Start with `kindred_launcher.exe`, load your character, press **F9** once (a second press is refused).
2. After a beep, open `Game\kindred\kindred.log` and find the line that starts with `join = `.
3. Send that whole line to your guest.

**Guest** (don't press F9)
1. Paste the line into `Game\kindred\kindred.ini` under `[session]`, replacing the empty `join =`, and save.
2. Start with `kindred_launcher.exe`, load your character, press **F10**.

Press F10 **once**. A normal beep means a step worked, an error beep that it didn't. Afterwards, both send their `kindred.log`:
the `state:` lines show how far the session got on each side.

What's still a guess in this build: the sign type (1) and two numbers in the host's summon data (0). The two
64-bit values in the session info are now the host session's own pair. The logs will show which one breaks, if any.

Test 12 hotkeys (both players): **F11** switches "solo rules" on/off (one beep on, error sound off): the area
events stop seeing the multiplayer session, which should remove the black lock-in fog. **F8** writes a marker
line in the log: press it when you reach a black fog, see frozen enemies, or anything odd, and say which mark
was what.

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
  `g++ -std=c++17 -Imod tests/test_rules.cpp mod/rules.cpp && ./a.out`
- End-to-end without the real game: run `build\e2e\kindred_launcher.exe`. It loads the mod into a stand-in
  `DarkSoulsII.exe` that writes a save and looks up the official servers. `build\e2e\fake_game_result.txt` should read:

  ```
  write_save=1
  attr_vanilla_name=1
  getaddrinfo_official=11001
  getaddrinfo_localhost=0
  GetAddrInfoW_official=11001
  gethostbyname_official=null err=11001
  done=1
  ```

  and `build\e2e\saves\` should contain only `DS2SOFS0001.kc2`. (11001 = host not found.)

## Roadmap

| Phase | What |
|---|---|
| 0 ✅ | Launcher, separate saves, server block |
| 1 🔧 | Map the game: session, summon, death, boss-kill, event-flag and bonfire functions in `DarkSoulsII.exe` 1.03. In progress: see [docs/re-map.md](docs/re-map.md) |
| 2 🔧 | Own sessions on Steam: host and join work (copy-paste join line); password lobbies still to do |
| 3 | Seamless rules: no "sent home", respawn at bonfire, synced world progress and bonfire rests |
| 4 | Your changes compared with Seamless Co-op; enemy scaling tuned for Seeker of Fire |

## Layout

```
launcher/launcher.cpp      start paused, load the DLL, wait for "ready", resume
mod/dllmain.cpp            start-up and fail-safe
mod/save_redirect.cpp      .sl2 -> .kc2 file hooks
mod/net_block.cpp          DNS hooks for the official servers
mod/session.cpp            F9 host / F10 join through the game's session and summon code, online-state fix
mod/steam.cpp              the few Steamworks calls the mod makes itself
mod/game.cpp               game build check and addresses
mod/events.cpp             area event multiplayer checks (test logging, F11 experiment)
mod/hooks.cpp              MinHook wrapper
mod/log.cpp                kindred.log
mod/rules.cpp              save path rule and server match (unit-tested)
tests/                     unit tests and the stand-in game
config/kindred.ini         the guest's join line
PROGRESS.md                what has been done and tested so far
docs/re-map.md             phase 1 map of the game's co-op code
re-tools/                  analysis scripts used to build the map (not part of the mod)
third_party/minhook        MinHook (BSD-2-Clause), license ships as kindred\MinHook-LICENSE.txt
```
