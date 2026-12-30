# Port a Windows x86-64 — estado y guía

El port de Windows ya está integrado con el de Linux; antes vivía en la rama `windows`.
Objetivo: compilar `payback3-up` en Windows x64 con `llvm-mingw` (clang 23, UCRT, `ld.lld`) y
poder repetir el port cuando el repositorio o la versión del juego cambien.

> **Validación anterior, con Payback 3 3.0.5.** Pasaron `test_config`, `test_bc7` y `test_photo`.
> Se probaron menú, partida, guardado, audio, opciones, radio de usuario, modo Foto, resolución
> de render y los tres modos de ventana. La 3.0.6 se preparó y se jugó el
> 27/12/2026 en Windows 11 con gráficos AMD Radeon integrados, desde el paquete para jugadores.

## Paquete para jugadores

El jugador no compila nada a mano: instala `Payback3UP-…-instalar.exe` y elige sus APK. El paquete se arma en Linux, con compilación cruzada
(`.github/workflows/windows.yml` y `scripts/windows/`), y nunca contiene nada del juego.

- `Payback 3 UP.exe` (Qt) abre `python/python.exe` con el mismo motor que Linux (`motor/bin/payback3-up`). Lo propio de Windows está en `tools/lanzador/windows.py`.
- `motor/llvm` es llvm-mingw recortado (`scripts/windows/compilador.py`): clang, lld y las cabeceras y bibliotecas que pide el código recompilado. Si `recomp_rt.hpp`
  o el enlace necesitan algo nuevo, el script lo recoge solo.
- En Windows el juego se enlaza **dentro** de `pb3_m4.exe` y `pb3_cache.exe`. `scripts/windows/enlace.py` saca de ninja qué objetos y bibliotecas hacen falta y el motor
  repite el enlace en la PC del usuario. El runtime va con `--whole-archive`: en COFF un símbolo débil no saca su objeto de un `.a`.
- `scripts/windows/dlls.py` falla si algún programa pide una DLL que ni va en el paquete ni trae Windows.
- El manifiesto (`runtime/win/pb3.manifest`) pone UTF-8 y rutas largas: así funcionan las carpetas con acentos.
- Datos en `%LOCALAPPDATA%\payback3-up\{datos,cache,config,estado}`. No es la carpeta de `jugar_windows.bat` (`payback3-win`). Para pasar las partidas hay que copiarlas.
- `tests/test_paquete_windows.py` prueba el paquete con un juego fabricado. No prueba el juego real ni Vulkan.

Lo que sigue es para compilar en el propio Windows.

## Validación de la 3.0.5

- `origin/main` (`998f5c1`, «Separa los controles por contexto de juego») está integrado en `windows`
  con un merge cuyos conflictos se resolvieron conservando la capa Windows y lo nuevo de `main`
  (radio de usuario, modo Foto, resolución de render, selector de GPU, swapchain virtual + escalado).
- `relocdump.exe` y `recomp.exe`: compilados en `build-3.0.5`.
- `test_bc7.exe`: compilado y ejecutado (`bc7: correcto`, código 0).
- `test_config.exe`: compilado y ejecutado (`config: correcta`, código 0). Necesita `SDL3.dll`
  en el `PATH` (`third_party/win/SDL3/SDL3-3.4.22/x86_64-w64-mingw32/bin`).
- `test_photo.exe`: compilado y ejecutado (`foto: hora local, hora del juego UTC y PNG RGB correctos`,
  código 0); usa `PB3_FOTO_DIR` en Windows (ver «Adaptaciones al runtime y herramientas»).
- `pb3_m3.exe`, `pb3_m4.exe`, `pb3_cache.exe`: compilados y enlazados. `generated/3.0.5/recomp/all`
  tiene el código del juego recompilado con `recomp.exe --hooks=... --hot=... emit all ALL`
  (7458 funciones, 176 ficheros) y `pb3_m4` ejecuta el juego real (no `juego_vacio.cpp`).
  `generated/3.0.5/target.hpp`, `m3/java_target.inc` y `juego_vacio.cpp` salían de
  `python -I tools/py/target.py cabeceras targets/3.0.5.toml generated/3.0.5`; `target.py resolve`
  completo no funciona con estos assets extraídos porque `Phrases_main.dat` no es LZMA (solo afecta a
  `target.tsv`, que usan `reproduce.sh`/`migrar.sh`, no a la compilación).
- `generated/comun/bionic`: generado con `scripts/bionic.sh` (libbionic de AOSP → AArch64 →
  recomp → C++): 457 funciones, 46 369 instrucciones, 100 % traducidas, 8 ficheros.
- `scripts/check-clean.sh`: pasado tras el merge.

## Herramientas y dependencias (fuera de git)

- Toolchain: `F:\Payback3-PC\llvm-mingw-20261215-ucrt-x86_64` (clang/clang++ 23.1.8, target
  `x86_64-w64-windows-gnu`). CMake 4.0.1, Ninja, Python 3.13 y Git Bash (`C:\Program Files\Git\bin\bash.exe`).
- `third_party/win/SDL3/SDL3-3.4.22/x86_64-w64-mingw32` (SDL3 3.4.22, `SDL3::SDL3`).
- `third_party/win/install`: zlib 1.3.1, libpng 1.6.50 (`PNG::PNG`), zstd 1.5.7
  (`zstd::libzstd_static`), capstone 5.0.3 (`capstone::capstone`), opus 1.5.2 (`Opus::opus`), y para
  la radio de usuario libogg 1.3.5 (`Ogg::ogg`), libvorbis 1.3.7 (`Vorbis::vorbisfile`), opusfile
  0.12 (`opusfile`, target importado `STATIC` en `CMakeLists.txt`) y TagLib 2.3.2 (`TagLib::TagLib`),
  compiladas estáticas con el mismo llvm-mingw (las configuraciones CMake `Ogg`, `Vorbis` y `taglib`
  están en `install/lib/cmake`).
- `third_party/win/Vulkan-Headers/include`: cabeceras Vulkan copiadas de
  `F:\Payback3-PC\Vulkan-Headers\include` (`VK_HEADER_VERSION 371`). Además se descargó
  `vulkan/vk_enum_string_helper.h` de Vulkan-Utility-Libraries, etiqueta `vulkan-sdk-1.4.370.0`
  (la de `main` usa `VK_DRIVER_ID_MESA_ETNAVK`, que no está en estas cabeceras), y en
  `third_party/win/vulkan-utility/include/vulkan/utility/vk_format_utils.h` el `vk_format_utils.h` de la
  misma etiqueta (lo incluye `vk_tex.inc` al integrar `main`). En Windows no se enlaza `Vulkan::Vulkan`:
  `vulkan.cpp` carga `vulkan-1.dll` con `dlopen`.
- `third_party/dr_libs` (`dr_mp3.h`, `dr_flac.h`, `dr_wav.h`, `LICENSE`, commit
  `dfbebc36e7a17a0f9511798c1bd77d96f0e74413`): lo baja `scripts/terceros.sh`; lo usa el decodificador
  de `tools/run/radio/decoder.cpp`.
- `third_party/*` y `generated/*` están ignorados por git.

### Checkouts dispersos de `third_party/` en Git Bash

En Git Bash (MSYS), al pasar patrones como `/libm/` a `git.exe`, MSYS los convertía en
`C:/Program Files/Git/libm/` y los repositorios quedaban vacíos o incompletos (pasó con
`bc7/basis_universal`, `aosp/bionic`, `aosp/llvm-libc`, `aosp/arm-optimized-routines` y
`astc-encoder`). `scripts/terceros.sh` ya usa un wrapper `gitw` que pasa las rutas `-C` en formato
Windows y desactiva la conversión solo para git (`MSYS_NO_PATHCONV=1`), así que en Git Bash basta:

```bash
bash scripts/terceros.sh
```

Si un checkout anterior quedó corrupto, se puede reparar con `git -C` desde PowerShell:

```powershell
$env:MSYS_NO_PATHCONV = "1"
git -C third_party/aosp/bionic sparse-checkout set --no-cone /libm/ /libc/async_safe/include/ /libc/bionic/ /libc/include/ /libc/kernel/android/uapi/ /libc/kernel/uapi/asm-arm64/ /libc/kernel/uapi/asm-generic/ /libc/kernel/uapi/linux/ /libc/private/ /libc/stdio/ /libc/upstream-netbsd/ /libc/upstream-openbsd/
```

(o borrar la carpeta afectada y volver a ejecutar `scripts/terceros.sh`).

## Capa Windows nueva (`runtime/win/`)

- `win_prelude.hpp`: se fuerza con `-include` en todos los objetivos. Define `_FILE_OFFSET_BITS 64`,
  macros `O_CLOEXEC`/`O_DIRECTORY`/`O_NOFOLLOW`/`O_DIRECT`/`O_NONBLOCK`/`O_LARGEFILE` a 0,
  `O_BINARY`, `F_GETFD`/`F_SETFD`/`F_GETFL`/`F_SETFL` si mingw no las declara, sobrecarga
  `mkdir(const char*, int)` (llama al `mkdir` de mingw `io.h`; `rmdir` ya existe y no se redefine),
  `pb3_home_env()` (`HOME` → `USERPROFILE` → `.`) y declara los wrappers POSIX propios.
- `win_extras.hpp`: preludio forzado + `sys/mman.h` + `dlfcn.h`.
- `sys/mman.h`, `dlfcn.h`, `sys/ioctl.h`, `sys/resource.h`, `elf.h`: cabeceras mínimas propias
  (tipos/constantes ELF64 y `R_AARCH64_*` para `tools/common/elf_image.hpp`).
- `win_posix.cpp`: implementación de `mmap`/`munmap`/`mprotect` (VirtualAlloc), `dlopen`/`dlsym`/
  `dlclose`/`dlerror` (traduce `libvulkan.so*` → `vulkan-1.dll`), `setenv` (`_putenv_s` + `_tzset`),
  `kill`, `gettid`, `fsync` (`_commit`), `pread`/`pread64`, `pipe` (`_pipe`), `fcntl` (dup/flag),
  `ioctl` (ENOTTY), `setpriority`, `strerror_r` (GNU), `fmemopen` (tmpfile), `open_memstream` (stub),
  `posix_memalign`/`aligned_alloc` con registro + `win_free` (`_aligned_free` o `_free_base`),
  `dl_iterate_phdr` vacío y modo binario por defecto (`_set_fmode(_O_BINARY)`).

## Adaptaciones al runtime y herramientas

- `runtime/sync.cpp`: rama `_WIN32` con tablas propias dirección → objeto del anfitrión
  (`GMutex` normal/recursivo/errorcheck, `GCond` con `seq` + reloj REALTIME/MONOTONIC,
  `GRwlock`, `GSem`), con una marca en la memoria del invitado para notar que se reutilizó. Reconoce los inicializadores estáticos de bionic
  (`0`, `1<<14`, `2<<14`) y deja el `kind` en +16 como glibc. La rama Linux queda intacta.
- `runtime/threads.cpp`: `win_aligned_alloc`/`win_free` para `Ctx`, `BionicTls` y la pila TLS;
  `sh_qsort` usa `std::qsort` con contexto `thread_local` (mingw no tiene `qsort_r`).
- `runtime/shims.cpp`: `free`/`memalign` usan el registro de asignación alineada en Windows;
  `mallopt` no llama a `malloc_trim`.
- `runtime/libc_host.cpp`: `sh_wmemchr` usa un wrapper en Windows (mingw declara `wmemchr` con
  retorno `const wchar_t*`); `sh_open` traduce los flags `O_*` de bionic arm64 a los de la CRT
  (`_O_CREAT`, `_O_EXCL`, `_O_TRUNC`, `_O_APPEND`, `_O_BINARY`); `sh_stat` rellena el `struct stat`
  de asm-generic con los campos de mingw; `sh_readdir` devuelve un `dirent` con el diseño de bionic
  (d_name en +19, `d_type` 4 para `.`/`..`, 0 para el resto); en Windows `sh_rename` usa
  `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` porque el `rename` de la
  CRT falla con `EEXIST` si el destino existe (el juego guarda renombrando `X.new` sobre `X`).
- `runtime/android/driver.cpp`: el cierre ordenado registra cada paso en `out/cierre_pasos.txt` y,
  tras `onSaveInstanceState`, espera a que `kSaving` baje a 0 y a que los ficheros `Resume_*`/
  `Campaign*` de `data` queden 250 ms sin cambios (máx. 12 s) antes de llamar a `onDestroy`; así el
  hilo de guardado del juego termina de escribir y renombrar.
- `runtime/android/looper.cpp`: rama Windows sin epoll: `condition_variable` + `wake` y sondeo de
  descriptores CRT con `_get_osfhandle`/`PeekNamedPipe`/`GetFileType`; `ALooper_wake` despierta
  `poll_once`.
- `runtime/android/vulkan.cpp`: incluye `<pthread.h>` (para `pthread_self` de `vk_tex.inc`);
  `vk_load()` carga `vulkan-1.dll` en Windows; `proc_status()` devuelve vacío (no hay `/proc`);
  swapchain virtual con escalado de render para que el juego sobreviva a `VK_ERROR_OUT_OF_DATE_KHR`
  (ver sección propia); `sp_vkCreateRenderPass` cambia `storeOp` `DONT_CARE` a `STORE` (y su
  equivalente de stencil) cuando `loadOp` es `LOAD`: el juego relee adjuntos cargados en pases
  posteriores y con `DONT_CARE` el driver podía descartarlos (cambio `2d5147b` de la rama
  `fix-nubes`).
- `tools/run/pb3_m4.cpp` y `pb3_m3.cpp`: `pb3_home_env()` en Windows; `pb3_m4` no fuerza el hint
  de SDL `wayland,x11` en Windows y convierte `std::filesystem::absolute(...)` a `.string()`;
  `pb3_m4` pasa `window_minimized` (`SDL_WINDOW_MINIMIZED`) a `VkPlatform` y `render_target`/
  `render_size`/`may_scale_swapchain` de `main`; `update_size()` ignora los tamaños que SDL informa
  mientras la ventana está minimizada (Windows da 160x28); al cerrar guarda en
  `out/cierre_eventos.txt` los últimos 40 eventos SDL y el estado del teclado (para distinguir
  Alt+F4 de la X).
- `tools/run/photo.cpp` y `tests/test_photo.cpp`: en Windows la carpeta de capturas del modo Foto se
  puede fijar con `PB3_FOTO_DIR` (se lee con `GetEnvironmentVariableW` para conservar rutas Unicode);
  `test_photo` usa `SetEnvironmentVariableW`, `localtime_s` (`_mkgmtime` para la hora UTC del
  invitado) y lee el PNG con `_wfopen` + `png_image_begin_read_from_stdio` (no lee bien rutas UTF-8
  con `png_image_begin_read_from_file`). `test_config` sustituye `mkdtemp("/tmp/...")` por
  `std::filesystem::temp_directory_path()/"pb3-test-config-tmp"` y cierra el `ifstream` antes de
  borrar.
- `tools/run/radio/library.cpp`: `static_cast<int64_t>(date.time_since_epoch().count())` porque en
  MinGW `file_clock::duration` es `__int128` y el narrowing de `Stamp` no compila.
- `tools/run/config.cpp`: `#include <windows.h>` y `MoveFileExA(..., MOVEFILE_REPLACE_EXISTING |
  MOVEFILE_WRITE_THROUGH)` en `save_options` (el `std::rename` de la CRT no reemplaza un fichero
  existente); `load_config` reconoce `/` y `\` al crear directorios.
- `tools/bc7/bc7cache.cpp`: aperturas binarias, `.string()` en rutas de `std::filesystem`, `rename`
  de POSIX sustituido por `std::filesystem::rename` (la CRT falla si el destino existe), `load()`
  con `.string()`.
- `tools/bc7/pb3_cache.cpp`, `tools/bc7/gpu_bench.cpp`: `.string()` en rutas y `HOME`.
- `tools/libc/build_bionic_aosp.sh`: añade `-I.../libm/upstream-freebsd/lib/msun/ld128` a `LIBMF`
  para que compilen las `*l.c` que incluyen `invtrig.h`/`k_expl.h`.
- `tools/py/reconcile.py`: si no existe `llvm-dwarfdump` (llvm-mingw no lo trae), usa
  `llvm-objdump --dwarf=frames`, que da las mismas líneas FDE.
- `scripts/terceros.sh`: wrapper `gitw` para Git Bash/MSYS (ver arriba).
- `CMakeLists.txt`: bloque `WIN32` (rutas de `runtime/win`, preludio forzado, `_FILE_OFFSET_BITS=64`,
  paquetes `CONFIG` y variables de objetivo para capstone/opus/zstd/png/SDL3/ZLIB/Ogg/Vorbis/taglib,
  `opusfile` importado y `RADIO_TARGETS`, sin `PkgConfig`); include de
  `third_party/win/vulkan-utility/include`; biblioteca `wincompat` con `win_posix.cpp` enlazada por
  `rt`, `bc7conv` y `pb3`; biblioteca `user_radio` (radio de usuario) y `test_photo`; `pb3` estático
  en Windows; sin `-lm`, sin `Vulkan::Vulkan`, sin `BUILD_RPATH`; se omiten `gpu_bench` y
  `vk_astc_test`.

## Cuelgue al minimizar la ventana (swapchain virtual)

Síntoma: al minimizar la ventana del juego (en cualquiera de los tres modos: `sin_bordes`, `ventana`,
`completa`) y volver a ella, el juego se queda congelado y la consola repite sin fin
`[android] Vulkan: vkAcquireNextImageKHR = VK_ERROR_OUT_OF_DATE_KHR`.

Causa: el juego está hecho para Android y nunca recrea la swapchain (en `vulkan.txt` hay un solo
`vkCreateSwapchainKHR` y un solo `vkGetSwapchainImagesKHR`); cuando Windows/SDL invalida la superficie al
minimizar, el driver devuelve `VK_ERROR_OUT_OF_DATE_KHR` en `vkAcquireNextImageKHR`/`vkQueuePresentKHR` y
el juego se queda reintentando el acquire para siempre (en `frames.txt` se ven ~18 700 acquires frente a
~18 700 presents reales).

Solución (en la capa Vulkan, `runtime/android/vulkan.cpp`): el juego recibe una **swapchain virtual** con
imágenes propias de la capa que nunca cambian, y la capa mantiene aparte la swapchain **real** del driver
para presentar:

- `sp_vkCreateSwapchainKHR`: crea la swapchain real (con `TRANSFER_SRC|TRANSFER_DST` añadidos al usage)
  y crea tantas imágenes virtuales como imágenes reales tiene, con el formato y la extensión que pidió
  el juego (`COLOR_ATTACHMENT|TRANSFER_SRC`, memoria del driver). El juego conserva sus image views,
  render passes y framebuffers.
- `sp_vkGetSwapchainImagesKHR`: devuelve las virtuales sin llamar al driver.
- `sp_vkAcquireNextImageKHR`: rotación virtual; señala el semáforo/fence que pasa el juego con un submit
  vacío en la primera `VkQueue` (`sp_vkGetDeviceQueue` la guarda). Nunca devuelve `OUT_OF_DATE`.
- `sp_vkQueuePresentKHR`: adquiere la imagen real, copia la virtual en la real con barreras
  (`PRESENT_SRC -> TRANSFER_SRC`, `UNDEFINED -> TRANSFER_DST -> PRESENT_SRC`) o la escala con
  `vkCmdBlitImage` si cambió el tamaño, presenta la real con un semáforo por imagen y devuelve
  `VK_SUCCESS` aunque el driver falle (si devuelve `OUT_OF_DATE`/`SUBOPTIMAL`, recrea la real con
  `vkDeviceWaitIdle` + `oldSwapchain` para el siguiente frame).
- Si la ventana está minimizada (`VkPlatform::window_minimized`, añadido en `android.hpp` e implementado
  con `SDL_WINDOW_MINIMIZED` en `tools/run/pb3_m4.cpp`) o la swapchain real no está disponible, el frame
  se descarta consumiendo los semáforos del juego con un submit vacío y se descansa 16 ms; al restaurar se
  recrea la real y se reanuda. El descanso va en el `vkAcquireNextImageKHR` siguiente, antes de tomar `g_sw_mu`.
- Con `g_sw_mu` tomado, la imagen real y el fence de la copia se esperan 1 s como mucho. Si el plazo vence se
  descarta el cuadro sin reiniciar el fence, que sigue en uso, y se vuelve a intentar en el siguiente.
- El juego nunca recibe el handle real del driver: `sp_vkCreateSwapchainKHR` le da un handle
  sintético (`g_swap_fake`), y `g_swaps` se indexa por él. Al recrear con `oldSwapchain` (cambio de
  modo de ventana) se traduce al `sw.real` anterior; `swap_recreate()` sólo sustituye `sw.real`, sin
  invalidar el handle que guarda el juego.
- `sp_vkDestroySwapchainKHR` libera ambas; la captura (`capture`) se integró en el flujo (su submit
  espera los semáforos del juego y el de la copia espera a `g_cap_sem`).
- `vk_report()` añade `swapchain real recreada N veces` en `frames.txt`.
- **Escalado de resolución de render de `main`**: integrado en la swapchain virtual en vez de en el
  mecanismo `ScaledSwap` de `main`. Con `may_scale_swapchain()` (resolución de render automática o
  altura fija), la real se crea al tamaño de la ventana y las virtuales al de render (`effective`,
  con fallback al de ventana si `scale_supported()` o `vkCreateImage` fallan). `sp_vkCreateSwapchainKHR`
  fija `g_fixed_scene_scale`, `t_swap_extent` y llama `render_size`, y `present_virtual()` elige
  `vkCmdBlitImage` si `sw.ext != sw.rext` (`sw.can_blit`) o `vkCmdCopyImage` si coinciden; `scale_supported()`
  ya no exige `VK_EXT_swapchain_maintenance1` ni se usan `g_scaled_swaps`/variantes de render pass.
  `sp_vkGetPhysicalDeviceSurfaceCapabilitiesKHR` informa como `currentExtent`/`min`/`max` del tamaño
  de ventana (`window_size`), también en Windows minimizada, y `update_size()` de `pb3_m4` ignora
  los tamaños que SDL da mientras la ventana está minimizada (Windows informa 160x28): así el juego no
  recrea su swapchain con 160x28 al minimizar/restaurar.

Trampa encontrada al probarlo: la creación de las imágenes virtuales fallaba con
`VK_ERROR_OUT_OF_DEVICE_MEMORY` porque `g_memprops` solo lo rellena el shim de
`vkGetPhysicalDeviceMemoryProperties` (1.0) y el juego pide las propiedades con la variante `2`; ahora
`swap_virtual_images()` las consulta directamente al driver si `g_memprops` está vacío.

Comprobado el 23/12/2026 con la ejecución real (modo `sin_bordes`, ventana 1360x768, RTX 3060):
`swapchain real recreada: 1360x768`, `ventana: presentación en espera` al minimizar y
`ventana: presentación reanudada` al volver, sin bucle de `OUT_OF_DATE`.

Comprobado también el 23/12/2026 (tras el arreglo del handle sintético) cambiando de modo en
caliente con el juego abierto: `ventana` → `completa` → `sin_bordes` → `ventana` → `completa` →
minimizar/restaurar → `sin_bordes`, con varias `swapchain real recreada: 1360x768` intercaladas
(virtual 1280x720 y 1360x768), todas con `vkCreateSwapchainKHR ... = VK_SUCCESS`, sin crash.
Dos ejecuciones completas seguidas: 4882 frames y 19989 frames, cerradas con la ventana sin errores.
Nota: el primer lanzamiento tras el crash previo del driver devolvió una vez `VK_ERROR_DEVICE_LOST`
en el submit de copia al arrancar (estado transitorio de la GPU); el siguiente arranque y las
pruebas de cambio de modo fueron limpias.

Comprobado el 24/12/2026 con el merge de `main` (swapchain virtual + escalado): ejecución real de
40 s, primer present a los ~24 s de onCreate (arranque lento puntual del entorno), 384 frames;
al minimizar y restaurar, `swapchain real recreada: 1360x768 (la virtual sigue 1360x768)` dos veces,
`ventana: presentación en espera`/`reanudada`, sin bucle de `OUT_OF_DATE` ni 160x28. Una ejecución
previa devolvió un `VK_ERROR_DEVICE_LOST` transitorio del driver antes de minimizar (el siguiente
arranque fue limpio).

## Guardado de la partida al cerrar (Alt+F4 y X)

Síntoma: al cerrar el juego la partida en curso no se guardaba y en `data` quedaban `Resume_.sav.new`
y `Campaign.sav.new` junto a los `.sav` antiguos.

Causa: el juego guarda en un hilo propio escribiendo `X.sav.new` y renombrándolo sobre `X.sav`
(`rename`), pero en Windows el `rename` de la CRT (y `MoveFileExA` sin flags) falla con `EEXIST` si
el destino ya existe; además el hilo ignora el resultado del `rename` y da la escritura por
terminada (`kSaving` vuelve a 0). Solo el primer guardado (cuando el `.sav` aún no existía)
funcionaba.

Solución: en `runtime/libc_host.cpp`, `sh_rename` usa en Windows `MoveFileExW` con
`MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH` (conversión UTF-8 → UTF-16 y `errno` traducido).
En `runtime/android/driver.cpp` el cierre ordenado espera además a que `kSaving` llegue a 0 y los
ficheros de partida queden 250 ms sin cambios antes de `onDestroy`, y deja el detalle en
`out/cierre_pasos.txt`; `pb3_m4` deja los eventos SDL del cierre en `out/cierre_eventos.txt`.

Comprobado por el usuario el 24/12/2026 cerrando con Alt+F4 y con la X: `Resume_.sav` y
`Campaign.sav` se actualizan (sin `.sav.new` huérfanos) y la partida se recupera al volver a abrir.

## Errores ya resueltos (útiles al re-portar)

- Cerrar con Alt+F4 o con la X dejaba la partida sin guardar (`Resume_.sav.new`/`Campaign.sav.new`
  huérfanos): `rename` de Windows falla si el destino existe. → `sh_rename` con `MoveFileExW`
  `MOVEFILE_REPLACE_EXISTING` y espera de guardado en el cierre (ver «Guardado de la partida al
  cerrar»). Verificado el 24/12/2026 con ambos cierres.
- Adjuntos de render pass con `loadOp=LOAD` y `storeOp=DONT_CARE` se descartaban y el juego los
  releía en pases posteriores. → `sp_vkCreateRenderPass` los pasa a `STORE` (cambio `2d5147b` de
  `fix-nubes`).
- Minimizar la ventana del juego congelaba el juego repitiendo `VK_ERROR_OUT_OF_DATE_KHR` en
  `vkAcquireNextImageKHR`. → Swapchain virtual en la capa Vulkan (ver «Cuelgue al minimizar la ventana»).
- Cambiar entre `ventana`/`sin_bordes`/`completa` crasheaba dentro del driver (fail-fast en
  `vkCreateSwapchainKHR`): el juego recreaba con `oldSwapchain` un handle real ya destruido por
  `swap_recreate()`. → Ahora el juego usa un handle sintético de la capa; el driver solo ve `sw.real`
  (ver el mismo apartado). Verificado por el usuario el 23/12/2026 en los tres modos y al minimizar.

- `TARGET` en CMakeCache quedaba en `3` si se pasaba `-DTARGET=3.0.6`; usar `-DTARGET:STRING=3.0.6`.
- Al añadir `std::filesystem::path` en Windows, convertir a `.string()` antes de pasarlo a
  `std::string`, `c_str()`, `open`, `unlink`, `load`, `read_amct` o `printf %s`.
- `mkdir`/`rmdir`: mingw ya declara `mkdir(const char*)` y `rmdir(const char*)` en `io.h`;
  no llamar a `_mkdir`/`_rmdir` (no declarados con esos nombres en clang 23).
- `wmemchr` en mingw: sobrecargada; usar wrapper con `const_cast`.
- `vk_enum_string_helper.h`: si la versión de `main` referencia enums que no están en las
  cabeceras Vulkan copiadas, descargar la etiqueta de Vulkan-Utility-Libraries que corresponda.
- `test_config.exe` termina con `0xC0000135` (`STATUS_DLL_NOT_FOUND`) si `SDL3.dll` no está en
  el `PATH`; `test_photo.exe` necesita además `libpng16.dll`/`zlib1.dll` o los `.dll` de
  `third_party/win/install/bin` y `third_party/win/build-zlib` en el `PATH`.
- `test_photo` en Windows: la hora local del nombre del PNG sale de `GetLocalTime()` (no hay `TZ` de
  POSIX como en Linux); para leer el PNG de una ruta con `Imágenes` hay que usar `_wfopen` +
  `png_image_begin_read_from_stdio` (con `png_image_begin_read_from_file` y UTF-8 falla).
- `tools/run/radio/library.cpp`: `file_clock::duration` es `__int128` en MinGW; castear con
  `static_cast<int64_t>` antes de guardarlo en `Stamp`.
- `vk_format_utils.h` de `vk_tex.inc`: descargarlo de Vulkan-Utility-Libraries en
  `third_party/win/vulkan-utility/include/vulkan/utility/` y añadir ese directorio en el bloque `WIN32`
  de `CMakeLists.txt`.
- Librerías de radio en Windows: `find_package(ZLIB/Ogg/Vorbis/taglib CONFIG REQUIRED)` y `opusfile`
  como `STATIC IMPORTED` apuntando a `third_party/win/install/lib/libopusfile.a` (no usar `PkgConfig`
  en Windows).
- Minimizar con el juego en marcha: si la ventana se minimiza justo al presentar, el driver da
  `OUT_OF_DATE`/tamaño 160x28; la capa traduce `currentExtent` a `window_size()` y `pb3_m4` ignora
  los tamaños recibidos mientras `SDL_WINDOW_MINIMIZED` está activo.
- Compilación completa (`cmake --build build-3.0.6`): el preludio `-include win_extras.hpp` debe ir
  solo en C++ (los `.c` de `tools/libm` y `tools/libc` chocan con el `mkdir` de C); y en
  `probe_libm_redirect` el `-include probe_redirect.h` va con `"SHELL:-include ..."` para que CMake
  no deduplique el `-include` con el del preludio (dejaba dos ficheros de entrada y «cannot specify
  -o when generating multiple output files»).

## Cómo configurar y compilar

En PowerShell, añade el toolchain y las DLL al `PATH` antes de ejecutar las herramientas:

```powershell
$env:Path = "F:\Payback3-PC\llvm-mingw-20261215-ucrt-x86_64\bin;$PWD\third_party\win\SDL3\SDL3-3.4.22\x86_64-w64-mingw32\bin;$PWD\third_party\win\install\bin;$PWD\third_party\win\build-zlib;" + $env:Path
$apk = "C:\ruta\a\los\APK\3.0.6"
$so = "analysis\3.0.6\ext\split_config.arm64_v8a\lib\arm64-v8a\libpayback3.so"
python -I tools/py/apk.py extrae $apk analysis/3.0.6/ext
python -I tools/py/meta.py generar targets/3.0.6.meta $so generated/3.0.6
python -I tools/py/target.py cabeceras targets/3.0.6.toml generated/3.0.6
cmake -S . -B build-3.0.6 -G Ninja -DTARGET:STRING=3.0.6 -DTERCEROS=third_party `
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-3.0.6 --parallel 3 --target relocdump recomp
.\build-3.0.6\recomp.exe --hooks=generated/3.0.6/hooks.tsv --hot=generated/3.0.6/target_hot.txt `
  $so generated/3.0.6 emit all ALL
```

Genera libbionic con `bash scripts/bionic.sh` en Git Bash con el mismo toolchain en el `PATH`.
Vuelve a configurar CMake para que encuentre el C++ recién generado y compila el port.

```powershell
cmake -S . -B build-3.0.6
cmake --build build-3.0.6 --parallel 3 --target test_bc7 test_config test_photo pb3_m3 pb3_m4 pb3_cache
```

En la misma sesión de PowerShell, ejecuta las pruebas.

```powershell
.\build-3.0.6\test_config.exe
.\build-3.0.6\test_bc7.exe "$env:TEMP\pb3_bc7"
.\build-3.0.6\test_photo.exe
.\scripts\jugar_windows.ps1 -Segundos 120
```

Para regenerar libbionic (en Git Bash normal; no poner `MSYS_NO_PATHCONV=1` en el entorno porque
rompe las rutas `/c/...` que reciben `clang.exe` y las herramientas):

```bash
export PATH="/f/Payback3-PC/llvm-mingw-20261215-ucrt-x86_64/bin:$PWD/third_party/win/install/bin:$PATH"
bash scripts/bionic.sh
```

## Cómo re-portar una versión nueva del juego

El port es genérico: los cambios de Windows están en `runtime/win/`, `CMakeLists.txt` y unos pocos
`#ifdef _WIN32` en runtime/herramientas. No dependen de la versión del juego. Para una versión nueva
(p. ej. `TARGET=3.0.6`):

1. **Herramientas (una vez por máquina)**: tener `llvm-mingw` (clang/clang++, UCRT, lld), CMake ≥ 3.25,
   Ninja, Python 3 y Git Bash en el `PATH`.
2. **Dependencias de `third_party/` (una vez; ignoradas por git)**:
   - `bash scripts/terceros.sh` en Git Bash (ya parcheado para MSYS). Debe bajar también
     `aosp/bionic`, `aosp/llvm-libc`, `aosp/arm-optimized-routines`, `aosp/compiler-rt-21.1.8.src`,
     `astc-encoder`, `bc7/basis_universal` y `dr_libs` (radio de usuario).
   - Librerías de Windows en `third_party/win/install` (capstone, opus, zstd, libpng, zlib, libogg,
     libvorbis, opusfile, TagLib), SDK `third_party/win/SDL3/SDL3-3.4.22/x86_64-w64-mingw32` y
     `third_party/win/build-zlib`, compiladas con el mismo llvm-mingw.
   - Cabeceras Vulkan en `third_party/win/Vulkan-Headers/include` + `vk_enum_string_helper.h` y
     `vk_format_utils.h` de la etiqueta correspondiente de Vulkan-Utility-Libraries
     (`third_party/win/vulkan-utility/include/vulkan/utility/`).
   - Regenerar `generated/<TARGET>/` con `meta.py`, `target.py` y `recomp.exe`, y `generated/comun/bionic/`
     con `scripts/bionic.sh`, como en los comandos de arriba. Ambas rutas están excluidas de git.
3. **Configurar y compilar** con los comandos de la sección anterior cambiando `3.0.6` por `<TARGET>`.
4. **Si el repo upstream cambia**, revisar/reaplicar en este orden:
   - `CMakeLists.txt`: bloque `WIN32`, `wincompat`, `pb3` estático y sustituciones de `PkgConfig::*`,
     `m`, `Vulkan::Vulkan` y `BUILD_RPATH`; incluir `vulkan-utility/include`; añadir a `find_package`
     las librerías nuevas (Ogg, Vorbis, taglib, opusfile) y `test_photo`.
   - `runtime/android/vulkan.cpp` / `vk_scale.inc` / `vk_dump.inc` / `vk_tex.inc`: mantener la
     swapchain virtual con handle sintético y el escalado de render por blit/composición de `main`
     (sin `ScaledSwap` ni `VK_EXT_swapchain_maintenance1`); `scale_supported()` sin la comprobación
     `g_scale_present_fences`; caps de superficie con `window_size()` y `update_size()` de
     `pb3_m4` ignora el tamaño minimizado.
   - `tools/run/photo.cpp` y `tests/test_photo.cpp`: `PB3_FOTO_DIR` con UTF-16 y PNG por `_wfopen` +
     `png_image_begin_read_from_stdio` en Windows.
   - `tools/run/radio/library.cpp`: castear `file_clock::duration` a `int64_t`.
   - `runtime/android/vulkan.cpp`: `#include <pthread.h>`, `vk_load()` con `vulkan-1.dll`,
     `proc_status()` vacío.
   - `tools/run/pb3_m3.cpp`, `pb3_m4.cpp`: `pb3_home_env()`, hint SDL solo fuera de Windows y
     `.string()` en `std::filesystem::path`.
   - `tools/bc7/bc7cache.cpp`: `rename` con `std::filesystem::rename`, aperturas binarias y `.string()`.
   - `tools/py/reconcile.py`: fallback a `llvm-objdump --dwarf=frames`.
   - `scripts/terceros.sh`: mantener `gitw` para MSYS.
   - Cualquier `.cpp` nuevo del repo que use `mmap`, `dlopen`, `stat`, `readdir`, `fork`... revisar
     con `grep` de las funciones declaradas en `runtime/win/win_prelude.hpp`.
5. **Comprobaciones**: ejecutar `test_config`, `test_bc7`, `test_photo`, una ejecución corta de
   `pb3_m4` y `scripts/check-clean.sh` antes de cada commit (nada del juego ni binarios en git;
   `third_party/`, `generated/`, `build-*` están ignorados). No meter direcciones del juego en el
   código (usar nombres de `target.hpp`).

## Pendiente

1. Portar el lanzador (`tools/lanzador/payback3-up`, hoy script Python para Linux): rutas XDG/Windows,
   extracción del APK, lanzamiento de `pb3_m4`/`pb3_cache` con rutas de Windows.
2. Completar `target.py resolve` en esta máquina: los assets extraídos no traen `Phrases_main.dat` en
   LZMA y falla la resolución de frases; `target.py cabeceras` y `recomp.exe` sí funcionan.
3. Remitir/actualizar los scripts de compilación Windows (`scripts/build.sh`/`paquete.sh`) y revisar
   la prueba manual de los extras del merge: radio de usuario, modo Foto, resolución de render y
   selector de GPU con `jugar_windows.ps1`.
