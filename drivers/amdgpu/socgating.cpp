/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU clock gating outside the engines
 *   Desktop Drivers
 **********************************************************/
#include "socgating.h"

#include <cstdio>

namespace desktop::amdgpu {

SocClockGating::Values SocClockGating::read() const {
  return {readPcie(kSmnPcieCntl2), mmio_.read(kHdpMemPowerLs), mmio_.read(kMmAtcL2MiscCg),
          mmio_.read(kMmDagb0CntlMisc2), mmio_.read(kAthubMiscCntl)};
}

void SocClockGating::enable() {
  if (ungated_) {
    return;
  }
  auto found = read();
  ungated_ = found;

  // soc15_common_set_clockgating_state for NBIO 7.0: the bus interface's light sleep, then HDP's.
  // Its medium-grain gating and the PSP's (BIF_MGCG, DRM_MGCG and DRM_LS) are not among Picasso's
  // flags, and amdgpu turns them off; they are left as firmware set them.
  if ((found.pcieCntl2 | kPcieCntl2MemoryLightSleep) != found.pcieCntl2) {
    writePcie(kSmnPcieCntl2, found.pcieCntl2 | kPcieCntl2MemoryLightSleep);
  }
  update(kHdpMemPowerLs, found.hdpMemPowerLs | kHdpMemLightSleep);

  // gmc_v9_0_set_clockgating_state: the MMHUB, then the ATHUB, each medium-grain gating before
  // light sleep, as amdgpu writes them one at a time.
  update(kMmAtcL2MiscCg, found.atcL2MiscCg | kAtcL2ClockGating);
  update(kMmDagb0CntlMisc2, found.dagb0CntlMisc2 & ~kDagbClockGatingDisables);
  update(kMmAtcL2MiscCg, found.atcL2MiscCg | kAtcL2ClockGating | kAtcL2MemoryLightSleep);
  update(kAthubMiscCntl, found.athubMiscCntl | kAthubClockGating);
  update(kAthubMiscCntl, found.athubMiscCntl | kAthubClockGating | kAthubMemoryLightSleep);
}

void SocClockGating::disable() {
  if (!ungated_) {
    return;
  }
  // amdgpu_device_set_cg_state ungates in the reverse of the order it gates: the memory hubs, then
  // HDP and the bus interface.
  update(kMmAtcL2MiscCg, ungated_->atcL2MiscCg);
  update(kMmDagb0CntlMisc2, ungated_->dagb0CntlMisc2);
  update(kAthubMiscCntl, ungated_->athubMiscCntl);
  update(kHdpMemPowerLs, ungated_->hdpMemPowerLs);
  if (readPcie(kSmnPcieCntl2) != ungated_->pcieCntl2) {
    writePcie(kSmnPcieCntl2, ungated_->pcieCntl2);
  }
  ungated_.reset();
}

std::string SocClockGating::describe(const Values &values) {
  char text[160];
  snprintf(text, sizeof text,
           "PCIE_CNTL2 %08x, HDP_MEM_POWER_LS %08x, ATC_L2_MISC_CG %08x, DAGB0_CNTL_MISC2 %08x, "
           "ATHUB_MISC_CNTL %08x",
           values.pcieCntl2, values.hdpMemPowerLs, values.atcL2MiscCg, values.dagb0CntlMisc2,
           values.athubMiscCntl);
  return text;
}

uint32_t SocClockGating::readPcie(uint32_t address) const {
  mmio_.write(kPcieIndex2, address);
  (void)mmio_.read(kPcieIndex2);
  return mmio_.read(kPcieData2);
}

void SocClockGating::writePcie(uint32_t address, uint32_t value) const {
  mmio_.write(kPcieIndex2, address);
  (void)mmio_.read(kPcieIndex2);
  mmio_.write(kPcieData2, value);
  (void)mmio_.read(kPcieData2);
}

void SocClockGating::update(const Register &reg, uint32_t value) const {
  if (mmio_.read(reg) != value) {
    mmio_.write(reg, value);
  }
}
} // namespace desktop::amdgpu
