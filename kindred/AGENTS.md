# Working on Kindred Co-op

Kindred is a seamless co-op mod for **Dark Souls II: Scholar of the First Sin, PC 64-bit, exe 1.03**: a C++17 DLL
(`kindred.dll`) that `kindred_launcher.exe` loads into the game while it is suspended. It must stay compatible with
**Seeker of Fire** (loaded by Mod Engine: `dinput8.dll` + `modengine.ini`).

## Priorities (in this order)

1. **Bare minimum.** Only code that the mod needs to run. No frameworks, no speculative hooks, no features that do
   nothing yet. Prefer a few plain lines in the file that uses them over a new abstraction.
2. **What works in game stays as it is.** The co-op path confirmed in test11 (join line, offline flags, session ID,
   host controller on lobby entry) is not restructured; new features go around it.
3. **Never damage player data.** Vanilla `.sl2` and Seamless `.co2` saves, game files and mod files are never written.
   FromSoftware's servers are never contacted. If the save redirect or the server block can't be set up, the game closes.
4. **Seeker of Fire compatible.** No vanilla event-flag, enemy or param IDs compiled in. Never edit `modengine.ini` or
   hook Mod Engine or `ws2_32!WSAStartup`.

## Layout

```
launcher/launcher.cpp   start suspended, load the DLL, wait for "ready", resume; version warning; launcher.log
mod/dllmain.cpp         start-up order: log, config, crash dump, compat, hooks, features, "ready" event
mod/config.*            kindred.ini (Windows INI reader)
mod/save_redirect.*     .sl2 -> .kc2 (or [save] extension) file hooks          (critical)
mod/net_block.*         DNS block for *.fromsoftware-game.net                    (critical)
mod/session.*           F9/F10/leave, join line, password lobbies + proof, invites, offline-flag fix, diagnostics
mod/steam.*             Steam calls through the game's steam_api64.dll accessors (slot numbers from the SDK)
mod/compat.*            Mod Engine override fingerprint, blockNetworkAccess, DS2 Seamless Co-op detection
mod/notice.*            messages to the player: click-through window on its own thread, no game code
mod/protocol.*          Kindred's messages on channel 7 (pure): Hello, Welcome, State, Rest
mod/progress.*          crash-safe progress log format (pure); only in the tests until the game side is known
mod/events.*            world rules: area event checks (no black fog), guest visitor checks
mod/travel.*            refuses journeys (loading screens) during a session
mod/observe.*           send-home / event-flag / prompt hooks, "world:" line
mod/crash.*             minidump on a crash (chained to the game's handler)
mod/heapwatch.*         crash guards: fix for the bit-16 stray write (its writer: exe+0x517E70), update-list guard, heap scan
mod/game.*              every address in DarkSoulsII.exe 1.03 and the build check
mod/rules.*             pure helpers (no windows.h); each pure file has its tests in tests/test_<name>.cpp
docs/re-map.md          what is known about the exe, with the evidence (test logs)
re-tools/               Python scripts for static analysis (needs your own DarkSoulsII.exe)
```

## Rules that keep the game alive

- Game addresses live in `mod/game.h` only, each with where it came from. Only 1.03 is supported (`IsSupportedBuild`).
- Check an object's vtable before reading it when the code doesn't own it. Follow unverified pointer chains only
  through readable memory (see `observe.cpp`).
- Hook detours always call the original and don't change arguments or results, unless that is the feature's
  documented job (the event-check experiment). Detours on unknown signatures only record; logging happens later.
- Game state and Steam are touched on the game thread (the `SteamAPI_RunCallbacks` hook in `session.cpp`).
- Steam P2P: Kindred's own messages use channel 7, and none may be 16 bytes long (the password proof). Never call `CloseP2PSessionWithUser` (it cuts the game's own link).
- Anything read from a lobby or a peer is bounded and checked before use.

## Build and test

```
cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release   # or: cmake -B build -A x64
cmake --build build -j
for t in rules protocol progress; do g++ -std=c++17 -Imod tests/test_$t.cpp mod/$t.cpp && ./a.out; done  # unit tests
```

A change is done when it builds with no warnings and the unit tests pass. Things only the game can confirm are
marked **verify in game** and checked with the next two-player test; write the evidence into `docs/re-map.md`.
