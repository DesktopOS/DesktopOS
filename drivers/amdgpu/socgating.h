/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU clock gating outside the engines
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <cstdint>
#include <optional>
#include <string>

namespace desktop::amdgpu {

// The clock gating amdgpu's late init turns on for Picasso outside the graphics and video engines
// (soc15_common_early_init's cg_flags BIF_LS, HDP_LS, MC_MGCG and MC_LS): light sleep for the PCIe
// interface's memories and the host data path's, and the MMHUB's and ATHUB's medium-grain clock
// gating and memory light sleep. amdgpu gates SDMA's clocks too; this driver powers SDMA down
// instead. See the README's Current behavior.
class SocClockGating {
public:
  explicit SocClockGating(const Mmio &mmio) : mmio_(mmio) {}

  // The registers it changes.
  struct Values {
    uint32_t pcieCntl2;
    uint32_t hdpMemPowerLs;
    uint32_t atcL2MiscCg;
    uint32_t dagb0CntlMisc2;
    uint32_t athubMiscCntl;
  };

  // Notes what the registers hold, then sets what nbio_v7_0_update_medium_grain_light_sleep,
  // hdp_v4_0_update_clock_gating, mmhub_v1_0_set_clockgating and athub_v1_0_set_clockgating set,
  // in that order, writing only what changes. Nothing if it is already on.
  void enable();

  // Writes back what enable found, in amdgpu's ungating order, so the hub is set up again after a
  // reset as it was before: amdgpu_device_ip_suspend_phase1 ungates every block before a suspend
  // or a reset, but its ungating clears bits firmware had set, as the graphics engine's did (see
  // Graphics::disableClockGating). Nothing if it is off.
  void disable();

  // What enable found, while it is on.
  const std::optional<Values> &ungated() const { return ungated_; }

  Values read() const;

  // "PCIE_CNTL2 00000000, HDP_MEM_POWER_LS 00000901, ...", for the log.
  static std::string describe(const Values &values);

private:
  // RREG32_PCIE and WREG32_PCIE: an SMN address through PCIE_INDEX2 and PCIE_DATA2, each write read
  // back, as amdgpu_device_indirect_rreg and amdgpu_device_indirect_wreg do. One executor thread
  // runs the driver, so nothing else moves the index between the two.
  uint32_t readPcie(uint32_t address) const;
  void writePcie(uint32_t address, uint32_t value) const;

  // Writes `value` unless the register already holds it.
  void update(const Register &reg, uint32_t value) const;

  const Mmio &mmio_;
  std::optional<Values> ungated_;
};
} // namespace desktop::amdgpu
