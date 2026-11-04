#include "machine.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

uint8_t mcu_read_cb(void* user, uint16_t a) { return static_cast<Machine*>(user)->mcu_read(a); }
void mcu_write_cb(void* user, uint16_t a, uint8_t d) { static_cast<Machine*>(user)->mcu_write(a, d); }

// DS5002FP power-on contents of MCON and RPCTL (MAME: DS5002FP_SET_MON(0x88), DS5002FP_SET_RPCTL(0x00))
constexpr uint8_t kMcon = 0x88, kRpctl = 0x00;

// result bit 15 = bit b[0] of v ... result bit 0 = bit b[15] of v
int bitswap16(int v, const int (&b)[16]) {
    int r = 0;
    for (int i = 0; i < 16; i++) r = (r << 1) | ((v >> b[i]) & 1);
    return r;
}
inline int bit(int v, int n) { return (v >> n) & 1; }

// Gaelco video RAM encryption (MAME gaelcrpt.cpp), parameters of World Rally
constexpr int kParam1 = 0x1f, kParam2 = 0x522a;

int gaelco_decrypt(int enc_prev, int dec_prev, int enc) {
    static const int kSwap[4][16] = {
        {1, 2, 0, 14, 12, 15, 4, 8, 13, 7, 3, 6, 11, 5, 10, 9},
        {14, 10, 4, 15, 1, 6, 12, 11, 8, 0, 9, 13, 7, 3, 5, 2},
        {2, 13, 15, 1, 12, 8, 14, 4, 6, 0, 9, 5, 10, 7, 3, 11},
        {3, 8, 1, 13, 14, 4, 15, 0, 10, 2, 7, 12, 6, 11, 9, 5},
    };
    static const int kFinal[16] = {2, 6, 0, 11, 14, 12, 7, 10, 5, 4, 8, 3, 9, 1, 13, 15};
    const int swap = (bit(dec_prev, 8) << 1) | bit(dec_prev, 7);
    const int type = (bit(dec_prev, 12) << 1) | bit(dec_prev, 2);
    int res = bitswap16(enc, kSwap[swap]) ^ kParam2;
    int k = 0;
    switch (type) {
    case 0: k = 0x3a; break;   // bits 1, 3, 4, 5
    case 1: k = bit(dec_prev, 0) | bit(dec_prev, 1) << 1 | bit(dec_prev, 1) << 2 | bit(enc_prev, 3) << 3 |
                bit(enc_prev, 8) << 4 | bit(enc_prev, 15) << 5; break;
    case 2: k = bit(enc_prev, 5) | bit(dec_prev, 5) << 1 | bit(enc_prev, 7) << 2 | bit(enc_prev, 3) << 3 |
                bit(enc_prev, 13) << 4 | bit(enc_prev, 14) << 5; break;
    case 3: k = bit(enc_prev, 0) | bit(enc_prev, 9) << 1 | bit(enc_prev, 6) << 2 | bit(dec_prev, 4) << 3 |
                bit(enc_prev, 2) << 4 | bit(dec_prev, 11) << 5; break;
    }
    k ^= kParam1;
    res = (res & 0xffc0) | ((res + k) & 0x003f);
    res ^= kParam1;
    switch (type) {
    case 0: k = bit(enc, 9) | bit(res, 2) << 1 | bit(enc, 5) << 2 | bit(res, 5) << 3 | bit(res, 4) << 4; break;
    case 1: k = bit(dec_prev, 2) | bit(enc_prev, 4) << 1 | bit(dec_prev, 14) << 2 | bit(res, 1) << 3 |
                bit(dec_prev, 12) << 4; break;
    case 2: k = bit(enc_prev, 6) | bit(dec_prev, 6) << 1 | bit(dec_prev, 15) << 2 | bit(res, 0) << 3 |
                bit(dec_prev, 7) << 4; break;
    case 3: k = bit(dec_prev, 2) | bit(dec_prev, 9) << 1 | bit(enc_prev, 5) << 2 | bit(dec_prev, 1) << 3 |
                bit(enc_prev, 10) << 4; break;
    }
    k ^= kParam1;
    res = (res & 0x003f) | ((res + (k << 6)) & 0x07c0) | ((res + (k << 11)) & 0xf800);
    res ^= (kParam1 << 6) | (kParam1 << 11);
    return bitswap16(res, kFinal);
}

}  // namespace

Machine::Machine() {
    std::memset(vram_, 0, sizeof vram_);
    std::memset(vregs_, 0, sizeof vregs_);
    std::memset(palette_, 0, sizeof palette_);
    std::memset(sprites_, 0, sizeof sprites_);
    std::memset(shared_, 0, sizeof shared_);
    std::memset(fb_, 0, sizeof fb_);
}

bool Machine::init(const RomSet& rom) {
    rom_ = rom;
    rom_orig_ = rom.maincpu;
    video_.init(rom_);
    oki_.init(rom_.oki);
    mcu_.init(rom_.mcu, kMcon, kRpctl, mcu_read_cb, mcu_write_cb, this);

    cpu_ = make_recomp_backend(this, rom_.maincpu, init_error_);
    if (!cpu_) {
        std::fprintf(stderr, "recompiled CPU unavailable: %s\n", init_error_.c_str());
        return false;
    }
    reset();
    return true;
}

void Machine::reset() {
    std::memset(vram_, 0, sizeof vram_);
    std::memset(vregs_, 0, sizeof vregs_);
    std::memset(sprites_, 0, sizeof sprites_);
    // the shared RAM keeps its contents (MAME does not clear it either on a soft reset)
    crypt_pc_ = crypt_offset_ = crypt_enc_ = crypt_dec_ = -1;
    latch_ = 0;
    analog_[0] = analog_[1] = 0;
    gear_ = false;
    coin_timer_[0] = coin_timer_[1] = 0;
    prev_pressed_ = 0;
    oki_.reset();
    oki_.set_bank(0);
    mcu_.reset();
    budget_68k_ = budget_mcu_ = 0;
    oki_phase_ = 0;
    audio_.clear();
    frame_ = 0;
    cpu_->reset();
}

void Machine::watch_mcu(uint16_t a, uint8_t d) {
    std::printf("frame %llu: MCU pc %04x writes %02x to %06x\n", (unsigned long long)frame_, mcu_.pc(), d, 0xfec000u + (a & 0x3fff));
}

std::string Machine::cpu_report() const {
    char buf[96];
    std::snprintf(buf, sizeof buf, "; MCU: %llu machine cycles, pc %04x", (unsigned long long)mcu_.total_cycles(), mcu_.pc());
    return cpu_->report() + buf;
}

// ---------------------------------------------------------------------------
// Video RAM encryption: the second word of a 32-bit write (same instruction, next word) is decrypted
// with the first one as key, a single word on its own
// ---------------------------------------------------------------------------
uint16_t Machine::vram_decrypt(uint32_t offset, uint16_t data, uint32_t pc) {
    static const bool log = std::getenv("WRALLY_VRAM_LOG") != nullptr;   // debug
    if (log) std::printf("vram f%llu pc %06x off %04x data %04x %s\n", (unsigned long long)frame_, pc, offset, data,
                         (crypt_pc_ == (int32_t)pc && (int32_t)offset == crypt_offset_ + 1) ? "second" : "first");
    if (crypt_pc_ == (int32_t)pc && (int32_t)offset == crypt_offset_ + 1) {
        crypt_pc_ = 0;
        return (uint16_t)gaelco_decrypt(crypt_enc_, crypt_dec_, data);
    }
    crypt_pc_ = (int32_t)pc;
    crypt_offset_ = (int32_t)offset;
    crypt_enc_ = data;
    crypt_dec_ = gaelco_decrypt(0, 0, data);
    return (uint16_t)crypt_dec_;
}

// ---------------------------------------------------------------------------
// Inputs (all active low unless noted)
// ---------------------------------------------------------------------------
uint16_t Machine::in_p1p2() const {
    uint16_t v = 0xffff;
    auto clr = [&](bool on, uint16_t m) { if (on) v &= (uint16_t)~m; };
    const bool joystick = (dsw_ & 0x0018) == 0x0018;
    if (joystick) {
        clr(pressed_ & IN_P1_UP, 0x0001);
        clr(pressed_ & IN_P1_DOWN, 0x0002);
        clr(pressed_ & IN_P1_RIGHT, 0x0004);
        clr(pressed_ & IN_P1_LEFT, 0x0008);
        clr(pressed_ & IN_P2_UP, 0x0100);
        clr(pressed_ & IN_P2_DOWN, 0x0200);
        clr(pressed_ & IN_P2_RIGHT, 0x0400);
        clr(pressed_ & IN_P2_LEFT, 0x0800);
    }
    clr(gear_, 0x0010);                       // gear shift: a toggle (MAME: active high, reversed)
    clr(pressed_ & IN_P1_B1, 0x0020);
    clr(coin_timer_[0] > 0, 0x0040);
    clr(coin_timer_[1] > 0, 0x0080);
    clr(pressed_ & IN_P2_B2, 0x1000);
    clr(pressed_ & IN_P2_B1, 0x2000);
    clr(pressed_ & IN_START1, 0x4000);
    clr(pressed_ & IN_START2, 0x8000);
    return v;
}

uint16_t Machine::in_system() const {
    uint16_t v = 0xfff3;
    if (pressed_ & IN_SERVICE) v &= ~0x0001;
    if (pressed_ & IN_TEST) v &= ~0x0002;
    if (analog_[0] & 0x80) v |= 0x0004;       // pot wheel serial bits (active high)
    if (analog_[1] & 0x80) v |= 0x0008;
    return v;
}

void Machine::set_steering(int player, float value, bool analog) {
    if (player < 0 || player > 1) return;
    float& w = wheel_[player];
    value = std::clamp(value, -1.0f, 1.0f);
    if (analog) { w = value; return; }
    // keys: turn by about a quarter of the range per 1/10 s, return to the centre when released
    const float step = 0.15f;
    const float target = value;
    if (w < target) w = std::min(target, w + step);
    else if (w > target) w = std::max(target, w - step);
}

// 74LS259: 0/1 coin lockout, 2/3 coin counter, 4 sound mute, 5 flip screen, 6 ADC enable, 7 ADC clock
void Machine::latch_write(int b, bool value) {
    const bool old = (latch_ >> b) & 1;
    static const bool log = std::getenv("WRALLY_LATCH_LOG") != nullptr;   // debug
    if (log && old != value) std::printf("frame %llu: latch bit %d = %d\n", (unsigned long long)frame_, b, (int)value);
    latch_ = (uint8_t)(value ? latch_ | (1 << b) : latch_ & ~(1 << b));
    if (old == value) return;                                       // the outputs react to changes only
    if (b == 6 && !value) {                                         // ADC enable: load the pot wheel positions
        // MAME: 0x00-0xff, centre 0x8a, reversed (turning right lowers the value)
        for (int p = 0; p < 2; p++) {
            const float w = wheel_[p];
            const int v = w >= 0 ? (int)(0x8a - w * 0x8a + 0.5f) : (int)(0x8a - w * 0x75 + 0.5f);
            analog_[p] = (uint8_t)std::clamp(v, 0, 255);
        }
    }
    if (b == 7 && !value) { analog_[0] <<= 1; analog_[1] <<= 1; }  // ADC clock: next bit
}

// ---------------------------------------------------------------------------
// 68000 bus
// ---------------------------------------------------------------------------
uint32_t Machine::read16(uint32_t a) {
    a &= 0xfffffe;
    if (a < 0x100000) return (uint32_t)(rom_.maincpu[a] << 8 | rom_.maincpu[a + 1]);
    if (a >= 0xfec000 && a < 0xff0000) { const uint32_t o = a - 0xfec000; return (uint32_t)(shared_[o] << 8 | shared_[o + 1]); }
    if (a >= 0x100000 && a < 0x104000) return vram_[(a - 0x100000) >> 1];
    if (a >= 0x108000 && a < 0x108008) return vregs_[(a - 0x108000) >> 1];
    if (a >= 0x200000 && a < 0x204000) return palette_[(a - 0x200000) >> 1];
    if (a >= 0x440000 && a < 0x441000) return sprites_[(a - 0x440000) >> 1];
    switch (a) {
    case 0x700000: return dsw_;
    case 0x700002: return in_p1p2();
    case 0x700004: return 0x00ff;            // optical wheel (not emulated) + unused bits
    case 0x700008: return in_system();
    case 0x70000e: return 0xff00 | oki_.read();
    default: break;
    }
    return 0;
}

uint32_t Machine::read8(uint32_t a) {
    const uint32_t w = read16(a);
    return (a & 1) ? (w & 0xff) : (w >> 8);
}

void Machine::write16(uint32_t a, uint32_t d, uint32_t pc) {
    a &= 0xfffffe;
    d &= 0xffff;
    if (watch_addr_ && (a == (watch_addr_ & ~1u)))
        std::printf("frame %llu: pc %06x writes %04x to %06x\n", (unsigned long long)frame_, pc, d, a);
    if (a >= 0xfec000 && a < 0xff0000) {
        const uint32_t o = a - 0xfec000;
        shared_[o] = (uint8_t)(d >> 8);
        shared_[o + 1] = (uint8_t)d;
        return;
    }
    if (a >= 0x100000 && a < 0x104000) {
        const uint32_t off = (a - 0x100000) >> 1;
        vram_[off] = vram_decrypt(off, (uint16_t)d, pc);
        return;
    }
    if (a >= 0x108000 && a < 0x108008) { vregs_[(a - 0x108000) >> 1] = (uint16_t)d; return; }
    if (a >= 0x200000 && a < 0x204000) { palette_[(a - 0x200000) >> 1] = (uint16_t)d; return; }
    if (a >= 0x440000 && a < 0x441000) { sprites_[(a - 0x440000) >> 1] = (uint16_t)d; return; }
    if (a >= 0x700000 && a < 0x700080) write8(a + 1, d & 0xff, pc);   // the I/O sits on the low byte
}

void Machine::write8(uint32_t a, uint32_t d, uint32_t pc) {
    a &= 0xffffff;
    d &= 0xff;
    if (a >= 0xfec000 && a < 0xff0000) {
        if (watch_addr_ && a == watch_addr_)
            std::printf("frame %llu: pc %06x writes %02x to %06x\n", (unsigned long long)frame_, pc, d, a);
        shared_[a - 0xfec000] = (uint8_t)d;
        return;
    }
    if (a >= 0x100000 && a < 0x104000) {   // byte write: the byte is on both halves of the data bus
        const uint32_t off = (a - 0x100000) >> 1;
        const uint16_t dec = vram_decrypt(off, (uint16_t)(d << 8 | d), pc);
        vram_[off] = (a & 1) ? (uint16_t)((vram_[off] & 0xff00) | (dec & 0x00ff)) : (uint16_t)((vram_[off] & 0x00ff) | (dec & 0xff00));
        return;
    }
    auto merge = [&](uint16_t& w) { w = (a & 1) ? (uint16_t)((w & 0xff00) | d) : (uint16_t)((w & 0x00ff) | d << 8); };
    if (a >= 0x108000 && a < 0x108008) { merge(vregs_[(a - 0x108000) >> 1]); return; }
    if (a >= 0x200000 && a < 0x204000) { merge(palette_[(a - 0x200000) >> 1]); return; }
    if (a >= 0x440000 && a < 0x441000) { merge(sprites_[(a - 0x440000) >> 1]); return; }
    if ((a & 0xffff8f) == 0x70000b) { latch_write((int)((a >> 4) & 7), d & 1); return; }
    static const bool oki_log = std::getenv("WRALLY_OKI_LOG") != nullptr;   // debug: sound commands
    if (a == 0x70000d) {
        if (oki_log) std::printf("frame %llu: oki bank %d\n", (unsigned long long)frame_, (int)(d & 0x0f));
        oki_.set_bank((int)d);
        return;
    }
    if (a == 0x70000f) {
        if (oki_log) std::printf("frame %llu: oki %02x\n", (unsigned long long)frame_, d);
        oki_.write((uint8_t)d);
        return;
    }
}

// ---------------------------------------------------------------------------
// Scheduling: per scan line kSlices slices of 68000 + MCU + sound
// ---------------------------------------------------------------------------
void Machine::run_slice(double cycles68) {
    budget_68k_ += cycles68;
    if (budget_68k_ >= 1) budget_68k_ -= cpu_->execute((int)budget_68k_);
    static const double mcu_scale = std::getenv("WRALLY_MCU_SCALE") ? std::atof(std::getenv("WRALLY_MCU_SCALE")) : 1.0;   // debug
    budget_mcu_ += cycles68 * mcu_scale * (kMcuClock / 12.0) / k68kClock;
    if (budget_mcu_ >= 1) budget_mcu_ -= mcu_.run((int)budget_mcu_);
    oki_phase_ += cycles68 * Oki6295::kSampleRate / k68kClock;
    while (oki_phase_ >= 1.0) {
        oki_phase_ -= 1.0;
        audio_.push_back((int16_t)std::clamp(oki_.generate(), -32768, 32767));
    }
}

void Machine::take_audio(std::vector<int16_t>& out) {
    out.insert(out.end(), audio_.begin(), audio_.end());
    audio_.clear();
}

void Machine::run_frame() {
    // coin impulse: 4 frames after a press; gear shift toggles on each press
    const uint32_t rising = pressed_ & ~prev_pressed_;
    if (rising & IN_COIN1) coin_timer_[0] = 4;
    if (rising & IN_COIN2) coin_timer_[1] = 4;
    if (rising & IN_P1_B2) gear_ = !gear_;
    prev_pressed_ = pressed_;

    // debug: WRALLY_SLICES = interleave steps per line, WRALLY_CPU_SCALE = 68000 speed factor
    static const int slices = std::getenv("WRALLY_SLICES") ? std::max(1, std::atoi(std::getenv("WRALLY_SLICES"))) : kSlices;
    static const double scale = std::getenv("WRALLY_CPU_SCALE") ? std::atof(std::getenv("WRALLY_CPU_SCALE")) : 1.0;
    const double per_slice = k68kClock * scale / kRefreshHz / kLinesPerFrame / slices;
    for (int line = 0; line < kLinesPerFrame; line++) {
        if (line == kVblankLine) {
            video_.render(vram_, vregs_, sprites_, palette_, fb_);   // screen update at the start of VBLANK
            cpu_->set_irq(6);                                        // irq6_line_hold
        }
        for (int s = 0; s < slices; s++) {
            run_slice(per_slice);
            static const bool idle_log = std::getenv("WRALLY_IDLE_LOG") != nullptr;   // debug: time in the wait loop
            if (idle_log) {
                CpuState st;
                cpu_->get_state(st);
                const uint32_t pc = st.pc & 0xffffff;
                idle_slices_ += (pc >= 0x33e6 && pc < 0x33ee) ? 1 : 0;
                if (frame_ >= 2950 && frame_ < 3050) std::printf("pcsample %06x\n", pc);
                if (line == kLinesPerFrame - 1 && s == slices - 1) {
                    std::printf("idle f%llu %d%%\n", (unsigned long long)frame_, idle_slices_ * 100 / (kLinesPerFrame * slices));
                    idle_slices_ = 0;
                }
            }
        }
    }
    if (frame_hook_) frame_hook_();
    for (int& t : coin_timer_)
        if (t > 0) t--;
    frame_++;
}

// ---------------------------------------------------------------------------
// Cheats
// ---------------------------------------------------------------------------
uint32_t Machine::cheat_read(int size, uint32_t a) const {
    a &= 0xffffff;
    uint32_t v = 0;
    for (int i = 0; i < size; i++) {
        const uint32_t b = a + i;
        uint8_t byte = 0;
        if (b < 0x100000) byte = rom_.maincpu[b];
        else if (b >= 0xfec000 && b < 0xff0000) byte = shared_[b - 0xfec000];
        v = (v << 8) | byte;
    }
    return v;
}

void Machine::cheat_write(int size, uint32_t a, uint32_t value) {
    a &= 0xffffff;
    if (a < 0x100000) {
        patch_rom(a, size, value);
        return;
    }
    for (int i = size - 1; i >= 0; i--) {
        const uint32_t b = a + i;
        if (b >= 0xfec000 && b < 0xff0000) shared_[b - 0xfec000] = (uint8_t)value;
        value >>= 8;
    }
}

bool Machine::patch_rom(uint32_t a, int size, uint32_t value) {
    a &= 0xffffff;
    bool changed = false;
    for (int i = size - 1; i >= 0; i--) {
        const uint32_t b = a + i;
        if (b < rom_.maincpu.size() && rom_.maincpu[b] != (uint8_t)value) {
            rom_.maincpu[b] = (uint8_t)value;
            changed = true;
        }
        value >>= 8;
    }
    if (changed) {
        std::vector<std::pair<uint32_t, uint32_t>> diff;   // ranges that differ from the original program
        for (uint32_t i = 0; i < rom_.maincpu.size(); i++) {
            if (rom_.maincpu[i] == rom_orig_[i]) continue;
            uint32_t j = i;
            while (j < rom_.maincpu.size() && rom_.maincpu[j] != rom_orig_[j]) j++;
            diff.push_back({i, j});
            i = j;
        }
        cpu_->code_changed(diff);
    }
    return changed;
}
