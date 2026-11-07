/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU platform security processor
 *   Desktop Drivers
 **********************************************************/
#include "psp.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// psp_gfx_if.h. The ring type amdgpu creates, and the answer's layout in C2PMSG_64: bit 31 once
// answered, the status in the low 16 bits.
constexpr uint32_t kRingTypeKernelMode = 2;
constexpr uint32_t kResponseFlag = 0x80000000;
constexpr uint32_t kResponseMask = 0x8000ffff;

// psp_gfx_if.h's GFX_CTRL_CMD_ID_DESTROY_RINGS, in C2PMSG_64's command field.
constexpr uint32_t kDestroyRings = 0x00030000;

// psp_gfx_if.h's command IDs this driver sends.
constexpr uint32_t kCommandSetupTmr = 0x5;
constexpr uint32_t kCommandLoadIpFirmware = 0x6;

// The layouts psp_gfx_if.h gives: a ring frame, and the command buffer's fixed offsets.
struct RingFrame {
  uint32_t commandLow;
  uint32_t commandHigh;
  uint32_t commandSize;
  uint32_t fenceLow;
  uint32_t fenceHigh;
  uint32_t fenceValue;
  uint32_t reserved[10];
};
static_assert(sizeof(RingFrame) == 64);

constexpr size_t kCommandBufferSize = 1024;
constexpr size_t kCommandIdOffset = 8;
constexpr size_t kCommandBodyOffset = 28;
constexpr size_t kResponseStatusOffset = 864;
constexpr size_t kResponseFirmwareLowOffset = 872;
constexpr size_t kResponseFirmwareHighOffset = 876;

// psp_gfx_cmd_setup_tmr's flag saying both addresses are given.
constexpr uint32_t kTmrVirtualAndPhysical = 1u << 1;

// amdgpu waits 20 ms after asking for the ring, for what psp_v10_0.c calls a handshake issue, then
// polls for its usual register-wait limit. A command gets psp_timeout's 20000 polls of at least
// 60 us.
constexpr auto kRingSettle = std::chrono::milliseconds(20);
constexpr auto kRingTimeout = std::chrono::milliseconds(100);
constexpr auto kCommandTimeout = std::chrono::seconds(2);

} // namespace

bool Psp::createRing(std::string &error) {
  // Zeroed first, so no stale frame is read and no stale fence looks like an answer.
  memset(const_cast<uint8_t *>(ring_.cpu), 0, ring_.size);
  memset(const_cast<uint8_t *>(fence_.cpu), 0, fence_.size);
  publish();

  mmio_.write(kMp0C2pMsg69, static_cast<uint32_t>(ring_.gpu));
  mmio_.write(kMp0C2pMsg70, static_cast<uint32_t>(ring_.gpu >> 32));
  mmio_.write(kMp0C2pMsg71, static_cast<uint32_t>(ring_.size));
  mmio_.write(kMp0C2pMsg64, kRingTypeKernelMode << 16);

  usleep(std::chrono::duration_cast<std::chrono::microseconds>(kRingSettle).count());

  auto deadline = std::chrono::steady_clock::now() + kRingTimeout;
  uint32_t answer = 0;
  do {
    answer = mmio_.read(kMp0C2pMsg64);
    if ((answer & kResponseMask) == kResponseFlag) {
      return true;
    }
  } while (std::chrono::steady_clock::now() < deadline);

  char text[96];
  snprintf(text, sizeof(text), "C2PMSG_64 reads %08x, not an answer with status zero", answer);
  error = text;
  return false;
}

bool Psp::destroyRing() {
  mmio_.write(kMp0C2pMsg64, kDestroyRings);
  usleep(std::chrono::duration_cast<std::chrono::microseconds>(kRingSettle).count());
  auto deadline = std::chrono::steady_clock::now() + kRingTimeout;
  do {
    if (mmio_.read(kMp0C2pMsg64) & kResponseFlag) {
      return true;
    }
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}

Psp::Result Psp::submit(uint32_t command) {
  write32(command_.cpu + kCommandIdOffset, command);

  // The frame the write pointer names, in dwords; it wraps with the ring.
  auto pointer = mmio_.read(kMp0C2pMsg67);
  auto ringDwords = static_cast<uint32_t>(ring_.size / 4);
  auto frameDwords = static_cast<uint32_t>(sizeof(RingFrame) / 4);
  auto *frame = ring_.cpu + (pointer % ringDwords) * 4;

  RingFrame contents = {};
  contents.commandLow = static_cast<uint32_t>(command_.gpu);
  contents.commandHigh = static_cast<uint32_t>(command_.gpu >> 32);
  contents.fenceLow = static_cast<uint32_t>(fence_.gpu);
  contents.fenceHigh = static_cast<uint32_t>(fence_.gpu >> 32);
  contents.fenceValue = ++fenceValue_;
  memcpy(const_cast<uint8_t *>(frame), &contents, sizeof(contents));

  publish();
  mmio_.write(kMp0C2pMsg67, (pointer + frameDwords) % ringDwords);

  Result result;
  auto deadline = std::chrono::steady_clock::now() + kCommandTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (read32(fence_.cpu) == fenceValue_) {
      result.completed = true;
      break;
    }
    usleep(60);
  }

  result.status = read32(command_.cpu + kResponseStatusOffset);
  result.firmwareAddress = (uint64_t{read32(command_.cpu + kResponseFirmwareHighOffset)} << 32) |
                           read32(command_.cpu + kResponseFirmwareLowOffset);
  return result;
}

Psp::Result Psp::setupTmr(const CarveOutRange &region) {
  memset(const_cast<uint8_t *>(command_.cpu), 0, kCommandBufferSize);

  auto *body = command_.cpu + kCommandBodyOffset;
  write32(body + 0, static_cast<uint32_t>(region.gpu));
  write32(body + 4, static_cast<uint32_t>(region.gpu >> 32));
  write32(body + 8, static_cast<uint32_t>(region.size));
  write32(body + 12, kTmrVirtualAndPhysical);
  write32(body + 16, static_cast<uint32_t>(region.physical));
  write32(body + 20, static_cast<uint32_t>(region.physical >> 32));
  return submit(kCommandSetupTmr);
}

Psp::Result Psp::loadIpFirmware(uint32_t type, const CarveOutRange &staged) {
  memset(const_cast<uint8_t *>(command_.cpu), 0, kCommandBufferSize);

  auto *body = command_.cpu + kCommandBodyOffset;
  write32(body + 0, static_cast<uint32_t>(staged.gpu));
  write32(body + 4, static_cast<uint32_t>(staged.gpu >> 32));
  write32(body + 8, static_cast<uint32_t>(staged.size));
  write32(body + 12, type);
  return submit(kCommandLoadIpFirmware);
}
} // namespace desktop::amdgpu
