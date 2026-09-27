/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU memory hub
 *   Desktop Drivers
 **********************************************************/
#include "hub.h"

#include <chrono>

namespace desktop::amdgpu {
namespace {

constexpr unsigned kPageShift = 12;

// The system aperture's bounds are in 256 KiB units, and the AGP window's in 16 MiB units; amdgpu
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

// gmc_v9_0_get_invalidate_req for VMID 0, flush type 0: every L2 level and the L1 TLBs. Engine 17
// is the one amdgpu keeps for the driver's own flushes.
constexpr uint32_t kInvalidateVmid0 = 0x007c0001;
constexpr uint32_t kAckVmid0 = 0x00000001;
constexpr auto kFlushTimeout = std::chrono::milliseconds(100);
} // namespace

void MemoryHub::modify(const Register &reg, uint32_t clear, uint32_t set) {
  mmio_.write(reg, (mmio_.read(reg) & ~clear) | set);
}

void MemoryHub::enableSystemDomain(uint64_t frameBufferStart, uint64_t frameBufferEnd,
                                   const CarveOutRange &pageTable,
                                   const CarveOutRange &defaultPage) {
  // mmhub_v1_0_init_gart_aperture_regs: context 0's page table and the GART range it covers, one
  // entry per page, from GPU address zero.
  auto base = pageTable.physical | kPdeValid;
  auto lastPage = pageTable.size / sizeof(uint64_t) - 1;
  mmio_.write(kMmContext0TableBaseLo, static_cast<uint32_t>(base));
  mmio_.write(kMmContext0TableBaseHi, static_cast<uint32_t>(base >> 32));
  mmio_.write(kMmContext0TableStartLo, 0);
  mmio_.write(kMmContext0TableStartHi, 0);
  mmio_.write(kMmContext0TableEndLo, static_cast<uint32_t>(lastPage));
  mmio_.write(kMmContext0TableEndHi, static_cast<uint32_t>(lastPage >> 32));

  // mmhub_v1_0_init_system_aperture_regs.
  mmio_.write(kMmAgpBase, 0);
  mmio_.write(kMmAgpBot, kAgpDisabledBottom);
  mmio_.write(kMmAgpTop, 0);
  mmio_.write(kMmSystemApertureLow, static_cast<uint32_t>(frameBufferStart >> kApertureShift));
  mmio_.write(kMmSystemApertureHigh, static_cast<uint32_t>(frameBufferEnd >> kApertureShift));
  auto defaultFrame = defaultPage.physical >> kPageShift;
  mmio_.write(kMmSystemApertureDefaultLsb, static_cast<uint32_t>(defaultFrame));
  mmio_.write(kMmSystemApertureDefaultMsb, static_cast<uint32_t>(defaultFrame >> 32));
  mmio_.write(kMmFaultDefaultLo, static_cast<uint32_t>(defaultFrame));
  mmio_.write(kMmFaultDefaultHi, static_cast<uint32_t>(defaultFrame >> 32));
  modify(kMmFaultCntl2, 0, kFaultPteReadRetry);

  // mmhub_v1_0_init_tlb_regs.
  modify(kMmMxL1TlbCntl, kL1TlbSystemAccessModeMask | kL1TlbUnmappedAccess | kL1TlbMtypeMask,
         kL1TlbEnable | (kSystemAccessBoth << kL1TlbSystemAccessModeShift) |
             kL1TlbAdvancedDriverModel | (kMtypeUncached << kL1TlbMtypeShift) | kL1TlbAtcEnable);

  // mmhub_v1_0_init_cache_regs.
  modify(kMmVmL2Cntl,
         kL2Pde0CacheTagGeneration | kL2PdeFaultClassification | kL2Context1IdentityAccessModeMask |
             kL2IdentityModeFragmentSizeMask,
         kL2CacheEnable | kL2FragmentProcessing | (1u << kL2Context1IdentityAccessModeShift));
  modify(kMmVmL2Cntl2, 0, kL2InvalidateAllL1Tlbs | kL2InvalidateL2Cache);
  mmio_.write(kMmVmL2Cntl3, kL2Cntl3);
  mmio_.write(kMmVmL2Cntl4, kL2Cntl4);

  // mmhub_v1_0_enable_system_domain: a one-level table, and no retry on faults.
  modify(kMmVmContext0Cntl, kContextPageTableDepthMask | kContextRetryFault, kContextEnable);
}

bool MemoryHub::flush() {
  mmio_.write(kMmInvalidateEng17Req, kInvalidateVmid0);
  auto deadline = std::chrono::steady_clock::now() + kFlushTimeout;
  do {
    if (mmio_.read(kMmInvalidateEng17Ack) & kAckVmid0) {
      return true;
    }
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}

MemoryHub::Fault MemoryHub::lastFault() const {
  Fault fault;
  fault.status = mmio_.read(kMmFaultStatus);
  fault.address = ((uint64_t{mmio_.read(kMmFaultAddrHi)} << 32) | mmio_.read(kMmFaultAddrLo))
                  << kPageShift;
  return fault;
}
} // namespace desktop::amdgpu
