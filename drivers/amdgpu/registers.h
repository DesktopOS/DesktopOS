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

enum class Block { kGc, kMmhub, kNbio, kMp0, kMp1 };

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
};

inline constexpr IpBases kVega10Bases{
    .gc = {0x00002000, 0x0000A000},
    .mmhub = {0x0001A000},
    .nbio = {0x00000000, 0x00000014, 0x00000D20, 0x00010400},
    .mp0 = {0x00016000},
    .mp1 = {0x00016000},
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

inline constexpr uint32_t kResultOk = 0x01;
inline constexpr uint32_t kResultFailed = 0xff;
inline constexpr uint32_t kResultUnknownCommand = 0xfe;
inline constexpr uint32_t kResultRejectedPrerequisite = 0xfd;
inline constexpr uint32_t kResultRejectedBusy = 0xfc;
} // namespace smu10
} // namespace desktop::amdgpu
