/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU memory hub
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"

#include <cstdint>

namespace desktop::amdgpu {

// One memory hub's registers. The GFXHUB, which the graphics and compute engines use, and the
// MMHUB, which SDMA, the IH and the rest use, have the same registers at different offsets.
struct HubRegisters {
  const char *name;
  const Register &agpTop, &agpBot, &agpBase;
  const Register &apertureLow, &apertureHigh, &apertureDefaultLsb, &apertureDefaultMsb;
  const Register &l1TlbCntl, &l2Cntl, &l2Cntl2, &l2Cntl3, &l2Cntl4;
  const Register &faultCntl2, &faultStatus, &faultAddrLo, &faultAddrHi, &faultDefaultLo,
      &faultDefaultHi;
  const Register &context0Cntl, &tableBaseLo, &tableBaseHi, &tableStartLo, &tableStartHi,
      &tableEndLo, &tableEndHi;
  const Register &invalidateReq, &invalidateAck;
};

inline constexpr HubRegisters kGfxhub{"GFXHUB",
                                      kGcAgpTop,
                                      kGcAgpBot,
                                      kGcAgpBase,
                                      kGcSystemApertureLow,
                                      kGcSystemApertureHigh,
                                      kGcSystemApertureDefaultLsb,
                                      kGcSystemApertureDefaultMsb,
                                      kGcMxL1TlbCntl,
                                      kGcVmL2Cntl,
                                      kGcVmL2Cntl2,
                                      kGcVmL2Cntl3,
                                      kGcVmL2Cntl4,
                                      kGcFaultCntl2,
                                      kGcFaultStatus,
                                      kGcFaultAddrLo,
                                      kGcFaultAddrHi,
                                      kGcFaultDefaultLo,
                                      kGcFaultDefaultHi,
                                      kGcVmContext0Cntl,
                                      kGcContext0TableBaseLo,
                                      kGcContext0TableBaseHi,
                                      kGcContext0TableStartLo,
                                      kGcContext0TableStartHi,
                                      kGcContext0TableEndLo,
                                      kGcContext0TableEndHi,
                                      kGcInvalidateEng17Req,
                                      kGcInvalidateEng17Ack};

inline constexpr HubRegisters kMmhub{"MMHUB",
                                     kMmAgpTop,
                                     kMmAgpBot,
                                     kMmAgpBase,
                                     kMmSystemApertureLow,
                                     kMmSystemApertureHigh,
                                     kMmSystemApertureDefaultLsb,
                                     kMmSystemApertureDefaultMsb,
                                     kMmMxL1TlbCntl,
                                     kMmVmL2Cntl,
                                     kMmVmL2Cntl2,
                                     kMmVmL2Cntl3,
                                     kMmVmL2Cntl4,
                                     kMmFaultCntl2,
                                     kMmFaultStatus,
                                     kMmFaultAddrLo,
                                     kMmFaultAddrHi,
                                     kMmFaultDefaultLo,
                                     kMmFaultDefaultHi,
                                     kMmVmContext0Cntl,
                                     kMmContext0TableBaseLo,
                                     kMmContext0TableBaseHi,
                                     kMmContext0TableStartLo,
                                     kMmContext0TableStartHi,
                                     kMmContext0TableEndLo,
                                     kMmContext0TableEndHi,
                                     kMmInvalidateEng17Req,
                                     kMmInvalidateEng17Ack};

// A hub's VMID 0, set up as gfxhub_v1_0.c's and mmhub_v1_0.c's gart_enable do: the system aperture
// covers the frame buffer, so a GPU address in the carve-out reaches it untranslated; the L1 TLB
// and L2 cache are on; and context 0 translates a GART range below the frame buffer through a
// one-level page table. The MMHUB's VMID 0 is where SDMA's kernel queue and the IH run, the
// GFXHUB's where the CP's kernel rings do.
class MemoryHub {
public:
  MemoryHub(const Mmio &mmio, const HubRegisters &registers) : mmio_(mmio), registers_(registers) {}

  // `frameBufferStart` and `frameBufferEnd` are the frame buffer's first and last GPU addresses.
  // `pageTable` is one zeroed page, so every GART address is invalid and faults to `defaultPage`,
  // as does an access in the aperture that maps nothing. Raven2's aperture ends a unit later, since
  // it cannot reach frame buffer memory at the aperture's last address.
  void enableSystemDomain(uint64_t frameBufferStart, uint64_t frameBufferEnd,
                          const CarveOutRange &pageTable, const CarveOutRange &defaultPage,
                          bool raven2);

  // Invalidates VMID 0's translations and waits for the hub to acknowledge. False if it does not.
  bool flush();

  struct Fault {
    uint32_t status = 0;
    // The page the fault was on, as a GPU address.
    uint64_t address = 0;
  };

  // The last protection fault the L2 recorded, for a report after an engine stalls.
  Fault lastFault() const;

  const HubRegisters &registers() const { return registers_; }

private:
  const Mmio &mmio_;
  const HubRegisters &registers_;
};
} // namespace desktop::amdgpu
