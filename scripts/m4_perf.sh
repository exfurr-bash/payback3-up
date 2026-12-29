#!/usr/bin/env bash
# m4_perf.sh RUN INICIO DURACIÓN INFORME — M4 tarea 5: ejecuta el juego sin entrada y, desde el segundo
# INICIO (85 = ya en el menú), lo muestrea con perf DURACIÓN segundos. Solo espacio de usuario
# (perf_event_paranoid=2). INFORME: reparto por biblioteca, por hilo y por función (nombres g_<dir>_<nombre>).
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
O=$1 START=$2 DUR=$3 REP=$4
DATA="$BUILD/tmp/m4.perf.data"; mkdir -p "$BUILD/tmp"
PB3_HUD=0 scripts/m4_run.sh "$O" $((START + DUR + 5)) PB3_NOTRACE=1 PB3_SHOT_EVERY=1000 PB3_FPS=0 > "$O.run.txt" & R=$!
sleep "$START"
P=$(pgrep -nx pb3_m4)   # -n: el recién lanzado
perf record -q -F 999 -o "$DATA" -p "$P" -- sleep "$DUR"
wait "$R"; grep -E "exit|memoria" "$O.run.txt"
rp() { perf report -i "$DATA" --stdio -q "$@" 2>/dev/null | grep -v '^$'; }
{ echo "# perf: $DUR s desde el segundo $START, -F 999, solo usuario"; grep -E "exit|memoria" "$O.run.txt"
  python3 -I tools/py/frame_stats.py "$O/frame_ms.tsv" "$START:$((START + DUR))"
  echo; echo "## por biblioteca"; rp --sort dso | awk "NR<=12"
  echo; echo "## por hilo"; rp --sort pid | awk "NR<=20"
  echo; echo "## por función"; rp --sort dso,symbol | awk "NR<=70"; } > "$REP"
