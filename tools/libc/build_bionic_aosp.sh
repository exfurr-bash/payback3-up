#!/usr/bin/env bash
# build_bionic_aosp.sh DIR_SALIDA FUENTES — M8 2: libbionic.so (AArch64) desde el CÓDIGO FUENTE de AOSP, con el
# clang del sistema y sin nada del NDK (ni libm.a ni libc.a ni sus cabeceras): lo mismo que hacía build_bionic.sh hasta M7 con el NDK
# (libm entera, las funciones de libc de la auditoría de M3 y sus dependencias), pero sin dudas de licencia.
#   bionic                  android.googlesource.com/platform/bionic, etiqueta ndk-r29 (BSD, ISC, MIT, Apache-2.0)
#   arm-optimized-routines  android.googlesource.com/platform/external/arm-optimized-routines (MIT)
#   llvm-libc               android.googlesource.com/platform/external/llvm-libc: solo qsort (Apache-2.0 WITH LLVM-exception)
#   compiler-rt 21.1.8      llvm-project: solo las funciones de long double (*tf*) (Apache-2.0 WITH LLVM-exception)
# Las banderas son las de bionic/libm/Android.bp, bionic/libc/Android.bp y arm-optimized-routines/Android.bp, más las
# globales de Android que cambian el resultado: -O2 y -ffp-contract=off (sin fusionar a*b+c), salvo arm-optimized-routines,
# que pide -ffp-contract=fast. Se valida con las sondas de M3 contra el teléfono (scripts/bionic.sh y reproduce.sh, paso 13).
set -euo pipefail
OUT=$(realpath -m "$1"); SRC=$2
B="$SRC/bionic" AOR="$SRC/arm-optimized-routines" CRT="$SRC/compiler-rt-21.1.8.src/lib/builtins"
HERE="$(cd "$(dirname "$0")" && pwd)"
for d in "$B/libm" "$AOR/math" "$CRT" "$SRC/llvm-libc/src"; do [ -d "$d" ] || { echo "falta $d: scripts/terceros.sh"; exit 2; }; done
rm -rf "$OUT/objs"; mkdir -p "$OUT/objs"
RES=$(clang -print-resource-dir)
# Cabeceras: solo las de bionic (libc_headers) y las propias de clang (stddef.h, float.h...).
SYS=(--target=aarch64-linux-android28 -nostdinc -nostdinc++ -isystem "$RES/include" -isystem "$B/libc/include"
     -isystem "$B/libc/kernel/uapi/asm-arm64" -isystem "$B/libc/kernel/uapi" -isystem "$B/libc/kernel/android/uapi")
COMUN=(-O2 -fPIC -ffunction-sections -fdata-sections -fno-exceptions
       -fno-strict-aliasing -ffp-contract=off -DANDROID -w)
LIBC=(-D_LIBC=1 -D__BIONIC_LP32_USE_STAT64 -fno-builtin -DUSE_SCUDO -I"$B/libc" -I"$B/libc/async_safe/include" -I"$B/libc/platform" -I"$HERE/aosp_stub")
TAREAS=()   # "salida|fuente|banderas..."
add() { local o=$1 s=$2; shift 2; TAREAS+=("$o|$s|$*"); }

# libm: srcs + multilib.lib64.srcs + arch.arm64.srcs - arch.arm64.exclude_srcs (como Soong).
mapfile -t LIBM < <(python3 -I - "$B/libm/Android.bp" <<'EOF'
import re, sys
s = open(sys.argv[1]).read()
s = s[s.index('cc_library {\n    name: "libm"'):]
s = s[:s.index('\n}\n')]
lista = lambda t: re.findall(r'"([^"]+\.(?:c|cpp))"', t)
def bloque(t, clave):   # el texto de "clave: [ ... ]" (primer nivel dentro de t)
    i = t.index(clave + ': [')
    return t[i:t.index(']', i)]
srcs = lista(bloque(s, 'srcs'))
lib64 = s[s.index('lib64: {'):]
srcs += lista(bloque(lib64, 'srcs'))
arm64 = s[s.index('arm64: {'):]
srcs += lista(bloque(arm64, 'srcs'))
fuera = set(lista(bloque(arm64, 'exclude_srcs')))
print('\n'.join(x for x in srcs if x not in fuera))
EOF
)
LIBMF=(-include freebsd-compat.h -fno-builtin -fno-math-errno -I"$B/libm" -I"$B/libm/upstream-freebsd/android/include" -I"$B/libm/upstream-freebsd/lib/msun/src" -I"$B/libm/upstream-freebsd/lib/msun/ld128" -I"$B/libc")
for f in "${LIBM[@]}"; do
  extra=; [[ $f == upstream-freebsd/lib/msun/ld128/* || $f == upstream-freebsd/lib/msun/src/*l.c || $f == */s_nexttoward*.c ]] && extra="-I$B/libm/upstream-freebsd/lib/msun/ld128"
  n=$(basename "${f%.*}"); [ "$n" != builtins ] || n=libm_builtins
  add "$n.o" "$B/libm/$f" "${LIBMF[*]} $extra"
done
# arm-optimized-routines: libarm-optimized-routines-math (en libm.a con whole_static_libs).
for f in cosf exp exp2 exp2f exp2f_data exp_data expf log log2 log2_data log2f log2f_data log_data logf logf_data math_err math_errf \
         pow pow_log_data powf powf_log2_data sincosf sincosf_data sinf; do
  add "aor_$f.o" "$AOR/math/$f.c" "-ffp-contract=fast -fno-math-errno -D__BIONIC_LP32_USE_LONG_DOUBLE -DFLT_EVAL_METHOD=0 -DWANT_ERRNO=0 -DWANT_VMATH=0 -DWANT_SIMD_TESTS=0 -DWANT_EXP10_TESTS=0 -DWANT_MOPS=1 -DHAVE_FAST_FMA=1 -I$AOR/math/include"
done
# libc: los mismos objetos que build_bionic.sh (M3-M7) sacaba de la libc.a del NDK, cada uno con las banderas de su biblioteca en libc/Android.bp.
L=$B/libc OB="${LIBC[*]} -include openbsd-compat.h -I$L/private -I$L/upstream-openbsd/android/include -I$L/upstream-openbsd/lib/libc/include"
# qsort es el de LLVM libc (external/llvm-libc, en libc_bionic con whole_static_libs), no el de FreeBSD: es el que llevan
# la libc.a del NDK r30 y el teléfono, y con claves repetidas los dos dejan los iguales en otro orden (M3, 0_qsort_comparadores).
add qsort.o "$SRC/llvm-libc/src/stdlib/qsort.cpp" "-std=gnu++20 -fno-rtti -DLIBC_NAMESPACE=llvmlibc -DLIBC_COPT_PUBLIC_PACKAGING -DLLVM_LIBC_FUNCTION_ATTR=__attribute__((visibility(\"default\"))) -I$SRC/llvm-libc"
for f in rand_r:upstream-netbsd/lib/libc/stdlib/rand_r.c random:upstream-netbsd/common/lib/libc/stdlib/random.c; do
  add "${f%%:*}.o" "$L/${f#*:}" "${LIBC[*]} -DPOSIX_MISTAKE -include netbsd-compat.h -I$L/upstream-netbsd/android/include -I$L/upstream-netbsd/lib/libc/include"
done
for f in gethex gmisc hd_init hexnan misc smisc strtod strtodg strtof strtord strtorQ sum ulp; do
  add "$f.o" "$L/upstream-openbsd/lib/libc/gdtoa/$f.c" "$OB"
done
add parsefloat.o "$L/stdio/parsefloat.c" "${LIBC[*]} -I$L/stdio -I$L/upstream-openbsd/android/include -I$L/upstream-openbsd/lib/libc/include"
for f in rand strtol strtold wcstod fpclassify; do add "$f.o" "$L/bionic/$f.cpp" "${LIBC[*]} -std=gnu++20 -fvisibility-inlines-hidden -I$L/stdio -I$L"; done
add s_scalbn_libc.o "$B/libm/upstream-freebsd/lib/msun/src/s_scalbn.c" "${LIBC[*]} -Dscalbn=ldexp -include freebsd-compat.h -I$B/libm -I$B/libm/upstream-freebsd/android/include -I$B/libm/upstream-freebsd/lib/msun/src -I$L"
# compiler-rt: las funciones de long double de 128 bits que usan las *l de libm y strtorQ.
for f in "$CRT"/*tf*.c "$CRT"/aarch64/fp_mode.c; do add "crt_$(basename "${f%.c}").o" "$f" "-I$CRT -fno-builtin -fvisibility=hidden"; done
add bionic_glue.o "$HERE/bionic_glue.c" ""

compila() {
  local o=${1%%|*} r=${1#*|}; local s=${r%%|*} fl=${r#*|} cc=clang
  [[ $s == *.cpp ]] && cc=clang++
  # shellcheck disable=SC2086
  $cc "${SYS[@]}" "${COMUN[@]}" $fl -c "$s" -o "$OUT/objs/$o" 2> "$OUT/objs/$o.err" || { echo "FALLO $o: $s"; head -20 "$OUT/objs/$o.err"; return 1; }
  rm -f "$OUT/objs/$o.err"
}
fallos=0
for t in "${TAREAS[@]}"; do
  compila "$t" & while [ "$(jobs -rp | wc -l)" -ge 3 ]; do wait -n || fallos=$((fallos+1)); done
done
while [ "$(jobs -rp | wc -l)" -gt 0 ]; do wait -n || fallos=$((fallos+1)); done
[ $fallos = 0 ] || { echo "$fallos objetos no compilan"; exit 1; }
# gdtoa (misc.o) usa sus locks como pthread_mutex_t de 8 bytes: bionic_glue.c los sustituye por mutex de tamaño completo.
llvm-objcopy --redefine-sym pthread_mutex_lock=bionic_dtoa_lock --redefine-sym pthread_mutex_unlock=bionic_dtoa_unlock "$OUT/objs/misc.o"
# Las funciones de compiler-rt van en un archivo: solo entran las que se usan (como libclang_rt.builtins del NDK).
rm -f "$OUT/crt.a"; llvm-ar rcs "$OUT/crt.a" "$OUT"/objs/crt_*.o
# Keep absolute object paths intact when the checkout contains spaces.
objects=()
for obj in "$OUT"/objs/*.o; do
  [[ ${obj##*/} == crt_* ]] || objects+=("$obj")
done
ld.lld -shared -soname libbionic.so -z max-page-size=16384 --Bsymbolic-functions --hash-style=both -o "$OUT/libbionic.so.tmp" \
  "${objects[@]}" "$OUT/crt.a"
mv "$OUT/libbionic.so.tmp" "$OUT/libbionic.so"
echo "libbionic.so (AOSP): ${#TAREAS[@]} objetos, $(llvm-nm -D --defined-only "$OUT/libbionic.so" | wc -l) símbolos exportados; imports: $(llvm-nm -D --undefined-only "$OUT/libbionic.so" | awk '{print $NF}' | tr '\n' ' ')"
