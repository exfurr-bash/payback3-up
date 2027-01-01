# Payback 3 UP (Unofficial Port)

Payback 3, the Android game, running natively on x86-64 Linux and Windows by recompiling the copy you already own.

> Unofficial fan project. No game files included.

## Experimental F7 integration for UP 0.8.5

This branch combines F7 with Payback 3 UP **0.8.5** for game version **3.0.6**. The texture converter and game share the same portable profile. UP's stall diagnostics also identify F7 callbacks. See the [testing checklist](TODO.md) for platform coverage. For the regular F7 build, use [f7-3.0.6](https://github.com/exfurr-bash/payback3-up/tree/f7-3.0.6). Both branches build F7 into the port.

[Visit the F7 website](https://exfurr-bash.github.io/payback3-up/) · [Controls](https://exfurr-bash.github.io/payback3-up/#controls) · [Setup](https://exfurr-bash.github.io/payback3-up/#setup) · [Changelog](https://exfurr-bash.github.io/payback3-up/#changelog)

Build from this checkout to use the [F7 mod menu](docs/F7.md) · [Português](docs/F7.md#português-brasil). Press **F7** or hold **Back / View** for half a second during play. **Infinite coins** starts enabled for local play. All other overrides start disabled. Use **Player → Anti-ragdoll** for impacts or **Radio → F7 folder** to play your music in a vehicle. The upstream downloads below contain the original port.

For contributors, [the F7 integration notes](docs/F7-MOD-API.md) explain the current code boundaries, offline tests and proposed loader API. Run `scripts/check-f7.sh` to check the menu and target metadata without game files.

### Personal files

Open **Profiles** to save and preview six F7 setups. Press **F / Y** to pin a favorite and **Home / R3** to see the list. **Preferences → Auto backups** can keep 3, 5 or 10 verified save copies. **Safe mode** in the launcher or `./payback3-up --safe-mode` uses temporary settings for one session. [Read the guide](docs/F7.md#profiles-favorites-and-backups) for controls, restore steps and file locations.

The F7 launcher keeps your custom files in **`F7/` beside the launcher**. Add songs to `F7/Radio/`. Your controls and audio choices live in `F7/port.toml`, menu preferences in `F7/port.toml.f7` and optional lighting profiles in `F7/Shaders/`. The radio index and playback positions stay in the same F7 folder. Git ignores this directory.

On first launch, existing settings are copied from the previous profile. If you used the earlier home-folder playlist, move those tracks into `F7/Radio/`. A system-wide Linux installation uses `$XDG_DATA_HOME/payback3/juego/F7/` (normally `~/.local/share/payback3/juego/F7/`) so personal files stay in the writable game directory.

## What it is, and what it is not

- It is a **static, ahead-of-time recompilation**. The game's AArch64 machine code is translated to C++ once, on your computer, and compiled to a normal x86-64 library.
- It is **not an emulator** and it does not use a JIT. No game code is translated while you play.
- It **does not include the game**. You need the APK files from your own installed copy.

## Status

| | |
|---|---|
| Game version | **3.0.6** only. Use Google Play to update an earlier installation, then import the APKs again |
| System | Linux on Fedora 45 with an AMD GPU. Windows 11 with integrated AMD Radeon graphics, using the packaged launcher. An earlier build with 3.0.5 was tested on an NVIDIA GPU |
| Features | Menus, the campaign and its first mission, saving and loading, sound, keyboard and mouse, adjustable interface size |
| Not available | Online services, ads and purchases: the game believes it is offline |
| Not tested | The whole campaign, multiplayer, physical gamepads (only simulated input), NVIDIA and Intel GPUs on Linux, other distributions, other GPUs and drivers on Windows |

**Performance:** on a Radeon 610M with 6 GB of RAM it reaches 60 FPS in quiet areas and drops during chases and fights. The port never goes above 60 FPS, on any monitor, because the game speeds up beyond that.

## Download for Windows

1. Download `Payback3UP-…-instalar.exe` from [Releases](https://github.com/Ricky182771/payback3-up/releases) and run it. It installs for your user only and does not ask for
   administrator rights. The `.zip` holds the same files: extract all of them and open `Payback 3 UP.exe`.
2. Copy the APK files from your own phone. See [Getting the game files](#getting-the-game-files).
3. Choose them in the window, select **Prepare**, wait, and select **Play**.

You need Windows 10 or 11 (64-bit), a CPU with AVX2 and FMA, and an up-to-date NVIDIA, AMD or Intel driver. Nothing else: the compiler, Python, Qt and every
library are included. The download has **no game code or assets**. Your PC recompiles the game from your APKs, which takes several minutes the first time.

The files are not signed, so SmartScreen may show "Windows protected your PC". Select **More info** and then **Run anyway** only if you downloaded the file from
the page above. `SHA256SUMS.txt` lists the checksums. GitHub Actions builds every release from this source
([workflow](.github/workflows/windows.yml)).

Saved games and caches are in `%LOCALAPPDATA%\payback3-up`. The uninstaller asks before deleting them. This branch keeps custom settings and music in `F7` beside `Payback 3 UP.exe`.

## How it works

1. **Launcher** (`payback3-up` on Linux, `Payback 3 UP.exe` on Windows): checks your APKs, extracts the game library and assets, and runs the steps below.
2. **Metadata** (`targets/`): addresses, sizes and hashes that tell the recompiler where each function starts and ends. They contain no game code.
3. **Recompiler** (`recomp`): decodes the ARM instructions with Capstone and writes equivalent C++.
4. **clang and lld** (with `llvm-mingw` on Windows): compile that C++ and link it with the runtime into `libpb3.so` on Linux, or into `pb3_m4.exe` and `pb3_cache.exe` on Windows.
5. **Runtime**: stands in for Android (JNI, threads, files, audio) and passes Vulkan calls to your driver. On Windows, `runtime/win/` provides a small POSIX layer over WinAPI/UCRT (`mmap`, `dlopen`, `pipe`, `stat`, `readdir`, …), `vulkan.cpp` loads `vulkan-1.dll`, and the looper uses condition variables instead of epoll. The Windows changes do not depend on the game version.
6. **libbionic**: Android's math functions and part of its C library, built from AOSP source, because glibc's results are slightly different.
7. **Texture converter** (`pb3_cache`): turns the game's ASTC textures into BC7, which PC graphics cards can read, and caches them.

```
your APKs -> launcher -> libpayback3.so -> recomp -> C++ -> clang -> libpb3.so -> pb3_m4 (the game window)
                      -> assets -> pb3_cache -> BC7 cache ----------------------^
```

More detail in [docs/TECHNICAL.md](docs/TECHNICAL.md).

## Requirements

An x86-64 CPU with AVX2 and FMA and a GPU with Vulkan and BC7 textures.

**Linux:** these Fedora packages:

```sh
sudo dnf install clang lld llvm cmake ninja-build git curl tar xz python3-capstone capstone-devel opus-devel \
  SDL3-devel libpng-devel libzstd-devel vulkan-loader-devel vulkan-headers vulkan-utility-libraries-devel \
  vulkan-tools mesa-vulkan-drivers \
  libvorbis-devel opusfile-devel taglib-devel
```

The vehicle radio build uses the system `pkg-config` modules. Fedora provides `vorbisfile` in `libvorbis-devel`,
`opusfile` in `opusfile-devel`, and `taglib` in `taglib-devel`. Install the packages listed above and build with the default
`pkg-config` search paths.

**Windows, to play:** only the GPU driver. See [Download for Windows](#download-for-windows).

**Windows, to build on Windows itself:** the `llvm-mingw` toolchain (clang/clang++, lld and UCRT; tested with clang 23.1.8), CMake 4, Ninja, Python 3,
Git Bash and a Vulkan driver providing `vulkan-1.dll`. The third-party libraries are not fetched by `scripts/terceros.sh`
for Windows: they must be built with the same `llvm-mingw` and placed under `third_party/win/` (ignored by git):

- `third_party/win/SDL3/SDL3-3.4.22/x86_64-w64-mingw32` (SDL3 3.4.22)
- `third_party/win/install` (zlib 1.3.1, libpng 1.6.50, zstd 1.5.7, capstone 5.0.3, opus 1.5.2, and for the vehicle radio
  libogg 1.3.5, libvorbis 1.3.7, opusfile 0.12 and TagLib 2.3.2; DLLs in `bin/`)
- `third_party/win/Vulkan-Headers/include` (Vulkan headers 1.4.371 plus `vulkan/vk_enum_string_helper.h` from
  Vulkan-Utility-Libraries `vulkan-sdk-1.4.370.0`)
- `third_party/win/vulkan-utility/include` (`vulkan/utility/vk_format_utils.h` from the same Vulkan-Utility-Libraries tag)

Measured on a Ryzen 5 7520U (4 cores, 8 threads) with three parallel jobs (Linux):

| Step | Time | Disk |
|---|---|---|
| Downloading third-party sources (7 MB over the network) | about 20 s, depends on your connection | 28 MB |
| Building the port | 1 min 20 s | 80 MB |
| Preparing the game (first run only) | about 8 min 30 s | 750 MB, plus your APK files (190 MB) |

**RAM:** 8 GB recommended. Each compiler process uses up to about 530 MB. The game uses up to 1.2 GB, plus up to 1.5 GB of graphics memory, which integrated GPUs
take from the same RAM. Keep about 3 GB of disk space free for the whole process.

## Getting the game files

Use your own copy, installed from the Play Store. The game is split into several APK files and you need all of them.
In the launcher, use **Import from phone** to copy and verify the APKs over USB. It needs ADB:

- **Windows:** the launcher offers to download it from Google the first time (8 MB). If the phone is connected with USB debugging on and is still not found,
  install the USB driver from the phone's manufacturer.
- **Linux:** install **android-tools** on Fedora or **adb** on Debian and Ubuntu through your package manager.

The launcher saves verified APKs in its data directory. You can also copy the files yourself, as shown below.

On the phone, enable *Developer options* (tap *Build number* seven times) and *USB debugging*, connect the cable and accept the prompt. Then, on the PC (Git Bash or any shell with `adb`):

```sh
adb devices                                   # your phone must appear as "device"
mkdir -p ~/payback3-apk && cd ~/payback3-apk
for p in $(adb shell pm path net.apex_designs.pb3 | sed 's/^package://'); do adb pull "$p"; done
ls                                            # base.apk, split_config.arm64_v8a.apk and a few more
```

Do not share these files.

## Building

```sh
git clone -b f7-3.0.6 --single-branch https://github.com/exfurr-bash/payback3-up.git ~/payback3-up
cd ~/payback3-up
scripts/terceros.sh                           # downloads third-party sources into third_party/ (7 MB)
scripts/build.sh                              # builds the port and creates ./payback3-up
```

None of this needs the game files. If the download is interrupted, run `scripts/terceros.sh` again: it keeps what was already complete.

### Optional graphical launcher

For the RPM, install the matching `payback3-up-qt` package. Building the window from source requires Qt 6 Widgets and Qt Concurrent (Qt 6.4 or later).
Install them with `sudo dnf install qt6-qtbase-devel` on Fedora and build the window in its own directory.

```sh
cmake -S tools/lanzador/qt -B build-lanzador -G Ninja -DBUILD_TESTING=OFF
cmake --build build-lanzador --parallel 3
```

This builds only the window. The port and terminal launcher work without Qt. If the window is built before running
`scripts/paquete.sh`, that script includes a separate `payback3-up-qt` RPM.

### Building the Windows package on Linux

This is what the [workflow](.github/workflows/windows.yml) runs, on Ubuntu 24.04. The Windows programs are cross-compiled with a pinned `llvm-mingw`:

```sh
sudo apt install cmake ninja-build librsvg2-bin imagemagick nsis zip unzip
pip install aqtinstall==3.3.0 capstone==5.0.3      # in a virtual environment
scripts/terceros.sh
scripts/windows/dependencias.sh               # llvm-mingw and the static libraries
scripts/windows/qt.sh                         # Qt for Windows and for this computer
scripts/windows/compilar.sh
scripts/windows/paquete.sh                    # build-win-3.0.6/Payback3UP-*-instalar.exe and .zip
```

`tests/test_paquete_windows.py` tests the package on Windows or Wine with a made-up game of a few functions. Pushing a tag such as `v0.8.4` makes the workflow
create a draft release.

### Building on Windows itself

For development. The Windows port can also be built directly with CMake and `llvm-mingw` (see
[docs/PORT-WINDOWS.md](docs/PORT-WINDOWS.md) for the detailed steps and for regenerating the game code):

```powershell
git clone -b f7-3.0.6 --single-branch https://github.com/exfurr-bash/payback3-up.git ~/payback3-up
cd ~/payback3-up
bash scripts/terceros.sh                       # in Git Bash; third_party/win/ libraries must also be present
$toolchain = "C:\llvm-mingw"                   # folder that contains bin\clang.exe (x86_64 UCRT build)
$env:Path = "$toolchain\bin;" + $env:Path
cmake -S . -B build-3.0.6 -G Ninja -DTARGET:STRING=3.0.6 -DTERCEROS=third_party `
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-3.0.6 --target pb3_m4 pb3_cache test_config test_bc7 -- -j3
```

The game code generated from your APK (`generated/3.0.6/...`) and `libbionic.so` are not in git; they are produced
locally as described in [docs/PORT-WINDOWS.md](docs/PORT-WINDOWS.md). Use `-DTARGET:STRING=3.0.6` (typed as a string;
otherwise CMake may store `3`).

## Usage

Open **Payback 3 UP** from the applications menu or run `./payback3-up --lanzador`. The window checks CPU, Vulkan, compiler, memory and disk space.
Choose a local APK, a .apks or .xapk archive, or a folder of split APKs, then select **Prepare**. Use **Cancel** to stop and **Resume**
to continue from the last completed work, even after reopening the window. Once preparation finishes, select **Play**. Use **View log**
to read the latest failure log.

**Compiler threads** sets how many files are compiled at once and how many threads convert the textures. **Automatic** picks a value from your CPU and free RAM.
You can choose any number up to the threads of your CPU, and the window warns you if they may not fit in memory. To change it halfway, select **Cancel**,
choose another number and select **Resume**: finished work is kept. In the terminal, set `PB3_TRABAJOS`.

The window uses Spanish on Spanish systems and English elsewhere. The **Theme** selector offers **System**, **Light** and **Dark**.
The engine reports system checks and errors in Spanish. The Fedora package `qt6-qttranslations` also localizes the standard file dialog controls.

The terminal launcher still prepares the game and starts it in one command:

```sh
./payback3-up ~/payback3-apk                  # first time: prepares the game, then opens it
./payback3-up                                 # after that
```

**The first start is slow.** After the recompilation, the first load takes about 75 s while the game and the driver fill their caches. Later loads take about 26 s. If you
interrupt the preparation, it continues where it stopped. The launcher's messages are in Spanish.

After an update, the launcher checks the build inputs and refreshes the cached game library as needed. It keeps the compiled game objects
so that a runtime-only update needs just a relink.

| Action | Keyboard and mouse | Gamepad |
|---|---|---|
| Move, drive | W A S D | left stick, RT and LT |
| Camera | mouse or arrow keys | right stick |
| Next camera viewpoint | V | configurable |
| Shoot / aim | left click / right click | RB or RT / LT on foot |
| Jump, or climb in aircraft / descend | Space / left Shift | A / B |
| Enter or leave a vehicle / interact | E / F | Y / X |
| Next weapon | Q or mouse wheel | LB |
| Map / pause | M / Esc | Back / Start |
| Show all controls / release the mouse | F1 / hold left Alt | |

In the game's pop-ups with one or two buttons, choose with the D-pad, the left stick or the arrow keys. **A** or **Enter** accepts and **B** or **Escape** cancels.

The port skips one of the game's pop-ups: the message that thanks you for playing and offers *Continue* or *Shop*. The port has no shop, so the game carries on as if you
had chosen *Continue*, without pausing. It also hides the *Ad break in...* countdown that came before it. You get no coins or rewards from this and nothing is unlocked.

Keys can be changed in the game (*Options > Controls*) or in `F7/port.toml`, which also sets the resolution, window mode, interface size, language and
mouse sensitivity. Every option is explained in the file, in Spanish.

Keyboard and gamepad bindings have separate pages for on foot, ground vehicles, and aircraft. A key can serve a different action on each page, and the
menu asks before removing a binding. On foot, LT aims and either RB or RT shoots by default. F1 shows the bindings for the current situation.

Existing `[teclas]` and `[mando]` settings provide the base bindings. You can override individual actions in `.a_pie`, `.terrestre`, `.aeronave`, `.foto`
and `.pausa` subsections. For example, `frenar = ["Space"]` in `[teclas.terrestre]` leaves the on-foot jump and aircraft climb bindings available.

In `[ventana]`, `ancho` and `alto` set the window size. Set `resolucion_render = "auto"` for the game's automatic scene resolution or choose
`"480p"`, `"540p"`, `"720p"`, `"900p"`, `"1080p"`, `"1440p"`, `"1800p"` or `"2160p"` for a fixed target height. The target width follows
the window aspect ratio. Below window resolution the game scales its scene internally and draws the HUD at window resolution. Above it the port uses
more GPU memory and scales the finished image to fit the window. The log gives the reason if Vulkan rejects the scaled images and the port uses automatic rendering.

With `resolucion_render = "personalizada"` or without that key, `escala_render` keeps accepting values from `0.5` to `2.0`, with `1.0` for automatic.

In *Options > Graphics > Render resolution*, switch between normal rendering and the configured preset while the game is open.
The row shows the current scene size in pixels. With the preset active, the port controls the game's resolution percentage.
The menu remembers the choice in `[ventana] render_configurada` and keeps the preset. If a switch exceeds the graphics memory budget,
the game keeps the previous resolution and displays a warning.

`[gpu] limite_mb` caps the GPU memory the game can allocate, and `[juego] memoria_mb` is the RAM the game sees. Their default values, `2600` and `3906`, mean
**Automatic**, and the settings window shows the number in use. With a discrete GPU and more than 8 GB of RAM, the automatic cap is 75% of the VRAM, between 2600 and
12288 MB. On other computers it is 2600 MB. Any other value you write is kept. The automatic `memoria_mb` is always 3906. Raising it to 4096 or more does not improve the
textures: the game reserves about 1 GB more GPU memory for HD textures that the port does not include.

On Linux, `[gpu] dispositivo = "auto"` chooses a compatible hardware GPU and prefers a discrete GPU when available. Set it to the exact device name
or UUID from `vulkaninfo --summary` to choose a specific GPU. Set it to `"software"` to allow a CPU Vulkan driver for testing. The game log lists the
detected devices, the one selected and any missing capability.

Saved games are in `~/.local/share/payback3/partidas/`. Open **Maintenance** to rebuild the game, clear caches, find your files, and back up or restore saves.
Backups stay under the launcher's data directory in `respaldos/partidas/`. The launcher verifies each copy and backs up the current saves before restoring.
**Copy diagnostics** lists the installed components, port version, supported game versions, memory, and available tools.
`./payback3-up --limpiar` lists the caches and asks before deleting them. `./payback3-up --ayuda` lists the other options.

### Vehicle radio

In this branch, choose **F7 → Radio → Radio source → F7 folder** and use **Open F7 folder**. Place one or more supported tracks in
`F7/Radio/` in the game directory. Subfolders work too. Select **Rescan music** or wait up to 30 seconds, then drive with music enabled.
F7 shares the source and volume with UP's audio options. Your existing library and station paths stay intact.

Choose the source under *Options > Audio > Radio source*. **Game radio** is the default. **Local music** plays your library as a list and saves your
position. **Custom stations** uses one folder per station, with at least five playable tracks in each. The *Station status* menu shows track counts
and why a station is unavailable. Custom stations keep time while you listen to another station. The station clock and playback pause with the game
or when the window loses focus.

Radio uses **R** or **D-pad down** by default. For custom stations, the last position in the cycle turns the radio off. For local music, a tap plays the
next song, holding for 0.35 to 1.1 seconds plays the previous song, and holding for at least 1.1 seconds toggles playback when released. **F1** shows these
controls in a vehicle. The in-game music mode still controls whether music is enabled. The user source plays in vehicles in both Radio and Continuous modes.

Edit the folders and optional station names in `port.toml`, then restart. The local folder defaults to the system Music folder and includes subfolders.
Use `orden = "aleatorio"` to shuffle the local playlist. Station folders are searched recursively. An empty station name takes the folder name.

```toml
[radio]
fuente = "local"                       # "juego", "f7", "local", or "estaciones"
volumen = 80
carpeta = ""                           # system Music folder
incluir_subcarpetas = true
orden = "alfabetico"
carpetas_estaciones = ["~/Music/Rock", "~/Music/Jazz"]
nombres_estaciones = ["Rock FM", ""]
```

Supported files are MP3, Ogg Vorbis, FLAC, Opus and WAV. M4A and AAC are unsupported. The radio displays artist and title from tags when both are
present. Otherwise it uses the filename with the extension and any leading track number removed. The port caches durations for future scans and
reads the music folders in read-only mode. The decoder dependencies and versions are listed in [THIRD_PARTY.md](THIRD_PARTY.md).

### Running a build made on Windows

This is for developers. To play, use the [launcher](#download-for-windows). Double-click `jugar_windows.bat` in the repository root (or run `scripts\jugar_windows.bat` /
`scripts\jugar_windows.ps1`). It starts `build-3.0.6\pb3_m4.exe` with the extracted game data, the recompiled
library, the BC7 cache, audio enabled and traces off. Options of the PowerShell launcher:

- `-Segundos N`: play at most N seconds (default: no time limit; close the window to exit).
- `-Traza`: enable the `T*.txt` trace files in the output folder (slower and much larger).
- `-LimpiarCache`: clear the cache and output folders before starting.

Set `PB3_TOOLCHAIN` to your `llvm-mingw` folder if it is not in the launcher's default location. Data, cache and captures stay in `%LOCALAPPDATA%\payback3-win\`. The development launcher reads `F7/port.toml` in this checkout. The Windows launcher expects the APK contents already extracted and the
game code generated; see [docs/PORT-WINDOWS.md](docs/PORT-WINDOWS.md).

## Common problems

- **"Ese APK es la versión..."** means the APK version differs from 3.0.6. Open Google Play to update an older copy, then copy the APK files again. Newer versions need changes in the port.
- **"Falta el código del juego para arm64"**: you copied only `base.apk`. Copy every APK.
- **"no admite texturas BC7"** or **"Vulkan no funciona"**: install the Vulkan driver for your GPU and check it with `vulkaninfo --summary`.
- **The computer runs out of memory while preparing the game**: close other programs and choose fewer **Compiler threads** in the window, or run `PB3_TRABAJOS=1 ./payback3-up` in the terminal.
- **"Compilando el conversor de texturas para tu GPU"** ("Compiling the texture converter for your GPU"): this happens once, and again after updating the graphics driver. Some drivers need several minutes. You can cancel; it starts over next time. If it fails, the launcher shows the reason and lets you retry or open the game anyway; then textures may be incomplete or loading may pause for a long time.
- **Something stopped working after updating the port**: run `scripts/build.sh` and then `./payback3-up --reconstruir`.
- **The game closes with an error**: open an issue with the output of `./payback3-up --diagnostico`.
- **Windows: the preparation fails or stops for a long time while compiling**: an antivirus may be checking every file. Select **Resume**: it continues where it stopped.
- **Windows build: configuration error about capstone, SDL3, PNG, zstd or Opus**: the libraries under `third_party/win/` are missing or were built with another toolchain; see *Requirements*.
- **Windows build: `test_config.exe` or `test_bc7.exe` exits with `0xC0000135`**: `SDL3.dll` or a dependency DLL is not found. Add the SDL3 `bin` folder and `third_party\win\install\bin` to `PATH`.
- **Windows: audio has small gaps right after starting**: the 120 ms buffer is still filling; it should be continuous once the cache is warm. If it persists, check the output of `audio.txt` in the output folder.
- **Windows: the game window does not open or a test seems hung**: install the GPU Vulkan driver (`vulkan-1.dll`) and close the stuck process with `taskkill /PID <pid> /F`. When running `pb3_m4.exe` by hand, make sure `PB3_PAUSE=0`, `PB3_AUDIO=1` and `PB3_STOP` are set as the launcher does.

## Contributing

Run the launcher cache regression test with `python3 tests/test_cache_lanzador.py`. It uses Clang, lld and llvm-ar to link a small test library.

To run the window tests, configure its build with `-DBUILD_TESTING=ON`, then run `cmake --build build-lanzador --parallel 3` and
`ctest --test-dir build-lanzador --output-on-failure`. The tests use a simulated engine and run offscreen.

Small pull requests are welcome. **Never upload game files, or code generated from the game.** Run `scripts/check-clean.sh` before each commit and read
[AGENTS.md](AGENTS.md). The design, solved issues and update notes of the Windows port are in
[docs/PORT-WINDOWS.md](docs/PORT-WINDOWS.md) and [docs/PORT-WINDOWS-DIFERENCIAS.md](docs/PORT-WINDOWS-DIFERENCIAS.md).

This project was developed with AI coding agents.

## License
Released under the MIT License. Third-party components keep their own licenses; see THIRD_PARTY.md

## Disclaimer

> **Unofficial project.** Not affiliated with or endorsed by Apex Designs.
> This repository contains no game code or assets. You must provide your own
> legally obtained copy of Payback 3. All trademarks belong to their owners.
