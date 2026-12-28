#!/usr/bin/env bash
# paquete.sh [INFORME] — M8: el RPM de payback3-up. Reúne en build-<versión>/paquete/raiz/ lo que se instala (lanzador, recompilador,
# runtime precompilado, cabecera, metadatos de la versión, documentación y licencias; nada del juego), hace el .tar.gz y llama a
# rpmbuild (sin mock ni sudo: todo en build-<versión>/paquete/rpmbuild). Después hay que pasar scripts/auditar_paquete.sh.
# Necesita haber pasado scripts/build.sh (o reproduce.sh, paso 7) y las fuentes de terceros (scripts/terceros.sh) para las licencias.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
VER=0.8.3 REL=13
P="$BUILD/paquete" T="$TERCEROS"
N="payback3-up-$VER" R="$BUILD/paquete/raiz/payback3-up-$VER"
rm -rf "$P/raiz" "$P/rpmbuild"; mkdir -p "$R" "$P/rpmbuild"/{SOURCES,SPECS,BUILD,RPMS,SRPMS}
construye pb3_m4 pb3_cache pb3_config recomp
pon() { install -D -m "$1" "$2" "$R/$3"; }   # pon MODO ORIGEN DESTINO

pon 755 tools/lanzador/payback3-up usr/bin/payback3-up
for b in pb3_m4 pb3_cache pb3_config recomp; do pon 755 "$BUILD/$b" "usr/libexec/payback3-up/$b"; llvm-strip "$R/usr/libexec/payback3-up/$b"; done
# El runtime precompilado: el del propio port (rt_pb3) y libbionic recompilada (bionic de AOSP, M8 2). Se enlaza con el juego
# recompilado en el equipo del usuario (--whole-archive).
mkdir -p "$R/usr/lib64/payback3-up"
find "$BUILD/CMakeFiles/rt_pb3.dir" "$BUILD/CMakeFiles/guest_bionic.dir" -name '*.o' | sort > "$P/objetos.txt"
mapfile -t objects < "$P/objetos.txt"
llvm-ar rcsD "$R/usr/lib64/payback3-up/libpb3_rt.a" "${objects[@]}"
llvm-strip -g "$R/usr/lib64/payback3-up/libpb3_rt.a"
pon 644 "$BIONIC_SO" usr/lib64/payback3-up/libbionic.so    # AArch64: la imagen de datos de libbionic que carga el runtime
pon 644 runtime/recomp_rt.hpp usr/share/payback3-up/include/recomp_rt.hpp
pon 644 "targets/$TARGET.meta" "usr/share/payback3-up/targets/$TARGET.meta"
for f in apk meta; do pon 644 "tools/py/$f.py" "usr/share/payback3-up/py/$f.py"; done
for f in protocolo configuracion mantenimiento accesos importar_adb; do pon 644 "tools/lanzador/$f.py" "usr/share/payback3-up/py/$f.py"; done
qt=()
if [ -x build-lanzador/pb3_lanzador ]; then
    qt=(--with qt)
    pon 644 tools/lanzador/payback3-up.svg usr/share/payback3-up/payback3-up.svg
    pon 755 build-lanzador/pb3_lanzador usr/libexec/payback3-up/pb3_lanzador
    llvm-strip "$R/usr/libexec/payback3-up/pb3_lanzador"
    pon 644 paquete/payback3-up.desktop usr/share/applications/payback3-up.desktop
    pon 644 tools/lanzador/payback3-up.svg usr/share/icons/hicolor/scalable/apps/payback3-up.svg
fi
echo "$VER-$REL" > "$P/VERSION"; pon 644 "$P/VERSION" usr/share/payback3-up/VERSION
# Perfil inicial del lanzador, sobre los valores por defecto del port.
"$BUILD/pb3_config" defectos | sed -e 's/^modo = "ventana"$/modo = "sin_bordes"/' \
    -e 's/^idioma = "en_US"$/idioma = "@IDIOMA@"/' -e 's/^version = "auto"$/version = "@VERSION@"/' > "$P/port.toml"
pon 644 "$P/port.toml" usr/share/payback3-up/port.toml
for d in README.md LEGAL.md THIRD_PARTY.md; do pon 644 "$d" "usr/share/doc/payback3-up/$d"; done

scripts/licencias.sh "$R/usr/share/licenses/payback3-up"

[ -z "${SOLO_RAIZ:-}" ] || exit 0   # scripts/build.sh: se usa desde ahí, sin hacer el RPM
tar -C "$BUILD/paquete/raiz" --owner=0 --group=0 --sort=name -czf "$P/rpmbuild/SOURCES/$N.tar.gz" "$N"
sed "s/@VER@/$VER/; s/@REL@/$REL/" paquete/payback3-up.spec > "$P/rpmbuild/SPECS/payback3-up.spec"
rpmbuild "${qt[@]}" --define "_topdir $P/rpmbuild" -bb "$P/rpmbuild/SPECS/payback3-up.spec" > "$P/rpmbuild.log" 2>&1 || { tail -30 "$P/rpmbuild.log"; exit 1; }
for RPM in "$P"/rpmbuild/RPMS/x86_64/payback3-up-*.rpm; do
    echo "RPM: $RPM ($(du -h "$RPM" | cut -f1)), sha256 $(sha256sum "$RPM" | cut -c1-16)"
    rpm -qp --requires "$RPM" | grep -v '^rpmlib' | tr '\n' ' '; echo
    rpm -qlp "$RPM" | wc -l | sed 's/$/ ficheros/'
done | tee "${1:-/dev/null}"
