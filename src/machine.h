// World Rally machine: 68000 main CPU, DS5002FP protection MCU (8051) with shared RAM, OKI M6295 with
// sample banking and the Gaelco video hardware, wired as in the MAME driver (gaelco/wrally.cpp).
//
//   68000     12 MHz  ROM 000000-0fffff, VRAM 100000-103fff (writes encrypted), scroll 108000,
//                     palette 200000, sprites 440000, I/O 700000, work RAM fec000-feffff (shared)
//   DS5002FP  12 MHz  program in its battery-backed SRAM; MOVX reaches the shared RAM
//   OKI M6295  1 MHz  0x00000-0x2ffff fixed, 0x30000-0x3ffff = one of 16 banks of 64 KiB
//   VBLANK IRQ6 once per frame at 60 Hz
//
// The 68000 runs the statically recompiled program (recomp_cpu.cpp, behind CpuBackend). The 68000 and the
// MCU run interleaved in short slices because they talk through the shared RAM.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "cpu_backend.h"
#include "mcu8051.h"
#include "oki6295.h"
#include "romset.h"
#include "video.h"

enum InputBit : uint32_t {
    IN_P1_UP = 1u << 0,   IN_P1_DOWN = 1u << 1,  IN_P1_LEFT = 1u << 2,  IN_P1_RIGHT = 1u << 3,
    IN_P1_B1 = 1u << 4,   IN_P1_B2 = 1u << 5,    IN_P1_B3 = 1u << 6,     // accelerate, gear shift, (unused)
    IN_P2_UP = 1u << 7,   IN_P2_DOWN = 1u << 8,  IN_P2_LEFT = 1u << 9,  IN_P2_RIGHT = 1u << 10,
    IN_P2_B1 = 1u << 11,  IN_P2_B2 = 1u << 12,   IN_P2_B3 = 1u << 13,
    IN_START1 = 1u << 14, IN_START2 = 1u << 15,
    IN_COIN1 = 1u << 16,  IN_COIN2 = 1u << 17,
    IN_SERVICE = 1u << 18, IN_TEST = 1u << 19,
};

class Machine {
public:
    static constexpr double kRefreshHz = 60.0;
    static constexpr int kLinesPerFrame = 256;
    static constexpr int kVblankLine = 248;          // first line after the visible area
    static constexpr double k68kClock = 12000000.0;  // 24 MHz / 2
    static constexpr double kMcuClock = 12000000.0;  // 24 MHz / 2, 12 clocks per machine cycle
    static constexpr int kSlices = 4;                // 68000/MCU interleave steps per scan line

    Machine();
    bool init(const RomSet& rom);
    const std::string& init_error() const { return init_error_; }   // why init() failed
    void reset();

    // Runs exactly one video frame. The screen is rendered when VBLANK starts.
    void run_frame();

    // CPU introspection
    void cpu_state(CpuState& s) const { cpu_->get_state(s); }
    const char* cpu_name() const { return cpu_->name(); }
    std::string cpu_report() const;

    const uint32_t* framebuffer() const { return fb_; }
    uint64_t frame_count() const { return frame_; }

    // Mono audio at audio_rate(); appends to `out`, then clears the internal buffer.
    void take_audio(std::vector<int16_t>& out);
    static double audio_rate() { return Oki6295::kSampleRate; }

    // pressed inputs (bitmask of InputBit); coin inputs produce a 4 frame impulse
    void set_inputs(uint32_t pressed) { pressed_ = pressed; }
    // Steering for the "Pot Wheel" control configuration: -1 = full left, 0 = centre, +1 = full right.
    // `analog` = true for a stick (used as it is); false: digital left/right, the wheel turns gradually.
    void set_steering(int player, float value, bool analog);
    void set_dsw(uint16_t dsw) { dsw_ = dsw; }

    // ---- bus accessors used by the CPU glue ----
    // `pc` is the address of the accessing instruction (the VRAM encryption needs it)
    uint32_t read8(uint32_t a);
    uint32_t read16(uint32_t a);
    void write8(uint32_t a, uint32_t d, uint32_t pc);
    void write16(uint32_t a, uint32_t d, uint32_t pc);

    // shared RAM as seen by the MCU (MOVX, big-endian bytes, 16 KiB)
    uint8_t mcu_read(uint16_t a) const { return shared_[a & 0x3fff]; }
    void mcu_write(uint16_t a, uint8_t d) {
        if (watch_addr_ && 0xfec000u + (a & 0x3fff) == watch_addr_) watch_mcu(a, d);
        mcu_writes_[a & 0x3fff]++;
        shared_[a & 0x3fff] = d;
    }

    const uint8_t* work_ram() const { return shared_; }   // 0xfec000-0xfeffff, 68000 byte order

    // ---- program ROM patching (cheats that change code) ----
    bool patch_rom(uint32_t addr, int size, uint32_t value);
    // Memory access for the cheat engine: ROM and work RAM only (no I/O side effects).
    uint32_t cheat_read(int size, uint32_t addr) const;
    void cheat_write(int size, uint32_t addr, uint32_t value);
    void set_frame_hook(std::function<void()> f) { frame_hook_ = std::move(f); }
    // debugging: print frame and program counter whenever the 68000 writes this address
    void set_watch_write(uint32_t addr) { watch_addr_ = addr; }
    void poke8(uint32_t addr, uint8_t v) { if (addr >= 0xfec000 && addr < 0xff0000) shared_[addr - 0xfec000] = v; }
    const uint16_t* scroll_regs() const { return vregs_; }
    const uint16_t* vram() const { return vram_; }   // debug: decrypted video RAM (0x2000 words)
    // debug: the whole tilemap of a layer as 1024x512 ARGB picture
    void tilemap_image(int layer, std::vector<uint32_t>& out) const { video_.render_tilemap(vram_, vregs_, palette_, layer, out); }
    uint16_t layer_enable() const { return 0; }

private:
    uint16_t vram_decrypt(uint32_t offset, uint16_t data, uint32_t pc);
    void watch_mcu(uint16_t a, uint8_t d);
    uint16_t in_p1p2() const;
    uint16_t in_system() const;
    void latch_write(int bit, bool value);
    void run_slice(double cycles68);

    RomSet rom_;
    Video video_;
    Mcu8051 mcu_;
    Oki6295 oki_;
    std::unique_ptr<CpuBackend> cpu_;

    uint16_t vram_[0x2000];       // decrypted video RAM
    uint16_t vregs_[4];
    uint16_t palette_[0x2000];
    uint16_t sprites_[0x800];
    uint8_t shared_[0x4000];      // work RAM shared with the MCU (68000 byte order)
    uint32_t fb_[Video::kWidth * Video::kHeight];

    // VRAM encryption state (two halves of a 32-bit write come from the same instruction)
    int32_t crypt_pc_ = -1, crypt_offset_ = -1, crypt_enc_ = -1, crypt_dec_ = -1;

    uint8_t latch_ = 0;           // 74LS259 outputs
    uint8_t analog_[2] = {0, 0};  // pot wheel shift registers
    float wheel_[2] = {0, 0};     // pot wheel positions (-1 .. +1)
    bool gear_ = false;           // gear shift toggle (player 1)
    uint32_t pressed_ = 0, prev_pressed_ = 0;
    int coin_timer_[2] = {0, 0};
    uint16_t dsw_ = 0xffdf;       // MAME defaults (demo sounds on)
    std::vector<uint8_t> rom_orig_;
    std::string init_error_;
    std::function<void()> frame_hook_;
    uint32_t watch_addr_ = 0;

    double budget_68k_ = 0, budget_mcu_ = 0;
    int idle_slices_ = 0;
public:
    uint32_t mcu_writes_[0x4000] = {};   // debug: MCU write count per shared RAM byte
private:
    std::vector<int16_t> audio_;
    double oki_phase_ = 0;
    uint64_t frame_ = 0;
};
