/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU memory hub
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "pm4.h"
#include "registers.h"

#include <array>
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
  // Engine 0's; each later engine's are two registers on.
  const Register &invalidateRangeLo, &invalidateRangeHi;
  // VMID 1's; a later VMID's are one register on for the control and two for each address.
  const Register &context1Cntl, &context1BaseLo, &context1BaseHi, &context1StartLo,
      &context1StartHi, &context1EndLo, &context1EndHi;
  const Register &faultCntl;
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
                                      kGcInvalidateEng17Ack,
                                      kGcInvalidateEng0RangeLo,
                                      kGcInvalidateEng0RangeHi,
                                      kGcContext1Cntl,
                                      kGcContext1TableBaseLo,
                                      kGcContext1TableBaseHi,
                                      kGcContext1TableStartLo,
                                      kGcContext1TableStartHi,
                                      kGcContext1TableEndLo,
                                      kGcContext1TableEndHi,
                                      kGcFaultCntl};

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
                                     kMmInvalidateEng17Ack,
                                     kMmInvalidateEng0RangeLo,
                                     kMmInvalidateEng0RangeHi,
                                     kMmContext1Cntl,
                                     kMmContext1TableBaseLo,
                                     kMmContext1TableBaseHi,
                                     kMmContext1TableStartLo,
                                     kMmContext1TableStartHi,
                                     kMmContext1TableEndLo,
                                     kMmContext1TableEndHi,
                                     kMmFaultCntl};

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

  // A process VMID (1-15), set up as gfxhub_v1_0_setup_vmid_config does on Raven: a four-level
  // table rooted at `root`, a physical address, over the whole 48-bit range. Faults on it may
  // retry, as amdgpu allows on the Raven family, but only for a client that asks to: the CPC does
  // not, so a compute queue's own access to an unmapped page faults once and stalls the queue.
  void enableContext(uint32_t vmid, uint64_t root);

  // Turns a process VMID's translation off, so any access through it faults to the default page.
  // The caller flushes it afterwards.
  void disableContext(uint32_t vmid);

  // Enables every process VMID enabled now again with the same table, and flushes each, after
  // waking cleared the hub. False if a flush is not acknowledged.
  bool restoreContexts();

  // gfxhub_v1_0_gart_disable and mmhub_v1_0_gart_disable, before a reset: every context off, the
  // L1 TLB and its advanced driver model off, and the L2 cache off, which drops the translations
  // and requests they hold. enableSystemDomain and restoreContexts set them up again; the process
  // contexts' tables are remembered for that.
  void disable();

  // Invalidates a VMID's translations and waits for the hub to acknowledge. False if it does not.
  // The driver's own flushes use invalidation engine 17, as amdgpu's do.
  bool flush(uint32_t vmid = 0);

  // What a ring writes to reload process VMID `vmid`'s table base `root` and invalidate its
  // translations with invalidation `engine`, as gmc_v9_0_emit_flush_gpu_tlb does. amdgpu gives each
  // ring on a hub its own engine, the first free of 0, 1 and 4-16, in the order the rings were
  // created.
  pm4::VmFlush ringFlush(uint32_t vmid, uint64_t root, uint32_t engine) const;

  struct Fault {
    uint32_t status = 0;
    // The page the fault was on, as a GPU address.
    uint64_t address = 0;
  };

  // The last protection fault the L2 recorded, for a report after an engine stalls.
  Fault lastFault() const;

  // Lets the L2 record the next fault, as gmc_v9_0_process_interrupt does after reading one.
  void clearFault();

  const HubRegisters &registers() const { return registers_; }

private:
  const Mmio &mmio_;
  const HubRegisters &registers_;
  // Each process VMID's root table while enabled, or zero.
  std::array<uint64_t, 16> roots_{};
};
} // namespace desktop::amdgpu
