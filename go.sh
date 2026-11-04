#!/bin/bash

set -e
bash tools/recomp_pipeline.sh roms/wrally.zip
cmake -S . -B build_tmp -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build_tmp
mkdir -p WorldRally_Recompiled/roms
cp build_tmp/wrally.exe WorldRally_Recompiled/wrally.exe
strip -s WorldRally_Recompiled/wrally.exe
[ -f WorldRally_Recompiled/roms/wrally.zip ] || cp roms/wrally.zip WorldRally_Recompiled/roms/
rm -rf build_tmp

echo "Done: WorldRally_Recompiled/wrally.exe"
