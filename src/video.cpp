#include "video.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr int kTiles = 0x4000;

// xxxxBBBBRRRRGGGG -> 0xffRRGGBB
uint32_t to_argb(uint16_t c) {
    const uint32_t b = (c >> 8) & 0x0f, r = (c >> 4) & 0x0f, g = c & 0x0f;
    return 0xff000000u | (r * 0x11) << 16 | (g * 0x11) << 8 | (b * 0x11);
}

}  // namespace

// Tile layout (MAME wrally_tilelayout16): 16x16, 4 bpp, 64 bytes per tile and half of the ROM.
// Planes (most significant first): second half +8, second half +0, first half +8, first half +0.
// Pixel x 0-7 at bits 0-7 of a row, x 8-15 at bit 256; rows are 16 bits apart. Bit 0 = MSB of a byte.
void Video::init(const RomSet& rom) {
    gfx_.assign((size_t)kTiles * 256, 0);
    const uint8_t* g = rom.gfx.data();
    const uint32_t half_bits = (uint32_t)(rom.gfx.size() / 2) * 8;
    auto bit = [&](uint32_t pos) { return (g[pos >> 3] >> (7 - (pos & 7))) & 1; };
    const uint32_t planes[4] = {half_bits + 8, half_bits + 0, 8, 0};
    for (int t = 0; t < kTiles; t++) {
        const uint32_t base = (uint32_t)t * 512;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                const uint32_t off = base + (uint32_t)y * 16 + (x < 8 ? (uint32_t)x : 256 + (uint32_t)(x - 8));
                int v = 0;
                for (int p = 0; p < 4; p++) v = (v << 1) | bit(planes[p] + off);
                gfx_[(size_t)t * 256 + y * 16 + x] = (uint8_t)v;
            }
    }
}

// Tile format: word 0 = code (bits 0-13); word 1 = colour (0-4), priority (5), flip x (6), flip y (7).
// (The table in MAME's comment swaps the flip bits; its code - TILE_FLIPYX((data2 >> 6) & 3) - has
// bit 6 = TILE_FLIPX and bit 7 = TILE_FLIPY, and that is what the game data needs.)
void Video::draw_layer(const uint16_t* vram, int layer, int scrollx, int scrolly, int category, Pens pens) {
    const uint16_t* map = vram + (layer << 12);
    for (int y = 0; y < kHeight; y++) {
        const int ty = (y + kVisY + scrolly) & 511;
        uint16_t* dst = &pix_[y * kWidth];
        for (int x = 0; x < kWidth; x++) {
            const int tx = (x + kVisX + scrollx) & 1023;
            const int index = (ty >> 4) * 64 + (tx >> 4);
            const uint16_t d0 = map[index * 2], d1 = map[index * 2 + 1];
            if (((d1 >> 5) & 1) != category) continue;
            int px = tx & 15, py = ty & 15;
            if (d1 & 0x40) px = 15 - px;
            if (d1 & 0x80) py = 15 - py;
            const int pen = gfx_[(size_t)(d0 & 0x3fff) * 256 + py * 16 + px];
            switch (pens) {
            case kAll: if (pen == 0) continue; break;
            case kOpaque: break;
            case kLow: if (pen == 0 || pen >= 8) continue; break;
            case kHigh: if (pen < 8) continue; break;
            }
            dst[x] = (uint16_t)((d1 & 0x1f) * 16 + pen);
        }
    }
}

// Sprite format (4 words, entries from word 3 to 0x7fc):
//   0: y (0-7), flip x (14), flip y (15)    2: x (0-9), colour (10-13), colour effect (14)    3: code (0-13)
void Video::draw_sprites(const uint16_t* s) {
    std::memset(spr_, 0, sizeof spr_);
    static int frame = 0;   // debug: WRALLY_SPR_DUMP=N prints the sprite list of rendered frame N
    static const int dump_at = std::getenv("WRALLY_SPR_DUMP") ? std::atoi(std::getenv("WRALLY_SPR_DUMP")) : -1;
    if (frame++ == dump_at)
        for (int i = 3; i < (0x1000 - 6) / 2; i += 4)
            std::printf("spr %03x: %04x %04x %04x %04x\n", (i - 3) / 4, s[i], s[i + 1], s[i + 2], s[i + 3]);
    for (int i = 3; i < (0x1000 - 6) / 2; i += 4) {
        const uint16_t* e = s + i;
        const int sx = e[2] & 0x3ff;
        const int sy = (240 - (e[0] & 0xff)) & 0xff;
        const int number = e[3] & 0x3fff;
        const int colr = (e[2] & 0x7c00) >> 10;
        const bool effect = (colr >> 4) & 1;
        const int color = colr & 0x0f;
        const int attr = (e[0] & 0xfe00) >> 9;
        static const bool all_top = std::getenv("WRALLY_SPR_TOP") != nullptr;   // debug
        const int high = (all_top || number >= 0x3700) ? 1 : 0;   // MAME's guess for the priority
        const bool xflip = (attr >> 5) & 1, yflip = (attr >> 6) & 1;
        const uint8_t* src = &gfx_[(size_t)number * 256];
        for (int py = 0; py < 16; py++) {
            const int Y = ((sy + py) & 0x1ff) - kVisY;
            if (Y < 0 || Y >= kHeight) continue;
            const uint8_t* row = src + (yflip ? 15 - py : py) * 16;
            for (int px = 0; px < 16; px++) {
                const int X = ((((sx + px) & 0x3ff) - 0x0f) & 0x3ff) - kVisX;
                if (X < 0 || X >= kWidth) continue;
                const int pen = row[xflip ? 15 - px : px];
                uint16_t& p = spr_[Y * kWidth + X];
                if (!effect) {
                    if (pen) p = (uint16_t)(pen | color << 4 | high << 8);
                } else {
                    if (pen < 8) continue;   // pens 8-15 choose a palette bank for what is below
                    if (p != 0) p = (uint16_t)(p | (pen - 8) << 12 | 0x200);
                    else p = (uint16_t)((pen - 8) << 12 | high << 8 | 0x200);
                }
            }
        }
    }
}

void Video::render_tilemap(const uint16_t* vram, const uint16_t* vregs, const uint16_t* palette, int layer,
                           std::vector<uint32_t>& out) const {
    out.assign(1024 * 512, 0);
    const uint16_t* map = vram + (layer << 12);
    for (int ty = 0; ty < 512; ty++)
        for (int tx = 0; tx < 1024; tx++) {
            const int index = (ty >> 4) * 64 + (tx >> 4);
            const uint16_t d0 = map[index * 2], d1 = map[index * 2 + 1];
            int px = tx & 15, py = ty & 15;
            if (d1 & 0x40) px = 15 - px;
            if (d1 & 0x80) py = 15 - py;
            const int pen = gfx_[(size_t)(d0 & 0x3fff) * 256 + py * 16 + px];
            out[ty * 1024 + tx] = to_argb(palette[((d1 & 0x1f) * 16 + pen) & 0x1fff]);
        }
    const int sx = (layer ? vregs[3] : vregs[1] + 4) + kVisX, sy = (layer ? vregs[2] : vregs[0]) + kVisY;
    for (int i = 0; i < kWidth; i++) {
        out[((sy) & 511) * 1024 + ((sx + i) & 1023)] = 0xffff00ff;
        out[((sy + kHeight - 1) & 511) * 1024 + ((sx + i) & 1023)] = 0xffff00ff;
    }
    for (int j = 0; j < kHeight; j++) {
        out[((sy + j) & 511) * 1024 + (sx & 1023)] = 0xffff00ff;
        out[((sy + j) & 511) * 1024 + ((sx + kWidth - 1) & 1023)] = 0xffff00ff;
    }
}

// bits of a sprite pixel: ssss --ez PPPP pppp (s shadow bank, e shadow, z priority, P colour, p pen)
void Video::mix_sprites(int priority) {
    for (int y = 0; y < kHeight - 1; y++)        // MAME leaves out the last line and column
        for (int x = 0; x < kWidth - 1; x++) {
            const uint16_t v = spr_[y * kWidth + x];
            if (!v || ((v >> 8) & 1) != priority) continue;
            uint16_t& d = pix_[y * kWidth + x];
            const int pen = v & 0xff;
            if (!(v & 0x200)) d = (uint16_t)(pen + 0x200);
            else if (pen) d = (uint16_t)(pen + 0x200 + ((v >> 12) << 10));
            else d = (uint16_t)((d & 0x3ff) + ((v >> 12) << 10));
        }
}

void Video::render(const uint16_t* vram, const uint16_t* vregs, const uint16_t* sprites, const uint16_t* palette,
                   uint32_t* argb) {
    std::memset(pix_, 0, sizeof pix_);
    draw_sprites(sprites);
    static int add_x = 0, add_y = 0;   // debug: WRALLY_SCROLL_ADD=x,y
    static const bool parsed = [] { if (const char* e = std::getenv("WRALLY_SCROLL_ADD")) std::sscanf(e, "%d,%d", &add_x, &add_y); return true; }();
    (void)parsed;
    const int sy0 = vregs[0] + add_y, sx0 = vregs[1] + 4 + add_x, sy1 = vregs[2] + add_y, sx1 = vregs[3] + add_x;
    // debug: WRALLY_LAYERS = bit 0 layer 1, bit 1 layer 0, bit 2 sprites (default all)
    static const int mask = std::getenv("WRALLY_LAYERS") ? std::atoi(std::getenv("WRALLY_LAYERS")) : 7;
    if (mask & 1) draw_layer(vram, 1, sx1, sy1, 0, kOpaque);
    if (mask & 2) draw_layer(vram, 0, sx0, sy0, 0, kLow);
    if (mask & 2) draw_layer(vram, 0, sx0, sy0, 0, kHigh);
    if (mask & 1) draw_layer(vram, 1, sx1, sy1, 1, kAll);
    if (mask & 2) draw_layer(vram, 0, sx0, sy0, 1, kLow);
    if (mask & 4) mix_sprites(0);
    if (mask & 2) draw_layer(vram, 0, sx0, sy0, 1, kHigh);
    if (mask & 4) mix_sprites(1);
    for (int i = 0; i < kWidth * kHeight; i++) argb[i] = to_argb(palette[pix_[i] & 0x1fff]);
}
