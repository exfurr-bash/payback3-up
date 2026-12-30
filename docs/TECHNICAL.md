# Technical notes

How the port works and why it is built this way. Measurements come from the development machine unless stated otherwise: Fedora 45,
Zen 2 CPU (8 threads), Radeon 610M (RADV), 6–7 GB of RAM shared with the GPU. The reference phone was a Galaxy A15 5G.

## 1. The recompiler (`tools/recomp`)

- Input: the AArch64 ELF from the user's APK and the list of function bounds. Output: C++20 that clang compiles to x86-64.
- Each function becomes `void g_<address>(rt::Ctx* c)`. `Ctx` holds x0–x30, sp, pc, NZCV, v0–v31, FPCR/FPSR, `tpidr_el0` and the exclusive monitor.
- Guest memory is host memory: a guest pointer is a host pointer. PC-relative addresses become `rt::g_base + offset`.
- Control flow: local branches are `goto`; tail calls use `[[clang::musttail]]`; `bl` is a C++ call; unknown `br`/`blr` go through `rt::dispatch`, which
  aborts with the address if the target was not recompiled; jump tables become `switch`. Nested entry points are cases of one `switch (c->entry)`.
- PLT stubs for symbols defined in the library itself go to the local function, as the linker would do.
- Coverage on 3.0.6 includes 1,222,425 instructions, all translated. Five GCS/MTE instructions inside libunwind are treated as "feature not present".
- Function reconciliation recovers short out-of-line blocks when a direct branch enters an uncovered gap and the gap branches back to the next instruction in the same FDE.
- NEON is written as plain C++ lane templates (`runtime/recomp_rt.hpp`), not SIMDe: one template per instruction family, exact FMA and exact ARM NaN rules.
- Floating point: `-ffp-contract=off`; fused operations are emitted explicitly with `std::fma` (`-mfma`). FPCR is assumed to be the default (round to
  nearest, no flush-to-zero), and FPSR exception flags are not modelled.
- Capstone 5 does not always fill operand details (`mov w0, v1.s[0]` has no lane size), so the translator parses the operand text.
- Hot functions (`[[hot.fn]]` in `targets/*.toml`, measured by `scripts/contar.sh`) are compiled with `-O2`, the rest with `-O1`. Measuring them reduced
  the first load by about a third. Count with the cache empty *and* full: the first run executes code that later runs skip.

Known limits: no C++ exceptions through guest frames (`__cxa_throw` aborts with a guest backtrace), no `longjmp`, and `stxr` is emulated with
compare-and-swap (theoretical ABA).

## 2. Memory model

`recomp --mem=` selects how normal loads and stores are emitted.

| Mode | Emitted as | Result |
|---|---|---|
| `plain` | `memcpy` | Works only by accident. With `Ctx* __restrict`, clang hoists the load out of a spin-wait and the test hangs |
| `volatile` | packed `volatile` access | Correct in the tests, no C++ guarantee |
| `relaxed` (default) | relaxed atomics; one unaligned volatile store when misaligned | Correct in all variants; about 8 % slower than `plain` on LZMA and Opus |
| `hybrid` | relaxed only inside wait loops | Correct in the tests, but depends on a heuristic |

`tests/litmus/` holds the concurrency tests (spin-wait, producer/consumer, LDXR/STXR and LSE counters, message passing, condvars, recursive mutexes, rwlocks,
locks in reused memory). `PB3_LITMUS_HILOS=16` runs them with 16 threads instead of 4.
`__restrict` on the whole game was correct in `relaxed` mode but gave no measurable gain, so it is off.

## 3. Loading, threads and synchronisation

- The library uses `DT_ANDROID_RELR` + RELA + JMPREL. There are no APS2 packed relocations; the loader rejects them.
- Imports resolve to handles inside a `PROT_NONE` area. A missing import prints its name and stops.
- Each guest thread is a host thread with its own `Ctx`, an 8 MB stack and a TLS block laid out like bionic (stack canary in slot 5).
- bionic arm64 and glibc x86-64 use the same sizes for `pthread_mutex_t`, `pthread_cond_t` and `pthread_rwlock_t` (40, 48, 56 bytes), so the glibc objects
  live directly in guest memory. bionic's static initialisers are recognised on first use. A `static_assert` in `runtime/sync.cpp` checks the sizes.
- On Windows the objects live in tables indexed by guest address. Each one also leaves a tag in guest memory; if the tag is gone, the game reused that memory and the
  object goes back to its initial state in place, so a waiter still gets the next wake-up. `tests/test_sync.cpp` runs that branch on Linux. Until 0.8.4-3 a rwlock
  released after writing stayed closed for ever with libc++. The game only writes to it when it streams its largest atlases (`memoria_mb` of 4096 or more), so only then
  did loading freeze.
- Exception: bionic's gdtoa declares 8-byte locks. `tools/libc/build_bionic_aosp.sh` renames those calls to full-size mutexes.

## 4. libbionic: Android's libm and part of libc

glibc and bionic do not return the same bits. Of the 29 libm functions the game imports, 16 differ by 1–2 ULP, among them `atan2f`, `tanf`, `acosf` and `sincos`, which
the procedural city code uses. `rand_r` uses another generator, and `qsort` leaves equal elements in another order (207 of 280 test cases with ties).

So `scripts/bionic.sh` builds the needed AOSP sources for AArch64 and passes the result through the same recompiler (`--ns=bionic`). Against the phone it
gave 0 differences over 2^21 inputs per libm function, and 0 for `rand`, `rand_r`, `qsort` and `strto*`. Nothing comes from the NDK binaries. See `THIRD_PARTY.md`.

## 5. The Android layer (`runtime/android`)

- `driver.cpp` replays the activity life cycle and owns the main thread; `jni.cpp` implements the JNI environment and answers `PaybackActivity` calls from a table.
  Answers are the ones of an offline device without an account: no ads, no purchases, no online services.
- Initial Java values matter. A wrong default (0 instead of -1 for a pending invite) left the game reloading its level forever behind a black screen.
- `looper.cpp` implements `ALooper` on epoll, `opensl.cpp` OpenSL ES on an SDL audio stream (48 kHz, about 43 ms of latency), `android.cpp` assets and configuration.
- The game reads only touches and Back, but still has gamepad logic underneath. The port writes there through **hooks**: named points in `targets/*.toml` where the
  recompiler inserts a call to a port function before one instruction. The instruction word is checked when the code is emitted.

### Vehicle radio

The hooks in `input.cpp` keep the guest's radio eligibility and use its original music input slot for user PCM. The hook replaces that slot
before the guest adds vehicle, weapon and other effects. The guest still gives pursuit music priority. Returning to the game source restores
the original radio selector and mixer input.

`tools/run/radio/` owns the library and playback. One worker scans folders and caches duration and tags by path, size and modification time.
Another worker opens the selected track, seeks and converts small blocks to stereo 48 kHz. The mixer reads a bounded queue using atomic indices.
Custom stations map elapsed play time to a track and position via their cumulative durations. Switching to a station opens its decoder at that
position. Source controls and the menu live in `input.cpp` and `hud.inc`. The native OpenSL and SDL device paths carry the resulting mix as usual.

## 6. Vulkan and textures

- `vulkan.cpp` forwards to the real driver. Changes: the surface extension (SDL picks it), a limit on `vkAllocateMemory` (`PB3_VRAM_MB`) and the texture layer below.
- `tools/common/gpu_limit.hpp` sets the automatic limit from the GPU the game is using: 75% of its VRAM, from 2600 to 12288 MB, when it is a discrete GPU and
  the computer has more than 8 GB of RAM; otherwise 2600 MB. `limite_mb = 2600` in `port.toml` means automatic, so files from older versions get it too. The launcher asks
  `pb3_config gpu` for the same number to show it. It has not been tested on a discrete GPU.
- The game compares `MemTotal` with one threshold, 4 GiB, and the port reports 3906 MB (`memoria_mb`). At 4 GiB or more it creates 18 texture atlases at twice the size
  (up to 8192×7808 instead of 4096×3904) and doubles its geometry buffers. It copies the same APK textures into the second mip level and leaves the first one empty: that
  level comes in the `hqtextures` asset pack, which the port does not include. Measured in the first mission: 1728 MB of Vulkan memory instead of 715 MB, with the same picture.
- The game writes ASTC textures. RADV can emulate ASTC (`vk_require_astc`), but it stores them uncompressed. `vk_tex.inc` converts them to **BC7** instead: about 1.4 GB of
  GPU memory for the whole system during the first mission, against 2.5 GB with emulation. Average quality is 45.6 dB PSNR over the 81 textures.
- Data written by the CPU is converted there (basis_universal's bc7f) and cached on disk. Data written by the GPU (mipmaps on the first run) is converted by two compute
  passes, ASTC → RGBA8 → BC7, and is not cached because its quality is lower.
- Compiling those two shaders takes RADV 6 s on an idle CPU and over 30 s while the game loads, and the game cannot draw until they are ready. So the launcher compiles
  them before the game opens (`pb3_m4 --conversor`, `vk_prepare.inc`), on the GPU and with the device options the game will use, and stores the `VkPipelineCache` in
  `bc7/conversor.bin`. The file is identified by GPU, driver version, `pipelineCacheUUID` and shader contents, and carries a hash. The launcher checks it before every
  start, which takes 0.1 s, and compiles again when it does not match. If the game itself finds no valid file, it compiles while running, as before.
  A failed compilation does not block the game: the user can retry or open it anyway. Only missing Vulkan or an incompatible GPU does.
- Cache files are written to a temporary name, synced and renamed, and carry a hash. Killing the process repeatedly never left a damaged entry.
- Host-visible memory that is not cached is remapped to a cached type: the game reads it back every frame, and doing so uncached took 27 % of the CPU time.
- The game stamps its own mipmap cache with the path, size and date of the APK, so the launcher gives the copied `base.apk` a fixed date. With another date the
  first slow load is repeated.
- A GPU job over about 2 s makes the kernel reset the GPU. `gpu_bench` never submits more than 4 Mtexels at once.
- The Vulkan validation layers report two errors that come from the game's own calls: `VUID-vkCmdDraw-None-09600` and a write-after-write hazard between two copies.

### Stalls

If 10 s pass without a presented frame, and the window is visible or the game thread is ignoring a pause, `vk_watch.inc` appends a report to `atasco.txt`, next to `stderr.txt`, and
repeats it at 30 and 60 s: the Vulkan call each thread is in, who holds and who waits for the layer's mutexes, the copy fence, the last `VkResult` and the memory in use.
Then comes the machine (uptime, CPU threads, clocks, audio channels, gamepads) and a block per thread from `guest_watch.cpp`: the call or port hook it is in and for how
long, the object it waits for, who holds it and who last signalled it, the guest backtrace, the CPU time used and its last 32 calls. Closing the window while the game thread
is busy writes one more report. It only reads atomics, so it still works when those mutexes are stuck, and it never stops the game. The start, end and result of each texture converter compilation go to
`stderr.txt`. `PB3_BC7_RETRASO=60` adds 60 s to the encoder's compilation, in the launcher or in the game, to test a slow driver.

### Frame limit

The game measures how long each frame took, but it never advances less than 1/60 s (nor more than 1/15 s) per frame, so above 60 FPS it runs fast: 1.35 times at 81 FPS.
Its own 30 FPS option works; its 60 FPS option relied on the phone's display. The port therefore limits the game to 60 FPS (`tools/common/frame_limit.hpp`, called
from `limit_frame` in `vulkan.cpp`). It sleeps before `vkAcquireNextImageKHR`, because the game holds its queue mutex while it presents. On Windows the layer serializes
queue calls with a mutex of its own, so there `sh<>` waits before taking it and other threads can keep submitting (`tests/test_cola.cpp`). Deadlines are absolute, and a
frame more than one period late starts a new series. When the display itself runs at about 60 Hz and presentation waits for it, the display sets the pace and the limit
stays 1 % above, so that two close rates do not repeat a frame every few seconds.

### Render resolution

In automatic mode, SDL supplies the window size to the guest and the game presents its own swapchain with automatic scene resolution.
The preset heights in `resolucion_render` follow the window aspect ratio. A preset or an explicit non-unit scale enables window resizing.
The port always disables the graphics profile's cap on the guest's base resolution. On displays above about 333 PPI that cap requests a swapchain smaller than the window,
which Android stretches; the port's swapchain always matches the window, so the image would only fill its top-left corner. Below window height, the preset sets the input to
`AGAPI_SetDynamicResolution` to the ratio of target to window height. At equal height it fixes the scale at `1.0` and uses the real swapchain directly.
The game quantizes the viewport size. Its TAA and prepasses run at sizes derived from that viewport, while the final composition and HUD use the full window.
Some render targets retain their full-size allocations even with a smaller viewport.

Above window height, the guest sees the target height and an aspect-correct width rounded to even pixels. Its scene runs at the full guest size. The port keeps the real swapchain
at the SDL surface size and supplies equally formatted, optimally tiled device-local render images to the guest. At presentation it waits on the
game's render semaphores, blits with linear filtering to the acquired swapchain image and presents with a semaphore associated with that image.
Presentation fences from `VK_EXT_swapchain_maintenance1` allow the port to release that semaphore when the swapchain is retired.
The real swapchain retains its negotiated color space. The guest's density scales with its height so that HUD controls retain their window size.
SDL mouse positions are normalized in window coordinates before conversion to guest pixels.

The port checks graphics and presentation support, including presentation fences, the format's blit features, Vulkan extent limits and allocation results when it creates the scaled images.
The guest receives the real extent and resumes its automatic scene resolution if the scaled images cannot be used. This check covers swapchain creation.
Later allocations by the game still follow its normal Vulkan error handling.

The graphics menu switches between these modes at presentation time. A viewport-only change takes effect on the next frame. A change to the
composition size uses the surface resize path. Before increasing that size, the port allocates the scaled images and checks headroom for the new
swapchain and scene attachments against its allocation limit and the driver's budget. It estimates attachment memory from live images and reserves
extra space for attachments the game may create during the resize. A rejected request keeps the previous mode. The port saves the selection once
the first frame at the new composition size presents.

## 7. Metadata: no Ghidra on the user's machine

`targets/<version>.toml` identifies functions, data, fields and hooks by **signatures** (hashes of masked code) and stores the resolved addresses. `targets/<version>.meta`
holds what the recompiler needs from the Ghidra analysis: function bounds, jump table targets and relocations. Both contain addresses, sizes, names and hashes, and no game code:
`tools/py/meta.py auditar` checks that no sequence of more than 12 bytes is shared with the library.

Ghidra is needed only to support a new game version (`docs/MIGRACION.md`, in Spanish).

## 8. How it is validated

- **Per instruction:** about 187,000 generated cases compared with Unicorn (and, in early milestones, with two phone cores): 0 failures.
- **Per component:** 56 LZMA assets and 9 Opus streams match the original ARM code bit for bit; static constructors leave identical memory (81.5 MB compared).
- **Against a phone:** `tools/oracle` runs the original library on Android with the same shims and compares call traces per thread. The last recorded run used 3.0.2.
- **In the game:** input scripts (`docs/GUION.md`) play the first mission, save, load and use the menus.
- **Packaging:** `scripts/auditar_paquete.sh` looks for any fragment of the game's files inside the RPM.

The full suite (`scripts/reproduce.sh`) needs the user's game files, Ghidra, the NDK and a graphical session, and takes about an hour.

## 9. Things we learned about the hardware

- The A15 raises SIGBUS on memory accesses with a misaligned SP and on misaligned exclusive or ordered accesses. Unicorn does not.
- Unicorn's default AArch64 model lacks LSE atomics; the tests select the "max" CPU.
- When the GPU runs out of system memory, amdgpu rejects submissions from every program, so the desktop session can die too. That is why the port reports less than
  4 GiB of RAM to the game (which then reserves about 1 GB less, section 6), limits its allocations and, in the test scripts, runs `memwatch.py`.
- niri drops an unfocused window to about 1 fps. Measurements use `PB3_PRESENT=mailbox`, plus `PB3_FPS=0` when they measure what a frame costs.
