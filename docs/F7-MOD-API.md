# What F7 needs from a Payback 3 UP mod API

Discussion draft for Rick and the F7 maintainers. These are use cases from
the 3.0.6 fork. The loader design, language and API names are open.

## First experiment — a radio menu

Can a player enable F7 in the launcher, restart UP, open the menu and play
their own music without recompiling the game? A restart is fine for the
first version. This slice exercises input, the HUD, storage and a host
service without requiring any new player or vehicle hooks.

| Player action | What F7 needs from UP |
| --- | --- |
| Enable the mod | Start and stop callbacks, a log tagged with the mod ID, an API version and a way to query optional features. |
| Open the menu | Keyboard and controller actions with press and release timing. Hold Back/View for 500 ms to toggle F7. A tap must reach the normal binding exactly once. |
| Navigate while driving | Draw text and a selection highlight on the HUD. Consume only the menu's actions while open, keep simulation running and release input on focus loss or shutdown. |
| Add music | A writable per-mod directory that survives upgrades. Keep existing installations' `F7/Radio/` and preferences in the game directory. |
| Play music | Register a folder with UP's player, select the source, rescan, read track and indexing status, skip, go back, toggle playback and adjust volume. |

UP already handles decoding, mixing and when music plays in a vehicle.
The F7 menu and UP's audio settings should read and update the same source
and volume. If the folder source is unavailable, keep the rest of the menu
usable and explain why the radio controls are disabled.

## Later experiment — prevent one reaction

Anti-ragdoll needs a decision **before** a knockdown or driver ejection.
A notification on the next frame arrives after the player has left the car.
For local play, UP could identify the affected actor and reaction, then ask
whether to allow that reaction. The default is to allow it.

With the option enabled, F7 would suppress only that reaction for the living,
locally controlled player. Damage, momentum, passengers, scripted exits and
death should behave normally. Other gameplay actions could use a game-thread
update with short-lived player and vehicle handles that expire on a session
or control change.

## Keeping the prepared game reusable

The [launcher](../tools/lanzador/payback3-up) includes target metadata in
the compilation cache key. Adding a new hook to the translated game can
therefore require a new build. UP could ship a small set of named events
and dispatch them to enabled mods at runtime. Installing, updating or
disabling a mod that uses those events should leave that key unchanged.
UP would own the version-specific addresses and object layouts.

## What the fork can reuse today

This branch still builds F7 into UP. It does not load external mods.
The following boundaries are internal to the fork and can change once
the upstream API is available.

| Code | Responsibility |
| --- | --- |
| [Menu state](../tools/run/f7.hpp) | Options, bilingual labels, the legacy profile layouts and simulations. |
| [Menu behavior](../tools/run/f7_menu.hpp) | Back timing, navigation, HUD lines and radio decisions. Compiles with only the C++20 standard library. |
| [Radio adapter](../tools/run/f7_radio.inc) | Read a fresh snapshot from UP and apply a requested action through [UP's player](../tools/run/radio/player.hpp). |
| [UP integration](../tools/run/f7.inc) | Translate input, draw the HUD, manage the session and apply game actions. |
| [Hook bindings](../tools/run/f7_bindings.inc) | Associate translated hook names with [gameplay callbacks](../tools/run/f7_hooks.inc). The same list declares and registers them in [input.cpp](../tools/run/input.cpp). |

A loader prototype can start by supplying a radio snapshot to the menu,
drawing the returned lines and executing its requested actions. A missing
radio service produces disabled controls. The integrated build still
requires the existing UP interfaces and matching translated hooks.

## Checking an update

Run `scripts/check-f7.sh` from the repository root with Bash, Python 3.11+
and a C++20 compiler. Set `CXX=clang++` or `CXX=g++` to select one.
No APK, device, graphics driver, saved profile or downloaded dependencies
are needed. The script builds inside a temporary directory.

1. [Standalone tests](../tests/test_f7_menu.cpp) exercise the menu with
   synthetic input and radio snapshots.
2. [Target checks](../tests/test_f7_target.py) compare the TOML, launcher
   metadata and F7 bindings. They catch duplicate sites, missing hooks,
   mismatched destinations, stale counts and inconsistent cached values.
3. [Integration tests](../tests/test_f7.cpp) compile against fresh target
   headers and simulate the host and game. They cover profile migration,
   input, radio, graphics and gameplay callbacks.

Before merging an upstream change, fetch the upstream branch and run
`git merge-tree --write-tree HEAD upstream/main` to preview conflicts.
Use a separate worktree for the integration. Keep F7 changes when merging
the target files and check both sides of any modified hook site. Never
resolve a metadata conflict by taking a complete file from one side.

After merging, run the checks again and build the real port. For a new
game build, follow the [version migration guide](MIGRACION.md) and verify
the signatures against your own copy. The offline checks can detect
disagreement between files but cannot prove that a hook still fires at the
right time. Finish with the [isolated gameplay test](F7.md#testing).

## Acceptance checks for the proposed loader

- Prepare the game once. Enable, update and disable the radio mod across
  restarts. Verify that the launcher reuses the compiled game each time.
- Tap Back/View to open the map with default bindings. Hold it to open F7
  without opening the map. Close F7 and confirm normal controls return.
- Rescan an empty folder, then add a track and rescan again. Check the
  displayed title and verify volume changes in both menus.
- Disable F7 while its source is selected. On restart, UP should fall back
  to a valid source and leave the player's tracks and preferences intact.
