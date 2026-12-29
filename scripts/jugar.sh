#!/usr/bin/env bash
# jugar.sh [libpayback3.so|CARPETA] [segundos=36000] — abre el port con las partidas y la configuración de verdad.
# La versión es la del .so que se le dé, por su sha256; sin él, la de juego.version en port.toml o la más nueva preparada.
# PB3_DATA y PB3_EXT (en el entorno): otra carpeta de partidas.
set -euo pipefail
cd "$(dirname "$0")/.."
export PB3_CONFIG="${PB3_CONFIG:-$PWD/F7/port.toml}"
V=auto
if [ -f "$PB3_CONFIG" ]; then V=$(python3 -I -c 'import sys,tomllib; print(tomllib.load(open(sys.argv[1],"rb")).get("juego",{}).get("version","auto"))' "$PB3_CONFIG"); fi
if [[ "${1:-}" =~ ^[0-9]+$ || $# = 0 ]]; then
  [ "$V" != auto ] || V=$(for t in targets/*.meta; do basename "$t" .meta; done | sort -V | tail -1)
else
  SO=$1; shift
  [ ! -d "$SO" ] || SO=$(find "$SO" -path '*arm64-v8a/libpayback3.so' | head -1)
  [ -f "$SO" ] || { echo "no hay ningún libpayback3.so de arm64 ahí"; exit 2; }
  S=$(python3 -I tools/py/target.py elegir "$SO")   # si no hay target, sale con el mensaje
  [ "$V" = auto ] || [ "$V" = "$S" ] || { echo "port.toml pide la $V (juego.version) y ese .so es de la $S"; exit 2; }
  V=$S
fi
[ -f "targets/$V.meta" ] || { echo "el port no admite la versión \"$V\" que pide port.toml. Cambia juego.version a auto"; exit 2; }
[ -x "build-$V/pb3_m4" ] || { echo "la $V tiene target pero no está compilada: TARGET=$V scripts/reproduce.sh --basico"; exit 2; }
echo "Payback 3 $V"
export TARGET=$V PB3_KEEP=1 PB3_PAUSE="${PB3_PAUSE:-1}" PB3_CACHE="${PB3_CACHE:-$HOME/.cache/payback3}"
export PB3_DATA="${PB3_DATA:-$HOME/.local/share/payback3}" PB3_EXT="${PB3_EXT:-$HOME/.local/share/payback3-ext}"
exec scripts/m4_run.sh "build-$V/partida/$(date +%Y%m%d-%H%M%S)" "${1:-36000}" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000
