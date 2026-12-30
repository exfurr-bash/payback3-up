cmake_minimum_required(VERSION 3.25)
project(payback3_recomp CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Ejecutables PIE. Este clang de Fedora NO lo hace por defecto: un ejecutable no PIE se carga en
# 0x200000 y el kernel pone su heap (brk) en cualquier punto de los ~1 GB siguientes, encima de las
# direcciones fijas del modo oráculo (0x0E000000-0x30000000, ver rt_host.hpp) en 2 de cada 3
# ejecuciones. Con PIE, binario y brk van a 0x55...
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
include(CheckPIESupported)
check_pie_supported()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# ccache si está instalado (acelera recompilar el .so completo tras cambios en el traductor
# que no tocan todos los ficheros).
find_program(CCACHE ccache)
if(CCACHE)
  set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE})
  set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE})
endif()

if(WIN32)
  # Capa POSIX propia (runtime/win): headers que sombrean a los del sistema y preludio forzado.
  include_directories(BEFORE ${CMAKE_SOURCE_DIR}/runtime/win)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-include> $<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/runtime/win/win_extras.hpp>)
  add_compile_definitions(_FILE_OFFSET_BITS=64 _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
  # libc++, libunwind y winpthread dentro de cada .exe: solo quedan DLL que trae Windows (scripts/windows/compilar.sh).
  option(PB3_ESTATICO "enlazar sin DLL del compilador" OFF)
  if(PB3_ESTATICO)
    add_link_options(-static)
  endif()
  list(APPEND CMAKE_PREFIX_PATH
    "${CMAKE_SOURCE_DIR}/third_party/win/install"
    "${CMAKE_SOURCE_DIR}/third_party/win/SDL3/SDL3-3.4.22/x86_64-w64-mingw32")
  include_directories(BEFORE ${CMAKE_SOURCE_DIR}/third_party/win/Vulkan-Headers/include)
  include_directories(BEFORE ${CMAKE_SOURCE_DIR}/third_party/win/vulkan-utility/include)
  find_package(capstone CONFIG REQUIRED)
  find_package(Opus CONFIG REQUIRED)
  find_package(zstd CONFIG REQUIRED)
  find_package(PNG CONFIG REQUIRED)
  find_package(SDL3 CONFIG REQUIRED)
  # Radio de usuario: libogg, libvorbis, opusfile y TagLib (estáticas, compiladas con el mismo
  # llvm-mingw e instaladas en third_party/win/install; ver docs/PORT-WINDOWS.md).
  find_package(ZLIB REQUIRED)
  find_package(Ogg CONFIG REQUIRED)
  find_package(Vorbis CONFIG REQUIRED)
  find_package(taglib CONFIG REQUIRED)
  add_library(opusfile STATIC IMPORTED)
  set_target_properties(opusfile PROPERTIES
    IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/third_party/win/install/lib/libopusfile.a"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/third_party/win/install/include;${CMAKE_SOURCE_DIR}/third_party/win/install/include/opus"
    INTERFACE_LINK_LIBRARIES "Opus::opus;Ogg::ogg")
  set(RADIO_TARGETS Vorbis::vorbisfile opusfile TagLib::TagLib)
  set(CAPSTONE_TARGET capstone::capstone)
  set(OPUS_TARGET Opus::opus)
  set(ZSTD_TARGET zstd::libzstd_static)
  set(PNG_TARGET PNG::PNG)
  set(SDL3_TARGET SDL3::SDL3)
  set(OPUS_FOUND TRUE)
  set(PNG_FOUND TRUE)
  set(SDL3_FOUND TRUE)
  set(MATH_LIBS "")
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(CAPSTONE REQUIRED IMPORTED_TARGET capstone)
  pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
  pkg_check_modules(SDL3 IMPORTED_TARGET sdl3)
  pkg_check_modules(PNG IMPORTED_TARGET libpng)
  set(CAPSTONE_TARGET PkgConfig::CAPSTONE)
  set(OPUS_TARGET PkgConfig::OPUS)
  set(ZSTD_TARGET zstd)
  set(PNG_TARGET PkgConfig::PNG)
  set(SDL3_TARGET PkgConfig::SDL3)
  set(MATH_LIBS m)
endif()

# ---------------------------------------------------------------- herramientas
add_executable(relocdump tools/relocdump/relocdump.cpp)

add_executable(recomp tools/recomp/main.cpp tools/recomp/translate.cpp)
target_link_libraries(recomp PRIVATE ${CAPSTONE_TARGET})

# ---------------------------------------------------------------- runtime + código generado
# El código generado (generated/<versión>/recomp/<conjunto>/) NO está en git: hay que generarlo antes
# con scripts/reproduce.sh. Si no existe, se compilan las herramientas y el port sin el juego (scripts/build.sh).
set(TARGET 3.0.6 CACHE STRING "versión del juego: targets/<versión>.toml")
set(GEN_ROOT ${CMAKE_SOURCE_DIR}/generated/${TARGET})
set(GEN_COMUN ${CMAKE_SOURCE_DIR}/generated/comun)
set(GEN_DIR ${GEN_ROOT}/recomp)

if(SDL3_FOUND)
  add_library(port_config STATIC tools/run/config.cpp)
  target_compile_definitions(port_config PRIVATE PB3_CONFIG_VERSION="${TARGET}")
  target_include_directories(port_config PUBLIC tools/common)
  target_link_libraries(port_config PUBLIC ${SDL3_TARGET})
  if(WIN32)
    target_include_directories(port_config PRIVATE runtime)
  endif()
  add_executable(pb3_config tools/run/config_cli.cpp)
  target_link_libraries(pb3_config PRIVATE port_config)
endif()

# Opciones para el código traducido:
#  -ffp-contract=off  : el compilador NO puede fusionar a*b+c por su cuenta (bit-exactitud);
#                       las FMA del ARM se emiten explícitamente con std::fma.
#  -mfma              : std::fma se compila a la instrucción FMA del x86 (rápida y exacta).
#  -fno-strict-aliasing: la memoria del invitado se reinterpreta libremente.
set(GUEST_FLAGS -O2 -ffp-contract=off -mfma -fno-strict-aliasing -fwrapv -Wno-unused-label)

# Fuentes del runtime.
# runtime/android/: APIs de Android falsas compartidas con el oráculo del teléfono (M3, tarea 4).
set(ANDROID_SRCS runtime/android/jni.cpp runtime/android/looper.cpp runtime/android/android.cpp runtime/android/vulkan.cpp
    runtime/android/opensl.cpp runtime/android/driver.cpp)
set(RT_SRCS runtime/loader.cpp runtime/shims.cpp runtime/threads.cpp runtime/format.cpp runtime/trace.cpp runtime/sync.cpp
    runtime/libc_host.cpp runtime/guest_watch.cpp ${ANDROID_SRCS})
if(WIN32)
  # Capa POSIX compartida por runtime y por las herramientas (bc7cache usa kill/fsync, etc.).
  add_library(wincompat STATIC runtime/win/win_posix.cpp)
endif()
if(TARGET port_config AND WIN32)
  target_link_libraries(port_config PRIVATE wincompat)
endif()
set(RT_INC runtime tools/common ${GEN_ROOT} ${GEN_ROOT}/m3)   # target.hpp; m3: java_target.inc
add_library(rt STATIC ${RT_SRCS})
target_include_directories(rt PUBLIC ${RT_INC})
find_package(Threads REQUIRED)
if(WIN32)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  target_link_libraries(rt PUBLIC wincompat)
endif()
target_link_libraries(rt PUBLIC Threads::Threads)
target_compile_options(rt PRIVATE -ffp-contract=off)

if(NOT WIN32)
  add_executable(test_sync tests/test_sync.cpp)   # la rama de Windows de sync.cpp, en Linux
  target_include_directories(test_sync PRIVATE ${RT_INC})
  target_link_libraries(test_sync PRIVATE Threads::Threads)
endif()

# add_guest_set(NOMBRE [DIRECTORIO]): por defecto ${GEN_DIR}/NOMBRE.
function(add_guest_set NAME)
  set(DIR ${GEN_DIR}/${NAME})
  if(ARGC GREATER 1)
    set(DIR ${ARGV1})
  endif()
  file(GLOB SRCS ${DIR}/*.cpp)
  if(NOT SRCS)
    message(STATUS "conjunto ${NAME}: sin código generado, se omite")
    return()
  endif()
  add_library(guest_${NAME} OBJECT ${SRCS})
  target_include_directories(guest_${NAME} PUBLIC runtime ${DIR})
  target_compile_options(guest_${NAME} PRIVATE ${GUEST_FLAGS})
  set(HAVE_${NAME} TRUE PARENT_SCOPE)
endfunction()

add_guest_set(lzma)
add_guest_set(opus)
add_guest_set(fuzz)

if(HAVE_lzma)
  add_executable(test_lzma tests/test_lzma.cpp)
  target_link_libraries(test_lzma PRIVATE guest_lzma rt)
endif()

if(HAVE_opus)
  add_executable(test_opus tests/test_opus.cpp)
  target_link_libraries(test_opus PRIVATE guest_opus rt ${OPUS_TARGET} ${MATH_LIBS})
endif()

# Coste de los modos de memoria (tarea 4): lzma/opus emitidos con --mem=plain|volatile|hybrid en
# generated/<versión>/recomp/{lzma,opus}_MODO (los conjuntos sin sufijo son el modo por defecto, relaxed).
foreach(MODE plain volatile hybrid)
  add_guest_set(lzma_${MODE})
  add_guest_set(opus_${MODE})
  if(HAVE_lzma_${MODE})
    add_executable(test_lzma_${MODE} tests/test_lzma.cpp)
    target_link_libraries(test_lzma_${MODE} PRIVATE guest_lzma_${MODE} rt)
  endif()
  if(HAVE_opus_${MODE})
    add_executable(test_opus_${MODE} tests/test_opus.cpp)
    target_link_libraries(test_opus_${MODE} PRIVATE guest_opus_${MODE} rt ${OPUS_TARGET} ${MATH_LIBS})
  endif()
endforeach()

if(HAVE_fuzz)
  add_executable(test_fuzz tests/test_fuzz.cpp)
  target_link_libraries(test_fuzz PRIVATE guest_fuzz rt)
  target_compile_options(test_fuzz PRIVATE -ffp-contract=off)
endif()

# Banco de concurrencia (tarea 4): liblitmus.so (tests/litmus/litmus.c, AArch64) recompilado en
# cada modo de memoria; un ejecutable por modo (cada conjunto trae su propia tabla de funciones).
# Los *_restrict son un experimento (docs/TECHNICAL.md): el mismo código con "rt::Ctx* __restrict c",
# lo que deja a clang guardar los registros del invitado en registros del anfitrión.
foreach(MODE plain volatile relaxed hybrid plain_restrict relaxed_restrict hybrid_restrict)
  if(NOT EXISTS ${GEN_COMUN}/litmus/recomp/litmus_${MODE})
    continue()
  endif()
  add_guest_set(litmus_${MODE} ${GEN_COMUN}/litmus/recomp/litmus_${MODE})
  if(HAVE_litmus_${MODE})
    add_executable(test_litmus_${MODE} tests/test_litmus.cpp)
    target_link_libraries(test_litmus_${MODE} PRIVATE guest_litmus_${MODE} rt)
  endif()
endforeach()

# ---------------------------------------------------------------- libbionic (M3, tarea 1)
# libm + rand/qsort/strto* de libc, de AOSP, recompilados con --ns=bionic (scripts/bionic.sh).
# Va dentro de libpb3.so y en los bancos test_{libm,libc}_bionic, que ejecutan las MISMAS sondas
# que el teléfono.
set(BIONIC_DIR ${GEN_COMUN}/bionic/recomp/bionic)
file(GLOB BIONIC_SRCS ${BIONIC_DIR}/*.cpp)
if(BIONIC_SRCS)
  add_library(guest_bionic OBJECT ${BIONIC_SRCS})
  target_include_directories(guest_bionic PUBLIC runtime ${BIONIC_DIR})
  target_compile_options(guest_bionic PRIVATE ${GUEST_FLAGS})
  add_library(probe_libm_redirect OBJECT tools/libm/libm_probe.c)
  target_compile_options(probe_libm_redirect PRIVATE "SHELL:-include ${CMAKE_SOURCE_DIR}/tools/libc/probe_redirect.h" -O2 -fno-builtin -ffp-contract=off)
  add_library(probe_libc_external OBJECT tools/libc/libc_probe.c)
  target_compile_options(probe_libc_external PRIVATE -DPROBE_EXTERNAL -O2 -fno-builtin)
  add_executable(test_libm_bionic tests/test_bionic.cpp $<TARGET_OBJECTS:probe_libm_redirect>)
  add_executable(test_libc_bionic tests/test_bionic.cpp $<TARGET_OBJECTS:probe_libc_external>)
  foreach(T test_libm_bionic test_libc_bionic)
    target_link_libraries(${T} PRIVATE guest_bionic rt ${MATH_LIBS})
  endforeach()
endif()

# ---------------------------------------------------------------- ASTC -> BC7 (M6)
# Código de terceros (scripts/terceros.sh y, el de Mesa, tools/bc7/mesa), todo Apache-2.0 o MIT: ver THIRD_PARTY.md.
set(TERCEROS ${CMAKE_SOURCE_DIR}/third_party CACHE PATH "fuentes de terceros")
if(EXISTS ${TERCEROS}/bc7/basis_universal AND EXISTS ${TERCEROS}/astc-encoder/Source)
  file(GLOB ASTCENC_SRCS ${TERCEROS}/astc-encoder/Source/astcenc_*.cpp)
  list(FILTER ASTCENC_SRCS EXCLUDE REGEX "astcenccli|astcenc_fuzz")
  add_library(bc7conv STATIC tools/bc7/bc7conv.cpp tools/bc7/bc7cache.cpp tools/bc7/bc7gpu.cpp tools/bc7/mesa/texcompress_astc_luts.cpp ${TERCEROS}/bc7/basis_universal/transcoder/basisu_transcoder.cpp ${ASTCENC_SRCS})
  target_include_directories(bc7conv PUBLIC tools/bc7 ${TERCEROS}/bc7/basis_universal PRIVATE ${TERCEROS}/astc-encoder/Source tools/bc7/mesa)
  set(SIMD -O3 -g0 -march=x86-64-v3 -fno-strict-aliasing)
  set_source_files_properties(${ASTCENC_SRCS} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off;-w" COMPILE_DEFINITIONS
    "ASTCENC_SSE=41;ASTCENC_AVX=2;ASTCENC_POPCNT=1;ASTCENC_F16C=1;ASTCENC_X86_GATHERS=1;ASTCENC_NEON=0;ASTCENC_SVE=0")
  set_source_files_properties(${TERCEROS}/bc7/basis_universal/transcoder/basisu_transcoder.cpp PROPERTIES COMPILE_OPTIONS "-w")
  target_compile_options(bc7conv PRIVATE ${SIMD})
  target_link_libraries(bc7conv PUBLIC ${ZSTD_TARGET} Threads::Threads)
  if(WIN32)
    target_link_libraries(bc7conv PUBLIC wincompat)
  endif()
  add_executable(test_bc7 tests/test_bc7.cpp)
  target_link_libraries(test_bc7 PRIVATE bc7conv)
  target_link_options(test_bc7 PRIVATE -fuse-ld=lld)
  if(HAVE_lzma AND NOT WIN32)
    find_package(Vulkan)
    if(Vulkan_FOUND)
      add_executable(gpu_bench tools/bc7/gpu_bench.cpp tools/bc7/amct.cpp)
      target_link_libraries(gpu_bench PRIVATE bc7conv guest_lzma rt Vulkan::Vulkan)
      target_link_options(gpu_bench PRIVATE -fuse-ld=lld)
    endif()
  endif()
  # Banco de codificadores (tarea 1). Con ispc, bc7e.ispc e ispc_texcomp; sin él, la versión en C++ de bc7e.
  if(HAVE_lzma AND EXISTS ${TERCEROS}/bc7/bc7enc_rdo)
    add_executable(bench_bc7 EXCLUDE_FROM_ALL tools/bc7/bench_bc7.cpp tools/bc7/amct.cpp ${TERCEROS}/bc7/basis_universal/encoder/basisu_bc7e_scalar.cpp
      ${TERCEROS}/bc7/bc7enc_rdo/bc7decomp.cpp)
    target_include_directories(bench_bc7 PRIVATE ${TERCEROS}/bc7/bc7enc_rdo)
    target_compile_options(bench_bc7 PRIVATE ${SIMD} -w)
    target_link_libraries(bench_bc7 PRIVATE bc7conv guest_lzma rt ${PNG_TARGET})
    target_link_options(bench_bc7 PRIVATE -fuse-ld=lld)
    find_program(ISPC ispc)
    if(ISPC)
      set(TC ${TERCEROS}/bc7/ISPCTextureCompressor/ispc_texcomp)
      foreach(K bc7e kernel)
        set(KSRC ${TERCEROS}/bc7/bc7enc_rdo/bc7e.ispc)
        if(K STREQUAL kernel)
          set(KSRC ${TC}/kernel.ispc)
        endif()
        add_custom_command(OUTPUT ${K}_ispc.o ${K}_ispc.h DEPENDS ${KSRC}
          COMMAND ${ISPC} -O2 ${KSRC} -o ${K}_ispc.o -h ${K}_ispc.h --target=avx2-i32x8 --opt=fast-math --opt=disable-assertions --pic)
        target_sources(bench_bc7 PRIVATE ${CMAKE_BINARY_DIR}/${K}_ispc.o ${CMAKE_BINARY_DIR}/${K}_ispc.h)
      endforeach()
      target_sources(bench_bc7 PRIVATE ${TC}/ispc_texcomp.cpp)
      target_include_directories(bench_bc7 PRIVATE ${TC} ${CMAKE_BINARY_DIR})
      target_compile_definitions(bench_bc7 PRIVATE PB3_ISPC)
    endif()
  endif()
endif()

# ---------------------------------------------------------------- build completo (tarea 5)
# Todo libpayback3.so recompilado (generated/<versión>/recomp/all, emitido con "emit all ALL --hot=...")
# + el runtime, en una biblioteca compartida del anfitrión: libpb3.so, enlazada con lld.
#   funcs_*.cpp -> -O1 (compila rápido y con poca RAM)   hot_*.cpp -> -O2 (funciones calientes)
# Sin -g: con 1,2 M de instrucciones la información de depuración multiplica tiempo y RAM.
# FULL_SET: qué emisión del .so completo se compila (M3 tarea 6: "all", "all_count" con recomp
# --count, "all_restrict" con --restrict), cada una en su propio directorio de build.
set(FULL_SET all CACHE STRING "conjunto completo en generated/<versión>/recomp/")
set(FULL_DIR ${GEN_DIR}/${FULL_SET})
# Sin él (scripts/build.sh) libpb3.so lleva las tablas vacías de juego_vacio.cpp: basta para enlazar pb3_m4 y pb3_cache, y
# el lanzador hace la de verdad con el APK del usuario.
set(FULL_TABLE ${GEN_ROOT}/juego_vacio.cpp)
if(EXISTS ${FULL_DIR}/table.cpp)
  set(FULL_TABLE ${FULL_DIR}/table.cpp)
  file(GLOB FULL_COLD ${FULL_DIR}/funcs_*.cpp)
  file(GLOB FULL_HOT ${FULL_DIR}/hot_*.cpp)
endif()
if(EXISTS ${FULL_TABLE})
  # El runtime va en su propia biblioteca OBJECT: así cambiar sus fuentes o includes no cambia la
  # línea de compilación de las ~180 unidades del juego (que tardan ~1 h en recompilarse).
  add_library(rt_pb3 OBJECT ${RT_SRCS})
  target_include_directories(rt_pb3 PUBLIC ${RT_INC})
  target_compile_options(rt_pb3 PRIVATE -ffp-contract=off -g0)
  set_target_properties(rt_pb3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
  if(WIN32)
    # OBJECT y no STATIC: en COFF, un simbolo debil indefinido (bionic::rt::g_fn_count) de
    # loader.cpp.obj puede quedarse a 0 aunque table.cpp.obj este en el mismo archivo.
    # Los objetos de rt_pb3 y guest_bionic se propagan a los ejecutables con target_link_libraries
    # (un $<TARGET_OBJECTS:...> dentro de una OBJECT library no llega a sus consumidores).
    add_library(pb3 OBJECT ${FULL_COLD} ${FULL_HOT} ${FULL_TABLE})
    target_link_libraries(pb3 PUBLIC rt_pb3)
    # Un OBJECT library no propaga los objetos anidados a sus consumidores; INTERFACE_SOURCES si.
    target_sources(pb3 INTERFACE $<TARGET_OBJECTS:rt_pb3>)
  else()
    add_library(pb3 SHARED ${FULL_COLD} ${FULL_HOT} ${FULL_TABLE} $<TARGET_OBJECTS:rt_pb3>)
  endif()
  if(TARGET guest_bionic)
    if(WIN32)
      target_link_libraries(pb3 PUBLIC guest_bionic)
      target_sources(pb3 INTERFACE $<TARGET_OBJECTS:guest_bionic>)
    else()
      target_sources(pb3 PRIVATE $<TARGET_OBJECTS:guest_bionic>)
    endif()
  endif()
  target_include_directories(pb3 PUBLIC ${RT_INC} ${FULL_DIR})
  target_compile_options(pb3 PRIVATE -ffp-contract=off -g0)
  set(GUEST_COMMON -mfma -fno-strict-aliasing -fwrapv -Wno-unused-label)
  set_source_files_properties(${FULL_COLD} ${FULL_TABLE} PROPERTIES COMPILE_OPTIONS "-O1;${GUEST_COMMON}")
  set_source_files_properties(${FULL_HOT} PROPERTIES COMPILE_OPTIONS "-O2;${GUEST_COMMON}")
  if(NOT WIN32)
    target_link_options(pb3 PRIVATE -fuse-ld=lld)
  endif()
  target_link_libraries(pb3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  if(WIN32)
    target_link_libraries(pb3 PUBLIC wincompat)
  endif()
  add_executable(test_lzma_full tests/test_lzma.cpp)
  target_link_libraries(test_lzma_full PRIVATE pb3)
  add_executable(test_opus_full tests/test_opus.cpp)
  target_link_libraries(test_opus_full PRIVATE pb3 ${OPUS_TARGET} ${MATH_LIBS})
  # Tareas 7-8: constructores y JNI_OnLoad contra el oráculo.
  add_executable(test_init tests/test_init.cpp)
  target_link_libraries(test_init PRIVATE pb3)
  # M3 tarea 4: de la carga a vkCreateInstance.
  add_executable(pb3_m3 tools/run/pb3_m3.cpp)
  target_link_libraries(pb3_m3 PRIVATE pb3)
  # M4: Vulkan real con una ventana SDL3 (tools/run/pb3_m4.cpp); M5: audio, entrada y configuración.
  set(FULL_EXES test_lzma_full test_opus_full test_init pb3_m3)
  if(NOT WIN32)
    add_executable(test_cola tests/test_cola.cpp)   # la rama de Windows de vulkan.cpp, en Linux
    target_link_libraries(test_cola PRIVATE pb3)
    list(APPEND FULL_EXES test_cola)
  endif()
  if(SDL3_FOUND AND PNG_FOUND AND TARGET bc7conv)
  if(WIN32)
    set(RADIO_LINK ${RADIO_TARGETS})
  else()
    pkg_check_modules(RADIO REQUIRED IMPORTED_TARGET vorbisfile opusfile taglib)
    set(RADIO_LINK PkgConfig::RADIO)
  endif()
  add_library(user_radio STATIC tools/run/radio/decoder.cpp tools/run/radio/library.cpp tools/run/radio/player.cpp)
  target_include_directories(user_radio SYSTEM PRIVATE ${TERCEROS}/dr_libs)
  target_link_libraries(user_radio PRIVATE Threads::Threads ${SDL3_TARGET} ${RADIO_LINK})
  target_link_libraries(pb3_config PRIVATE user_radio)
  target_compile_definitions(pb3_config PRIVATE PB3_CONFIG_RADIO)
  add_executable(pb3_m4 tools/run/pb3_m4.cpp tools/run/input.cpp tools/run/audio.cpp tools/run/photo.cpp)
  target_link_libraries(pb3_m4 PRIVATE pb3 bc7conv user_radio port_config ${SDL3_TARGET} ${PNG_TARGET})
    list(APPEND FULL_EXES pb3_m4)
    # M8: pb3_cache va en el paquete, así que enlaza con libpb3.so (la del usuario) y no con guest_lzma: no lleva código del juego.
    add_executable(pb3_cache tools/bc7/pb3_cache.cpp tools/bc7/amct.cpp)
    target_link_libraries(pb3_cache PRIVATE bc7conv pb3)
    list(APPEND FULL_EXES pb3_cache)
    add_executable(test_f7 tests/test_f7.cpp)
    target_include_directories(test_f7 PRIVATE tools/run ${GEN_ROOT})
    add_executable(test_config tests/test_config.cpp)
    target_include_directories(test_config PRIVATE tools/run)
    target_link_libraries(test_config PRIVATE port_config)
    add_executable(test_photo tests/test_photo.cpp tools/run/photo.cpp)
    target_include_directories(test_photo PRIVATE tools/run)
    target_link_libraries(test_photo PRIVATE pb3 ${SDL3_TARGET} ${PNG_TARGET})
    list(APPEND FULL_EXES test_config test_photo test_f7)
  endif()
  foreach(T ${FULL_EXES})
    target_link_options(${T} PRIVATE -fuse-ld=lld)
  endforeach()
  # Los que van en el paquete (M8) buscan libpb3.so junto a ellos y no en esta carpeta; instalados, la da LD_LIBRARY_PATH.
  if(TARGET pb3_m4 AND NOT WIN32)
    set_target_properties(pb3_m4 pb3_cache PROPERTIES BUILD_RPATH "$ORIGIN")
  endif()
endif()

# ---------------------------------------------------------------- herramientas de M2
# Tarea 9a: prueba de la emulación ASTC de RADV (sin shaders; ver tools/astc/).
if(NOT WIN32)
  find_package(Vulkan)
  if(Vulkan_FOUND)
    add_executable(vk_astc_test tools/astc/vk_astc_test.cpp)
    target_link_libraries(vk_astc_test PRIVATE Vulkan::Vulkan)
  endif()
endif()
# Tarea 9b: sonda de libm (la versión del teléfono se compila con el NDK, ver reproduce.sh).
add_executable(libm_probe tools/libm/libm_probe.c)
target_compile_options(libm_probe PRIVATE -O2 -fno-builtin -ffp-contract=off)
target_link_libraries(libm_probe PRIVATE ${MATH_LIBS})

# Manifiesto (UTF-8 en main() y getenv(), rutas largas) e icono de los programas de Windows.
if(WIN32)
  enable_language(RC)
  add_library(recursos OBJECT runtime/win/pb3.rc)
  if(PB3_ICONO)
    get_filename_component(CARPETA_ICONO "${PB3_ICONO}" DIRECTORY)
    target_compile_definitions(recursos PRIVATE PB3_ICONO)
    target_include_directories(recursos PRIVATE "${CARPETA_ICONO}")
  endif()
  foreach(T recomp pb3_config pb3_m3 pb3_m4 pb3_cache test_config test_photo test_f7 test_bc7)
    if(TARGET ${T})
      target_sources(${T} PRIVATE $<TARGET_OBJECTS:recursos>)
    endif()
  endforeach()
endif()
