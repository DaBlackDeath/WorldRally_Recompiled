#include "mcu8051.h"

#include <cstdio>
#include <cstdlib>

namespace {

// machine cycles per opcode (Intel MCS-51 instruction set table)
const uint8_t kCycles[256] = {
//  0  1  2  3  4  5  6  7  8  9  A  B  C  D  E  F
    1, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 0
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 1
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 2
    2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 3
    2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 4
    2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 5
    2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 6
    2, 2, 2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 7
    2, 2, 2, 2, 4, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // 8
    2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 9
    2, 2, 1, 2, 4, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // A
    2, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // B
    2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // C
    2, 2, 1, 1, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2,  // D
    2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // E
    2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // F
};

// SFR addresses
enum : uint8_t {
    P0 = 0x80, SP = 0x81, DPL = 0x82, DPH = 0x83, PCON = 0x87, TCON = 0x88, TMOD = 0x89,
    TL0 = 0x8a, TL1 = 0x8b, TH0 = 0x8c, TH1 = 0x8d, P1 = 0x90, SCON = 0x98, SBUF = 0x99, P2 = 0xa0,
    IE = 0xa8, P3 = 0xb0, IP = 0xb8, CRCR = 0xc1, MCON = 0xc6, TA = 0xc7, PSW = 0xd0, RPCTL = 0xd8,
    ACC = 0xe0, B = 0xf0,
};

int parity(uint8_t v) {
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return v & 1;
}

}  // namespace

void Mcu8051::init(const std::vector<uint8_t>& sram, uint8_t mcon, uint8_t rpctl, ReadFn rd, WriteFn wr, void* user) {
    sram_ = sram;
    sram_.resize(0x8000, 0);
    mcon_init_ = mcon;
    rpctl_init_ = rpctl;
    rd_ = rd;
    wr_ = wr;
    user_ = user;
    reset();
}

void Mcu8051::reset() {
    for (uint8_t& b : sfr_) b = 0;
    sfr_[P0 - 0x80] = sfr_[P1 - 0x80] = sfr_[P2 - 0x80] = sfr_[P3 - 0x80] = 0xff;
    sp() = 7;
    pc_ = 0;
    mcon_ = mcon_init_;
    rpctl_ = rpctl_init_ & 0x01;   // EXBS, AE, IBI, DMA and RPCON are cleared by every reset
    range_ = ((mcon_ >> 3) & 1) << 1 | (rpctl_ & 1);
    ta_ = 0;
    ta_window_ = 0;
    pcon_ = 0;
    crcr_ = 0x80;
    in_service_ = 0;
    irq_delay_ = false;
}

// ---- external data memory (DS5002FP partitioned mode) ----

bool Mcu8051::to_sram(uint16_t a) const {
    static const uint16_t kRanges[4] = {0x1fff, 0x3fff, 0x7fff, 0xffff};
    static const uint32_t kPartitions[16] = {0x0000, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000,
                                             0x8000, 0x9000, 0xa000, 0xb000, 0xc000, 0xd000, 0xe000, 0x10000};
    if (mcon_ & 0x04) return false;          // PES: peripherals on the byte-wide bus (not used by the game)
    if (mcon_ & 0x02) return false;          // PM = 1: non-partitioned, everything on the expanded bus
    if (rpctl_ & 0x20) return false;         // EXBS: expanded bus selected
    return a >= kPartitions[mcon_ >> 4] && a <= kRanges[range_];
}

uint8_t Mcu8051::xread(uint16_t a) {
    if (to_sram(a)) return sram_[a & 0x7fff];
    return rd_(user_, a);
}

void Mcu8051::xwrite(uint16_t a, uint8_t d) {
    if (to_sram(a)) { sram_[a & 0x7fff] = d; return; }
    wr_(user_, a, d);
}

// ---- internal data memory and SFRs ----

uint8_t Mcu8051::sfr_read(uint8_t a) {
    switch (a) {
    case PSW: return (uint8_t)((psw() & 0xfe) | parity(acc()));
    case PCON: return pcon_;
    case MCON: return mcon_;
    case TA: return ta_;
    case RPCTL: return (uint8_t)((rpctl_ & 0x3f) | 0x80);   // RNR: a random number is always ready
    case CRCR: return crcr_;
    case 0xcf: return (uint8_t)(total_ * 0x9e37 >> 3);      // RNR: random number register
    default: return sfr_[a - 0x80];
    }
}

uint64_t g_mcu_sfr_writes[128];

void Mcu8051::sfr_write(uint8_t a, uint8_t d) {
    g_mcu_sfr_writes[a - 0x80]++;
    // registers protected by the timed access sequence (0xAA, 0x55 to TA within 4 machine cycles)
    auto protect = [&](uint8_t& val, uint8_t ta_mask, uint8_t mask) {
        if (ta_window_ > 0 && ta_ == 0x55) ta_mask = 0xff;
        const uint8_t v = (uint8_t)((val & ~ta_mask) | (d & ta_mask));
        val = (uint8_t)((val & ~mask) | (v & mask));
    };
    static const bool log = std::getenv("WRALLY_MCU_STATS") != nullptr;
    if (log && (a == PCON || a == MCON || a == RPCTL || a == CRCR || a == TA))
        std::printf("mcu pc %04x writes %02x to SFR %02x (ta %02x window %d)\n", pc_, d, a, ta_, ta_window_);
    switch (a) {
    case PCON: protect(pcon_, 0xb9, 0xff); return;
    case MCON: protect(mcon_, 0x0f, 0xf7); if (log) std::printf("  -> MCON %02x\n", mcon_); return;
    case RPCTL: protect(rpctl_, 0xef, 0x3e); if (log) std::printf("  -> RPCTL %02x\n", rpctl_); return;
    case CRCR: protect(crcr_, 0xff, 0x0f); return;
    case IP: protect(sfr_[IP - 0x80], 0x7f, 0xff); irq_delay_ = true; return;
    case TA:
        if (d == 0xaa && ta_window_ == 0) ta_window_ = 6;
        ta_ = d;
        return;
    case IE: irq_delay_ = true; break;
    case SBUF: sfr_[SCON - 0x80] |= 0x02; break;   // nothing is connected: the byte is "sent" at once (TI)
    default: break;
    }
    sfr_[a - 0x80] = d;
}

uint8_t Mcu8051::dread(uint8_t a) { return a < 0x80 ? iram_[a] : sfr_read(a); }
void Mcu8051::dwrite(uint8_t a, uint8_t d) {
    if (a < 0x80) iram_[a] = d;
    else sfr_write(a, d);
}

bool Mcu8051::bit_read(uint8_t b) {
    const uint8_t byte = b < 0x80 ? iram_[0x20 + (b >> 3)] : sfr_read(b & 0xf8);
    return (byte >> (b & 7)) & 1;
}

void Mcu8051::bit_write(uint8_t b, bool v) {
    const uint8_t m = (uint8_t)(1 << (b & 7));
    if (b < 0x80) {
        uint8_t& byte = iram_[0x20 + (b >> 3)];
        byte = (uint8_t)(v ? byte | m : byte & ~m);
    } else {
        const uint8_t a = b & 0xf8;
        const uint8_t byte = a == PSW ? psw() : sfr_read(a);   // ports: the latch (read-modify-write)
        sfr_write(a, (uint8_t)(v ? byte | m : byte & ~m));
    }
}

// ---- arithmetic ----

void Mcu8051::add(uint8_t v, bool carry) {
    const int c = carry ? 1 : 0;
    const int a = acc();
    const int r = a + v + c;
    uint8_t p = psw() & ~(0x80 | 0x40 | 0x04);
    if (r > 0xff) p |= 0x80;
    if ((a & 0x0f) + (v & 0x0f) + c > 0x0f) p |= 0x40;
    if ((~(a ^ v) & (a ^ r)) & 0x80) p |= 0x04;
    psw() = p;
    acc() = (uint8_t)r;
}

void Mcu8051::subb(uint8_t v) {
    const int c = cy() ? 1 : 0;
    const int a = acc();
    const int r = a - v - c;
    uint8_t p = psw() & ~(0x80 | 0x40 | 0x04);
    if (r < 0) p |= 0x80;
    if ((a & 0x0f) - (v & 0x0f) - c < 0) p |= 0x40;
    if (((a ^ v) & (a ^ r)) & 0x80) p |= 0x04;
    psw() = p;
    acc() = (uint8_t)r;
}

// ---- timers and interrupts ----

void Mcu8051::timers(int cycles) {
    if (ta_window_ > 0 && (ta_window_ -= cycles) <= 0) { ta_window_ = 0; ta_ = 0; }
    const uint8_t tmod = sfr_[TMOD - 0x80];
    uint8_t& tcon = sfr_[TCON - 0x80];
    const bool t0_split = (tmod & 0x03) == 3;   // timer 0 in mode 3: TH0 is a second 8 bit timer on TR1/TF1
    for (int t = 0; t < 2; t++) {
        const int mode = (tmod >> (4 * t)) & 3;
        if (tmod & (0x04 << (4 * t))) continue;            // counter input: nothing connected
        const bool run = tcon & (t ? 0x40 : 0x10);
        uint8_t& tl = sfr_[(t ? TL1 : TL0) - 0x80];
        uint8_t& th = sfr_[(t ? TH1 : TH0) - 0x80];
        const uint8_t tf = (t && !t0_split) ? 0x80 : (t ? 0 : 0x20);   // with the split, timer 1 sets no flag
        if (t == 0 && t0_split && (tcon & 0x40)) {
            const int h = th + cycles;
            if (h > 0xff) tcon |= 0x80;
            th = (uint8_t)h;
        }
        if (!run) continue;
        switch (mode) {
        case 0: {   // 13 bit
            uint32_t v = ((uint32_t)th << 5 | (tl & 0x1f)) + (uint32_t)cycles;
            if (v > 0x1fff) tcon |= tf;
            tl = (uint8_t)((tl & 0xe0) | (v & 0x1f));
            th = (uint8_t)(v >> 5);
            break;
        }
        case 1: {   // 16 bit
            uint32_t v = ((uint32_t)th << 8 | tl) + (uint32_t)cycles;
            if (v > 0xffff) tcon |= tf;
            tl = (uint8_t)v;
            th = (uint8_t)(v >> 8);
            break;
        }
        case 2: {   // 8 bit auto reload
            int v = tl + cycles;
            while (v > 0xff) {
                tcon |= tf;
                v = v - 0x100 + th;
            }
            tl = (uint8_t)v;
            break;
        }
        case 3:
            if (t == 0) {   // TL0 as 8 bit timer with TR0/TF0 (TH0 is handled above)
                const int v = tl + cycles;
                if (v > 0xff) tcon |= 0x20;
                tl = (uint8_t)v;
            }
            break;   // timer 1 in mode 3: stopped
        }
    }
}

bool Mcu8051::interrupts() {
    const uint8_t ie = sfr_[IE - 0x80];
    if (!(ie & 0x80)) return false;
    uint8_t& tcon = sfr_[TCON - 0x80];
    const uint8_t scon = sfr_[SCON - 0x80];
    const bool pending[5] = {(tcon & 0x02) != 0, (tcon & 0x20) != 0, (tcon & 0x08) != 0, (tcon & 0x80) != 0,
                             (scon & 0x03) != 0};
    const uint8_t ip = sfr_[IP - 0x80];
    for (int level = 1; level >= 0; level--) {
        if (in_service_ >> level) return false;   // same or higher level already running
        for (int i = 0; i < 5; i++) {
            if (!pending[i] || !(ie & (1 << i)) || ((ip >> i) & 1) != level) continue;
            if (i == 0) tcon &= ~0x02;
            if (i == 1) tcon &= ~0x20;
            if (i == 2) tcon &= ~0x08;
            if (i == 3) tcon &= ~0x80;
            push((uint8_t)pc_);
            push((uint8_t)(pc_ >> 8));
            pc_ = (uint16_t)(0x03 + 8 * i);
            in_service_ |= 1 << level;
            return true;
        }
    }
    return false;
}

int Mcu8051::run(int cycles) {
    int used = 0;
    while (used < cycles) {
        int n;
        if (!irq_delay_ && interrupts()) n = 2;
        else {
            irq_delay_ = false;
            n = step();
        }
        timers(n);
        used += n;
    }
    total_ += (uint64_t)used;
    return used;
}

// ---- instructions ----

uint64_t g_mcu_op_count[256];   // debug statistics (WRALLY_MCU_STATS)

int Mcu8051::step() {
    const uint8_t op = fetch();
    g_mcu_op_count[op]++;
    const int lo = op & 0x0f;
    // the "source" operand of the arithmetic/logic rows: #imm, direct, @Ri, Rn
    auto src = [&]() -> uint8_t {
        if (lo == 4) return fetch();
        if (lo == 5) return dread(fetch());
        if (lo < 8) return iram_[reg(lo & 1)];
        return reg(lo & 7);
    };
    auto rel_jump = [&](bool cond) {
        const int8_t r = (int8_t)fetch();
        if (cond) pc_ = (uint16_t)(pc_ + r);
    };

    switch (op >> 4) {
    case 0x2: if (lo >= 4) { add(src(), false); return kCycles[op]; } break;
    case 0x3: if (lo >= 4) { add(src(), cy()); return kCycles[op]; } break;
    case 0x4: if (lo >= 4) { acc() |= src(); return kCycles[op]; } break;
    case 0x5: if (lo >= 4) { acc() &= src(); return kCycles[op]; } break;
    case 0x6: if (lo >= 4) { acc() ^= src(); return kCycles[op]; } break;
    case 0x9: if (lo >= 4) { subb(src()); return kCycles[op]; } break;
    case 0xe: if (lo >= 5) { acc() = src(); return kCycles[op]; } break;
    default: break;
    }
    if ((op & 0x1f) == 0x01) {   // AJMP addr11
        const uint16_t a = (uint16_t)(((op & 0xe0) << 3) | fetch());
        pc_ = (uint16_t)((pc_ & 0xf800) | a);
        return 2;
    }
    if ((op & 0x1f) == 0x11) {   // ACALL addr11
        const uint16_t a = (uint16_t)(((op & 0xe0) << 3) | fetch());
        push((uint8_t)pc_);
        push((uint8_t)(pc_ >> 8));
        pc_ = (uint16_t)((pc_ & 0xf800) | a);
        return 2;
    }

    switch (op) {
    case 0x00: break;                                                        // NOP
    case 0x02: { const uint8_t h = fetch(); pc_ = (uint16_t)(h << 8 | fetch()); break; }   // LJMP
    case 0x03: acc() = (uint8_t)(acc() >> 1 | acc() << 7); break;           // RR A
    case 0x04: acc()++; break;                                               // INC A
    case 0x05: { const uint8_t a = fetch(); dwrite(a, (uint8_t)(dread(a) + 1)); break; }
    case 0x06: case 0x07: iram_[reg(op & 1)]++; break;
    case 0x08: case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f: reg(op & 7)++; break;

    case 0x10: {                                                             // JBC bit,rel
        const uint8_t b = fetch();
        const bool v = bit_read(b);
        if (v) bit_write(b, false);
        rel_jump(v);
        break;
    }
    case 0x12: {                                                             // LCALL
        const uint8_t h = fetch(), l = fetch();
        push((uint8_t)pc_);
        push((uint8_t)(pc_ >> 8));
        pc_ = (uint16_t)(h << 8 | l);
        break;
    }
    case 0x13: { const bool c = acc() & 1; acc() = (uint8_t)(acc() >> 1 | (cy() ? 0x80 : 0)); set_cy(c); break; }   // RRC A
    case 0x14: acc()--; break;
    case 0x15: { const uint8_t a = fetch(); dwrite(a, (uint8_t)(dread(a) - 1)); break; }
    case 0x16: case 0x17: iram_[reg(op & 1)]--; break;
    case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f: reg(op & 7)--; break;

    case 0x20: { const uint8_t b = fetch(); rel_jump(bit_read(b)); break; }          // JB
    case 0x22: { const uint8_t h = pop(); pc_ = (uint16_t)(h << 8 | pop()); break; } // RET
    case 0x23: acc() = (uint8_t)(acc() << 1 | acc() >> 7); break;                    // RL A
    case 0x30: { const uint8_t b = fetch(); rel_jump(!bit_read(b)); break; }         // JNB
    case 0x32: {                                                                     // RETI
        const uint8_t h = pop();
        pc_ = (uint16_t)(h << 8 | pop());
        if (in_service_ & 2) in_service_ &= ~2;
        else in_service_ &= ~1;
        irq_delay_ = true;
        break;
    }
    case 0x33: { const bool c = acc() & 0x80; acc() = (uint8_t)(acc() << 1 | (cy() ? 1 : 0)); set_cy(c); break; }  // RLC A

    case 0x40: rel_jump(cy()); break;                                                // JC
    case 0x42: { const uint8_t a = fetch(); dwrite(a, dread(a) | acc()); break; }    // ORL dir,A
    case 0x43: { const uint8_t a = fetch(), d = fetch(); dwrite(a, dread(a) | d); break; }
    case 0x50: rel_jump(!cy()); break;                                               // JNC
    case 0x52: { const uint8_t a = fetch(); dwrite(a, dread(a) & acc()); break; }
    case 0x53: { const uint8_t a = fetch(), d = fetch(); dwrite(a, dread(a) & d); break; }
    case 0x60: rel_jump(acc() == 0); break;                                          // JZ
    case 0x62: { const uint8_t a = fetch(); dwrite(a, dread(a) ^ acc()); break; }
    case 0x63: { const uint8_t a = fetch(), d = fetch(); dwrite(a, dread(a) ^ d); break; }
    case 0x70: rel_jump(acc() != 0); break;                                          // JNZ
    case 0x72: { const uint8_t b = fetch(); set_cy(cy() || bit_read(b)); break; }    // ORL C,bit
    case 0x73: pc_ = (uint16_t)(acc() + dptr()); break;                              // JMP @A+DPTR
    case 0x74: acc() = fetch(); break;
    case 0x75: { const uint8_t a = fetch(); dwrite(a, fetch()); break; }
    case 0x76: case 0x77: iram_[reg(op & 1)] = fetch(); break;
    case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f: reg(op & 7) = fetch(); break;

    case 0x80: rel_jump(true); break;                                                // SJMP
    case 0x82: { const uint8_t b = fetch(); set_cy(cy() && bit_read(b)); break; }    // ANL C,bit
    case 0x83: acc() = code((uint16_t)(acc() + pc_)); break;                         // MOVC A,@A+PC
    case 0x84: {                                                                     // DIV AB
        uint8_t p = psw() & ~(0x80 | 0x04);
        if (bReg() == 0) p |= 0x04;
        else {
            const uint8_t q = (uint8_t)(acc() / bReg()), r = (uint8_t)(acc() % bReg());
            acc() = q;
            bReg() = r;
        }
        psw() = p;
        break;
    }
    case 0x85: { const uint8_t s = fetch(), d = fetch(); dwrite(d, dread(s)); break; }   // MOV dir,dir (source first)
    case 0x86: case 0x87: { const uint8_t a = fetch(); dwrite(a, iram_[reg(op & 1)]); break; }
    case 0x88: case 0x89: case 0x8a: case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f: {
        const uint8_t a = fetch();
        dwrite(a, reg(op & 7));
        break;
    }

    case 0x90: { const uint8_t h = fetch(); set_dptr((uint16_t)(h << 8 | fetch())); break; }
    case 0x92: bit_write(fetch(), cy()); break;                                      // MOV bit,C
    case 0x93: acc() = code((uint16_t)(acc() + dptr())); break;                      // MOVC A,@A+DPTR

    case 0xa0: { const uint8_t b = fetch(); set_cy(cy() || !bit_read(b)); break; }   // ORL C,/bit
    case 0xa2: set_cy(bit_read(fetch())); break;                                     // MOV C,bit
    case 0xa3: set_dptr((uint16_t)(dptr() + 1)); break;
    case 0xa4: {                                                                     // MUL AB
        const uint16_t r = (uint16_t)(acc() * bReg());
        acc() = (uint8_t)r;
        bReg() = (uint8_t)(r >> 8);
        psw() = (uint8_t)((psw() & ~(0x80 | 0x04)) | (r > 0xff ? 0x04 : 0));
        break;
    }
    case 0xa5: break;                                                                // undefined
    case 0xa6: case 0xa7: iram_[reg(op & 1)] = dread(fetch()); break;
    case 0xa8: case 0xa9: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf: reg(op & 7) = dread(fetch()); break;

    case 0xb0: { const uint8_t b = fetch(); set_cy(cy() && !bit_read(b)); break; }   // ANL C,/bit
    case 0xb2: { const uint8_t b = fetch(); bit_write(b, !bit_read(b)); break; }     // CPL bit
    case 0xb3: set_cy(!cy()); break;
    case 0xb4: case 0xb5: case 0xb6: case 0xb7:
    case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf: {   // CJNE
        uint8_t a, b;
        if (op == 0xb4) { a = acc(); b = fetch(); }
        else if (op == 0xb5) { a = acc(); b = dread(fetch()); }
        else if (op < 0xb8) { a = iram_[reg(op & 1)]; b = fetch(); }
        else { a = reg(op & 7); b = fetch(); }
        set_cy(a < b);
        rel_jump(a != b);
        break;
    }

    case 0xc0: push(dread(fetch())); break;                                          // PUSH
    case 0xc2: bit_write(fetch(), false); break;                                     // CLR bit
    case 0xc3: set_cy(false); break;
    case 0xc4: acc() = (uint8_t)(acc() << 4 | acc() >> 4); break;                    // SWAP
    case 0xc5: { const uint8_t a = fetch(); const uint8_t t = dread(a); dwrite(a, acc()); acc() = t; break; }
    case 0xc6: case 0xc7: { uint8_t& m = iram_[reg(op & 1)]; const uint8_t t = m; m = acc(); acc() = t; break; }
    case 0xc8: case 0xc9: case 0xca: case 0xcb: case 0xcc: case 0xcd: case 0xce: case 0xcf: {
        uint8_t& m = reg(op & 7);
        const uint8_t t = m;
        m = acc();
        acc() = t;
        break;
    }

    case 0xd0: { const uint8_t a = fetch(); dwrite(a, pop()); break; }               // POP
    case 0xd2: bit_write(fetch(), true); break;                                      // SETB bit
    case 0xd3: set_cy(true); break;
    case 0xd4: {                                                                     // DA A
        int a = acc();
        if ((a & 0x0f) > 9 || (psw() & 0x40)) a += 0x06;
        if (a > 0xff) set_cy(true);
        if (((a >> 4) & 0x1f) > 9 || cy()) a += 0x60;
        if (a > 0xff) set_cy(true);
        acc() = (uint8_t)a;
        break;
    }
    case 0xd5: { const uint8_t a = fetch(); const uint8_t v = (uint8_t)(dread(a) - 1); dwrite(a, v); rel_jump(v != 0); break; }   // DJNZ dir
    case 0xd6: case 0xd7: {                                                          // XCHD A,@Ri
        uint8_t& m = iram_[reg(op & 1)];
        const uint8_t t = m;
        m = (uint8_t)((m & 0xf0) | (acc() & 0x0f));
        acc() = (uint8_t)((acc() & 0xf0) | (t & 0x0f));
        break;
    }
    case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf: {
        uint8_t& r = reg(op & 7);
        r--;
        rel_jump(r != 0);
        break;
    }

    case 0xe0: acc() = xread(dptr()); break;                                         // MOVX A,@DPTR
    // MOVX @Ri: on the DS5002FP the address is Ri alone (MAME ds5002fp external_ram_iaddr; no P2 high byte)
    case 0xe2: case 0xe3: acc() = xread(reg(op & 1)); break;
    case 0xe4: acc() = 0; break;
    case 0xf0: xwrite(dptr(), acc()); break;                                         // MOVX @DPTR,A
    case 0xf2: case 0xf3: xwrite(reg(op & 1), acc()); break;
    case 0xf4: acc() = (uint8_t)~acc(); break;
    case 0xf5: dwrite(fetch(), acc()); break;
    case 0xf6: case 0xf7: iram_[reg(op & 1)] = acc(); break;
    case 0xf8: case 0xf9: case 0xfa: case 0xfb: case 0xfc: case 0xfd: case 0xfe: case 0xff: reg(op & 7) = acc(); break;
    default: break;
    }
    return kCycles[op];
}
