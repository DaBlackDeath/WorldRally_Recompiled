#!/bin/bash
# Generates the recompiled program from YOUR ROM. The generated code is a translation of the game's
# program, so it is not shipped with the project.
#
# usage (from the project root):
#     bash tools/recomp_pipeline.sh roms/wrally.zip
# needs: python3 (no extra packages). Compiling the generated code takes a few minutes (go.sh).
#
# There is no execution trace for World Rally: the generator finds the code by a static analysis
# (reset/exception vectors, branches, constants and jump tables that point to code). Entry points it
# cannot find (computed jumps) are listed in data/entries_wrally.txt; the game adds the ones it meets
# to that file when it runs with  WRALLY_DISCOVER=1  (see src/recomp_cpu.cpp).
set -e
ROM=${1:-roms/wrally.zip}
mkdir -p work generated
echo "== 1. extract the 68000 program image"
python3 tools/dump_prg.py "$ROM" work/prg.bin
echo "== 2. find the code and translate instructions and basic blocks"
python3 tools/gen_recomp.py work/prg.bin static data/m68k_cycles.bin \
        work/recomp_insns.inc --blocks work/recomp_blocks.inc \
        --entries data/entries_wrally.txt --patchable data/patchable_wrally.txt --report work/report.txt
# replace the files only when they changed (compiling them takes minutes)
for f in recomp_insns.inc recomp_blocks.inc; do
    cmp -s work/$f generated/$f || cp work/$f generated/$f
done
rm -rf work
echo "done: generated/recomp_insns.inc, generated/recomp_blocks.inc"
