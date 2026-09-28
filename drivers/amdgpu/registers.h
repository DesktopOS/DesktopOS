/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU register layout
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// Registers are named as in Linux's amdgpu (MIT licensed), from which these values are taken: an
// offset within one of a block's segments, whose base the chip's IP base table gives. A register's
// byte offset in the register BAR is four times the sum. Only registers this driver uses are here.
namespace desktop::amdgpu {

enum class Block { kGc, kMmhub, kNbio, kMp0, kMp1, kSdma0, kOsssys };

struct Register {
  Block block;
  uint8_t segment;
  uint32_t offset;
  const char *name;
};

// Segment bases in dwords, from drivers/gpu/drm/amd/include/vega10_ip_offset.h, which amdgpu's
// soc15_reg_base_init uses for Vega 10, Vega 12, Raven and Renoir.
struct IpBases {
  uint32_t gc[2];
  uint32_t mmhub[1];
  uint32_t nbio[4];
  uint32_t mp0[1];
  uint32_t mp1[1];
  uint32_t sdma0[1];
  uint32_t osssys[1];
};

inline constexpr IpBases kVega10Bases{
    .gc = {0x00002000, 0x0000A000},
    .mmhub = {0x0001A000},
    .nbio = {0x00000000, 0x00000014, 0x00000D20, 0x00010400},
    .mp0 = {0x00016000},
    .mp1 = {0x00016000},
    .sdma0 = {0x00001260},
    .osssys = {0x000010A0},
};

inline size_t byteOffset(const IpBases &bases, const Register &reg) {
  uint32_t base = 0;
  switch (reg.block) {
  case Block::kGc:
    base = bases.gc[reg.segment];
    break;
  case Block::kMmhub:
    base = bases.mmhub[reg.segment];
    break;
  case Block::kNbio:
    base = bases.nbio[reg.segment];
    break;
  case Block::kMp0:
    base = bases.mp0[reg.segment];
    break;
  case Block::kMp1:
    base = bases.mp1[reg.segment];
    break;
  case Block::kSdma0:
    base = bases.sdma0[reg.segment];
    break;
  case Block::kOsssys:
    base = bases.osssys[reg.segment];
    break;
  }
  return (size_t{base} + reg.offset) * 4;
}

// The register BAR, mapped, with the chip's base table to place registers in it. Accesses outside
// the BAR read zero and write nothing, since the table and the BAR's size come from different
// places.
class Mmio {
public:
  Mmio() = default;
  Mmio(volatile uint8_t *base, size_t size, const IpBases &bases)
      : base_(base), size_(size), bases_(&bases) {}

  uint32_t read(const Register &reg) const {
    auto at = byteOffset(*bases_, reg);
    return (at + 4 <= size_) ? *reinterpret_cast<const volatile uint32_t *>(base_ + at) : 0;
  }

  void write(const Register &reg, uint32_t value) const {
    auto at = byteOffset(*bases_, reg);
    if (at + 4 <= size_) {
      *reinterpret_cast<volatile uint32_t *>(base_ + at) = value;
    }
  }

  size_t size() const { return size_; }

private:
  volatile uint8_t *base_ = nullptr;
  size_t size_ = 0;
  const IpBases *bases_ = nullptr;
};

// NBIO 7.0 (nbio_7_0_offset.h, nbio_7_0_sh_mask.h).
inline constexpr Register kRccConfigMemsize{Block::kNbio, 2, 0x00c3, "RCC_CONFIG_MEMSIZE"};
inline constexpr Register kRccDev0Epf0Strap0{Block::kNbio, 2, 0x000f, "RCC_DEV0_EPF0_STRAP0"};
inline constexpr uint32_t kStrapRevisionMask = 0x0f000000;
inline constexpr unsigned kStrapRevisionShift = 24;

// The interrupt handler's side of the bus interface: where the IH's dummy reads go, and whether its
// writes snoop.
inline constexpr Register kInterruptCntl{Block::kNbio, 2, 0x00f1, "INTERRUPT_CNTL"};
inline constexpr Register kInterruptCntl2{Block::kNbio, 2, 0x00f2, "INTERRUPT_CNTL2"};
inline constexpr uint32_t kInterruptDummyReadOverride = 0x00000001;
inline constexpr uint32_t kInterruptRequestNonSnoop = 0x00000008;

// GC 9.1 (gc_9_1_offset.h, gc_9_1_sh_mask.h).
inline constexpr Register kGrbmStatus{Block::kGc, 0, 0x0004, "GRBM_STATUS"};
inline constexpr Register kGrbmStatus2{Block::kGc, 0, 0x0002, "GRBM_STATUS2"};
inline constexpr Register kCpMeCntl{Block::kGc, 0, 0x01b6, "CP_ME_CNTL"};
inline constexpr Register kCpMecCntl{Block::kGc, 0, 0x008d, "CP_MEC_CNTL"};
inline constexpr Register kGbAddrConfig{Block::kGc, 0, 0x063e, "GB_ADDR_CONFIG"};
inline constexpr Register kGcMcVmFbOffset{Block::kGc, 0, 0x096b, "MC_VM_FB_OFFSET"};
inline constexpr Register kRlcCntl{Block::kGc, 1, 0x4c00, "RLC_CNTL"};

// The graphics hub's side of the memory controller, reported to show what firmware left it set to.
// Aperture addresses are in 256 KiB units.
inline constexpr Register kGcSystemApertureLow{Block::kGc, 0, 0x0985,
                                               "GC MC_VM_SYSTEM_APERTURE_LOW"};
inline constexpr Register kGcSystemApertureHigh{Block::kGc, 0, 0x0986,
                                                "GC MC_VM_SYSTEM_APERTURE_HIGH"};
inline constexpr Register kGcMxL1TlbCntl{Block::kGc, 0, 0x0987, "GC MC_VM_MX_L1_TLB_CNTL"};
inline constexpr Register kGcVmL2Cntl{Block::kGc, 0, 0x0840, "GC VM_L2_CNTL"};
inline constexpr Register kGcVmContext0Cntl{Block::kGc, 0, 0x0880, "GC VM_CONTEXT0_CNTL"};

// MMHUB 9.1 (mmhub_9_1_offset.h). Location fields are in 16 MiB units, 24 bits wide.
inline constexpr Register kMcVmFbLocationBase{Block::kMmhub, 0, 0x082c, "MC_VM_FB_LOCATION_BASE"};
inline constexpr Register kMcVmFbLocationTop{Block::kMmhub, 0, 0x082d, "MC_VM_FB_LOCATION_TOP"};
inline constexpr Register kMmSystemApertureLow{Block::kMmhub, 0, 0x0831,
                                               "MM MC_VM_SYSTEM_APERTURE_LOW"};
inline constexpr Register kMmSystemApertureHigh{Block::kMmhub, 0, 0x0832,
                                                "MM MC_VM_SYSTEM_APERTURE_HIGH"};
inline constexpr Register kMmMxL1TlbCntl{Block::kMmhub, 0, 0x0833, "MM MC_VM_MX_L1_TLB_CNTL"};
inline constexpr Register kMmVmL2Cntl{Block::kMmhub, 0, 0x0680, "MM VM_L2_CNTL"};
inline constexpr Register kMmVmContext0Cntl{Block::kMmhub, 0, 0x06c0, "MM VM_CONTEXT0_CNTL"};
inline constexpr uint32_t kFbLocationMask = 0x00ffffff;

// The rest of the MMHUB's VMID 0 setup, as mmhub_v1_0.c's gart_enable programs it
// (mmhub_9_1_offset.h, mmhub_9_1_sh_mask.h). The AGP window is in 16 MiB units and the default
// and fault pages are page numbers.
inline constexpr Register kMmAgpTop{Block::kMmhub, 0, 0x082e, "MM MC_VM_AGP_TOP"};
inline constexpr Register kMmAgpBot{Block::kMmhub, 0, 0x082f, "MM MC_VM_AGP_BOT"};
inline constexpr Register kMmAgpBase{Block::kMmhub, 0, 0x0830, "MM MC_VM_AGP_BASE"};
inline constexpr Register kMmSystemApertureDefaultLsb{Block::kMmhub, 0, 0x0818,
                                                      "MM MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB"};
inline constexpr Register kMmSystemApertureDefaultMsb{Block::kMmhub, 0, 0x0819,
                                                      "MM MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB"};
inline constexpr Register kMmVmL2Cntl2{Block::kMmhub, 0, 0x0681, "MM VM_L2_CNTL2"};
inline constexpr Register kMmVmL2Cntl3{Block::kMmhub, 0, 0x0682, "MM VM_L2_CNTL3"};
inline constexpr Register kMmVmL2Cntl4{Block::kMmhub, 0, 0x0697, "MM VM_L2_CNTL4"};
inline constexpr Register kMmFaultCntl2{Block::kMmhub, 0, 0x0688,
                                        "MM VM_L2_PROTECTION_FAULT_CNTL2"};
inline constexpr Register kMmFaultStatus{Block::kMmhub, 0, 0x068b,
                                         "MM VM_L2_PROTECTION_FAULT_STATUS"};
inline constexpr Register kMmFaultAddrLo{Block::kMmhub, 0, 0x068c,
                                         "MM VM_L2_PROTECTION_FAULT_ADDR_LO32"};
inline constexpr Register kMmFaultAddrHi{Block::kMmhub, 0, 0x068d,
                                         "MM VM_L2_PROTECTION_FAULT_ADDR_HI32"};
inline constexpr Register kMmFaultDefaultLo{Block::kMmhub, 0, 0x068e,
                                            "MM VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32"};
inline constexpr Register kMmFaultDefaultHi{Block::kMmhub, 0, 0x068f,
                                            "MM VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32"};
inline constexpr Register kMmContext0TableBaseLo{Block::kMmhub, 0, 0x072b,
                                                 "MM VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32"};
inline constexpr Register kMmContext0TableBaseHi{Block::kMmhub, 0, 0x072c,
                                                 "MM VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32"};
inline constexpr Register kMmContext0TableStartLo{Block::kMmhub, 0, 0x074b,
                                                  "MM VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32"};
inline constexpr Register kMmContext0TableStartHi{Block::kMmhub, 0, 0x074c,
                                                  "MM VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32"};
inline constexpr Register kMmContext0TableEndLo{Block::kMmhub, 0, 0x076b,
                                                "MM VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32"};
inline constexpr Register kMmContext0TableEndHi{Block::kMmhub, 0, 0x076c,
                                                "MM VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32"};
inline constexpr Register kMmInvalidateEng17Req{Block::kMmhub, 0, 0x06f4,
                                                "MM VM_INVALIDATE_ENG17_REQ"};
inline constexpr Register kMmInvalidateEng17Ack{Block::kMmhub, 0, 0x0706,
                                                "MM VM_INVALIDATE_ENG17_ACK"};

inline constexpr uint32_t kL1TlbEnable = 0x00000001;
inline constexpr uint32_t kL1TlbSystemAccessModeMask = 0x00000018;
inline constexpr uint32_t kL1TlbSystemAccessModeShift = 3;
inline constexpr uint32_t kL1TlbUnmappedAccess = 0x00000020;
inline constexpr uint32_t kL1TlbAdvancedDriverModel = 0x00000040;
inline constexpr uint32_t kL1TlbMtypeMask = 0x00001800;
inline constexpr uint32_t kL1TlbMtypeShift = 11;
inline constexpr uint32_t kL1TlbAtcEnable = 0x00002000;
inline constexpr uint32_t kL2CacheEnable = 0x00000001;
inline constexpr uint32_t kL2FragmentProcessing = 0x00000002;
inline constexpr uint32_t kL2Pde0CacheTagGeneration = 0x00000100;
inline constexpr uint32_t kL2PdeFaultClassification = 0x00040000;
inline constexpr uint32_t kL2Context1IdentityAccessModeMask = 0x00180000;
inline constexpr uint32_t kL2Context1IdentityAccessModeShift = 19;
inline constexpr uint32_t kL2IdentityModeFragmentSizeMask = 0x03e00000;
inline constexpr uint32_t kL2InvalidateAllL1Tlbs = 0x00000001;
inline constexpr uint32_t kL2InvalidateL2Cache = 0x00000002;
inline constexpr uint32_t kFaultPteReadRetry = 0x00040000;
inline constexpr uint32_t kContextEnable = 0x00000001;
inline constexpr uint32_t kContextPageTableDepthMask = 0x00000006;
inline constexpr uint32_t kContextRetryFault = 0x00000080;

// SDMA 4.1 (sdma0_4_1_offset.h, sdma0_4_1_sh_mask.h), the one SDMA engine of the Raven family.
// Its queue registers are the graphics queue's; the RLC queues are named only for the golden
// settings amdgpu writes to them.
inline constexpr Register kSdmaPowerCntl{Block::kSdma0, 0, 0x001a, "SDMA0_POWER_CNTL"};
inline constexpr Register kSdmaClkCtrl{Block::kSdma0, 0, 0x001b, "SDMA0_CLK_CTRL"};
inline constexpr Register kSdmaCntl{Block::kSdma0, 0, 0x001c, "SDMA0_CNTL"};
inline constexpr Register kSdmaChickenBits{Block::kSdma0, 0, 0x001d, "SDMA0_CHICKEN_BITS"};
inline constexpr Register kSdmaGbAddrConfig{Block::kSdma0, 0, 0x001e, "SDMA0_GB_ADDR_CONFIG"};
inline constexpr Register kSdmaGbAddrConfigRead{Block::kSdma0, 0, 0x001f,
                                                "SDMA0_GB_ADDR_CONFIG_READ"};
inline constexpr Register kSdmaSemWaitFailTimerCntl{Block::kSdma0, 0, 0x0021,
                                                    "SDMA0_SEM_WAIT_FAIL_TIMER_CNTL"};
inline constexpr Register kSdmaStatus{Block::kSdma0, 0, 0x0025, "SDMA0_STATUS_REG"};
inline constexpr Register kSdmaStatus1{Block::kSdma0, 0, 0x0026, "SDMA0_STATUS1_REG"};
inline constexpr Register kSdmaF32Cntl{Block::kSdma0, 0, 0x002a, "SDMA0_F32_CNTL"};
inline constexpr Register kSdmaPhase0Quantum{Block::kSdma0, 0, 0x002c, "SDMA0_PHASE0_QUANTUM"};
inline constexpr Register kSdmaPhase1Quantum{Block::kSdma0, 0, 0x002d, "SDMA0_PHASE1_QUANTUM"};
inline constexpr Register kSdmaUtcl1Watermark{Block::kSdma0, 0, 0x003d, "SDMA0_UTCL1_WATERMK"};
inline constexpr Register kSdmaUtcl1Timeout{Block::kSdma0, 0, 0x0047, "SDMA0_UTCL1_TIMEOUT"};
inline constexpr Register kSdmaUtcl1Page{Block::kSdma0, 0, 0x0048, "SDMA0_UTCL1_PAGE"};
inline constexpr Register kSdmaPhase2Quantum{Block::kSdma0, 0, 0x004f, "SDMA0_PHASE2_QUANTUM"};
inline constexpr Register kSdmaRbCntl{Block::kSdma0, 0, 0x0080, "SDMA0_GFX_RB_CNTL"};
inline constexpr Register kSdmaRbBase{Block::kSdma0, 0, 0x0081, "SDMA0_GFX_RB_BASE"};
inline constexpr Register kSdmaRbBaseHi{Block::kSdma0, 0, 0x0082, "SDMA0_GFX_RB_BASE_HI"};
inline constexpr Register kSdmaRbRptr{Block::kSdma0, 0, 0x0083, "SDMA0_GFX_RB_RPTR"};
inline constexpr Register kSdmaRbRptrHi{Block::kSdma0, 0, 0x0084, "SDMA0_GFX_RB_RPTR_HI"};
inline constexpr Register kSdmaRbWptr{Block::kSdma0, 0, 0x0085, "SDMA0_GFX_RB_WPTR"};
inline constexpr Register kSdmaRbWptrHi{Block::kSdma0, 0, 0x0086, "SDMA0_GFX_RB_WPTR_HI"};
inline constexpr Register kSdmaRbWptrPollCntl{Block::kSdma0, 0, 0x0087,
                                              "SDMA0_GFX_RB_WPTR_POLL_CNTL"};
inline constexpr Register kSdmaRbRptrAddrHi{Block::kSdma0, 0, 0x0088, "SDMA0_GFX_RB_RPTR_ADDR_HI"};
inline constexpr Register kSdmaRbRptrAddrLo{Block::kSdma0, 0, 0x0089, "SDMA0_GFX_RB_RPTR_ADDR_LO"};
inline constexpr Register kSdmaIbCntl{Block::kSdma0, 0, 0x008a, "SDMA0_GFX_IB_CNTL"};
inline constexpr Register kSdmaDoorbell{Block::kSdma0, 0, 0x0092, "SDMA0_GFX_DOORBELL"};
inline constexpr Register kSdmaRbWptrPollAddrHi{Block::kSdma0, 0, 0x00b2,
                                                "SDMA0_GFX_RB_WPTR_POLL_ADDR_HI"};
inline constexpr Register kSdmaRbWptrPollAddrLo{Block::kSdma0, 0, 0x00b3,
                                                "SDMA0_GFX_RB_WPTR_POLL_ADDR_LO"};
inline constexpr Register kSdmaMinorPtrUpdate{Block::kSdma0, 0, 0x00b5,
                                              "SDMA0_GFX_MINOR_PTR_UPDATE"};
inline constexpr Register kSdmaRlc0RbWptrPollCntl{Block::kSdma0, 0, 0x0147,
                                                  "SDMA0_RLC0_RB_WPTR_POLL_CNTL"};
inline constexpr Register kSdmaRlc0IbCntl{Block::kSdma0, 0, 0x014a, "SDMA0_RLC0_IB_CNTL"};
inline constexpr Register kSdmaRlc1RbWptrPollCntl{Block::kSdma0, 0, 0x01a7,
                                                  "SDMA0_RLC1_RB_WPTR_POLL_CNTL"};
inline constexpr Register kSdmaRlc1IbCntl{Block::kSdma0, 0, 0x01aa, "SDMA0_RLC1_IB_CNTL"};

inline constexpr uint32_t kSdmaCntlTrapEnable = 0x00000001;
inline constexpr uint32_t kSdmaCntlUtcL1Enable = 0x00000002;
inline constexpr uint32_t kSdmaCntlAutoContextSwitch = 0x00040000;
inline constexpr uint32_t kSdmaF32Halt = 0x00000001;
inline constexpr uint32_t kSdmaStatusIdle = 0x00000001;
inline constexpr uint32_t kSdmaRbEnable = 0x00000001;
inline constexpr uint32_t kSdmaRbSizeMask = 0x0000007e;
inline constexpr uint32_t kSdmaRbSizeShift = 1;
inline constexpr uint32_t kSdmaRptrWriteback = 0x00001000;
inline constexpr uint32_t kSdmaIbEnable = 0x00000001;
inline constexpr uint32_t kSdmaDoorbellEnable = 0x10000000;
inline constexpr uint32_t kSdmaWptrPollEnable = 0x00000004;

// OSSSYS 4.0 (osssys_4_0_offset.h, osssys_4_0_sh_mask.h): the interrupt handler's ring 0, which
// collects every engine's interrupts and signals the function's first MSI-X vector.
inline constexpr Register kIhRbCntl{Block::kOsssys, 0, 0x0080, "IH_RB_CNTL"};
inline constexpr Register kIhRbBase{Block::kOsssys, 0, 0x0081, "IH_RB_BASE"};
inline constexpr Register kIhRbBaseHi{Block::kOsssys, 0, 0x0082, "IH_RB_BASE_HI"};
inline constexpr Register kIhRbRptr{Block::kOsssys, 0, 0x0083, "IH_RB_RPTR"};
inline constexpr Register kIhRbWptr{Block::kOsssys, 0, 0x0084, "IH_RB_WPTR"};
inline constexpr Register kIhRbWptrAddrHi{Block::kOsssys, 0, 0x0085, "IH_RB_WPTR_ADDR_HI"};
inline constexpr Register kIhRbWptrAddrLo{Block::kOsssys, 0, 0x0086, "IH_RB_WPTR_ADDR_LO"};
inline constexpr Register kIhDoorbellRptr{Block::kOsssys, 0, 0x0087, "IH_DOORBELL_RPTR"};
inline constexpr Register kIhStatus{Block::kOsssys, 0, 0x00c2, "IH_STATUS"};

inline constexpr uint32_t kIhRbEnable = 0x00000001;
inline constexpr uint32_t kIhRbSizeMask = 0x0000003e;
inline constexpr uint32_t kIhRbSizeShift = 1;
inline constexpr uint32_t kIhRbGpuTimestamp = 0x00000080;
inline constexpr uint32_t kIhWptrWriteback = 0x00000100;
inline constexpr uint32_t kIhWptrOverflowEnable = 0x00010000;
inline constexpr uint32_t kIhEnableInterrupt = 0x00020000;
inline constexpr uint32_t kIhMcSnoop = 0x00100000;
inline constexpr uint32_t kIhRptrRearm = 0x00200000;
inline constexpr uint32_t kIhMcReadOnly = 0x00400000;
inline constexpr uint32_t kIhMcVmidMask = 0x0f000000;
inline constexpr uint32_t kIhMcSpaceMask = 0x70000000;
inline constexpr uint32_t kIhMcSpaceShift = 28;
inline constexpr uint32_t kIhWptrOverflowClear = 0x80000000;
inline constexpr uint32_t kIhWptrOverflow = 0x00000001;
inline constexpr uint32_t kIhWptrOffsetMask = 0x0003fffc;
inline constexpr uint32_t kIhDoorbellEnable = 0x10000000;
inline constexpr unsigned kFbLocationShift = 24;

// MP 10.0 (mp_10_0_offset.h): the PSP's (MP0) and SMU's (MP1) message registers. The SMU's mailbox
// is three of them, as smu10_smumgr.c uses them: the message, its argument (and afterwards its
// result), and the response to the last message.
inline constexpr Register kMp0C2pMsg33{Block::kMp0, 0, 0x0061, "MP0_SMN_C2PMSG_33"};
inline constexpr Register kMp0C2pMsg81{Block::kMp0, 0, 0x0091, "MP0_SMN_C2PMSG_81"};

// The PSP's ring, as psp_v10_0.c uses it: C2PMSG_64 takes ring commands and answers them, 67 is the
// write pointer in dwords, and 69-71 are the ring's GPU address and size.
inline constexpr Register kMp0C2pMsg64{Block::kMp0, 0, 0x0080, "MP0_SMN_C2PMSG_64"};
inline constexpr Register kMp0C2pMsg67{Block::kMp0, 0, 0x0083, "MP0_SMN_C2PMSG_67"};
inline constexpr Register kMp0C2pMsg69{Block::kMp0, 0, 0x0085, "MP0_SMN_C2PMSG_69"};
inline constexpr Register kMp0C2pMsg70{Block::kMp0, 0, 0x0086, "MP0_SMN_C2PMSG_70"};
inline constexpr Register kMp0C2pMsg71{Block::kMp0, 0, 0x0087, "MP0_SMN_C2PMSG_71"};
inline constexpr Register kMp1C2pMsg66{Block::kMp1, 0, 0x0282, "MP1_SMN_C2PMSG_66"};
inline constexpr Register kMp1C2pMsg82{Block::kMp1, 0, 0x0292, "MP1_SMN_C2PMSG_82"};
inline constexpr Register kMp1C2pMsg90{Block::kMp1, 0, 0x029a, "MP1_SMN_C2PMSG_90"};

// SMU 10 messages and responses (pm/powerplay/inc/rv_ppsmc.h). Only those this driver sends.
namespace smu10 {
inline constexpr uint16_t kGetSmuVersion = 0x02;
inline constexpr uint16_t kGetDriverIfVersion = 0x03;
inline constexpr uint16_t kGetMinGfxclkFrequency = 0x2c;
inline constexpr uint16_t kGetMaxGfxclkFrequency = 0x2d;
inline constexpr uint16_t kPowerUpSdma = 0x0e;

inline constexpr uint32_t kResultOk = 0x01;
inline constexpr uint32_t kResultFailed = 0xff;
inline constexpr uint32_t kResultUnknownCommand = 0xfe;
inline constexpr uint32_t kResultRejectedPrerequisite = 0xfd;
inline constexpr uint32_t kResultRejectedBusy = 0xfc;
} // namespace smu10
} // namespace desktop::amdgpu
