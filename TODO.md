# F7 development checklist

This branch targets Payback 3 UP 0.8.5 and Payback 3 3.0.6. Keep real game files, private profiles and captures out of the repository.

## Current priorities

- [x] Integrate UP 0.8.5. Use the same F7 profile for the texture converter and game, register F7 hooks with the stall monitor and preserve controller input priority for native dialogs.
- [ ] Verify the Linux build, launcher cache, menu and radio with an isolated profile.
- [ ] Build the Windows package and run the F7 simulation, installer, mock game and uninstall checks on a Windows runner. A real Windows playthrough with user-owned APKs remains a separate check.
- [ ] Investigate [upstream issue #12](https://github.com/Ricky182771/payback3-up/issues/12). Compare the first campaign mission with and without F7. Record whether the boss alert actually occurred and whether the game stayed responsive.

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
