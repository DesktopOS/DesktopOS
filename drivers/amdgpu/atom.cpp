/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU AtomBIOS interpreter
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright 2006-2007 Advanced Micro Devices, Inc.
 * Copyright 2008 Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#include "atom.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace desktop::amdgpu {
namespace {

// atom.h's layout of the image, from amdgpu.
constexpr uint16_t kBiosMagic = 0xaa55;
constexpr size_t kAtiMagicAt = 0x30;
constexpr const char kAtiMagic[] = " 761295520";
constexpr size_t kRomTableAt = 0x48;
constexpr size_t kPartNumberAt = 0x6e;
constexpr const char kRomMagic[] = "ATOM";
constexpr size_t kRomMagicAt = 4;
constexpr size_t kRomCommandListAt = 0x1e;
constexpr size_t kRomDataListAt = 0x20;
// Where the master data list keeps the indirect I/O table, and the firmware's VRAM usage table
// (atom_master_list_of_data_tables_v2_1's indirectioaccess and vram_usagebyfirmware), as offsets
// past the list's header.
constexpr size_t kDataIndirectAt = 0x32;
constexpr unsigned kVramUsageTable = 11;

// A command table's header: its size, then the work space it needs in dwords and the parameter
// space it takes in bytes, then its code.
constexpr size_t kTableWorkSpaceAt = 4;
constexpr size_t kTableParameterSpaceAt = 5;
constexpr uint8_t kTableParameterSpaceMask = 0x7f;
constexpr size_t kTableCodeAt = 6;

constexpr unsigned kOpcodeCount = 127;
constexpr uint8_t kOpEndOfTable = 91;
constexpr uint8_t kCaseMagic = 0x63;
constexpr uint16_t kCaseEnd = 0x5a5a;

enum Argument : unsigned {
  kArgRegister = 0,
  kArgParameter = 1,
  kArgWork = 2,
  kArgFrameBuffer = 3,
  kArgData = 4,
  kArgImmediate = 5,
  kArgPll = 6,
  kArgMemoryController = 7,
};

enum Alignment : unsigned {
  kDword = 0,
  kWord0 = 1,
  kWord8 = 2,
  kWord16 = 3,
  kByte0 = 4,
  kByte8 = 5,
  kByte16 = 6,
  kByte24 = 7,
};

// The work space indexes that name the interpreter's own state.
constexpr uint8_t kWsQuotient = 0x40;
constexpr uint8_t kWsRemainder = 0x41;
constexpr uint8_t kWsDataPointer = 0x42;
constexpr uint8_t kWsShift = 0x43;
constexpr uint8_t kWsOrMask = 0x44;
constexpr uint8_t kWsAndMask = 0x45;
constexpr uint8_t kWsFbWindow = 0x46;
constexpr uint8_t kWsAttributes = 0x47;
constexpr uint8_t kWsRegisterPointer = 0x48;

enum IndirectOp : uint8_t {
  kIioNop = 0,
  kIioStart = 1,
  kIioRead = 2,
  kIioWrite = 3,
  kIioClear = 4,
  kIioSet = 5,
  kIioMoveIndex = 6,
  kIioMoveAttributes = 7,
  kIioMoveData = 8,
  kIioEnd = 9,
};
constexpr uint8_t kIndirectLength[] = {1, 2, 3, 3, 3, 3, 4, 4, 4, 3};

constexpr unsigned kIoMemoryMapped = 0;
constexpr unsigned kIoPci = 1;
constexpr unsigned kIoSystem = 2;
constexpr unsigned kIoIndirect = 0x80;

enum Condition : unsigned {
  kAbove = 0,
  kAboveOrEqual = 1,
  kAlways = 2,
  kBelow = 3,
  kBelowOrEqual = 4,
  kEqual = 5,
  kNotEqual = 6,
};

constexpr uint32_t kArgMask[8] = {0xffffffff, 0xffff, 0xffff00, 0xffff0000,
                                  0xff,       0xff00, 0xff0000, 0xff000000};
constexpr unsigned kArgShift[8] = {0, 0, 8, 16, 0, 8, 16, 24};

// A destination's alignment field, in the destination's own encoding, to the source encoding.
constexpr unsigned kDestinationToSource[8][4] = {
    {0, 0, 0, 0}, {1, 2, 3, 0}, {1, 2, 3, 0}, {1, 2, 3, 0},
    {4, 5, 6, 7}, {4, 5, 6, 7}, {4, 5, 6, 7}, {4, 5, 6, 7},
};
constexpr unsigned kDefaultDestination[8] = {0, 0, 1, 2, 0, 1, 2, 3};

// Parameter space for a top-level call and every table it calls, each of which may address up to
// 255 dwords past where its caller's own parameters start.
constexpr size_t kParameterSpace = 1024;
constexpr unsigned kMaxDepth = 16;

// amdgpu's scratch when the image does not ask for any (amdgpu_atomfirmware_allocate_fb_scratch).
constexpr size_t kDefaultScratch = 20 * 1024;

std::string format(const char *what, unsigned value) {
  char text[96];
  snprintf(text, sizeof(text), "%s %x", what, value);
  return text;
}
} // namespace

struct AtomBios::Execution {
  explicit Execution(AtomBus &on) : bus(on) {}

  AtomBus &bus;
  // The parameter space for the whole call, and where this table's starts in it.
  uint32_t *space = nullptr;
  size_t parameters = 0;
  size_t parameterShift = 0;
  std::vector<uint32_t> work;
  size_t start = 0;
  size_t lastJump = 0;
  std::chrono::steady_clock::time_point lastJumpTime;
  std::string error;

  bool failed() const { return !error.empty(); }
  void fail(std::string why) {
    if (error.empty()) {
      error = std::move(why);
    }
  }
};

std::optional<AtomBios> AtomBios::parse(std::vector<uint8_t> image, std::string &error) {
  AtomBios bios;
  bios.image_ = std::move(image);
  const auto &bytes = bios.image_;
  auto has = [&](size_t at, size_t size) { return at + size <= bytes.size(); };

  if (!has(0, kRomTableAt + 2) || (bios.u16(0) != kBiosMagic)) {
    error = "no option ROM signature";
    return std::nullopt;
  }
  if (memcmp(bytes.data() + kAtiMagicAt, kAtiMagic, strlen(kAtiMagic)) != 0) {
    error = "no ATI signature";
    return std::nullopt;
  }
  auto rom = bios.u16(kRomTableAt);
  if (!has(rom, kRomDataListAt + 2) ||
      (memcmp(bytes.data() + rom + kRomMagicAt, kRomMagic, strlen(kRomMagic)) != 0)) {
    error = "no ATOM signature";
    return std::nullopt;
  }

  bios.commandList_ = bios.u16(rom + kRomCommandListAt);
  bios.dataList_ = bios.u16(rom + kRomDataListAt);
  if (!has(bios.commandList_, 4) || !has(bios.dataList_, kDataIndirectAt + 2)) {
    error = "its table lists are outside it";
    return std::nullopt;
  }

  // atom_index_iio: a run of programs, each a start opcode naming its port, then operations up to
  // an end opcode, whose two operand bytes follow it.
  bios.indirect_.assign(256, 0);
  size_t at = bios.u16(bios.dataList_ + kDataIndirectAt) + 4;
  while (has(at, 2) && (bios.u8(at) == kIioStart)) {
    bios.indirect_[bios.u8(at + 1)] = static_cast<uint16_t>(at + 2);
    at += 2;
    while (has(at, 1) && (bios.u8(at) != kIioEnd)) {
      auto op = bios.u8(at);
      if (op >= std::size(kIndirectLength)) {
        error = format("an indirect I/O program has unknown operation", op);
        return std::nullopt;
      }
      at += kIndirectLength[op];
    }
    at += 3;
  }

  auto part = bios.u16(kPartNumberAt);
  if (!part) {
    part = 0x80;
  }
  for (size_t i = part; (i < bytes.size()) && bytes[i] && (bios.partNumber_.size() < 64); ++i) {
    bios.partNumber_ += static_cast<char>(bytes[i]);
  }

  // amdgpu_atomfirmware_allocate_fb_scratch, for vram_usagebyfirmware 2.1: what the image wants the
  // driver to set aside.
  size_t scratch = 0;
  if (auto usage = bios.dataTable(kVramUsageTable);
      usage && (usage->format == 2) && (usage->content == 1) && has(usage->offset, 12)) {
    scratch = size_t{bios.u16(usage->offset + 10)} * 1024;
  }
  bios.scratch_.assign((scratch ? scratch : kDefaultScratch) / 4, 0);
  return bios;
}

uint8_t AtomBios::u8(size_t at) const { return (at < image_.size()) ? image_[at] : 0; }

uint16_t AtomBios::u16(size_t at) const { return u8(at) | (uint16_t{u8(at + 1)} << 8); }

uint32_t AtomBios::u32(size_t at) const { return u16(at) | (uint32_t{u16(at + 2)} << 16); }

std::span<const uint8_t> AtomBios::bytes(size_t offset, size_t size) const {
  if ((offset > image_.size()) || (size > image_.size() - offset)) {
    return {};
  }
  return {image_.data() + offset, size};
}

std::optional<AtomBios::Table> AtomBios::commandTable(unsigned index) const {
  auto listSize = u16(commandList_);
  if (4 + 2 * size_t{index} + 2 > listSize) {
    return std::nullopt;
  }
  auto offset = u16(commandList_ + 4 + 2 * size_t{index});
  if (!offset || (size_t{offset} + kTableCodeAt > image_.size())) {
    return std::nullopt;
  }
  return Table{offset, u16(offset), u8(offset + 2), u8(offset + 3)};
}

std::optional<AtomBios::Table> AtomBios::dataTable(unsigned index) const {
  auto listSize = u16(dataList_);
  if (4 + 2 * size_t{index} + 2 > listSize) {
    return std::nullopt;
  }
  auto offset = u16(dataList_ + 4 + 2 * size_t{index});
  if (!offset || (size_t{offset} + 4 > image_.size())) {
    return std::nullopt;
  }
  Table table{offset, u16(offset), u8(offset + 2), u8(offset + 3)};
  if (size_t{offset} + table.size > image_.size()) {
    return std::nullopt;
  }
  return table;
}

// atom_iio_execute: an indirect I/O program, which reaches a register through others, such as an
// index and data pair. `temp` starts with a value no register holds, as amdgpu's does.
uint32_t AtomBios::indirect(AtomBus &bus, size_t base, uint32_t index, uint32_t data,
                            bool &failed) {
  uint32_t temp = 0xcdcdcdcd;
  auto field = [](unsigned bits) { return 0xffffffffu >> (32 - bits); };
  for (unsigned steps = 0; steps < 4096; ++steps) {
    switch (u8(base)) {
    case kIioNop:
      base++;
      break;
    case kIioRead:
      temp = bus.read(u16(base + 1));
      base += 3;
      break;
    case kIioWrite:
      bus.write(u16(base + 1), temp);
      base += 3;
      break;
    case kIioClear:
      temp &= ~(field(u8(base + 1)) << u8(base + 2));
      base += 3;
      break;
    case kIioSet:
      temp |= field(u8(base + 1)) << u8(base + 2);
      base += 3;
      break;
    case kIioMoveIndex:
    case kIioMoveData:
    case kIioMoveAttributes: {
      auto from = (u8(base) == kIioMoveIndex)  ? index
                  : (u8(base) == kIioMoveData) ? data
                                               : uint32_t{ioAttributes_};
      auto mask = field(u8(base + 1));
      temp &= ~(mask << u8(base + 3));
      temp |= ((from >> u8(base + 2)) & mask) << u8(base + 3);
      base += 4;
      break;
    }
    case kIioEnd:
      return temp;
    default:
      failed = true;
      return 0;
    }
  }
  failed = true;
  return 0;
}

bool AtomBios::execute(AtomBus &bus, unsigned index, std::span<uint32_t> parameters,
                       std::string &error) {
  if (parameters.size() > kParameterSpace / 2) {
    error = "too many parameters";
    return false;
  }

  anomaly_.clear();
  dataBlock_ = 0;
  registerBlock_ = 0;
  fbBase_ = 0;
  ioMode_ = kIoMemoryMapped;
  divmul_[0] = 0;
  divmul_[1] = 0;

  std::vector<uint32_t> space(kParameterSpace, 0);
  std::copy(parameters.begin(), parameters.end(), space.begin());
  Execution top(bus);
  top.space = space.data();
  auto ok = run(top, index, space.data(), 0);
  std::copy(space.begin(), space.begin() + static_cast<ptrdiff_t>(parameters.size()),
            parameters.begin());
  if (!ok) {
    error = top.error;
  }
  return ok;
}

// amdgpu_atom_execute_table_locked and every opcode it dispatches.
bool AtomBios::run(Execution &outer, unsigned index, uint32_t *parameters, unsigned depth) {
  auto table = commandTable(index);
  if (!table) {
    outer.fail(format("no command table", index));
    return false;
  }
  if (depth >= kMaxDepth) {
    outer.fail("command tables nest too deeply");
    return false;
  }

  Execution ctx(outer.bus);
  ctx.space = outer.space;
  ctx.parameters = static_cast<size_t>(parameters - outer.space);
  ctx.parameterShift = (u8(table->offset + kTableParameterSpaceAt) & kTableParameterSpaceMask) / 4;
  ctx.work.assign(u8(table->offset + kTableWorkSpaceAt), 0);
  ctx.start = table->offset;
  size_t ptr = table->offset + kTableCodeAt;
  auto &bus = ctx.bus;

  auto parameter = [&](unsigned at) -> uint32_t * {
    auto slot = ctx.parameters + at;
    if (slot >= kParameterSpace) {
      ctx.fail("a table addressed parameters past the parameter space");
      return nullptr;
    }
    return ctx.space + slot;
  };
  auto workSlot = [&](unsigned at) -> uint32_t * {
    if (at >= ctx.work.size()) {
      ctx.fail(format("a table addressed work space past its own at", at));
      return nullptr;
    }
    return &ctx.work[at];
  };

  // Something amdgpu would log and carry on from. The first is kept for the caller to log.
  auto note = [this](std::string what) {
    if (anomaly_.empty()) {
      anomaly_ = std::move(what);
    }
  };

  // atom_get_src_int: reads an argument of kind `attr & 7`, aligned by `(attr >> 3) & 7`, advancing
  // ptr. `saved` receives the whole value before alignment, for a write back.
  auto getSource = [&](uint8_t attr, size_t &at, uint32_t *saved) -> uint32_t {
    unsigned arg = attr & 7;
    unsigned align = (attr >> 3) & 7;
    uint32_t value = 0xcdcdcdcd;
    switch (arg) {
    case kArgRegister: {
      uint32_t reg = u16(at);
      at += 2;
      reg += registerBlock_;
      if (ioMode_ == kIoMemoryMapped) {
        value = bus.read(reg);
      } else if ((ioMode_ == kIoPci) || (ioMode_ == kIoSystem)) {
        note("a table read a PCI or system I/O register, which reads zero");
        return 0;
      } else if (!(ioMode_ & kIoIndirect) || !indirect_[ioMode_ & 0x7f]) {
        note(format("a table read through undefined indirect I/O port", ioMode_ & 0x7f));
        return 0;
      } else {
        bool failed = false;
        value = indirect(bus, indirect_[ioMode_ & 0x7f], reg, 0, failed);
        if (failed) {
          ctx.fail("an indirect I/O program has an unknown operation");
          return 0;
        }
      }
      break;
    }
    case kArgParameter: {
      auto *slot = parameter(u8(at));
      at++;
      value = slot ? *slot : 0;
      break;
    }
    case kArgWork: {
      auto which = u8(at);
      at++;
      switch (which) {
      case kWsQuotient:
        value = divmul_[0];
        break;
      case kWsRemainder:
        value = divmul_[1];
        break;
      case kWsDataPointer:
        value = dataBlock_;
        break;
      case kWsShift:
        value = shift_;
        break;
      case kWsOrMask:
        value = 1u << shift_;
        break;
      case kWsAndMask:
        value = ~(1u << shift_);
        break;
      case kWsFbWindow:
        value = fbBase_;
        break;
      case kWsAttributes:
        value = ioAttributes_;
        break;
      case kWsRegisterPointer:
        value = registerBlock_;
        break;
      default: {
        auto *slot = workSlot(which);
        value = slot ? *slot : 0;
      }
      }
      break;
    }
    case kArgData: {
      uint32_t offset = u16(at);
      at += 2;
      value = u32(offset + dataBlock_);
      break;
    }
    case kArgFrameBuffer: {
      auto slot = u8(at);
      at++;
      auto byteAt = size_t{fbBase_} + size_t{slot} * 4;
      // amdgpu's own bound, which lets the dword at the scratch's end through; this one does not.
      value = (byteAt + 4 <= scratch_.size() * 4) ? scratch_[byteAt / 4] : 0;
      break;
    }
    case kArgImmediate:
      switch (align) {
      case kDword:
        value = u32(at);
        at += 4;
        return value;
      case kWord0:
      case kWord8:
      case kWord16:
        value = u16(at);
        at += 2;
        return value;
      default:
        value = u8(at);
        at++;
        return value;
      }
    case kArgPll:
    case kArgMemoryController:
      at++;
      value = 0;
      break;
    }
    if (saved) {
      *saved = value;
    }
    return (value & kArgMask[align]) >> kArgShift[align];
  };

  auto skipSource = [&](uint8_t attr, size_t &at) {
    unsigned arg = attr & 7;
    unsigned align = (attr >> 3) & 7;
    switch (arg) {
    case kArgRegister:
    case kArgData:
      at += 2;
      break;
    case kArgImmediate:
      at += (align == kDword) ? 4 : (align <= kWord16) ? 2 : 1;
      break;
    default:
      at++;
    }
  };

  auto direct = [&](unsigned align, size_t &at) -> uint32_t {
    uint32_t value = 0;
    if (align == kDword) {
      value = u32(at);
      at += 4;
    } else if (align <= kWord16) {
      value = u16(at);
      at += 2;
    } else {
      value = u8(at);
      at++;
    }
    return value;
  };

  auto destinationAlign = [](uint8_t attr) {
    return kDestinationToSource[(attr >> 3) & 7][(attr >> 6) & 3];
  };

  auto getDestination = [&](unsigned arg, uint8_t attr, size_t &at, uint32_t *saved) {
    return getSource(static_cast<uint8_t>(arg | (destinationAlign(attr) << 3)), at, saved);
  };

  auto skipDestination = [&](unsigned arg, uint8_t attr, size_t &at) {
    skipSource(static_cast<uint8_t>(arg | (destinationAlign(attr) << 3)), at);
  };

  // atom_put_dst: writes `value`, aligned, into `saved`'s other bits.
  auto putDestination = [&](unsigned arg, uint8_t attr, size_t &at, uint32_t value,
                            uint32_t saved) {
    auto align = destinationAlign(attr);
    value <<= kArgShift[align];
    value &= kArgMask[align];
    saved &= ~kArgMask[align];
    value |= saved;
    switch (arg) {
    case kArgRegister: {
      uint32_t reg = u16(at);
      at += 2;
      reg += registerBlock_;
      if (ioMode_ == kIoMemoryMapped) {
        // Register 0 is MM_INDEX, which takes a byte address.
        bus.write(reg, reg ? value : value << 2);
      } else if ((ioMode_ == kIoPci) || (ioMode_ == kIoSystem)) {
        note("a table wrote a PCI or system I/O register, which goes nowhere");
      } else if (!(ioMode_ & kIoIndirect) || !indirect_[ioMode_ & 0xff]) {
        // amdgpu looks the port up with the indirect flag still set when writing, unlike when
        // reading, so its writes through a port go nowhere; so do these.
        note(format("a table wrote through undefined indirect I/O port", ioMode_ & 0xff));
      } else {
        bool failed = false;
        (void)indirect(bus, indirect_[ioMode_ & 0xff], reg, value, failed);
        if (failed) {
          ctx.fail("an indirect I/O program has an unknown operation");
        }
      }
      break;
    }
    case kArgParameter: {
      auto *slot = parameter(u8(at));
      at++;
      if (slot) {
        *slot = value;
      }
      break;
    }
    case kArgWork: {
      auto which = u8(at);
      at++;
      switch (which) {
      case kWsQuotient:
        divmul_[0] = value;
        break;
      case kWsRemainder:
        divmul_[1] = value;
        break;
      case kWsDataPointer:
        dataBlock_ = static_cast<uint16_t>(value);
        break;
      case kWsShift:
        shift_ = static_cast<uint8_t>(value);
        break;
      case kWsOrMask:
      case kWsAndMask:
        break;
      case kWsFbWindow:
        fbBase_ = value;
        break;
      case kWsAttributes:
        ioAttributes_ = static_cast<uint16_t>(value);
        break;
      case kWsRegisterPointer:
        registerBlock_ = static_cast<uint16_t>(value);
        break;
      default:
        if (auto *slot = workSlot(which)) {
          *slot = value;
        }
      }
      break;
    }
    case kArgFrameBuffer: {
      auto slot = u8(at);
      at++;
      auto byteAt = size_t{fbBase_} + size_t{slot} * 4;
      if (byteAt + 4 <= scratch_.size() * 4) {
        scratch_[byteAt / 4] = value;
      }
      break;
    }
    case kArgPll:
    case kArgMemoryController:
      at++;
      break;
    }
  };

  // The read-modify-write opcodes: dst = op(dst, src).
  auto arithmetic = [&](unsigned arg, auto operation) {
    uint8_t attr = u8(ptr++);
    uint32_t saved = 0;
    auto destination = ptr;
    auto value = getDestination(arg, attr, ptr, &saved);
    auto source = getSource(attr, ptr, nullptr);
    putDestination(arg, attr, destination, operation(value, source), saved);
  };

  // Opcodes come in runs of six, one for each destination kind, in the order REG, PS, WS, FB, PLL,
  // MC (atom.c's opcode_table).
  constexpr unsigned kKinds[6] = {kArgRegister,    kArgParameter, kArgWork,
                                  kArgFrameBuffer, kArgPll,       kArgMemoryController};

  for (;;) {
    if (ptr >= image_.size()) {
      ctx.fail(format("a table ran off the image at", static_cast<unsigned>(ptr)));
      break;
    }
    auto opAt = ptr;
    uint8_t op = u8(ptr++);
    if ((op == 0) || (op >= kOpcodeCount)) {
      // atom.c ends the table on an opcode it does not know, without an error.
      break;
    }

    auto run6 = [&](unsigned first) { return kKinds[(op - first) % 6]; };
    if (op >= 1 && op <= 6) { // MOVE
      auto arg = run6(1);
      uint8_t attr = u8(ptr++);
      uint32_t saved = 0xcdcdcdcd;
      auto destination = ptr;
      if (((attr >> 3) & 7) != kDword) {
        (void)getDestination(arg, attr, ptr, &saved);
      } else {
        skipDestination(arg, attr, ptr);
      }
      auto source = getSource(attr, ptr, nullptr);
      putDestination(arg, attr, destination, source, saved);
    } else if (op >= 7 && op <= 12) {
      arithmetic(run6(7), [](uint32_t a, uint32_t b) { return a & b; });
    } else if (op >= 13 && op <= 18) {
      arithmetic(run6(13), [](uint32_t a, uint32_t b) { return a | b; });
    } else if ((op >= 19 && op <= 24) || (op >= 25 && op <= 30)) { // SHIFT_LEFT, SHIFT_RIGHT
      auto left = op <= 24;
      auto arg = run6(left ? 19 : 25);
      uint8_t attr = u8(ptr++);
      attr &= 0x38;
      attr |= static_cast<uint8_t>(kDefaultDestination[attr >> 3] << 6);
      uint32_t saved = 0;
      auto destination = ptr;
      auto value = getDestination(arg, attr, ptr, &saved);
      auto amount = direct(kByte0, ptr);
      value = left ? (value << amount) : (value >> amount);
      putDestination(arg, attr, destination, value, saved);
    } else if (op >= 31 && op <= 36) { // MUL
      auto arg = run6(31);
      uint8_t attr = u8(ptr++);
      auto value = getDestination(arg, attr, ptr, nullptr);
      auto source = getSource(attr, ptr, nullptr);
      divmul_[0] = value * source;
    } else if (op >= 37 && op <= 42) { // DIV
      auto arg = run6(37);
      uint8_t attr = u8(ptr++);
      auto value = getDestination(arg, attr, ptr, nullptr);
      auto source = getSource(attr, ptr, nullptr);
      divmul_[0] = source ? value / source : 0;
      divmul_[1] = source ? value % source : 0;
    } else if (op >= 43 && op <= 48) {
      arithmetic(run6(43), [](uint32_t a, uint32_t b) { return a + b; });
    } else if (op >= 49 && op <= 54) {
      arithmetic(run6(49), [](uint32_t a, uint32_t b) { return a - b; });
    } else if (op == 55) { // SET_ATI_PORT
      auto port = u16(ptr);
      ioMode_ = port ? (kIoIndirect | port) : kIoMemoryMapped;
      ptr += 2;
    } else if (op == 56) { // SET_PCI_PORT
      ioMode_ = kIoPci;
      ptr++;
    } else if (op == 57) { // SET_SYSIO_PORT
      ioMode_ = kIoSystem;
      ptr++;
    } else if (op == 58) { // SET_REG_BLOCK
      registerBlock_ = u16(ptr);
      ptr += 2;
    } else if (op == 59) { // SET_FB_BASE
      uint8_t attr = u8(ptr++);
      fbBase_ = getSource(attr, ptr, nullptr);
    } else if (op >= 60 && op <= 65) { // COMPARE
      auto arg = run6(60);
      uint8_t attr = u8(ptr++);
      auto value = getDestination(arg, attr, ptr, nullptr);
      auto source = getSource(attr, ptr, nullptr);
      equal_ = value == source;
      above_ = value > source;
    } else if (op == 66) { // SWITCH
      uint8_t attr = u8(ptr++);
      auto value = getSource(attr, ptr, nullptr);
      bool matched = false;
      while (!ctx.failed() && (u16(ptr) != kCaseEnd)) {
        if (u8(ptr) != kCaseMagic) {
          ctx.fail(format("a switch has a bad case at", static_cast<unsigned>(ptr)));
          break;
        }
        ptr++;
        auto candidate =
            getSource(static_cast<uint8_t>((attr & 0x38) | kArgImmediate), ptr, nullptr);
        auto target = u16(ptr);
        if (candidate == value) {
          ptr = ctx.start + target;
          matched = true;
          break;
        }
        ptr += 2;
      }
      if (!matched) {
        ptr += 2;
      }
    } else if (op >= 67 && op <= 73) { // JUMP, then each condition
      constexpr unsigned kConditions[] = {kAlways,       kEqual,        kBelow,   kAbove,
                                          kBelowOrEqual, kAboveOrEqual, kNotEqual};
      auto target = u16(ptr);
      ptr += 2;
      bool taken = false;
      switch (kConditions[op - 67]) {
      case kAbove:
        taken = above_;
        break;
      case kAboveOrEqual:
        taken = above_ || equal_;
        break;
      case kAlways:
        taken = true;
        break;
      case kBelow:
        taken = !(above_ || equal_);
        break;
      case kBelowOrEqual:
        taken = !above_;
        break;
      case kEqual:
        taken = equal_;
        break;
      case kNotEqual:
        taken = !equal_;
        break;
      }
      if (taken) {
        auto now = std::chrono::steady_clock::now();
        if (ctx.lastJump == ctx.start + target) {
          if (now - ctx.lastJumpTime > stuckLimit_) {
            ctx.fail(format("a table spun past its limit on a jump to", target));
          }
        } else {
          ctx.lastJump = ctx.start + target;
          ctx.lastJumpTime = now;
        }
        ptr = ctx.start + target;
      }
    } else if (op >= 74 && op <= 79) { // TEST
      auto arg = run6(74);
      uint8_t attr = u8(ptr++);
      auto value = getDestination(arg, attr, ptr, nullptr);
      auto source = getSource(attr, ptr, nullptr);
      equal_ = (value & source) == 0;
    } else if (op == 80 || op == 81) { // DELAY_MILLISEC, DELAY_MICROSEC
      auto count = u8(ptr++);
      bus.delay((op == 80) ? count * 1000u : count);
    } else if (op == 82) { // CALL_TABLE
      auto called = u8(ptr++);
      if (u16(commandList_ + 4 + 2 * size_t{called})) {
        if (auto *nested = parameter(static_cast<unsigned>(ctx.parameterShift))) {
          (void)run(ctx, called, nested, depth + 1);
        }
      }
    } else if (op == 83) { // REPEAT
      ctx.fail("a table used REPEAT, which amdgpu does not implement");
    } else if (op >= 84 && op <= 89) { // CLEAR
      auto arg = run6(84);
      uint8_t attr = u8(ptr++);
      attr &= 0x38;
      attr |= static_cast<uint8_t>(kDefaultDestination[attr >> 3] << 6);
      uint32_t saved = 0;
      auto destination = ptr;
      (void)getDestination(arg, attr, ptr, &saved);
      putDestination(arg, attr, destination, 0, saved);
    } else if (op == 90) { // NOP
    } else if (op == kOpEndOfTable) {
      break;
    } else if (op >= 92 && op <= 97) { // MASK
      auto arg = run6(92);
      uint8_t attr = u8(ptr++);
      uint32_t saved = 0;
      auto destination = ptr;
      auto value = getDestination(arg, attr, ptr, &saved);
      auto mask = direct((attr >> 3) & 7, ptr);
      auto source = getSource(attr, ptr, nullptr);
      value &= mask;
      value |= source;
      putDestination(arg, attr, destination, value, saved);
    } else if (op == 98) { // POST_CARD
      ptr++;
    } else if (op == 99) {               // BEEP
    } else if (op == 100 || op == 101) { // SAVE_REG, RESTORE_REG
      ctx.fail("a table saved or restored a register, which amdgpu does not implement");
    } else if (op == 102) { // SET_DATA_BLOCK
      auto which = u8(ptr++);
      if (!which) {
        dataBlock_ = 0;
      } else if (which == 255) {
        dataBlock_ = static_cast<uint16_t>(ctx.start);
      } else {
        dataBlock_ = u16(dataList_ + 4 + 2 * size_t{which});
      }
    } else if (op >= 103 && op <= 108) {
      arithmetic(run6(103), [](uint32_t a, uint32_t b) { return a ^ b; });
    } else if ((op >= 109 && op <= 114) || (op >= 115 && op <= 120)) { // SHL, SHR
      auto left = op <= 114;
      auto arg = run6(left ? 109 : 115);
      uint8_t attr = u8(ptr++);
      auto align = destinationAlign(attr);
      uint32_t saved = 0;
      auto destination = ptr;
      (void)getDestination(arg, attr, ptr, &saved);
      // These shift the whole destination, then take the aligned part back out of it.
      auto value = saved;
      auto amount = getSource(attr, ptr, nullptr);
      value = left ? (value << (amount & 31)) : (value >> (amount & 31));
      value &= kArgMask[align];
      value >>= kArgShift[align];
      putDestination(arg, attr, destination, value, saved);
    } else if (op == 121) { // DEBUG
      ptr++;
    } else if (op == 122) { // PROCESS_DS
      ptr += u16(ptr) + 2;
    } else if (op == 123 || op == 124) { // MUL32 into PS or WS
      auto arg = (op == 123) ? kArgParameter : kArgWork;
      uint8_t attr = u8(ptr++);
      auto value = getDestination(arg, attr, ptr, nullptr);
      auto source = getSource(attr, ptr, nullptr);
      auto product = uint64_t{value} * source;
      divmul_[0] = static_cast<uint32_t>(product);
      divmul_[1] = static_cast<uint32_t>(product >> 32);
    } else if (op == 125 || op == 126) { // DIV32 from PS or WS
      auto arg = (op == 125) ? kArgParameter : kArgWork;
      uint8_t attr = u8(ptr++);
      auto value = getDestination(arg, attr, ptr, nullptr);
      auto source = getSource(attr, ptr, nullptr);
      if (source) {
        auto dividend = uint64_t{value} | (uint64_t{divmul_[1]} << 32);
        dividend /= source;
        divmul_[0] = static_cast<uint32_t>(dividend);
        divmul_[1] = static_cast<uint32_t>(dividend >> 32);
      } else {
        divmul_[0] = 0;
        divmul_[1] = 0;
      }
    }

    if (ctx.failed()) {
      ctx.error += format(" (table", index) + format(", opcode", op) +
                   format(" at", static_cast<unsigned>(opAt)) + ")";
      break;
    }
  }

  if (ctx.failed()) {
    outer.fail(ctx.error);
    return false;
  }
  return true;
}
} // namespace desktop::amdgpu
