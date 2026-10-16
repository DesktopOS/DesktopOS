/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI function helper tests
 **********************************************************/
#include <pci/pci.h>

#include <cassert>
#include <cstdint>
#include <cstring>

namespace {
uint16_t read16(const uint8_t *base, size_t offset) {
  return *reinterpret_cast<const uint16_t *>(base + offset);
}

uint32_t read32(const uint8_t *base, size_t offset) {
  return *reinterpret_cast<const uint32_t *>(base + offset);
}

void write16(uint8_t *base, size_t offset, uint16_t value) {
  *reinterpret_cast<uint16_t *>(base + offset) = value;
}

void write32(uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<uint32_t *>(base + offset) = value;
}

void testMsix() {
  alignas(8) uint8_t configuration[0x1000] = {};
  alignas(8) uint8_t tableBar[0x1000] = {};
  volatile uint8_t *bars[6] = {};
  bars[2] = tableBar;

  write16(configuration, 0x06, 1 << 4);
  configuration[0x34] = 0x40;
  configuration[0x40] = 0x11;
  write16(configuration, 0x42, 1 << 14);
  write32(configuration, 0x44, 0x100 | 2);

  desktop::pci::Function function;
  function.probe(configuration);
  assert((read16(configuration, 0x04) & 6) == 6);
  assert(function.neededRegisters() == (1u << 2));

  const char *reason = nullptr;
  assert(function.programOneVector(bars, 0x123456789abcdef0ULL, 0x87654321, reason));
  assert(!reason);
  assert(function.usesMsix());
  assert(read32(tableBar, 0x100) == 0x9abcdef0);
  assert(read32(tableBar, 0x104) == 0x12345678);
  assert(read32(tableBar, 0x108) == 0x87654321);
  assert(read32(tableBar, 0x10c) == 0);
  assert((read16(configuration, 0x42) & (uint16_t{3} << 14)) == (uint16_t{1} << 15));
}

void testMsiFallback() {
  alignas(8) uint8_t configuration[0x1000] = {};
  write16(configuration, 0x06, 1 << 4);
  configuration[0x34] = 0x50;
  configuration[0x50] = 0x05;
  write16(configuration, 0x52, (1 << 7) | (1 << 8) | (3 << 4));
  write32(configuration, 0x60, 0xffffffff);

  desktop::pci::Function function;
  function.probe(configuration);
  assert(function.neededRegisters() == 0);

  const char *reason = nullptr;
  assert(function.programOneVector(nullptr, 0x1122334455667788ULL, 0xa5a5, reason));
  assert(!reason);
  assert(function.usesMsi());
  assert(read32(configuration, 0x54) == 0x55667788);
  assert(read32(configuration, 0x58) == 0x11223344);
  assert(read16(configuration, 0x5c) == 0xa5a5);
  assert((read32(configuration, 0x60) & 1) == 0);
  assert((read16(configuration, 0x52) & ((7 << 4) | 1)) == 1);
}
} // namespace

int main() {
  testMsix();
  testMsiFallback();
}
