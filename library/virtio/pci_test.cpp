/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio PCI transport tests
 **********************************************************/
#include <virtio/pci.h>

#include <cassert>
#include <cstdint>

namespace {
void write16(uint8_t *base, size_t offset, uint16_t value) {
  *reinterpret_cast<uint16_t *>(base + offset) = value;
}

void write32(uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<uint32_t *>(base + offset) = value;
}

void capability(uint8_t *configuration, size_t at, uint8_t next, uint8_t type, uint8_t bar,
                uint32_t offset, uint32_t length) {
  configuration[at] = 0x09;
  configuration[at + 1] = next;
  configuration[at + 2] = 16;
  configuration[at + 3] = type;
  configuration[at + 4] = bar;
  write32(configuration, at + 8, offset);
  write32(configuration, at + 12, length);
}

void testSharedMemory() {
  alignas(8) uint8_t configuration[0x1000] = {};
  write16(configuration, 0x00, 0x1af4);
  write16(configuration, 0x02, 0x1050);
  write16(configuration, 0x06, 1 << 4);
  configuration[0x34] = 0x40;

  capability(configuration, 0x40, 0x50, desktop::virtio::PciTransport::kCapabilityCommon, 1, 0x100,
             0x38);
  capability(configuration, 0x50, 0x64, desktop::virtio::PciTransport::kCapabilityNotify, 2, 0x200,
             0x100);
  write32(configuration, 0x60, 4);
  capability(configuration, 0x64, 0x74, desktop::virtio::PciTransport::kCapabilityInterrupt, 3,
             0x300, 1);
  capability(configuration, 0x74, 0, desktop::virtio::PciTransport::kCapabilitySharedMemory, 4,
             0x4000, 0x20000000);
  configuration[0x74 + 2] = 24;
  configuration[0x74 + 5] = 1;
  write32(configuration, 0x74 + 16, 1);
  write32(configuration, 0x74 + 20, 2);

  desktop::virtio::PciTransport transport;
  const char *reason = nullptr;
  assert(transport.probe(configuration, reason));
  assert(!reason);
  assert(transport.deviceId() == desktop::virtio::Transport::kDeviceGpu);
  assert(transport.neededRegisters() == ((1u << 1) | (1u << 2) | (1u << 3)));

  auto shared = transport.sharedMemory(1);
  assert(shared);
  assert(shared->bar == 4);
  assert(shared->offset == 0x100004000ULL);
  assert(shared->length == 0x220000000ULL);
  assert(!transport.sharedMemory(0));
}

void testRejectsShortSharedMemory() {
  alignas(8) uint8_t configuration[0x1000] = {};
  write16(configuration, 0x06, 1 << 4);
  configuration[0x34] = 0x40;
  capability(configuration, 0x40, 0, desktop::virtio::PciTransport::kCapabilitySharedMemory, 4, 0,
             0x1000);

  desktop::virtio::PciTransport transport;
  const char *reason = nullptr;
  assert(!transport.probe(configuration, reason));
  assert(reason);
}
} // namespace

int main() {
  testSharedMemory();
  testRejectsShortSharedMemory();
}
