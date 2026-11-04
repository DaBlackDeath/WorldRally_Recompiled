// World Rally (Gaelco, 1993) - ROM set loading
//
// ROM names, sizes, CRCs and the layout of the memory regions follow the
// MAME driver (src/mame/gaelco/wrally.cpp, set "wrally").
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct RomSet {
    std::vector<uint8_t> maincpu;   // 0x100000 68000 program, already in 68k byte order
    std::vector<uint8_t> mcu;       // 0x8000   DS5002FP program / battery-backed SRAM (8051 code)
    std::vector<uint8_t> gfx;       // 0x200000 16x16 tiles and sprites, 4 bpp (two planes per half)
    std::vector<uint8_t> oki;       // 0x100000 OKI M6295 samples (0x30000-0x3ffff banked in 64 KiB steps)
    std::string set_name;
    std::string description;
};

// Only the set "wrally" is supported: the recompiled program is a translation of its 68000 code.
// `paths` is a list of .zip files or directories searched in order (a merged zip with clones works too).
// Within a zip/dir a file is looked up as "<name>" and as "wrally/<name>".
// CRC mismatches only produce warnings (appended to `warnings`).
bool load_romset(const std::vector<std::string>& paths, RomSet& out, std::string& error, std::string& warnings);
