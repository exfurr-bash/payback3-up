#!/usr/bin/env bash
# m5_medida.sh SALIDA INFORME [VAR=valor...] — M5: juega scripts/guiones/mision1.txt sin HUD y resume por tramos (menú y
# partida) los tiempos por frame; con PERF=1 además muestrea la CPU en los dos. No uses el equipo mientras mide.
# PB3_PRESENT=mailbox y PB3_FPS=0: sin vsync ni límite de FPS, así el tiempo por frame es lo que cuesta y no depende de que la ventana se vea.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
O=$1 REP=$2; shift 2
D="$BUILD/tmp"; mkdir -p "$D" "$O"; rm -f "$O/marcas.tsv" "$D"/m5.*.data
grep -v ' foto ' scripts/guiones/mision1.txt > "$D/m5.guion.txt"   # cada captura para el juego unos 200 ms
PB3_EVID="${PB3_EVID:-m5}" PB3_HUD=0 scripts/m4_run.sh "$O" 420 PB3_INPUT_PLAY="$D/m5.guion.txt" PB3_NOTRACE=1 PB3_SHOT_EVERY=100000 \
  PB3_PRESENT=mailbox PB3_FPS=0 "$@" > "$O.run.txt" 2>&1 & R=$!
marca() { until grep -q "^$1	" "$O/marcas.tsv" 2>/dev/null; do kill -0 $R 2>/dev/null || return 1; sleep 0.1; done; }
TRAMOS="menu:menu_fin juego:juego_fin conducir:a_pie"
# CPU de todo el proceso en centésimas de segundo: a 60 fps fijos, es lo que distingue una variante de otra.
cpu() { sed 's/.*) //' "/proc/$(pgrep -nx pb3_m4)/stat" | awk '{print $12+$13}'; }
declare -A C
for t in menu:menu_fin juego:juego_fin; do
  marca "${t%:*}" || break
  C[${t%:*}]=$(cpu)
  [ "${PERF:-0}" = 1 ] || { marca "${t#*:}" && C[${t%:*}]=$(($(cpu) - C[${t%:*}])); continue; }
  perf record -q -F 999 -o "$D/m5.${t%:*}.data" -p "$(pgrep -nx pb3_m4)" 2>/dev/null & PR=$!
  marca "${t#*:}" || true
  C[${t%:*}]=$(($(cpu) - C[${t%:*}]))
  kill -INT $PR 2>/dev/null || true; wait $PR || true
done
wait $R || true
grep -q '^juego_fin	' "$O/marcas.tsv" || { echo "el guion no llegó al final"; tail -5 "$O.run.txt"; grep guion "$O/stderr.txt" | tail -3; exit 1; }
ms() { awk -F'\t' -v m="$1" '$1==m{print $3/1000}' "$O/marcas.tsv"; }
rp() { perf report -i "$1" --stdio -q "${@:2}" 2>/dev/null | grep -v '^$' | sed -E 's/ +$//; s/ {3,}/  /g' | cut -c1-110; }
{ echo "# $* — $(date '+%F %T')"; grep -E "^exit|memoria:" "$O.run.txt"
  echo "fin de la carga: $(ms menu) s"
  for t in $TRAMOS; do echo -n "${t%:*}: "; python3 -I tools/py/frame_stats.py "$O/frame_ms.tsv" "$(ms "${t%:*}"):$(ms "${t#*:}")"; done
  for t in menu:menu_fin juego:juego_fin; do
    awk -F'\t' -v a="${t%:*}" -v b="${t#*:}" -v c="${C[${t%:*}]}" '{f[$1]=$2} END{printf "CPU %s: %.2f ms por frame\n", a, c*10/(f[b]-f[a])}' "$O/marcas.tsv"; done
  for f in "$D"/m5.*.data; do [ -s "$f" ] || continue
    echo; echo "## perf $(basename "$f" .data | cut -d. -f2)"
    echo "### por biblioteca"; rp "$f" --sort dso | awk 'NR<=8'
    echo "### por hilo"; rp "$f" --sort comm | awk 'NR<=10'
    echo "### por función"; rp "$f" --sort dso,symbol | awk 'NR<=45'
  done; } > "$REP"
head -9 "$REP"
