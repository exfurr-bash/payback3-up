# F7 development checklist

This branch targets Payback 3 UP 0.8.5 and Payback 3 3.0.6. Keep real game files, private profiles and captures out of the repository.

## Current priorities

- [x] Integrate UP 0.8.5. Use the same F7 profile for the texture converter and game, register F7 hooks with the stall monitor and preserve controller input priority for native dialogs.
- [x] Check the Linux build and launcher cache. All 25 launcher tests passed. In an isolated profile, keyboard and simulated controller input worked, the tornado became active, and the radio indexed two silent test tracks and saved its settings.
- [x] Compare Mission 1 in UP 0.8.5 and F7 using the [same checkpoint and input sequence](docs/F7.md#mission-1-alert-on-linux). The alert appeared in both builds at 1100 and 1650 MB on Intel Iris Xe. All four runs continued through the final marker.
- [x] Cross-compile the Windows launcher, runtime and F7 simulation. Run the simulation and the synthetic package test under Wine, including cache reuse, settings and save restoration.
- [x] Verify the baseline build at `32deafd`. [Windows packaging, installation and uninstall](https://github.com/exfurr-bash/payback3-up/actions/runs/52831178208) and [GCC and Clang compatibility](https://github.com/exfurr-bash/payback3-up/actions/runs/52831178484) passed before the new features below.
- [ ] Try a real Windows playthrough with user-owned APKs. The package test uses a simulated game.

## F7 tools for UP 0.8.5

- [x] Launch once with temporary settings, no F7 hooks and no shader overlays from the launcher or `--safe-mode`.
- [x] Save six named F7 profiles with previews, validation and persistent undo.
- [x] Pin up to eight favorites from the keyboard or gamepad.
- [x] Add optional pre-launch backups with duplicate detection, restore and a choice of 3, 5 or 10 copies.
- [x] Verify favorites, profile preview, load, undo and backup settings in an isolated Linux game. Compare all F7 files before and after a safe launch. All 29 Python launcher tests, the Qt window test, GCC and Clang checks and the Windows F7 simulation under Wine passed.
- [ ] Run native Windows checks again after publishing these changes.

## On hold

Revisit [issue #12](https://github.com/Ricky182771/payback3-up/issues/12) if a backtrace or a reproduction on HD 520 becomes available. The manual session and scripted checks on Iris Xe passed. No upstream post is planned.

## Next

- [ ] Decide whether to enable GitHub Issues for this fork. Include a report template for port version, F7 branch, operating system and reproduction steps.
- [ ] Track controller issues for [map markers](https://github.com/Ricky182771/payback3-up/issues/7) and [recruiting allies](https://github.com/Ricky182771/payback3-up/issues/9). Check for upstream fixes before changing shared controls.
- [ ] Once Rick shares the loader API, try the menu and personal radio first. See the [API notes](docs/F7-MOD-API.md).

## Ideas

- [ ] Assign keyboard and controller shortcuts while respecting existing bindings.
- [ ] Display frame time, FPS and actual render resolution. Show memory measurements only when the host provides them.
- [ ] Add radio playlist selection, shuffle controls and optional track notifications.
- [ ] Add sandbox presets combining weather, time and gameplay options.
