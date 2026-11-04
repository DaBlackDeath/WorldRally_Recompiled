#!/bin/bash
# Finds the entry points the static analysis misses (computed jumps): generates the code, builds a
# development binary in build_dev, lets the game run (scripted inputs and the random autoplay bot) with
# WRALLY_DISCOVER=1, and repeats while the game still reaches untranslated code.
#
# usage (project root, MSYS2 MINGW64 shell):   bash tools/discover.sh [rounds] [frames]
set -e
ROUNDS=${1:-10}
FRAMES=${2:-8000}
ROM=roms/wrally.zip
for ((r = 1; r <= ROUNDS; r++)); do
    before=$(grep -vc '^#' data/entries_wrally.txt || true)
    bash tools/recomp_pipeline.sh $ROM > /dev/null
    cmake -S . -B build_dev -G Ninja -DCMAKE_BUILD_TYPE=Release -DBLOODBRO_CONSOLE=ON > /dev/null
    cmake --build build_dev > /dev/null
    for run in "--press coin1@1000+6 --press start1@1100+6 --press b1@1300+6000 --press left@2000+90 --press right@2600+90" \
               "--autoplay 1" "--autoplay 2" "--autoplay 3"; do
        WRALLY_DISCOVER=1 build_dev/wrally.exe --headless --nothrottle --frames $FRAMES $run $ROM > /dev/null 2>&1 || true
    done
    after=$(grep -vc '^#' data/entries_wrally.txt || true)
    echo "round $r: $before -> $after entry points"
    [ "$after" = "$before" ] && break
done
