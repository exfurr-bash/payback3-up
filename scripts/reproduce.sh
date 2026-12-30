#!/usr/bin/env bash
# reproduce.sh — rehace el port de una versión del juego desde cero: datos derivados del .so, recompilación, compilación y
# todas las pruebas (la escalera de validación de docs/MIGRACION.md). La evidencia va a $ANALYSIS/evidencia/ui/<versión>/m2 ... m7.
#
#   TARGET=3.0.6 scripts/reproduce.sh     # todo (el build completo del .so tarda ~7 min con -j3)
#   scripts/reproduce.sh --sin-movil      # se salta los pasos del teléfono aunque esté conectado
#   scripts/reproduce.sh --basico         # hasta la primera misión validada, guardar y cargar: sin bancos, medidas ni caché BC7
#
# Solo se mantiene la versión más reciente con target (TARGET en scripts/env.sh). Las anteriores quedan en targets/ como base de migrar.sh.
#
# Requisitos: los del README y además (capstone-devel, clang, lld, cmake, ninja,
# opus-devel, python3-unicorn, llvm, vulkan-loader-devel, Ghidra 12.1.4 + JDK 21, Android NDK r30
# en GHIDRA_HOME y NDK, astcenc compilado en $TERCEROS/astc-encoder, de scripts/terceros.sh --todo). ccache se usa si está instalado.
# M4 además: SDL3-devel, vulkan-validation-layers, perf. Los pasos 19-22 EJECUTAN el juego recompilado
# en una ventana (hace falta sesión gráfica), siempre con scripts/m4_run.sh: LOG de memoria y límite de GPU.
# M6 además: ispc (solo el banco de codificadores), ffmpeg, ImageMagick, libpng-devel y las fuentes de scripts/terceros.sh --todo (eso sí usa la red, una vez).
# M8 además: rpm-build y cpio (el RPM, sin instalarlo), y las fuentes de AOSP de scripts/terceros.sh (libbionic se compila de ellas).
# La red no se usa. En el teléfono solo se tocan /data/local/tmp/pb3m2/, pb3m3/ y pb3m4/, que se borran.
set -euo pipefail
cd "$(dirname "$0")/.."
MOVIL=1 BASICO=0
for a in "$@"; do case $a in
  --sin-movil) MOVIL=0;; --basico) BASICO=1;;
  *) echo "opción desconocida: $a"; exit 2;; esac; done
completo() { [ $BASICO = 0 ]; }
source scripts/env.sh
mkdir -p "$GEN" "$BUILD" "$BUILD/tmp"
EVR="ui/$TARGET" EVT="$ANALYSIS/evidencia/ui/$TARGET"
EV="$EVT/m2"
EV3="$EVT/m3"
mkdir -p "$EV" "$EV3"
# M3 0-pre: el .so tiene que ser la versión del target (sha256), o nada de lo de abajo vale.
python3 -I tools/py/target.py check "$GAME_SO" "targets/$TARGET.toml"
step() { printf '\n==== %s\n' "$*"; }
: "${NDK:?pon en NDK la carpeta del Android NDK r30}"
NDKBIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
PHONE_DIR=/data/local/tmp/pb3m2
PHONE=0
if [ $MOVIL = 1 ] && [ -n "$PHONE_SERIAL" ] && adb -s "$PHONE_SERIAL" get-state >/dev/null 2>&1; then PHONE=1; fi
export ANDROID_SERIAL="$PHONE_SERIAL"

step "0. herramientas (CMake + Ninja)"
cmake -S . -B "$BUILD" -G Ninja -DTARGET="$TARGET" -DTERCEROS="$TERCEROS" -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang >/dev/null
ninja -C "$BUILD" -j3 relocdump recomp

step "0a. relocaciones (dumper propio) y comparación RELR con llvm-readelf"
"$BUILD/relocdump" "$GAME_SO" > "$GEN/relocs.tsv"
awk -F'\t' '$1=="relr"{print $2}' "$GEN/relocs.tsv" | sort > "$BUILD/tmp/relr_mine.txt"
llvm-readelf -r "$GAME_SO" 2>/dev/null | awk '/^Relocation section/{f=/relr/} f{a=""; for(i=1;i<=NF;i++) if($i ~ /^[0-9a-f]{16}$/) a=$i; if(a!="") print a}' \
  | sed 's/^0*/0x/' | sort > "$BUILD/tmp/relr_llvm.txt"
cmp -s "$BUILD/tmp/relr_mine.txt" "$BUILD/tmp/relr_llvm.txt" && echo "RELR: idéntico a llvm-readelf ($(wc -l < "$BUILD/tmp/relr_mine.txt") entradas)" \
  || echo "AVISO: RELR difiere de llvm-readelf"

step "1. exportar funciones desde Ghidra"
scripts/ghidra.sh "$GEN/functions.json"

step "2. reconciliación de entradas"
python3 -I tools/py/reconcile.py "$GAME_SO" "$GEN/functions.json" "$GEN/relocs.tsv" "$GEN/entries.json"
python3 -I tools/py/export_tsv.py "$GEN" "$GAME_SO"

step "2b. (M3 0-pre, M7) todo lo que depende de la versión: targets/$TARGET.toml, sin usar la caché -> $GEN/target.*"
python3 -I tools/py/target.py resolve "$GAME_SO" "targets/$TARGET.toml" "$GEN" "$GEN/target.tsv" --assets="$ASSETS" --sin-cache | tee "$EV3/0pre_target.txt"
python3 -I tools/py/target.py unicidad "$GAME_SO" "$GEN" | tee -a "$EV3/0pre_target.txt"
python3 -I tests/test_target.py "$GAME_SO" "$GEN" "$ASSETS" "targets/$TARGET.toml" | tee -a "$EV3/0pre_target.txt"
LZMA_ALONE=$(python3 -I tools/py/target.py addr "$GEN/target.tsv" lzma_alone)
# (M3 2) firmas C de los imports, de las cabeceras del NDK: la traza y el oráculo las necesitan.
mkdir -p "$GEN/m3" && python3 -I tools/py/sigs.py "$NDK" "$GAME_SO" runtime/sigs.inc | tail -1
step "3. (M2 0b/0c) cobertura de todo el .so y cierres de las pruebas (modo de memoria por defecto: relaxed)"
"$BUILD/recomp" "$GAME_SO" "$GEN" coverage
"$BUILD/recomp" "$GAME_SO" "$GEN" emit lzma "$LZMA_ALONE"
"$BUILD/recomp" "$GAME_SO" "$GEN" emit opus opus_decoder_get_size opus_decoder_init opus_decode
completo && for m in plain volatile hybrid; do   # tarea 4: coste de cada modo
  "$BUILD/recomp" --mem=$m "$GAME_SO" "$GEN" emit lzma_$m "$LZMA_ALONE" | tail -1
  "$BUILD/recomp" --mem=$m "$GAME_SO" "$GEN" emit opus_$m opus_decoder_get_size opus_decoder_init opus_decode | tail -1
done

step "4. (M2 1-3) fuzz a 3 bandas: casos insn/mem/seq, Unicorn y recompilado"
sort -u -t$'\t' -k2,2 "$GEN/recomp/lzma/insns.tsv" "$GEN/recomp/opus/insns.tsv" "$GEN/insn_shapes.tsv" > "$GEN/insn_list.tsv"
python3 -I tools/py/fuzz.py cases "$GAME_SO" "$GEN"
python3 -I tools/py/fuzz.py vectors "$GAME_SO" "$GEN" 6 6 8
"$BUILD/recomp" "$GAME_SO" "$GEN" fuzz fuzz "$GEN/fuzz/cases.tsv"
cmake -S . -B "$BUILD" >/dev/null
ninja -C "$BUILD" -j3 test_fuzz
"$BUILD/test_fuzz" "$GEN/fuzz/vectors.bin" "$BUILD/fuzz_recomp.bin" | tail -1
BANDS="$BUILD/fuzz_recomp.bin"
if [ $PHONE = 1 ]; then
  step "4b. fuzz en el Galaxy A15 (A55 = cpu0, A76 = cpu7), binario estático del NDK"
  python3 -I tools/py/fuzz.py asm "$GEN"
  mkdir -p "$BUILD/phone"
  "$NDKBIN/aarch64-linux-android28-clang" -static -O2 -march=armv8.2-a+lse -o "$BUILD/phone/pb3fuzz" \
    tools/fuzz/phone_main.c tools/fuzz/phone_run.S "$GEN/fuzz/stubs.S"
  adb shell mkdir -p "$PHONE_DIR"
  adb push "$BUILD/phone/pb3fuzz" "$GEN/fuzz/vectors.bin" "$PHONE_DIR/" >/dev/null
  adb shell "cd $PHONE_DIR && chmod 755 pb3fuzz && taskset 01 ./pb3fuzz vectors.bin out_a55.bin && taskset 80 ./pb3fuzz vectors.bin out_a76.bin"
  adb pull "$PHONE_DIR/out_a55.bin" "$PHONE_DIR/out_a76.bin" "$BUILD/phone/" >/dev/null
  BANDS="$BANDS $BUILD/phone/out_a55.bin $BUILD/phone/out_a76.bin"
else
  echo "teléfono no conectado (o --sin-movil): solo recompilado vs Unicorn"
fi
# Devuelve 1 si hay diferencias: con teléfono siempre hay 22 (celular != Unicorn),
# que se informan sin parar el script.
python3 -I tools/py/fuzz.py compare "$GEN" "$GEN/fuzz/vectors.bin" $BANDS > "$BUILD/fuzz_compare.md" || true
cp "$BUILD/fuzz_compare.md" "$EV/1-3_fuzz_3bandas.md"
"$BUILD/test_fuzz" "$GEN/fuzz/vectors.bin" "$BUILD/fuzz_recomp.bin" | tail -1 >> "$EV/1-3_fuzz_3bandas.md"
tail -3 "$BUILD/fuzz_compare.md"

step "5. LZMA y Opus (modo por defecto) contra referencia y Unicorn"
ninja -C "$BUILD" -j3 test_lzma test_opus
rm -rf "$BUILD/lzma_out"
"$BUILD/test_lzma" "$GAME_SO" "$ASSETS" "$DECOMP" "$BUILD/lzma_out" | tail -1 || true
python3 -I tests/lzma_oracle.py "$GAME_SO" "$ASSETS" "$BUILD/lzma_out" | tail -1
"$BUILD/test_opus" "$GAME_SO" "$BUILD/opus_relaxed" | tail -3
python3 -I tests/opus_oracle.py "$GAME_SO" "$BUILD/opus_relaxed" | tail -1

if completo; then
step "6. (M2 4, 6) coste de los modos de memoria (3 pasadas por modo) y banco de litmus/runtime"
ninja -C "$BUILD" -j3 test_lzma_plain test_lzma_volatile test_lzma_hybrid test_opus_plain test_opus_volatile test_opus_hybrid
for m in plain volatile relaxed hybrid; do
  s=_$m; [ $m = relaxed ] && s=
  for r in 1 2 3; do
    "$BUILD/test_lzma$s" "$GAME_SO" "$ASSETS" "$DECOMP" | tail -1 | sed "s/^/lzma $m: /"
    "$BUILD/test_opus$s" "$GAME_SO" "$BUILD/opus_$m" | grep "opus_decode rec" | sed "s/^/opus $m: /"
  done
  echo "$m: $(python3 -I tests/opus_oracle.py "$GAME_SO" "$BUILD/opus_$m" | tail -1)"
done | tee "$EV/4_coste_modos.txt"
scripts/litmus.sh 5 3 | tee "$EV/4_6_litmus.txt" | grep -E "^==|resumen"
fi

step "7. (M2 5) build completo del .so: -O1, hot -O2, -g0, lld, -j3"
# (M3 6) target_hot.txt: las [[hot.fn]] de targets/$TARGET.toml (funciones ejecutadas en el arranque,
# LZMA y Opus, medidas con un build de recomp --count, paso 19), resueltas por nombre en el paso 2b.
"$BUILD/recomp" --hooks="$GEN/hooks.tsv" --hot="$GEN/target_hot.txt" "$GAME_SO" "$GEN" emit all ALL | tail -2
cmake -S . -B "$BUILD" >/dev/null
zramctl || true
/usr/bin/time -v ninja -C "$BUILD" -j3 pb3 test_lzma_full test_opus_full test_init > "$BUILD/full_build.log" 2>&1
rm -rf "$BUILD/lzma_full_out"
{ grep -E "Elapsed|Maximum resident|User time|Exit status" "$BUILD/full_build.log"; ls -l "$BUILD/libpb3.so"; llvm-size "$BUILD/libpb3.so"
  "$BUILD/test_lzma_full" "$GAME_SO" "$ASSETS" "$DECOMP" "$BUILD/lzma_full_out" | tail -1
  python3 -I tests/lzma_oracle.py "$GAME_SO" "$ASSETS" "$BUILD/lzma_full_out" | tail -1
  "$BUILD/test_opus_full" "$GAME_SO" "$BUILD/opus_full" | grep "opus_decode rec"
  python3 -I tests/opus_oracle.py "$GAME_SO" "$BUILD/opus_full" | tail -1; } 2>&1 | tee "$EV/5_build_completo.txt"

step "7m. (M8 1) metadatos del paquete: sin Ghidra, el mismo C++ (diff vacío); y no llevan 12 bytes seguidos del .so"
EV8="$ANALYSIS/evidencia/m8"; mkdir -p "$EV8/1"
scripts/meta_prueba.sh "$EV8/1/diff_vacio.txt"
python3 -I tools/py/meta.py auditar 12 "$GAME_SO" "targets/$TARGET.meta" | tee "$EV8/1/auditoria_meta.txt"

step "8. (M2 7) DT_INIT_ARRAY recompilado vs Unicorn, misma base; segmento RW completo"
{ python3 -I tools/py/init_compare.py oracle "$GAME_SO" "$BUILD/init_oracle.bin"
  "$BUILD/test_init" "$GAME_SO" "$BUILD/init_recomp.bin"
  python3 -I tools/py/init_compare.py compare "$GAME_SO" "$BUILD/init_oracle.bin" "$BUILD/init_recomp.bin"; } | tee "$EV/7_init_array.txt" | tail -2

step "9. (M2 8) JNI_OnLoad con JavaVM/JNIEnv falsos: llamadas, nativos y memoria"
{ python3 -I tools/py/jni_oracle.py "$GAME_SO" "$BUILD/jni_oracle.bin" "$BUILD/jni_oracle.txt"
  "$BUILD/test_init" "$GAME_SO" "$BUILD/jni_recomp.bin" "$BUILD/jni_recomp.txt" | tail -1
  diff <(sed -n '1,/## nativos/p' "$BUILD/jni_oracle.txt") <(sed -n '1,/## nativos/p' "$BUILD/jni_recomp.txt") && echo "registro JNI IDÉNTICO"
  python3 -I tools/py/init_compare.py compare "$GAME_SO" "$BUILD/jni_oracle.bin" "$BUILD/jni_recomp.bin"
  cat "$BUILD/jni_recomp.txt"; } > "$EV/8_jni_onload.txt" 2>&1
grep -E "IDÉNTICO|resumen" "$EV/8_jni_onload.txt"

if completo; then
step "10. (M2 9a) ASTC en RADV: vk_require_astc + prueba Vulkan frente a astcenc"
{ vulkaninfo 2>/dev/null | grep -i "deviceName\|textureCompressionASTC_LDR"
  vk_require_astc=true vulkaninfo 2>&1 | grep -i "deviceName\|textureCompressionASTC_LDR\|overridden"; } | tee "$EV/9a_astc_vulkaninfo.txt"
AE="$TERCEROS/astc-encoder/build/Source/astcenc-avx2"
if [ -x "$AE" ]; then
  ninja -C "$BUILD" -j3 vk_astc_test
  D="$BUILD/astc"; mkdir -p "$D"
  python3 -I tools/astc/astc_compare.py gen "$D/test.tga"
  for b in 4x4 8x8; do
    "$AE" -cl "$D/test.tga" "$D/test_$b.astc" $b -medium -silent
    "$AE" -dl "$D/test_$b.astc" "$D/ref_$b.ktx" -silent
    vk_require_astc=true "$BUILD/vk_astc_test" "$D/test_$b.astc" "$D/gpu_$b.rgba" 2>&1 | grep -v ATTENTION
    python3 -I tools/astc/astc_compare.py cmp "$D/ref_$b.ktx" "$D/gpu_$b.rgba" || true
  done | tee "$EV/9a_astc_vulkan.txt"
else
  echo "astcenc no compilado en $TERCEROS/astc-encoder: se omite la prueba Vulkan"
fi

step "11. (M2 9b) libm: imports, sitios de llamada, procedural; bionic (teléfono) vs glibc"
python3 -I tools/py/libm_usage.py "$GAME_SO" "$GEN/functions.json" > "$EV/9b_libm_imports.md"
sed -n 3p "$EV/9b_libm_imports.md"
if [ $PHONE = 1 ]; then
  ninja -C "$BUILD" -j3 libm_probe
  rm -rf "$BUILD/libm_pc" "$BUILD/libm_phone" && mkdir -p "$BUILD/libm_pc"
  "$BUILD/libm_probe" "$BUILD/libm_pc"
  "$NDKBIN/aarch64-linux-android28-clang" -O2 -fno-builtin -ffp-contract=off -o "$BUILD/phone/libm_probe" tools/libm/libm_probe.c -lm
  adb push "$BUILD/phone/libm_probe" "$PHONE_DIR/" >/dev/null
  adb shell "cd $PHONE_DIR && chmod 755 libm_probe && mkdir -p libm_out && taskset 80 ./libm_probe libm_out"
  adb pull "$PHONE_DIR/libm_out" "$BUILD/libm_phone" >/dev/null
  python3 -I tools/libm/libm_compare.py "$BUILD/libm_phone" "$BUILD/libm_pc" | tee "$EV/9b_libm_bionic_vs_glibc.md" | tail -1
  step "limpieza del teléfono (M2)"
  adb shell rm -rf "$PHONE_DIR"
fi
fi

# ============================================================================================ M3
PHONE_DIR3=/data/local/tmp/pb3m3
M3="$BUILD/m3"; mkdir -p "$M3"
if completo; then
step "12. (M3 0) auditoría de libc: imports con comportamiento, sitios, procedural; bionic vs glibc"
python3 -I tools/py/libc_usage.py "$GAME_SO" "$GEN/functions.json" > "$EV3/0_libc_imports.md"
rm -rf "$M3/libc_pc" "$M3/libc_phone" && mkdir -p "$M3/libc_pc" "$M3/phone"
clang -O2 -fno-builtin tools/libc/libc_probe.c -o "$M3/libc_probe" && "$M3/libc_probe" "$M3/libc_pc"
if [ $PHONE = 1 ]; then
  "$NDKBIN/aarch64-linux-android28-clang" -O2 -fno-builtin tools/libc/libc_probe.c -o "$M3/phone/libc_probe"
  adb shell mkdir -p "$PHONE_DIR3" && adb push "$M3/phone/libc_probe" "$PHONE_DIR3/" >/dev/null
  adb shell "cd $PHONE_DIR3 && rm -rf libc_out && mkdir libc_out && ./libc_probe libc_out"
  adb pull "$PHONE_DIR3/libc_out" "$M3/libc_phone" >/dev/null
  python3 -I tools/libc/libc_compare.py "$M3/libc_phone" "$M3/libc_pc" bionic glibc > "$EV3/0_libc_bionic_vs_glibc.md" || true
  head -12 "$EV3/0_libc_bionic_vs_glibc.md"
fi
fi

step "13. (M3 1) libbionic (libm.a + rand/qsort/strto* de libc.a) por el pipeline; sondas vs teléfono"
scripts/bionic.sh
cmake -S . -B "$BUILD" >/dev/null
ninja -C "$BUILD" -j3 test_libm_bionic test_libc_bionic
rm -rf "$M3/libm_bionic" "$M3/libc_bionic"; mkdir -p "$M3/libm_bionic" "$M3/libc_bionic"
"$BUILD/test_libm_bionic" "$M3/libm_bionic"
"$BUILD/test_libc_bionic" "$M3/libc_bionic"
if [ $PHONE = 1 ]; then   # libm_phone es la del paso 11 (libm.so del teléfono)
  { echo "# Tarea 1: libbionic recompilada (PC) frente al teléfono"; echo
    echo "## libm: libm_probe, teléfono vs test_libm_bionic"
    python3 -I tools/libm/libm_compare.py "$BUILD/libm_phone" "$M3/libm_bionic"; echo
    echo "## libc: libc_probe, teléfono vs test_libc_bionic"
    python3 -I tools/libc/libc_compare.py "$M3/libc_phone" "$M3/libc_bionic" bionic recompilada; } > "$EV3/1_libbionic_validacion.md" || true
  grep -E "^resumen|distintas" "$EV3/1_libbionic_validacion.md" | tail -3
fi

step "13m. (M8 2) libbionic desde el código de AOSP (no del NDK): sondas iguales al teléfono (libm) y a la libc del NDK"
# Referencias guardadas en build-comun/referencia: libm_telefono (salidas de libm_probe en el Galaxy A15, M3) y libc_ndk (las de
# libc_probe con la libbionic del NDK, que M3 dejó iguales al teléfono).
REF="$BUILDC/referencia"; mkdir -p "$EV8/2"
if [ -d "$REF/libm_telefono" ] && [ -d "$REF/libc_ndk" ]; then
{ echo "# M8 2: libbionic desde el código de AOSP (recompilada) frente al teléfono"; echo
  echo "## libm: teléfono vs test_libm_bionic"
  python3 -I tools/libm/libm_compare.py "$REF/libm_telefono" "$M3/libm_bionic"; echo
  echo "## libc: libbionic del NDK (M3, igual al teléfono) vs test_libc_bionic"
  python3 -I tools/libc/libc_compare.py "$REF/libc_ndk" "$M3/libc_bionic" "bionic del NDK" "bionic de AOSP"; } > "$EV8/2/sondas_aosp.md"
grep -E "^resumen" "$EV8/2/sondas_aosp.md"
else echo "sin $REF/{libm_telefono,libc_ndk} (salen de un teléfono): se omite la comparación de libbionic"; fi

if completo; then
step "14. (M3 3) mutex/cond/rwlock sobre la memoria del invitado: litmus nuevos; init/JNI enmascarados"
scripts/litmus.sh 5 1 | tee "$EV3/3_litmus.txt" | grep -E "^==|resumen"
{ echo "## DT_INIT_ARRAY"; sed -n '/^| sección/,$p' "$EV/7_init_array.txt"
  echo; echo "## JNI_OnLoad"; grep IDÉNTICO "$EV/8_jni_onload.txt"
  sed -n '/^| sección/,/^resumen/p' "$EV/8_jni_onload.txt"; } > "$EV3/3_init_jni_enmascarado.md"
grep -E "resumen|IDÉNTICO" "$EV3/3_init_jni_enmascarado.md"
fi

step "15. (M3 4) PC: de GameActivity_onCreate a vkCreateInstance (Android falso, trazas por hilo)"
scripts/vk_host.sh "$M3/vk_host.txt"
ninja -C "$BUILD" -j3 pb3_m3
D3="$HOME/.local/share/payback3-pruebas-m3"   # nunca ~/.local/share/payback3: ahí están las partidas de verdad
pc_run() {   # pc_run SALIDA [VAR=valor...]: datos internos vacíos al empezar, como en el teléfono
  local o=$1; shift
  rm -rf "$D3" "$D3-ext" "$o"
  mkdir -p "$D3" "$D3-ext" "$o"
  env "$@" PB3_DATA="$D3" PB3_EXT="$D3-ext" PB3_VK_HOST="$M3/vk_host.txt" /usr/bin/time -f "%e s, pico %M KB" \
    "$BUILD/pb3_m3" "$GAME_SO" "$BIONIC_SO" "$ASSETS" "$o" 60 > "$o/stdout.txt" 2> "$o/stderr.txt"
}
pc_run "$M3/pc"
grep -E "^\[driver\]|pico" "$M3/pc/stderr.txt"; cat "$M3/pc/vkCreateInstance.txt"
rm -rf "$EV3/4_pc_run" && cp -r "$M3/pc" "$EV3/4_pc_run"

if [ $PHONE = 1 ]; then
  step "16. (M3 2) teléfono: el .so ORIGINAL nativo con el oráculo y los mismos fakes"
  scripts/oracle_build.sh
  scripts/oracle_run.sh "$M3/pc" "$M3/telefono"
  rm -rf "$EV3/2_telefono_run" && cp -r "$M3/telefono" "$EV3/2_telefono_run"

  step "17. (M3 5) comparación por hilo PC vs teléfono (3 ejecuciones por banda, todas contra todas)"
  for i in 1 2 3; do pc_run "$M3/pc$i"; scripts/oracle_run.sh "$M3/pc" "$M3/telefono$i" >/dev/null; done
  { echo "# M3 tarea 5: PC (recompilado, pb3_m3) vs Galaxy A15 (libpayback3.so original, pb3_oracle)"; echo
    python3 -I tools/py/trace_compare.py "$M3/pc" "$M3/telefono" || true; echo
    echo "## Estabilidad"
    for i in 1 2 3; do for j in 1 2 3; do
      echo "- pc$i vs telefono$j: $(python3 -I tools/py/trace_compare.py "$M3/pc$i" "$M3/telefono$j" | grep resumen)"
    done; done; } > "$EV3/5_comparacion.md"
  grep resumen "$EV3/5_comparacion.md" | sort | uniq -c

  step "18. (M3 6) tiempo de onCreate a vkCreateInstance, sin traza: PC y teléfono (5 cada uno)"
  { echo "# M3 tarea 6: ms desde initializeNativeCode (onCreate) hasta vkCreateInstance, sin traza"
    for i in 1 2 3 4 5; do pc_run "$M3/t$i" PB3_NOTRACE=1; grep -o "a los [0-9.]* ms" "$M3/t$i/stderr.txt" | sed "s/^/PC: /"; done
    for i in 1 2 3 4 5; do scripts/oracle_run.sh "$M3/pc" "$M3/tt$i" 60 PB3_NOTRACE=1 | grep -o "a los [0-9.]* ms" | sed "s/^/A15 sin fijar: /"; done
    for i in 1 2 3 4 5; do scripts/oracle_run.sh "$M3/pc" "$M3/tt$i" 60 "PB3_NOTRACE=1 taskset 80" | grep -o "a los [0-9.]* ms" | sed "s/^/A15 A76 (taskset 80): /"; done
  } | tee "$EV3/6_tiempos_arranque.md"
  step "limpieza del teléfono (M3)"
  adb shell rm -rf "$PHONE_DIR3"
fi

# ============================================================================================ M4
EV4="$EVT/m4"; export PB3_EVID="$EVR/m4"; M4="$BUILD/m4"; mkdir -p "$EV4" "$M4"
PHONE_DIR4=/data/local/tmp/pb3m4
export PB3_HUD=0   # aquí se mide y se valida: sin MangoHud
guardar() {   # guardar RUN: registros (no capturas ni volcados) de una ejecución a la evidencia
  rm -rf "$EV4/runs/$1"; mkdir -p "$EV4/runs/$1"
  find "$M4/$1" -maxdepth 1 -type f ! -name 'T*.txt' ! -name '*.png' -exec cp {} "$EV4/runs/$1/" \;
}
if [ -z "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ]; then
  echo "AVISO: sin sesión gráfica se omiten los pasos de M4 (19-22)"; exit 0
fi

step "19. (M4 1-3) PC hasta vkCreateDevice con Vulkan real; el A15 con el suyo; comparación por hilo"
ninja -C "$BUILD" -j3 pb3_m4
# La misma MemTotal que el A15: con menos de 4 GiB el juego reserva atlas y búferes más pequeños.
scripts/m4_run.sh "$M4/pc_dev" 20 PB3_STOP=vkCreateDevice PB3_MEMTOTAL_KB=5690100
guardar pc_dev
if [ $PHONE = 1 ]; then
  PHONE_DIR=$PHONE_DIR4 VK_REAL=1 scripts/oracle_run.sh "$M4/pc_dev" "$M4/tel_dev" 60 PB3_STOP=vkCreateDevice
  guardar tel_dev
  python3 -I tools/py/trace_compare.py "$M4/pc_dev" "$M4/tel_dev" > "$EV4/3_comparacion_vkCreateDevice.md" || true
  grep resumen "$EV4/3_comparacion_vkCreateDevice.md"
  step "limpieza del teléfono (M4)"
  adb shell rm -rf "$PHONE_DIR4"
fi

if completo; then
step "20. (M4 3) validación y validación de sincronización hasta el menú principal"
scripts/m4_run.sh "$M4/val_menu" 110 PB3_NOTRACE=1 PB3_SHOT_EVERY=30 PB3_VK_VALIDATION=1
scripts/m4_run.sh "$M4/sync_menu" 110 PB3_NOTRACE=1 PB3_SHOT_EVERY=30 PB3_VK_VALIDATION=1 PB3_VK_SYNC=1
for r in val_menu sync_menu; do guardar $r; cat "$M4/$r/validacion_resumen.txt"; done

step "21. (M4 4) 130 s sin entrada: capturas, tiempo por frame, RAM y VRAM"
scripts/m4_run.sh "$M4/menu" 130 PB3_NOTRACE=1 PB3_SHOT_EVERY=5
guardar menu; mkdir -p "$EV4/capturas"; rm -f "$EV4"/capturas/captura_*.png; cp "$M4"/menu/captura_*.png "$EV4/capturas/"
head -4 "$M4/menu/frames.txt"; python3 -I tools/py/frame_stats.py "$M4/menu/frame_ms.tsv" | tee "$EV4/4_tiempos_frame.txt"
python3 -I tools/py/load_time.py "$EV4/memoria/menu.log" | tee -a "$EV4/4_tiempos_frame.txt"

step "22. (M4 5) perfil con perf: 25 s de menú"
scripts/m4_perf.sh "$M4/perf" 85 25 "$EV4/5_perfil.txt"
head -30 "$EV4/5_perfil.txt"
fi

# ============================================================================================ M5
EV5="$EVT/m5"; M5="$BUILD/m5"; mkdir -p "$EV5/medidas" "$EV5/memoria_vk" "$EV5/validacion" "$M5"
export PB3_EVID="$EVR/m5"
G5="$PWD/scripts/guiones"

step "23. (M5) pruebas sin ventana: port.toml y los FILE de funopen (radio y partidas)"
ninja -C "$BUILD" -j3 pb3_m4 test_config test_cola test_sync test_init
"$BUILD/test_cola"
"$BUILD/test_sync"
{ "$BUILD/test_config"; "$BUILD/test_init" "$GAME_SO" "$BUILD/tmp/m5_init.bin" | grep funopen; } | tee "$EV5/pruebas.txt"
grep -q 'igual que glibc' "$EV5/pruebas.txt"

if completo; then
step "24. (M5 1) tipos de memoria: sin remapear, solo la que se lee y toda, con perf en el menú y en la misión"
for v in 0 read all; do PERF=1 scripts/m5_medida.sh "$M5/mem_$v" "$EV5/memoria_vk/ab_$v.txt" PB3_VK_CACHED=$v; cp "$M5/mem_$v/memoria_vk.tsv" "$EV5/memoria_vk/asignaciones_$v.tsv"; done

step "25. (M5 5, 6) la misión a 1280x720 y a 1920x1080"
for r in 1280x720 1920x1080; do scripts/m5_medida.sh "$M5/$r" "$EV5/medidas/$r.txt" PB3_RES=$r; done
fi

step "26. (M5 1, 5) la misión con validación y sincronización: solo los dos errores del juego que ya salían en M4"
scripts/m4_run.sh "$M5/val" 900 PB3_INPUT_PLAY="$G5/mision1.txt" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000 PB3_PRESENT=mailbox PB3_VK_VALIDATION=1 PB3_VK_SYNC=1
cp "$M5"/val/validacion{,_resumen}.txt "$EV5/validacion/"; cat "$EV5/validacion/validacion_resumen.txt"
# Los del juego: una copia de imagen a buffer que repite durante toda la partida sin barrera, y un draw sin descriptor.
CONOCIDOS='SYNC-HAZARD-WRITE-AFTER-WRITE vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer$|VUID-vkCmdDraw-None-09600$'
nuevos() { if grep ERROR "$1" | grep -vE "$CONOCIDOS"; then echo "errores de validación nuevos"; exit 1; fi; }
nuevos "$EV5/validacion/validacion_resumen.txt"

step "27. (M5 2, 5) audio por los dos lados, pausa sin foco, guardar, salir y cargar"
PB3_PAUSE=1 scripts/m4_run.sh "$M5/guardar" 300 PB3_INPUT_PLAY="$G5/guardar.txt" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000 PB3_PRESENT=mailbox PB3_AUDIO_REC=1
python3 -I tools/py/audio_cmp.py "$M5/guardar" | tee "$EV5/audio_cmp.txt"; tail -3 "$M5/guardar/audio.txt" | tee -a "$EV5/audio_cmp.txt"
test -s "$HOME/.local/share/payback3-pruebas/data/Resume_.sav"
PB3_KEEP=1 scripts/m4_run.sh "$M5/cargar" 300 PB3_INPUT_PLAY="$G5/cargar.txt" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000 PB3_PRESENT=mailbox
test -s "$M5/cargar/foto_cargada.png" && echo "guardar y cargar: correcto" | tee "$EV5/partida.txt"

# ============================================================================================ M7
EV7="$EVT/m7"; M7="$BUILD/m7"; mkdir -p "$EV7" "$M7"
export PB3_EVID="$EVR/m7"
step "27a. (M7 3, partidas) la partida que dejó otra versión del port en el paso 27 se abre en esta"
D7="$HOME/.local/share/payback3-pruebas"   # con los datos del paso 27
rm -rf "$M7/partida"; cp -a "$D7" "$M7/partida"
for otra in build-*/m7/partida; do
  v=${otra#build-}; v=${v%%/*}; [ "$v" != "$TARGET" ] || continue
  # Como en Android, solo hacia delante: una versión vieja no tiene por qué abrir lo de una más nueva.
  [ "$(printf '%s\n' "$v" "$TARGET" | sort -V | head -1)" = "$v" ] || continue
  rm -rf "$D7"; cp -a "$otra" "$D7"
  PB3_KEEP=1 scripts/m4_run.sh "$M7/desde_$v" 300 PB3_INPUT_PLAY="$G5/cargar.txt" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000 PB3_PRESENT=mailbox
  test -s "$M7/desde_$v/foto_cargada.png"; echo "partida de la $v en la $TARGET: correcta" | tee "$EV7/partida_desde_$v.txt"
done
step "27b. (M7 3f) entrada completa: menús, aeronave, pasajero, a pie, cambio de arma, mapa, opciones y modo de ventana"
scripts/entrada.sh "$M7/entrada" "$EV7/entrada.txt"
step "27c. (interfaz) tamaños a 20, 70, 100 y 250 %: el clic cae donde se ve el botón, y el HUD mínimo conserva las teclas"
scripts/interfaz.sh "$M7/interfaz_coche" "$EVT/interfaz_coche.txt" coche 1280x720
scripts/interfaz.sh "$M7/interfaz_helicoptero" "$EVT/interfaz_helicoptero.txt" helicoptero 1920x1080
step "27d. (pre-M9) paneles de la pausa y del juego: listas AIR DROP y BUY AMMO, chat y colocación del AIR DROP con rueda, teclas y mando"
EVP="$ANALYSIS/evidencia/pre-m9"; mkdir -p "$EVP" "$BUILD/pre-m9"
PB3_EVID=pre-m9 scripts/paneles.sh "$BUILD/pre-m9/paneles" "$EVP/paneles.txt" "${PB3_CAMPANA_COPIA:-}"

step "27e. (mapa) solo el mapa en la pausa: botón a 20, 70 y 250 %, ratón, teclado y mando, zoom y sus límites, marcar y volver"
EVMA="$ANALYSIS/evidencia/mapa"; mkdir -p "$EVMA"
for r in 1280x720 1920x1080; do PB3_EVID=mapa scripts/mapa.sh "$BUILD/mapa/$r" "$EVMA/mapa_$r.txt" $r; done

completo || { echo "$TARGET, hasta la primera misión: correcto"; exit 0; }

# ============================================================================================ M6
EV6="$EVT/m6"; M6="$BUILD/m6"; mkdir -p "$EV6/medidas" "$EV6/validacion" "$M6"
export PB3_EVID="$EVR/m6"
TEX="$ASSETS/Data/Additional"
# Cachés de estas pruebas: aparte de la del usuario y de la de los pasos anteriores.
export PB3_CACHE="$HOME/.cache/payback3-pruebas-m6"; rm -rf "$PB3_CACHE"

step "28. (M6 0a, 1) recuento de texturas, codificadores de CPU y shaders de GPU"
ninja -C "$BUILD" -j3 pb3_m4 pb3_cache test_bc7 gpu_bench bench_bc7
"$BUILD/bench_bc7" cuenta "$TEX" > "$EV6/0a_texturas.tsv"; wc -l "$EV6/0a_texturas.tsv"
# ~10 min. Con ispc instalado mide bc7e.ispc e ispc_texcomp; sin él, bc7e en C++.
MUESTRA="Caustics000 DamageMaskMetal DamageSpecNorm Detail GlassCracks ObjCharacterFemaleDiffuse ObjCharacterMaleNormalAgeDiff Puddle SkinPores Stars TexGroupAlpha_0
  TexGroupApparelOpaqueDiffuse_0 TexGroupDistantWrapEmissive_0 TexGroupEnvDiffuse_0 TexGroupEnvSpecNormal_0 TexGroupHairDirection_0 TexGroupNoWrapMaskMetal_0
  TexGroupPaintAlphaDiffuse_0 TexGroupTerrainSpecNormal_0 TexGroupWrapDiffuse_0 Water WaterFoam"
"$BUILD/bench_bc7" mide "$TEX" "$M6/bench" $MUESTRA | tee "$EV6/1_codificadores.md"; cp "$M6/bench/detalle.tsv" "$EV6/1_detalle.tsv"
"$BUILD/gpu_bench" "$TEX" > "$EV6/2_gpu_bench.txt"; tail -2 "$EV6/2_gpu_bench.txt"
grep -q ' 0 con diferencias al decodificar' "$EV6/2_gpu_bench.txt"

step "29. (M6 3) caché BC7: pruebas, preparación en frío y en caliente, y cortes con SIGKILL"
"$BUILD/test_bc7" "$BUILD/tmp/test_bc7" | tee "$EV6/3_test_bc7.txt"
{ for v in fría caliente; do echo "== $v"; "$BUILD/pb3_cache" --preparar "$GAME_SO" "$ASSETS" --hilos "${PB3_TRABAJOS:-3}" --cache "$BUILD/tmp/bc7_prep" | tail -2; done; } | tee "$EV6/3_preparar.txt"
rm -rf "$BUILD/tmp/bc7_prep"
scripts/m6_cortes.sh "$BUILD/tmp/bc7_cortes" | tee "$EV6/3_cortes.txt"

step "30. (M6 4) la misión: primer arranque (todo vacío), segundo, y el segundo con ASTC emulado"
scripts/m5_medida.sh "$M6/bc7_fria" "$EV6/medidas/bc7_fria.txt"
scripts/m5_medida.sh "$M6/bc7_caliente" "$EV6/medidas/bc7_caliente.txt"
scripts/m5_medida.sh "$M6/astc_emulado" "$EV6/medidas/astc_emulado.txt" PB3_TEXTURAS=astc_emulado
for r in fria caliente; do grep -A1 "texturas ASTC" "$M6/bc7_$r/frames.txt" | tail -1; done | tee "$EV6/2_regiones.txt"
if grep -vq ' 0 sin convertir' "$EV6/2_regiones.txt"; then echo "quedan regiones sin convertir"; exit 1; fi
du -sm "$PB3_CACHE"/* | tee "$EV6/3_tamano.txt"

step "31. (M6 3) dos entradas dañadas a mano: el juego las detecta y las rehace"
mapfile -t f < <(find "$PB3_CACHE/bc7" -name '*.bc7' -size +1M | sort | head -2)
printf '\377\000\377' | dd of="${f[0]}" bs=1 seek=500000 conv=notrunc status=none; truncate -s 700000 "${f[1]}"
"$BUILD/pb3_cache" --comprobar --cache "$PB3_CACHE/bc7" | tee "$EV6/3_danadas.txt" || true
scripts/m4_run.sh "$M6/danadas" 45 PB3_NOTRACE=1 PB3_SHOT_EVERY=100000
grep '^\[bc7\] caché' "$M6/danadas/stderr.txt" | tee -a "$EV6/3_danadas.txt"; grep -q ' 2 dañadas rehechas' "$EV6/3_danadas.txt"
"$BUILD/pb3_cache" --comprobar --cache "$PB3_CACHE/bc7" | tee -a "$EV6/3_danadas.txt"

step "32. (M6 4) validación y sincronización en el primer arranque (los mips se convierten en la GPU)"
PB3_CACHE="$PB3_CACHE-val" scripts/m4_run.sh "$M6/val" 900 PB3_INPUT_PLAY="$G5/mision1.txt" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000 PB3_PRESENT=mailbox PB3_VK_VALIDATION=1 PB3_VK_SYNC=1
rm -rf "$PB3_CACHE-val"; cp "$M6"/val/validacion{,_resumen}.txt "$EV6/validacion/"; cat "$EV6/validacion/validacion_resumen.txt"
nuevos "$EV6/validacion/validacion_resumen.txt"

step "33. (M6 4) calidad: la misma escena congelada con ASTC y con BC7, y antes el control (colores invertidos)"
CONTROL=2 scripts/m6_calidad.sh "$M6/control" "$EV6/control"
scripts/m6_calidad.sh "$M6/calidad" "$EV6/calidad"
step "34. (M8 4, 5) el RPM y su auditoría: nada del juego dentro"
scripts/paquete.sh "$EV8/4_paquete.txt"
RPM=$(ls "$BUILD"/paquete/rpmbuild/RPMS/x86_64/payback3-up-[0-9]*.rpm)
PB3_CACHE_BC7="$HOME/.cache/payback3-pruebas/bc7" scripts/auditar_paquete.sh "$RPM" "$EV8/5_auditoria.md"
for qt in "$BUILD"/paquete/rpmbuild/RPMS/x86_64/payback3-up-qt-*.rpm; do
  [ ! -f "$qt" ] || PB3_CACHE_BC7="$HOME/.cache/payback3-pruebas/bc7" scripts/auditar_paquete.sh "$qt" "$EV8/5_auditoria_qt.md"
done
# Control: con 64 B del .so y 48 de una frase del juego metidos en el paquete, la auditoría tiene que fallar, y solo por ellos.
if PB3_CONTROL=1 PB3_CACHE_BC7="$HOME/.cache/payback3-pruebas/bc7" scripts/auditar_paquete.sh "$RPM" "$EV8/5_auditoria_control.md"; then
  echo "el control no falló: la auditoría no detecta nada" >&2; exit 1
fi
[ "$(cut -f2 "$BUILD/auditoria/sin_explicar.tsv" | sort -u)" = "usr/share/payback3-up/control.bin" ] || { echo "el control falló por otra cosa" >&2; exit 1; }

step "35. (M8 6) instalación limpia en un HOME vacío: APK viejo, primera y segunda vez, otra vez el APK, cortes con SIGKILL"
scripts/instalacion_limpia.sh "$RPM" "$EV8/6"
echo "$TARGET completo: correcto"
