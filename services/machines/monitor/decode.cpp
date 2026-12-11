/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The instructions a guest uses on device registers
 *   Desktop Machines Service
 **********************************************************/
#include "decode.h"

namespace desktop::machines::monitor {
namespace {

uint64_t mask(unsigned size) {
  return (size == 8) ? ~uint64_t{0} : (uint64_t{1} << (size * 8)) - 1;
}

// A byte register: without a REX prefix, numbers 4 to 7 are the second bytes of the first four.
uint64_t readByteRegister(const Registers &registers, unsigned number, bool rex) {
  if (!rex && (number >= 4) && (number < 8)) {
    return (*registers.numbered[number - 4] >> 8) & 0xff;
  }
  return *registers.numbered[number] & 0xff;
}
} // namespace

bool decode(const uint8_t *code, size_t available, const Registers &registers, Access &access) {
  access = {};
  size_t at = 0;
  bool operand16 = false;
  for (;; ++at) {
    if (at >= available) {
      return false;
    }
    auto byte = code[at];
    if (byte == 0x66) {
      operand16 = true;
    } else if ((byte != 0x67) && (byte != 0x2e) && (byte != 0x3e) && (byte != 0x26) &&
               (byte != 0x36) && (byte != 0x64) && (byte != 0x65)) {
      break;
    }
  }

  uint8_t rex = 0;
  if ((code[at] & 0xf0) == 0x40) {
    rex = code[at++];
  }
  if (at + 2 > available) {
    return false;
  }
  unsigned opcode = code[at++];
  if (opcode == 0x0f) {
    opcode = 0x0f00 | code[at++];
  }
  if (at >= available) {
    return false;
  }

  uint8_t modrm = code[at++];
  unsigned mod = modrm >> 6;
  unsigned reg = ((modrm >> 3) & 7) | ((rex & 4) ? 8 : 0);
  unsigned rm = modrm & 7;
  // A register operand is not a device's.
  if (mod == 3) {
    return false;
  }
  if (rm == 4) {
    if (at >= available) {
      return false;
    }
    auto sib = code[at++];
    if ((mod == 0) && ((sib & 7) == 5)) {
      at += 4;
    }
  }
  if ((mod == 0) && (rm == 5)) {
    at += 4;
  } else if (mod == 1) {
    at += 1;
  } else if (mod == 2) {
    at += 4;
  }

  bool wide = rex & 8;
  uint8_t size = wide ? 8 : (operand16 ? 2 : 4);
  switch (opcode) {
  case 0x88:
    access.write = true;
    access.size = 1;
    access.value = readByteRegister(registers, reg, rex);
    break;
  case 0x89:
    access.write = true;
    access.size = size;
    access.value = *registers.numbered[reg] & mask(size);
    break;
  case 0x8a:
    access.size = 1;
    access.target = static_cast<uint8_t>(reg);
    if (!rex && (reg >= 4) && (reg < 8)) {
      access.target = static_cast<uint8_t>(reg - 4);
      access.highByte = true;
    }
    break;
  case 0x8b:
    access.size = size;
    access.target = static_cast<uint8_t>(reg);
    break;
  case 0xc6:
    if ((reg & 7) || (at + 1 > available)) {
      return false;
    }
    access.write = true;
    access.size = 1;
    access.value = code[at++];
    break;
  case 0xc7: {
    unsigned immediate = operand16 ? 2 : 4;
    if ((reg & 7) || (at + immediate > available)) {
      return false;
    }
    uint64_t value = 0;
    for (unsigned i = 0; i < immediate; ++i) {
      value |= uint64_t{code[at + i]} << (i * 8);
    }
    at += immediate;
    // A 32-bit immediate is sign-extended to a 64-bit move.
    if (wide && (value & 0x80000000)) {
      value |= 0xffffffff00000000;
    }
    access.write = true;
    access.size = size;
    access.value = value;
    break;
  }
  case 0x0fb6:
  case 0x0fb7:
    access.size = (opcode == 0x0fb6) ? 1 : 2;
    access.target = static_cast<uint8_t>(reg);
    access.widened = size;
    break;
  default:
    return false;
  }

  if (at > available) {
    return false;
  }
  access.length = static_cast<uint8_t>(at);
  return true;
}

void complete(const Access &access, uint64_t value, const Registers &registers) {
  auto &target = *registers.numbered[access.target];
  value &= mask(access.size);
  if (access.highByte) {
    target = (target & ~uint64_t{0xff00}) | (value << 8);
    return;
  }
  // A 32-bit result clears the upper half, and a narrower one leaves the rest as it was.
  auto size = access.widened ? access.widened : access.size;
  if (size >= 4) {
    target = value;
  } else {
    target = (target & ~mask(size)) | value;
  }
}
} // namespace desktop::machines::monitor
