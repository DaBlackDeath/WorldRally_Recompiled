// Intel 8051 core with the extras of the Dallas DS5002FP "secure microprocessor" that World Rally uses
// as protection device: memory control (MCON/RPCTL with timed access), partitioned external data memory.
//
// The program memory is the battery-backed SRAM (wrdallas.bin, already decrypted). MOVX accesses go,
// depending on the partition, to that SRAM ("byte-wide bus") or to the expanded bus, which is wired to
// the RAM shared with the 68000 (callbacks).
#pragma once

#include <cstdint>
#include <vector>

class Mcu8051 {
public:
    using ReadFn = uint8_t (*)(void* user, uint16_t addr);
    using WriteFn = void (*)(void* user, uint16_t addr, uint8_t data);

    // sram: program + data memory of the DS5002FP (32 KiB). mcon/rpctl: power-on contents of those
    // registers (kept in the device's non-volatile memory; MAME: MCON 0x88, RPCTL 0x00).
    void init(const std::vector<uint8_t>& sram, uint8_t mcon, uint8_t rpctl, ReadFn rd, WriteFn wr, void* user);
    void reset();

    // Runs at least `cycles` machine cycles (1 machine cycle = 12 clocks). Returns the cycles used.
    int run(int cycles);

    uint16_t pc() const { return pc_; }
    uint64_t total_cycles() const { return total_; }

private:
    // memory
    uint8_t code(uint16_t a) const { return a < sram_.size() ? sram_[a] : 0xff; }
    uint8_t fetch() { return code(pc_++); }
    uint8_t xread(uint16_t a);
    void xwrite(uint16_t a, uint8_t d);
    bool to_sram(uint16_t a) const;
    uint8_t dread(uint8_t a);              // direct addressing: 0x00-0x7f internal RAM, 0x80-0xff SFR
    void dwrite(uint8_t a, uint8_t d);
    uint8_t sfr_read(uint8_t a);
    void sfr_write(uint8_t a, uint8_t d);
    bool bit_read(uint8_t b);
    void bit_write(uint8_t b, bool v);
    uint8_t& reg(int n) { return iram_[(psw() & 0x18) + n]; }

    // registers
    uint8_t& acc() { return sfr_[0xe0 - 0x80]; }
    uint8_t& bReg() { return sfr_[0xf0 - 0x80]; }
    uint8_t& sp() { return sfr_[0x81 - 0x80]; }
    uint8_t& psw() { return sfr_[0xd0 - 0x80]; }
    uint16_t dptr() const { return (uint16_t)((sfr_[0x83 - 0x80] << 8) | sfr_[0x82 - 0x80]); }
    void set_dptr(uint16_t v) { sfr_[0x82 - 0x80] = (uint8_t)v; sfr_[0x83 - 0x80] = (uint8_t)(v >> 8); }
    bool cy() { return psw() & 0x80; }
    void set_cy(bool v) { psw() = (uint8_t)((psw() & 0x7f) | (v ? 0x80 : 0)); }

    void push(uint8_t v) { sp()++; iram_[sp()] = v; }
    uint8_t pop() { return iram_[sp()--]; }
    void add(uint8_t v, bool carry);
    void subb(uint8_t v);

    int step();               // one instruction, returns machine cycles
    void timers(int cycles);
    bool interrupts();        // takes a pending interrupt, true if one was taken

    std::vector<uint8_t> sram_;
    uint8_t iram_[256] = {};
    uint8_t sfr_[128] = {};
    uint16_t pc_ = 0;
    uint8_t mcon_init_ = 0, rpctl_init_ = 0;
    uint8_t mcon_ = 0, rpctl_ = 0, ta_ = 0, pcon_ = 0, crcr_ = 0;
    int ta_window_ = 0;
    int range_ = 0;
    int in_service_ = 0;      // bit 0: low priority interrupt running, bit 1: high priority
    bool irq_delay_ = false;  // no interrupt directly after RETI / IE / IP writes
    uint64_t total_ = 0;

    ReadFn rd_ = nullptr;
    WriteFn wr_ = nullptr;
    void* user_ = nullptr;
};
