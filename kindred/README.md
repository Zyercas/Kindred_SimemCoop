# Kindred Co-op — Dark Souls II: Scholar of the First Sin

A seamless co-op mod for **Dark Souls II: SotFS on PC (64-bit, game version 1.03)**, built from scratch.

**Status: 0.3.0-test23.** Two players can play together through the game's own summon code (since test 11), across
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

## Playing together (0.3.0-test23)

Both players need this same build, Dark Souls II 1.03 and the same Seeker of Fire files. Keys (changeable in
`kindred.ini`): **F9** host, **F10** join, **F7** leave. Test tools: **F11** solo rules off/on (on by default; off brings the black fog
back, test only), **F8** log marker.
A normal beep means a step worked, an error beep that it didn't; `Game\kindred\kindred.log` says why.

**Password mode** (`[session] password` set, the same on both PCs):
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

Still a guess in this build: the sign type (1) and two numbers in the host's summon data (0). Still to verify in
game: the leave key (calls the game's own leave-session), invites, and the observer's `world:` line.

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
| 2 🔧 | Own sessions on Steam: host and join work (join line, password lobbies, invites) |
| 3 | Seamless rules: no "sent home", respawn at bonfire, synced world progress and bonfire rests |
| 4 | Your changes compared with Seamless Co-op; enemy scaling tuned for Seeker of Fire |

## Layout

See [AGENTS.md](AGENTS.md) for what each file does and the rules for changing them.
