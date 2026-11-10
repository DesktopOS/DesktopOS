/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU memory hub
 *   Desktop Drivers
 **********************************************************/
#include "hub.h"

#include <chrono>

namespace desktop::amdgpu {
namespace {

constexpr unsigned kPageShift = 12;

// The system aperture's bounds are in 256 KB units, and the AGP window's in 16 MB units; amdgpu
// disables the AGP window on this chip by putting its bottom above its top.
constexpr unsigned kApertureShift = 18;
constexpr uint32_t kAgpDisabledBottom = 0x00ffffff;

// MC_VM_MX_L1_TLB_CNTL's system access mode 3: an address in the system aperture is used as it is,
// and any other goes through context 0's page table. MTYPE 3 is uncached.
constexpr uint32_t kSystemAccessBoth = 3;
constexpr uint32_t kMtypeUncached = 3;

// VM_L2_CNTL3 and VM_L2_CNTL4 as amdgpu writes them whole on this chip: the defaults with the bank
// select and big-fragment size for a GMC that does not translate further, and page table fetches
// through the frame buffer path.
constexpr uint32_t kL2Cntl3 = 0x80130009;
constexpr uint32_t kL2Cntl4 = 0x00000001;

// A page directory entry's valid bit, which amdgpu_gmc_pd_addr sets on the page table's address.
constexpr uint64_t kPdeValid = 1;

// gmc_v9_0_get_invalidate_req, flush type 0: every L2 level and the L1 TLBs, for the VMIDs in the
// low 16 bits. Engine 17 is the one amdgpu keeps for the driver's own flushes, and acknowledges
// each VMID by its bit.
constexpr uint32_t kInvalidateAllLevels = 0x007c0000;
constexpr int32_t kDriverEngine = 17;

// gfxhub_v1_0_program_invalidation and mmhub_v1_0_program_invalidation: each of the eighteen
// engines invalidates every page, from page 0 to the last of 49-bit addresses. An engine
// invalidates only within its range, and firmware leaves ranges that miss process addresses: on
// Picasso a flush left VMID 1's translation of GPU 100040000 in place.
constexpr uint32_t kInvalidationEngines = 18;
constexpr uint32_t kInvalidateRangeLo = 0xffffffff;
constexpr uint32_t kInvalidateRangeHi = 0x1f;

// amdgpu_vm_adjust_size(256 TB, 9, 3, 48) on Raven and Picasso: three levels of directory above
// the page tables, 512 entries each, over 48 bits.
constexpr uint32_t kProcessDepth = 3;
constexpr uint64_t kLastProcessPage = (uint64_t{1} << 36) - 1;
constexpr auto kFlushTimeout = std::chrono::milliseconds(100);
} // namespace

void MemoryHub::enableSystemDomain(uint64_t frameBufferStart, uint64_t frameBufferEnd,
                                   const CarveOutRange &pageTable, const CarveOutRange &defaultPage,
                                   bool raven2) {
  const auto &r = registers_;
  // gart_enable's init_gart_aperture_regs: context 0's page table and the GART range it covers, one
  // entry per page, from GPU address zero.
  auto base = pageTable.physical | kPdeValid;
  auto lastPage = pageTable.size / sizeof(uint64_t) - 1;
  mmio_.write(r.tableBaseLo, static_cast<uint32_t>(base));
  mmio_.write(r.tableBaseHi, static_cast<uint32_t>(base >> 32));
  mmio_.write(r.tableStartLo, 0);
  mmio_.write(r.tableStartHi, 0);
  mmio_.write(r.tableEndLo, static_cast<uint32_t>(lastPage));
  mmio_.write(r.tableEndHi, static_cast<uint32_t>(lastPage >> 32));

  // init_system_aperture_regs.
  mmio_.write(r.agpBase, 0);
  mmio_.write(r.agpBot, kAgpDisabledBottom);
  mmio_.write(r.agpTop, 0);
  mmio_.write(r.apertureLow, static_cast<uint32_t>(frameBufferStart >> kApertureShift));
  mmio_.write(r.apertureHigh,
              static_cast<uint32_t>(frameBufferEnd >> kApertureShift) + (raven2 ? 1 : 0));
  auto defaultFrame = defaultPage.physical >> kPageShift;
  mmio_.write(r.apertureDefaultLsb, static_cast<uint32_t>(defaultFrame));
  mmio_.write(r.apertureDefaultMsb, static_cast<uint32_t>(defaultFrame >> 32));
  mmio_.write(r.faultDefaultLo, static_cast<uint32_t>(defaultFrame));
  mmio_.write(r.faultDefaultHi, static_cast<uint32_t>(defaultFrame >> 32));
  mmio_.modify(r.faultCntl2, 0, kFaultPteReadRetry);

  // init_tlb_regs.
  mmio_.modify(r.l1TlbCntl, kL1TlbSystemAccessModeMask | kL1TlbUnmappedAccess | kL1TlbMtypeMask,
               kL1TlbEnable | (kSystemAccessBoth << kL1TlbSystemAccessModeShift) |
                   kL1TlbAdvancedDriverModel | (kMtypeUncached << kL1TlbMtypeShift) |
                   kL1TlbAtcEnable);

  // init_cache_regs.
  mmio_.modify(r.l2Cntl,
               kL2Pde0CacheTagGeneration | kL2PdeFaultClassification |
                   kL2Context1IdentityAccessModeMask | kL2IdentityModeFragmentSizeMask,
               kL2CacheEnable | kL2FragmentProcessing | (1u << kL2Context1IdentityAccessModeShift));
  mmio_.modify(r.l2Cntl2, 0, kL2InvalidateAllL1Tlbs | kL2InvalidateL2Cache);
  mmio_.write(r.l2Cntl3, kL2Cntl3);
  mmio_.write(r.l2Cntl4, kL2Cntl4);

  for (uint32_t engine = 0; engine < kInvalidationEngines; ++engine) {
    auto at = [engine](const Register &reg) {
      return Register{reg.block, reg.segment, reg.offset + 2 * engine, reg.name};
    };
    mmio_.write(at(r.invalidateRangeLo), kInvalidateRangeLo);
    mmio_.write(at(r.invalidateRangeHi), kInvalidateRangeHi);
  }

  // enable_system_domain: a one-level table, and no retry on faults.
  mmio_.modify(r.context0Cntl, kContextPageTableDepthMask | kContextRetryFault, kContextEnable);
}

void MemoryHub::enableContext(uint32_t vmid, uint64_t root) {
  roots_[vmid] = root;
  const auto &r = registers_;
  auto shift = [](const Register &reg, uint32_t by) {
    return Register{reg.block, reg.segment, reg.offset + by, reg.name};
  };
  auto one = vmid - 1;
  auto two = 2 * (vmid - 1);
  auto base = root | kPdeValid;
  mmio_.write(shift(r.context1BaseLo, two), static_cast<uint32_t>(base));
  mmio_.write(shift(r.context1BaseHi, two), static_cast<uint32_t>(base >> 32));
  mmio_.write(shift(r.context1StartLo, two), 0);
  mmio_.write(shift(r.context1StartHi, two), 0);
  mmio_.write(shift(r.context1EndLo, two), static_cast<uint32_t>(kLastProcessPage));
  mmio_.write(shift(r.context1EndHi, two), static_cast<uint32_t>(kLastProcessPage >> 32));
  mmio_.modify(shift(r.context1Cntl, one), kContextPageTableDepthMask | kContextBlockSizeMask,
               kContextEnable | (kProcessDepth << kContextPageTableDepthShift) |
                   kContextRetryFault);
}

void MemoryHub::disableContext(uint32_t vmid) {
  roots_[vmid] = 0;
  const auto &r = registers_;
  mmio_.modify(Register{r.context1Cntl.block, r.context1Cntl.segment,
                        r.context1Cntl.offset + (vmid - 1), r.context1Cntl.name},
               kContextEnable, 0);
}

bool MemoryHub::restoreContexts() {
  bool acknowledged = true;
  for (uint32_t vmid = 1; vmid < roots_.size(); ++vmid) {
    if (roots_[vmid]) {
      enableContext(vmid, roots_[vmid]);
      acknowledged = flush(vmid) && acknowledged;
    }
  }
  return acknowledged;
}

void MemoryHub::disable() {
  const auto &r = registers_;
  mmio_.write(r.context0Cntl, 0);
  for (uint32_t vmid = 1; vmid < roots_.size(); ++vmid) {
    mmio_.write(Register{r.context1Cntl.block, r.context1Cntl.segment,
                         r.context1Cntl.offset + (vmid - 1), r.context1Cntl.name},
                0);
  }
  mmio_.modify(r.l1TlbCntl, kL1TlbEnable | kL1TlbAdvancedDriverModel, 0);
  mmio_.modify(r.l2Cntl, kL2CacheEnable, 0);
  mmio_.write(r.l2Cntl3, 0);
}

bool MemoryHub::flush(uint32_t vmid) {
  mmio_.write(registers_.invalidateReq, kInvalidateAllLevels | (1u << vmid));
  // gmc_v9_0_flush_gpu_tlb's dummy read: before GC 9.4.2, the GFXHUB's acknowledgement can still
  // be the last invalidation's until the request has been read back.
  (void)mmio_.read(registers_.invalidateReq);
  auto deadline = std::chrono::steady_clock::now() + kFlushTimeout;
  do {
    if (mmio_.read(registers_.invalidateAck) & (1u << vmid)) {
      return true;
    }
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}

pm4::VmFlush MemoryHub::ringFlush(uint32_t vmid, uint64_t root, uint32_t engine) const {
  // The engines' registers are consecutive, and engine 17's are the ones the hub names.
  const auto &r = registers_;
  auto two = 2 * (vmid - 1);
  auto at = [this](const Register &reg, int32_t by) {
    return mmio_.index(Register{reg.block, reg.segment, reg.offset + by, reg.name});
  };
  auto fromLast = static_cast<int32_t>(engine) - kDriverEngine;
  return pm4::VmFlush{
      .vmid = vmid,
      .tableBaseLo = at(r.context1BaseLo, static_cast<int32_t>(two)),
      .tableBaseHi = at(r.context1BaseHi, static_cast<int32_t>(two)),
      .tableBase = root | kPdeValid,
      .request = at(r.invalidateReq, fromLast),
      .acknowledge = at(r.invalidateAck, fromLast),
      .requestValue = kInvalidateAllLevels | (1u << vmid),
  };
}

MemoryHub::Fault MemoryHub::lastFault() const {
  Fault fault;
  fault.status = mmio_.read(registers_.faultStatus);
  fault.address =
      ((uint64_t{mmio_.read(registers_.faultAddrHi)} << 32) | mmio_.read(registers_.faultAddrLo))
      << kPageShift;
  return fault;
}

void MemoryHub::clearFault() { mmio_.modify(registers_.faultCntl, 0, kFaultClearStatus); }
} // namespace desktop::amdgpu
