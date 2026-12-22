#!/bin/bash
# check.sh [-v] [file.txt ...]: checks the tables (all, or just these files)
# with the app's own solver. -v shows every example worked through.
# ENGINE: the folder with engine.h and engine.cpp (apps/physics in Epsilon).
set -e
cd "$(dirname "$0")"
ENGINE=${ENGINE:-epsilon/epsilon/apps/physics}
V=; [ "$1" = -v ] && { V=-v; shift; }
F=(); for f in "$@"; do F+=("$(realpath "$f")"); done
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
python3 gen_physics.py "$T/data.cpp" --tests "$T/tests.inc" "${F[@]}"
g++ -std=c++20 -O2 -w -I"$T" -I"$ENGINE" physics_test.cpp "$ENGINE/engine.cpp" "$T/data.cpp" -o "$T/test"
"$T/test" $V
