#!/usr/bin/env bash
# Full pipeline: trace the game with the interpreter, recompile the traced code to C, rebuild.
# usage: tools/regen.sh <path to THPS4 .gba> [extra seed files...]
set -euo pipefail
cd "$(dirname "$0")/.."
ROM="$(realpath "$1")"; shift || true
WORK="build/trace"
mkdir -p seeds "$WORK" generated

# Only one build at a time on this machine.
while pgrep -f "Godot_v4|cmake --build|ninja" >/dev/null; do echo "waiting for another build..."; sleep 5; done

# 1. Interpreter-only binary (empty generated table) for tracing.
rm -f generated/*.c
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build

# 2. Trace boot + menus with scripted input, snapshotting IWRAM to spot self-modifying code.
INPUT="seeds/boot_input.txt"
[ -f "$INPUT" ] || printf "0 0\n1000 8\n1010 0\n1400 8\n1410 0\n1800 1\n1810 0\n2200 1\n2210 0\n" > "$INPUT"
( cd "$WORK" && rm -f recomp_misses.txt iwram_snap_*.bin &&
  THPS_DUMPRAM=1 THPS_SNAP_EVERY=50 ../thps4 --interp --trace-misses --input "../../$INPUT" --frames 2600 "$ROM" )
mv "$WORK/recomp_misses.txt" seeds/trace_boot.txt
mv "$WORK/iwram.bin" seeds/iwram_boot.bin
rm -f "$WORK/ewram.bin"

SNAPS=()
for f in "$WORK"/iwram_snap_*.bin; do
  n=$(basename "$f" .bin); n=$((10#${n#iwram_snap_}))
  [ "$n" -ge 100 ] && SNAPS+=(--ram-snap 03000000 "$f")
done

# 3. Recompile (play-session traces in seeds/trace_play*.txt are included automatically).
EXTRA=( "$@" )
for f in seeds/trace_play*.txt; do [ -f "$f" ] && EXTRA+=("$f"); done
python3 tools/recomp.py "$ROM" generated seeds/trace_boot.txt "${EXTRA[@]}" --ram 03000000 seeds/iwram_boot.bin "${SNAPS[@]}"

# 4. Rebuild with the generated code.
cmake -S . -B build >/dev/null
cmake --build build
echo "done: build/thps4"
