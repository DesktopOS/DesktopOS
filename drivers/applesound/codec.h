/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The codec of a Mac's headphone jack
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>

// What the Cirrus Logic CS42L84 is told over I2C, as lists of its registers, and what it says of
// its jack. It takes sound at 48 kHz as port.h sends it, and runs on that port's bit clock. A
// register has an address of 16 bits, high byte first, and 8 bits. See
// drivers/audio.md#a-macs-sound.
namespace desktop::apple_sound::codec {
// Which chip this is, in the 20 highest bits of the three bytes from the first on.
constexpr uint16_t kIdentity = 0x0000;
constexpr unsigned kIdentityShift = 4;
constexpr uint32_t kExpected = 0x42a84;
constexpr uint16_t kRevision = 0x73fe;

// How long it takes to start once it is let out of reset, in microseconds.
constexpr uint32_t kStartTime = 6000;

// Bits of a register to change, and how long to wait after, in microseconds.
struct Step {
  uint16_t address;
  uint8_t mask;
  uint8_t value;
  uint32_t wait = 0;
};

// What takes its interrupt down once it is read, and which plugs raise one.
constexpr uint16_t kPlugEvents = 0x0400;
constexpr uint16_t kPlugEventsOff = 0x0418;

// How the jack's tip, which a plug's left channel touches, and its first ring are: two bits each.
constexpr uint16_t kPlugState = 0x1288;
enum class Contact : uint8_t { kOpen = 0, kChanging = 1, kBouncing = 2, kTouched = 3 };
constexpr Contact tipOf(uint8_t state) { return static_cast<Contact>((state >> 2) & 3); }
constexpr Contact ringOf(uint8_t state) { return static_cast<Contact>(state & 3); }

// Whether its clock has settled on the port's.
constexpr uint16_t kClockState = 0x040e;
constexpr uint8_t kClockSettled = 1u << 4;
constexpr uint32_t kClockLook = 250;
constexpr unsigned kClockLooks = 20;

// Once, as it starts: it watches for a plug, of which only the tip raises an interrupt yet, with
// every switch of the jack's sleeve and second ring closed to ground. Sound is at 0 dB.
constexpr Step kSetUp[] = {
    {0x0418, 0x0f, 0x03}, {0x5000, 0x04, 0x00}, // I2S
    {0x3020, 0x03, 0x02},                       // change volume as the signal crosses zero
    {0x5028, 0xff, 0x00}, // left and right, to play and to record, are each a slot's 32 bits
    {0x5029, 0x07, 0x00}, {0x502a, 0xff, 0x1f},
    {0x502c, 0xff, 0x01}, {0x502d, 0x07, 0x00},
    {0x502e, 0xff, 0x1f}, {0x5068, 0xff, 0x00},
    {0x5069, 0x07, 0x00}, {0x506a, 0xff, 0x1f},
    {0x506c, 0xff, 0x01}, {0x506d, 0x07, 0x00},
    {0x506e, 0xff, 0x1f}, {0x4001, 0xff, 0xed}, // the two DACs play the two slots
    {0x4000, 0xff, 0x07},                       // the ADC is the first slot recorded
    {0x5010, 0xfe, 0x80},                       // 64 bits a frame
    {0x5011, 0x1f, 0x00}, {0x0601, 0xff, 0x04}, // 48 kHz
    {0x0800, 0x07, 0x06},                       // its clock is 12.288 MHz, made of the bit clock
    {0x0602, 0x06, 0x00}, {0x0807, 0xff, 0x40},
    {0x0804, 0xff, 0x00}, {0x0805, 0xff, 0x00},
    {0x0806, 0xff, 0x00}, {0x0808, 0xff, 0x10},
    {0x3004, 0xff, 0x00}, {0x3005, 0xff, 0x00},
    {0x3006, 0xff, 0x00}, {0x3007, 0xff, 0x00},
    {0x1477, 0x02, 0x02}, // watch the tip and the ring, with 500 ms for a plug and 125 for the rest
    {0x1473, 0xc0, 0xc0}, {0x1282, 0xff, 0xc9},
    {0x1283, 0xbf, 0x8b}, {0x1802, 0x08, 0x08},
    {0x1475, 0x3f, 0x2c}, {0x1812, 0xff, 0xf3},
    {0x1811, 0xf0, 0x20}, {0x1813, 0x01, 0x01},
};

// A plug is in: power for a microphone goes to its sleeve, with the second ring as ground, as
// headsets for phones are wired. kMicrophone then says whether one draws any, after which one of
// the two lists below follows.
constexpr Step kSense[] = {
    {0x1474, 0x1e, 0x06}, {0x1474, 0x01, 0x00, 50'000}, {0x1812, 0xff, 0xa6},
    {0x1811, 0x30, 0x00}, {0x1474, 0x18, 0x18, 50'000},
};
constexpr uint16_t kMicrophone = 0x147d;
constexpr bool hasMicrophone(uint8_t state) { return (state & 3) == 2; }
constexpr Step kSensedHeadset[] = {{0x1474, 0x01, 0x01}, {0x0418, 0x0f, 0x00}};
constexpr Step kSensedHeadphones[] = {
    {0x1474, 0x01, 0x01}, {0x1474, 0x06, 0x02}, {0x0418, 0x0f, 0x00}};

// The plug is out.
constexpr Step kUnplugged[] = {
    {0x1474, 0x1e, 0x02}, {0x1812, 0xff, 0xf3}, {0x1811, 0x30, 0x20}, {0x0418, 0x0f, 0x03}};

// For the first of playing and recording, with the port's clocks on: what both need. kClockOn
// follows what the direction needs, since the codec's clock must not start with neither converter
// on, and kClockUse once kClockState says it has settled.
constexpr Step kPowerOn[] = {{0x1801, 0x60, 0x60}, {0x5000, 0x02, 0x02}};
constexpr Step kClockOn[] = {{0x0603, 0x01, 0x01}, {0x0800, 0x01, 0x01}};
constexpr Step kClockUse[] = {{0x0600, 0x0f, 0x0b, 300}};

// The same the other way around, after the last.
constexpr Step kClockOff[] = {
    {0x0600, 0x0f, 0x00, 300}, {0x0800, 0x01, 0x00}, {0x0603, 0x01, 0x00}};
constexpr Step kPowerOff[] = {{0x5000, 0x02, 0x00}, {0x1801, 0x60, 0x00}};

constexpr Step kPlayOn[] = {{0x5020, 0x03, 0x03}, {0x1801, 0x10, 0x10}};
constexpr Step kPlayOff[] = {{0x1801, 0x10, 0x00}, {0x5020, 0x03, 0x00}};
constexpr Step kUnmute[] = {{0x3000, 0x01, 0x01}};
constexpr Step kMute[] = {{0x3000, 0x01, 0x00}};

// The microphone's amplifiers add 20 dB, and what is below hearing is taken out.
constexpr Step kRecordOn[] = {
    {0x2000, 0xff, 0x98}, {0x2003, 0x01, 0x01}, {0x1801, 0x08, 0x08}, {0x5024, 0x01, 0x01}};
constexpr Step kRecordOff[] = {{0x5024, 0x01, 0x00}, {0x1801, 0x08, 0x00}};
} // namespace desktop::apple_sound::codec
