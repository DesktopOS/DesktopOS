/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU platform security processor
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace desktop::amdgpu {

// The PSP's kernel-mode ring, as amdgpu_psp.c and psp_v10_0.c drive it. A command is a 1 KB buffer
// the PSP reads and answers in place; a 64-byte ring frame points at it and at a fence, a dword the
// PSP sets to the frame's value once the command is done. All three live in the carve-out, which
// the PSP reaches by GPU address.
class Psp {
public:
  Psp(const Mmio &mmio, CarveOutRange ring, CarveOutRange fence, CarveOutRange command)
      : mmio_(mmio), ring_(ring), fence_(fence), command_(command) {}

  // Gives the PSP the ring. False, with `error` set, if it does not accept it in time.
  bool createRing(std::string &error);

  // Takes the ring back, as psp_v10_0_ring_stop does before a suspend, so the PSP takes a new one
  // after. False if it does not answer in time.
  bool destroyRing();

  struct Result {
    // Whether the PSP set the fence before the timeout.
    bool completed = false;
    // The response's status: zero for success.
    uint32_t status = 0;
    // For LOAD_IP_FW, where the PSP put the image in its trusted region, as a GPU address. An
    // engine whose firmware the PSP does not start itself, such as VCN, is pointed there.
    uint64_t firmwareAddress = 0;
  };

  // Reserves the trusted memory region the PSP loads firmware into (GFX_CMD_ID_SETUP_TMR).
  Result setupTmr(const CarveOutRange &region);

  // Has the PSP load one engine's firmware, already copied to `staged`, into its trusted region
  // (GFX_CMD_ID_LOAD_IP_FW). `type` is psp_gfx_if.h's psp_gfx_fw_type.
  Result loadIpFirmware(uint32_t type, const CarveOutRange &staged);

private:
  // Submits the command in the command buffer, whose id is `command`, and waits for its fence.
  Result submit(uint32_t command);

  const Mmio &mmio_;
  CarveOutRange ring_;
  CarveOutRange fence_;
  CarveOutRange command_;
  uint32_t fenceValue_ = 0;
};
} // namespace desktop::amdgpu
