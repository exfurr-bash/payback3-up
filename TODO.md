# F7 development checklist

This branch targets Payback 3 UP 0.8.5 and Payback 3 3.0.6. Keep real game files, private profiles and captures out of the repository.

## Current priorities

- [x] Integrate UP 0.8.5. Use the same F7 profile for the texture converter and game, register F7 hooks with the stall monitor and preserve controller input priority for native dialogs.
- [x] Check the Linux build and launcher cache. All 25 launcher tests passed. In an isolated profile, keyboard and simulated controller input worked, the tornado became active, and the radio indexed two silent test tracks and saved its settings.
- [x] Compare Mission 1 in UP 0.8.5 and F7 using the [same checkpoint and input sequence](docs/F7.md#mission-1-alert-on-linux). The alert appeared in both builds at 1100 and 1650 MB on Intel Iris Xe. All four runs continued through the final marker.
- [ ] Follow up on [upstream issue #12](https://github.com/Ricky182771/payback3-up/issues/12) with a trace or a reproduction on the affected HD 520. The cause of the crash is still unknown.
- [x] Cross-compile the Windows launcher, runtime and F7 simulation. Run the simulation and the synthetic package test under Wine, including cache reuse, settings and save restoration.
- [ ] Confirm the [Windows workflow](https://github.com/exfurr-bash/payback3-up/actions/workflows/windows.yml) on a native Windows runner, including installation and preservation of F7 profiles and radio files on uninstall.
- [ ] Try a real Windows playthrough with user-owned APKs. The package test uses a simulated game.

## Next

- [ ] Add a safe launch option that ignores overrides for one session without overwriting the player's profile.
- [ ] Add named settings profiles with preview, validation and a way to restore the previous configuration.
- [ ] Decide whether to enable GitHub Issues for this fork. Include a report template for port version, F7 branch, operating system and reproduction steps.
- [ ] Track controller issues for [map markers](https://github.com/Ricky182771/payback3-up/issues/7) and [recruiting allies](https://github.com/Ricky182771/payback3-up/issues/9). Check for upstream fixes before changing shared controls.
- [ ] Once Rick shares the loader API, try the menu and personal radio first. See the [API notes](docs/F7-MOD-API.md).

## Ideas

- [ ] Pin favorite actions on one page.
- [ ] Assign keyboard and controller shortcuts while respecting existing bindings.
- [ ] Display frame time, FPS and actual render resolution. Show memory measurements only when the host provides them.
- [ ] Extend the launcher's existing save backups with optional automatic snapshots and a retention limit.
- [ ] Add radio playlist selection, shuffle controls and optional track notifications.
- [ ] Add sandbox presets combining weather, time and gameplay options.
