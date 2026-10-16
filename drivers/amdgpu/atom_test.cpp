/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU AtomBIOS interpreter tests
 *   Desktop Drivers
 **********************************************************/
#include "atom.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

// The interpreter against images built here, whose tables exercise what the laptop's video BIOS
// relies on: argument kinds and alignments, nested calls with their parameter shift, loops, the
// data and scratch spaces, and the failures. The laptop's own image is checked against the Linux
// register trace off the build machine; see Waking the display in the README.
namespace {
using desktop::amdgpu::AtomBios;
using desktop::amdgpu::AtomBus;

void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "AtomBIOS: %s\n", message);
    exit(1);
  }
}

struct Bus final : AtomBus {
  std::map<uint32_t, uint32_t> registers;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  uint32_t delayed = 0;

  uint32_t read(uint32_t index) override { return registers[index]; }
  void write(uint32_t index, uint32_t value) override {
    registers[index] = value;
    writes.push_back({index, value});
  }
  void delay(uint32_t microseconds) override { delayed += microseconds; }
};

// An image laid out as atom.c expects: the option ROM and ATI signatures, the ROM header with its
// two table lists, the indirect I/O table (empty), one data table and the command tables.
class Image {
public:
  Image() : bytes_(0x400, 0) {
    put16(0, 0xaa55);
    memcpy(bytes_.data() + 0x30, " 761295520", 10);
    put16(0x48, kRom);
    memcpy(bytes_.data() + kRom + 4, "ATOM", 4);
    put16(kRom + 0x1e, kCommands);
    put16(kRom + 0x20, kData);
    // Command list: header, then 8 entries.
    put16(kCommands, 4 + 2 * 8);
    // Data list: header and 34 entries; the indirect I/O table at index 23, one more at index 4.
    put16(kData, 4 + 2 * 34);
    put16(kData + 4 + 2 * 23, kIndirect);
    put16(kIndirect, 5);
    put16(kData + 4 + 2 * 4, kDataTable);
    put16(kDataTable, 12);
    bytes_[kDataTable + 2] = 1;
    bytes_[kDataTable + 3] = 1;
    put32(kDataTable + 8, 0xfeedf00d);
  }

  // Adds command table `index` with `work` dwords of work space and `parameters` bytes of
  // parameter space.
  void table(unsigned index, uint8_t work, uint8_t parameters, std::vector<uint8_t> code) {
    put16(kCommands + 4 + 2 * index, next_);
    put16(next_, static_cast<uint16_t>(6 + code.size()));
    bytes_[next_ + 2] = 1;
    bytes_[next_ + 3] = 1;
    bytes_[next_ + 4] = work;
    bytes_[next_ + 5] = parameters;
    memcpy(bytes_.data() + next_ + 6, code.data(), code.size());
    next_ = static_cast<uint16_t>(next_ + 6 + code.size());
  }

  // Where table `index`'s code starts, which jumps are relative to the table's start.
  static constexpr uint16_t kCodeStart = 6;

  std::vector<uint8_t> bytes() const { return bytes_; }

private:
  static constexpr uint16_t kRom = 0x80;
  static constexpr uint16_t kCommands = 0xc0;
  static constexpr uint16_t kData = 0xe0;
  static constexpr uint16_t kIndirect = 0x140;
  static constexpr uint16_t kDataTable = 0x150;

  void put16(size_t at, uint16_t value) {
    bytes_[at] = static_cast<uint8_t>(value);
    bytes_[at + 1] = static_cast<uint8_t>(value >> 8);
  }
  void put32(size_t at, uint32_t value) {
    put16(at, static_cast<uint16_t>(value));
    put16(at + 2, static_cast<uint16_t>(value >> 16));
  }

  std::vector<uint8_t> bytes_;
  uint16_t next_ = 0x200;
};

// Opcodes (atom.c's opcode_table) and argument encodings (atom.h).
enum : uint8_t {
  kMoveReg = 1,
  kMovePs = 2,
  kMoveWs = 3,
  kMoveFb = 4,
  kOrReg = 13,
  kShiftLeftReg = 19,
  kAddWs = 45,
  kSetAtiPort = 55,
  kCompareWs = 62,
  kJumpBelow = 69,
  kDelayMicroseconds = 81,
  kCallTable = 82,
  kClearWs = 86,
  kEndOfTable = 91,
  kSetDataBlock = 102,
};
enum : uint8_t { kArgReg = 0, kArgPs = 1, kArgWs = 2, kArgFb = 3, kArgId = 4, kArgImm = 5 };
enum : uint8_t { kDword = 0, kByte0 = 4, kByte8 = 5 };

uint8_t attr(uint8_t source, uint8_t align, uint8_t destination = 0) {
  return static_cast<uint8_t>(source | (align << 3) | (destination << 6));
}
} // namespace

int main() {
  std::string error;
  check(!AtomBios::parse(std::vector<uint8_t>(0x100, 0), error), "accepted an image with no "
                                                                 "signature");

  Image image;
  // Table 0: REG[20h] = PS[1]; REG[20h] bits 15:8 |= ABh; REG[21h] = ID[8] of data table 4;
  // REG[22h] <<= 4; then call table 1, whose parameters start two dwords in.
  image.table(0, 0, 8,
              {kMoveReg,
               attr(kArgPs, kDword),
               0x20,
               0x00,
               1,
               kOrReg,
               attr(kArgImm, kByte8, 1),
               0x20,
               0x00,
               0xab,
               kSetDataBlock,
               4,
               kMoveReg,
               attr(kArgId, kDword),
               0x21,
               0x00,
               0x08,
               0x00,
               kShiftLeftReg,
               attr(0, kDword),
               0x22,
               0x00,
               4,
               kCallTable,
               1,
               kEndOfTable});
  // Table 1: PS[0] (its caller's PS[2]) = 77h, then a 5 us delay.
  image.table(1, 0, 0,
              {kMovePs, attr(kArgImm, kByte0), 0x00, 0x77, kDelayMicroseconds, 5, kEndOfTable});
  // Table 2: count WS[0] to 3, then REG[30h] = WS[0]; FB[1] = WS[0]; REG[31h] = FB[1].
  image.table(2, 1, 0,
              {kClearWs,
               attr(0, kDword),
               0x00,
               kAddWs,
               attr(kArgImm, kByte0),
               0x00,
               1,
               kCompareWs,
               attr(kArgImm, kByte0),
               0x00,
               3,
               kJumpBelow,
               Image::kCodeStart + 3,
               0x00,
               kMoveReg,
               attr(kArgWs, kDword),
               0x30,
               0x00,
               0x00,
               kMoveFb,
               attr(kArgWs, kDword),
               0x01,
               0x00,
               kMoveReg,
               attr(kArgFb, kDword),
               0x31,
               0x00,
               0x01,
               kEndOfTable});
  // Table 3: a move through an indirect I/O port the image does not define, then an ordinary one.
  image.table(3, 0, 0,
              {kSetAtiPort, 0x05, 0x00, kMoveReg, attr(kArgReg, kDword), 0x40, 0x00, 0x41, 0x00,
               kSetAtiPort, 0x00, 0x00, kMoveReg, attr(kArgImm, kByte0), 0x42, 0x00, 0x01,
               kEndOfTable});
  // Table 4: work space it does not have.
  image.table(4, 1, 0, {kMoveWs, attr(kArgImm, kByte0), 0x05, 0x01, kEndOfTable});

  auto bios = AtomBios::parse(image.bytes(), error);
  check(bios.has_value(), error.c_str());

  Bus bus;
  bus.registers[0x20] = 0xffffffff;
  bus.registers[0x22] = 0x0000000f;
  uint32_t parameters[4] = {0, 0x12345678, 0, 0};
  check(bios->execute(bus, 0, parameters, error), error.c_str());
  check(bus.registers[0x20] == 0x1234ff78, "an aligned OR did not merge into the register");
  check(bus.registers[0x21] == 0xfeedf00d, "a data table argument read the wrong dword");
  check(bus.registers[0x22] == 0xf0, "a shift left did not shift the register");
  check(parameters[2] == 0x77, "a called table's parameters did not start at the caller's shift");
  check(bus.delayed == 5, "a called table's delay did not reach the bus");
  check(bios->anomaly().empty(), "an ordinary run reported an anomaly");

  check(bios->execute(bus, 2, {}, error), error.c_str());
  check(bus.registers[0x30] == 3, "a counting loop did not stop at its comparison");
  check(bus.registers[0x31] == 3, "the scratch area did not hold a value");

  // As in amdgpu, the read gives zero and the write through the same port goes nowhere.
  bus.registers[0x40] = 0x1234;
  bus.registers[0x41] = 0x5555;
  check(bios->execute(bus, 3, {}, error), error.c_str());
  check(bus.registers[0x40] == 0x1234, "a write through an undefined indirect port landed");
  check(bus.registers[0x42] == 1, "the table did not carry on after an undefined port");
  check(!bios->anomaly().empty(), "an undefined indirect port was not reported");

  check(!bios->execute(bus, 4, {}, error), "work space past a table's own was allowed");
  check(!bios->execute(bus, 7, {}, error), "a missing table ran");
  return 0;
}
