#!/usr/bin/env bash
# Run from any checkout. No APK, SDL, generated sources or local profile required.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
compiler=${CXX:-c++}

# Keep this first. A loader adapter should be able to reuse the UI without UP.
"$compiler" -std=c++20 -Itools/run -Wall -Wextra -Werror tests/test_f7_menu.cpp -o "$scratch/menu"
"$scratch/menu"

python3 -IB tests/test_f7_target.py "targets/$TARGET.toml" "targets/$TARGET.meta"
python3 -IB tools/py/target.py cabeceras "targets/$TARGET.toml" "$scratch/gen"
"$compiler" -std=c++20 -Itools/run -I"$scratch/gen" -pthread tests/test_f7.cpp -o "$scratch/integration"
"$scratch/integration"
