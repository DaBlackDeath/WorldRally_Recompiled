// DIP switches of World Rally (from the MAME driver): one 16-bit word, SW2 = low byte, SW1 = high byte.
// A setting is shown only while its condition (cond_mask/cond_value on the DSW word) holds.
#pragma once

#include <cstdint>

struct DipOption {
    uint16_t value;
    const char* label;
};

struct DipDef {
    const char* name;
    const char* loc;       // switch positions, e.g. "SW1:8,7,6"
    uint16_t mask;
    uint16_t def;
    uint16_t cond_mask;    // 0 = always shown
    uint16_t cond_value;
    int count;
    DipOption opts[16];
};

constexpr uint16_t kDipDefault = 0xffdf;   // demo sounds on, everything else off / standard

static const DipDef kDips[] = {
    {"Difficulty", "SW2:8,7", 0x0003, 0x0003, 0, 0, 4,
     {{0x0002, "Easy"}, {0x0003, "Normal"}, {0x0001, "Hard"}, {0x0000, "Hardest"}}},
    {"Number of Joysticks", "SW2:6", 0x0004, 0x0004, 0, 0, 2, {{0x0000, "1"}, {0x0004, "2"}}},
    // Pot Wheel: analog steering with the left stick of a gamepad (keys turn gradually); the optical wheel
    // is not emulated
    {"Control Configuration", "SW2:5,4", 0x0018, 0x0018, 0, 0, 2, {{0x0018, "Joystick"}, {0x0010, "Pot Wheel (analog stick)"}}},
    {"Demo Sounds", "SW2:3", 0x0020, 0x0000, 0, 0, 2, {{0x0020, "Off"}, {0x0000, "On"}}},
    {"Cabinet", "SW2:2", 0x0040, 0x0040, 0, 0, 1, {{0x0040, "Upright"}}},   // cocktail (flip screen) not emulated
    {"Service Mode", "SW2:1", 0x0080, 0x0080, 0, 0, 2, {{0x0080, "Off"}, {0x0000, "On"}}},
    {"Coin A", "SW1:8,7,6", 0x0700, 0x0700, 0, 0, 8,
     {{0x0700, "1 Coin/1 Credit"}, {0x0000, "3 Coins/4 Credits"}, {0x0100, "2 Coins/3 Credits"}, {0x0600, "1 Coin/2 Credits"},
      {0x0500, "1 Coin/3 Credits"}, {0x0400, "1 Coin/4 Credits"}, {0x0300, "1 Coin/5 Credits"}, {0x0200, "1 Coin/6 Credits"}}},
    {"Coin B", "SW1:5,4,3", 0x3800, 0x3800, 0, 0, 8,
     {{0x1000, "6 Coins/1 Credit"}, {0x1800, "5 Coins/1 Credit"}, {0x2000, "4 Coins/1 Credit"}, {0x2800, "3 Coins/1 Credit"},
      {0x3000, "2 Coins/1 Credit"}, {0x0800, "3 Coins/2 Credits"}, {0x0000, "4 Coins/3 Credits"}, {0x3800, "1 Coin/1 Credit"}}},
    {"Credit Configuration", "SW1:2", 0x4000, 0x4000, 0, 0, 2,
     {{0x4000, "Start 1C/Continue 1C"}, {0x0000, "Start 2C/Continue 1C"}}},
    {"Free Play", "SW1:1", 0x8000, 0x8000, 0, 0, 2, {{0x8000, "Off"}, {0x0000, "On"}}},
};
constexpr int kDipCount = (int)(sizeof(kDips) / sizeof(kDips[0]));
