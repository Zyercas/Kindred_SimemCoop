# Kindred architecture

Kindred is a seamless co-op mod for Dark Souls II: SotFS 1.03 (64-bit), meant as a stable replacement for
DS2 Seamless Co-op and compatible with Seeker of Fire (SoF). This document is the contract every part of the
code follows. If code and this document disagree, one of them is a bug.

## Goals, in priority order

1. **Never crash the game.** A wrong offset, an unexpected game state, a hostile or outdated peer, a missing
   file: each costs at most one feature, never the process. The player keeps playing (alone, if need be).
2. **Never desync.** Players that could diverge are not allowed into the same session; shared state has exactly
   one writer; every change is versioned and idempotent; a peer that falls out of step is resynced or removed.
3. **Never damage the player's data.** Vanilla `.sl2` and Seamless Co-op `.co2` saves are never touched; game and
   mod files (SoF) are never written; FromSoftware's servers are never contacted.
4. **Minimal footprint ("conservative with the map").** Only what an enabled feature needs is resolved, hooked or
   read. No blanket scans, no speculative hooks, no forcing the game to load map areas it hasn't loaded itself.
   World-state sync is scoped to the maps a player actually has loaded.
5. **Seeker of Fire compatible.** Kindred never assumes vanilla content: no hard-coded vanilla event flag lists,
   enemy IDs or param rows. Both players must run byte-identical mod content, which Kindred checks.

## Layers

```
mod/core/      Pure C++17. No <windows.h>, no game addresses, no Steam. Deterministic, clock injected.
               Unit-tested on any OS (tests/test_*.cpp). Everything that decides something lives here.
mod/platform/  Windows plumbing: hooks (MinHook), log, guard (fault containment), sigscan, game thread, crash report.
mod/game/      DarkSoulsII.exe 1.03: symbol table with per-symbol verification (symbols.h), structure offsets (layout.h),
               and small typed accessors that read game objects only through guard::.
mod/steam/     Steam interfaces through the game's own steam_api64.dll (no SDK headers), P2P transport.
mod/features/  What the mod does, each a features::Feature: save_redirect, net_block, mod_compat, session, observer...
mod/dllmain.cpp Registers features, installs them, signals the launcher.
```

Dependencies point downward only: features → steam/game/platform/core; game → platform; core → nothing.

## Threads

| Thread | May do | Must not |
|---|---|---|
| Init thread (from DllMain) | install hooks while the launcher keeps the game suspended | touch game objects, call Steam |
| **Game thread** (calls `SteamAPI_RunCallbacks`; our hook runs `game_thread::Pump()` right after) | everything that touches game memory, game functions, Steam interfaces; all feature `Tick()`s | block (no file IO, no waits) |
| Hook detours (file, DNS) on any thread | their own logic with their own locks | call into features or game state |
| Background worker (fingerprint hashing) | file reads, hashing | anything else; it posts results with `game_thread::Post` |

## Fault containment

- Game memory is read only through `guard::Read / Chase / ReadBytes`. Game functions are called only through
  `guard::Invoke`. A fault inside is caught, logged once with its address, and the calling feature is disabled
  (`features::Disable`), which disables its hooks (they pass through) and runs its `Shutdown()`.
- Every game address comes from `game::Resolve(Sym)`, which verifies it on first use (build timestamp, then signature,
  .pdata function start, RTTI vtable name, or RIP-relative global). Unverified = 0 = feature stays off.
- Before reading an object, check what it is: `game::IsA(obj, Sym::VtX)`.
- Critical features (save redirect, server block) close the game if they can't install. Nothing else may.
- A crash report (minidump + log line) is written if the process dies anyway, without replacing the game's own handler.
- Every hook detour is exception-free C++ (no throw across the game's frames) and calls the original on every path.

## Sessions (high level)

The game's own co-op machinery (Steam lobbies + its `NetSummon*` controllers, docs/re-map.md) carries the actual
gameplay traffic. Kindred replaces only what FromSoftware's servers did (matchmaking: who joins whom), and adds its
own control channel for compatibility checks and seamless rules:

1. Host: the game creates its Steam lobby (`CreateHostSession`). Kindred publishes on that lobby: protocol version,
   password tag (`core::lobby` — SHA-256 based, never the password), content fingerprint, session info bytes.
2. Guest: searches lobbies filtered by protocol version + password tag, reads the lobby data **without joining**,
   compares the content fingerprint, and only then feeds the session info to the game's guest factory.
3. Both: once in the lobby, Kindred's control channel (ISteamNetworking, Kindred's own P2P channel; `core::Transport`)
   runs the handshake: Hello (versions, fingerprint, build) → Challenge (nonce) → Proof (SHA-256 of nonce + password)
   → Welcome (host's session rules) or Reject (reason). The host creates the game's host-side controller for a guest
   only after Welcome. Nobody plays with mismatched content, versions or rules.
4. Heartbeats every second; a peer silent for 10 s is lost; leaving is explicit and clean on both sides.

## World state (seamless rules, later phases)

Shared world facts (event flags, bonfires, boss kills...) go through `core::replica`: the host is the only writer;
guests send proposals, the host validates, commits with a monotonically increasing revision and broadcasts. Facts are
scoped (global or per map ID); a guest receives a map's facts only while it reports that map as loaded, and gets a
snapshot of that map's facts when it loads it. A revision gap triggers a resync of that scope. Applying a fact is
idempotent. No vanilla IDs are compiled in: which flag ranges are shared is data, so SoF can be supported.

## Seeker of Fire / Mod Engine

- SoF is loaded by Mod Engine (`dinput8.dll` + `modengine.ini` override folder). Kindred never touches those files
  and never hooks Mod Engine's code; its own file hooks only rename save files.
- `features/mod_compat` computes a content fingerprint of the mod content (override folder from `modengine.ini`,
  plus relevant game files) on a background thread, cached by path/size/mtime. Peers must match exactly.
- It also detects conflicting mods in the same process (DS2 Seamless Co-op) and turns sessions off with a clear message.

## Configuration

`Game\kindred\kindred.ini`, parsed by `core::config` (pure; unknown keys warned, bad values clamped, defaults
always valid). The host's session rules are sent to guests in Welcome, so a guest's local rule settings can't cause
divergence.

## Testing without the game

- `kindred_tests`: all pure logic, including multi-peer session simulations over a fake transport (loss of peers,
  hostile/malformed bytes, version/content mismatch).
- `kindred_platform_tests` (Windows): guard containment of real access violations, signature scan, game thread queue.
- `e2e/`: the launcher injects the real DLL into a stand-in `DarkSoulsII.exe` (save redirect, DNS block).
- Things only the real game can confirm are marked **verify in game** in code and in docs/re-map.md.
