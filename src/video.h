// World Rally video hardware (Gaelco): two 64x32 tilemaps of 16x16 tiles, sprites, xBRG_444 palette.
//
// Follows wrally_state::screen_update and gaelco_wrally_sprites_device in MAME. The screen bitmap is
// 1024x512 like the tilemaps; the visible area is x 8..375, y 16..247 (368x232). Only that area is drawn.
//
// Draw order (lowest first):
//   1. layer 1, tiles with priority 0, opaque
//   2. layer 0, priority 0, pens 1-7      3. layer 0, priority 0, pens 8-15
//   4. layer 1, priority 1, pen 0 transparent
//   5. layer 0, priority 1, pens 1-7      6. sprites with priority 0
//   7. layer 0, priority 1, pens 8-15     8. sprites with priority 1
// Sprites with the "colour effect" bit darken/lighten what is below them by switching to one of the
// palette banks 1..7 (shadows).
#pragma once

#include <cstdint>
#include <vector>

#include "romset.h"

class Video {
public:
    static constexpr int kWidth = 368;
    static constexpr int kHeight = 232;
    static constexpr int kVisX = 8, kVisY = 16;   // first visible pixel of the 1024x512 bitmap

    void init(const RomSet& rom);

    // vram:    0x2000 words (decrypted), layer 0 = words 0x0000-0x0fff, layer 1 = 0x1000-0x1fff
    // vregs:   4 scroll words: [0] y0, [1] x0, [2] y1, [3] x1
    // sprites: 0x800 words of sprite RAM
    // palette: 0x2000 words (xxxxBBBBRRRRGGGG)
    // argb:    kWidth*kHeight output pixels (0xAARRGGBB)
    void render(const uint16_t* vram, const uint16_t* vregs, const uint16_t* sprites, const uint16_t* palette,
                uint32_t* argb);

    // debug: the whole 1024x512 tilemap of a layer (opaque) with the visible window outlined, ARGB
    void render_tilemap(const uint16_t* vram, const uint16_t* vregs, const uint16_t* palette, int layer,
                        std::vector<uint32_t>& out) const;

private:
    // which pixels of a tile layer to draw
    enum Pens { kAll, kOpaque, kLow, kHigh };   // kAll: pen 0 transparent; kLow: pens 1-7; kHigh: pens 8-15
    void draw_layer(const uint16_t* vram, int layer, int scrollx, int scrolly, int category, Pens pens);
    void draw_sprites(const uint16_t* sprites);
    void mix_sprites(int priority);

    std::vector<uint8_t> gfx_;          // 16384 16x16 tiles, 1 byte per pixel (shared by tiles and sprites)
    uint16_t pix_[kWidth * kHeight];    // palette index per visible pixel
    uint16_t spr_[kWidth * kHeight];    // sprite buffer: ssss --ez PPPP pppp (as in MAME)
};
