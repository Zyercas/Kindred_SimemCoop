# Working on Kindred Co-op

Kindred is a seamless co-op mod for **Dark Souls II: Scholar of the First Sin, PC 64-bit, exe 1.0.3**: a C++17 DLL
(`kindred.dll`) that `kindred_launcher.exe` injects into the game while it is suspended. It replaces DS2 Seamless
Co-op and must stay compatible with **Seeker of Fire** (loaded by Mod Engine: `dinput8.dll` + `modengine.ini`).

Read [docs/architecture.md](docs/architecture.md) before changing code. It is the contract; this file is the short version.

## Priorities (in this order)

1. **Never crash the game.** A bug costs one feature, never the process.
2. **Never desync.** Mismatched players can't join; shared state has one writer (the host); changes are versioned.
3. **Never damage player data.** Vanilla `.sl2` and Seamless `.co2` saves, game files and mod files are never written.
   FromSoftware's servers are never contacted.
4. **Minimal footprint.** Resolve, hook and read only what an enabled feature needs. No speculative hooks.
5. **Seeker of Fire compatible.** No vanilla event-flag, enemy or param IDs compiled in.

## Layout

```
mod/core/       pure C++17: no <windows.h>, no game addresses, no Steam; clock and randomness injected; unit-tested
mod/platform/   Windows plumbing: hooks (MinHook), log, guard (fault containment), sigscan, game thread, crash dumps
mod/game/       DarkSoulsII.exe 1.03: symbols.{h,cpp} (every address + how it's verified), layout.h (offsets), world.* (reads)
mod/steam/      Steam through the game's steam_api64.dll (pinned interface versions, no SDK headers), P2P transport
mod/features/   features::Feature implementations: save_redirect, net_block (critical), mod_compat, session, observer
mod/dllmain.cpp loads kindred.ini, registers features, signals the launcher
launcher/       kindred_launcher.exe
tests/          test_*.cpp: core unit tests (one runner, tests/check.h); platform/: Windows-only tests; fake_game.cpp: e2e stand-in
docs/           architecture.md (contract), re-map.md (what is known about the exe, and what to verify in game)
re-tools/       Python scripts for static analysis of DarkSoulsII.exe (needs your own copy of the exe)
config/         kindred.ini template shipped to players
releases/       old prebuilt releases (not built from this tree)
third_party/    MinHook (vendored, don't edit)
```

Dependencies point down only: `features → steam/game/platform/core`, `game → platform`, `core → nothing`.

## Build and test

Toolchain: CMake ≥ 3.21 with either Visual Studio 2022 (x64) or a 64-bit MinGW-w64 gcc with SEH (e.g. WinLibs, MSYS2
UCRT64) plus Ninja. Old 32-bit MinGW or gcc < 10 won't work.

```
cmake --preset mingw            # or: msvc
cmake --build --preset mingw
ctest --preset mingw            # kindred_tests (core) + kindred_platform_tests (MinGW only)
pwsh scripts/e2e.ps1            # launcher + DLL against the stand-in game; must print "e2e OK"
```

Run a subset of core tests: `build/mingw/kindred_tests.exe protocol` (substring filter on test names).
A change is done when it builds with **no warnings** (`-Wall -Wextra`), all tests pass, and e2e prints `e2e OK`.
Keep code MSVC-compatible even when you only build with gcc (no GCC extensions outside `#ifdef`, no VLAs).

## Rules that keep the game alive

- **Game memory:** read only through `guard::Read / Chase / ReadBytes`; call game functions only through
  `guard::Invoke`. Check an object's type with `game::IsA(obj, Sym::VtX)` before reading it.
- **Addresses:** only from `game::Resolve(Sym)`. To add one: add a `Sym` before `Count` and a row in `symbols.cpp`
  with the strongest check available (Signature > RipGlobal/Vtable > FunctionStart). Unverified = 0 = feature stays off.
- **Threads:** game state, game functions and Steam interfaces are touched only on the game thread (inside
  `game_thread::Pump`, i.e. a feature's `Tick` or a posted task). Hook detours on other threads only record data.
  Never block the game thread (no file IO, no waits, no modal dialogs).
- **Hook detours:** no exceptions out of a detour, always call the original, don't change arguments or results unless
  that is the feature's documented job, keep them cheap. Hooks belong to a feature (owner) so `features::Disable` can
  switch them off.
- **Faults:** a guarded fault or an exception in a feature → `features::Disable(feature, reason)`; the feature's
  `Shutdown()` must leave the game vanilla and never call into the game. Only critical features may close the game.
- **Peers are untrusted:** everything from the network or from lobby data is validated with bounded sizes
  (`core::ByteReader`, `core::lobby::ParseLobbyData`). No unbounded containers keyed by remote input.
- **Steam P2P:** use only Kindred's channel (`steam::kKindredChannel`). Never call `CloseP2PSessionWithUser`: it
  would also cut the game's own connection.
- **Never** hook `WSAStartup` (Mod Engine does), write into the game folder outside `Game\kindred\`, edit
  `modengine.ini`, or touch Mod Engine's `chainDInput8DLLPath`.

## Unknowns: "verify in game"

The game is not always available to whoever is working on the code. Anything that depends on the real exe or real
Steam behaviour and hasn't been confirmed in game is marked `verify in game` in the code and listed in
[docs/re-map.md](docs/re-map.md) ("Verify in game" checklist). Don't present a guess as a fact; when something is
confirmed, update re-map.md with the evidence (log lines, build, date).

## Adding things

- **Pure logic** (decisions, parsing, protocols, state machines) goes in `mod/core/` with a `tests/test_<area>.cpp`.
  The Windows side should be thin glue that feeds core objects and executes their decisions.
- **A feature:** subclass `features::Feature` (`mod/features/feature.h`), expose `MakeXxx(...)` in its header,
  register it in `dllmain.cpp`. Non-critical unless it protects player files or accounts.
- **A wire message:** add it to `core/protocol.{h,cpp}` with strict decode limits, a round-trip test, and make sure
  `tests/test_fuzz.cpp` still passes. Bump `kProtocolVersion` for any incompatible change.
- **A config key:** `core/config.{h,cpp}` (default, validation, warning), `config/kindred.ini` (documented), test.
- New `.cpp` files are picked up by CMake globs; re-run the configure step after adding one.

## Style

Follow the surrounding code: 4-space indent, 120 columns, `.clang-format` matches it. Format only lines you touch
(`git clang-format`), don't reformat whole files. Short comments that explain *why*. Log lines are for players and
testers: plain words, one line per event, include the values needed to diagnose.
