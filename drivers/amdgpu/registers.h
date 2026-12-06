/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU register layout
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright (C) 2017  Advanced Micro Devices, Inc.
 * Copyright (C) 2020  Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <cstddef>
#include <cstdint>

// Registers are named as in Linux's amdgpu (MIT licensed), from which these values are taken: an
// offset within one of a block's segments, whose base the chip's IP base table gives. A register's
// byte offset in the register BAR is four times the sum. Only registers this driver uses are here.
namespace desktop::amdgpu {

enum class Block {
  kGc,
  kMmhub,
  kAthub,
  kHdp,
  kNbio,
  kMp0,
  kMp1,
  kSdma0,
  kOsssys,
  kPwr,
  kThm,
  kDce,
  kUvd
};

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
  uint32_t athub[1];
  uint32_t hdp[1];
  uint32_t nbio[4];
  uint32_t mp0[1];
  uint32_t mp1[1];
  uint32_t sdma0[1];
  uint32_t osssys[1];
  uint32_t pwr[1];
  uint32_t thm[1];
  uint32_t dce[3];
  uint32_t uvd[2];
};

inline constexpr IpBases kVega10Bases{
    .gc = {0x00002000, 0x0000A000},
    .mmhub = {0x0001A000},
    .athub = {0x00000C20},
    .hdp = {0x00000F20},
    .nbio = {0x00000000, 0x00000014, 0x00000D20, 0x00010400},
    .mp0 = {0x00016000},
    .mp1 = {0x00016000},
    .sdma0 = {0x00001260},
    .osssys = {0x000010A0},
    .pwr = {0x00016A00},
    .thm = {0x00016600},
    .dce = {0x00000012, 0x000000C0, 0x000034C0},
    .uvd = {0x00007800, 0x00007E00},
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
  case Block::kAthub:
    base = bases.athub[reg.segment];
    break;
  case Block::kHdp:
    base = bases.hdp[reg.segment];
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
  case Block::kPwr:
    base = bases.pwr[reg.segment];
    break;
  case Block::kThm:
    base = bases.thm[reg.segment];
    break;
  case Block::kDce:
    base = bases.dce[reg.segment];
    break;
  case Block::kUvd:
    base = bases.uvd[reg.segment];
    break;
  }
  return (size_t{base} + reg.offset) * 4;
}

// The register BAR, mapped, with the chip's base table to place registers in it. Accesses outside
// the BAR read zero and write nothing, since the table and the BAR's size come from different
// places.
class GfxOff;

class Mmio {
public:
  Mmio() = default;
  Mmio(volatile uint8_t *base, size_t size, const IpBases &bases)
      : base_(base), size_(size), bases_(&bases) {}

  // From here on, every graphics-core register access first makes sure the engine is on. See
  // gfxoff.h.
  void guardGraphics(GfxOff *gfxOff) { gfxOff_ = gfxOff; }

  uint32_t read(const Register &reg) const {
    awaken(reg);
    auto at = byteOffset(*bases_, reg);
    return (at + 4 <= size_) ? *reinterpret_cast<const volatile uint32_t *>(base_ + at) : 0;
  }

  void write(const Register &reg, uint32_t value) const {
    awaken(reg);
    auto at = byteOffset(*bases_, reg);
    if (at + 4 <= size_) {
      *reinterpret_cast<volatile uint32_t *>(base_ + at) = value;
    }
  }

  size_t size() const { return size_; }

  // A register's index in dwords from the start of the BAR, as packets that write registers name
  // it.
  uint32_t index(const Register &reg) const {
    return static_cast<uint32_t>(byteOffset(*bases_, reg) / 4);
  }

  // Replaces the bits in `clear` with `set`, reading only when some bits are kept.
  void modify(const Register &reg, uint32_t clear, uint32_t set) const {
    write(reg, ((clear == 0xffffffff) ? 0 : (read(reg) & ~clear)) | set);
  }

  // A register by its dword index from the BAR's start, as the video BIOS's tables name them. These
  // skip the graphics guard: the tables reach the display, the SMU and the bus interface, never
  // the graphics core.
  uint32_t readIndex(uint32_t index) const {
    auto at = size_t{index} * 4;
    return (at + 4 <= size_) ? *reinterpret_cast<const volatile uint32_t *>(base_ + at) : 0;
  }

  void writeIndex(uint32_t index, uint32_t value) const {
    auto at = size_t{index} * 4;
    if (at + 4 <= size_) {
      *reinterpret_cast<volatile uint32_t *>(base_ + at) = value;
    }
  }

private:
  void awaken(const Register &reg) const {
    if (gfxOff_ && (reg.block == Block::kGc)) {
      awakenGraphics();
    }
  }

  // Defined in gfxoff.cpp, which knows GfxOff.
  void awakenGraphics() const;

  volatile uint8_t *base_ = nullptr;
  size_t size_ = 0;
  const IpBases *bases_ = nullptr;
  GfxOff *gfxOff_ = nullptr;
};

// One of amdgpu's golden settings: the bits of a register to replace, and their values.
struct Golden {
  const Register *reg;
  uint32_t mask;
  uint32_t value;
};

// soc15_program_register_sequence: a full mask writes the value whole; otherwise only the masked
// bits of the value are merged in.
template <size_t count> void programGolden(const Mmio &mmio, const Golden (&settings)[count]) {
  for (const auto &golden : settings) {
    mmio.modify(*golden.reg, golden.mask, golden.value & golden.mask);
  }
}

// DCN 1.0 (dcn_1_0_offset.h, dcn_1_0_sh_mask.h): whether the display is in VGA mode, and the size
// of the first pipe's scanout, which say how much frame buffer memory firmware is scanning out.
inline constexpr Register kD1VgaControl{Block::kDce, 1, 0x000c, "D1VGA_CONTROL"};
inline constexpr uint32_t kD1VgaModeEnable = 0x00000001;
inline constexpr Register kHubp0PriViewportDimension{Block::kDce, 2, 0x055d,
                                                     "HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION"};
inline constexpr uint32_t kViewportWidthMask = 0x00003fff;
inline constexpr uint32_t kViewportHeightMask = 0x3fff0000;
inline constexpr unsigned kViewportHeightShift = 16;

// The first pipe's surface: its format, layout and pitch, where it is, how it flips, and whether
// the pipe fetches it at all. See The display engine in the README.
inline constexpr Register kHubp0SurfaceConfig{Block::kDce, 2, 0x0559,
                                              "HUBP0_DCSURF_SURFACE_CONFIG"};
inline constexpr uint32_t kSurfacePixelFormatMask = 0x0000007f;
inline constexpr uint32_t kSurfaceFormatArgb8888 = 8;
// ARGB2101010: ten bits each of red, green and blue, blue lowest, two of alpha on top, as
// hubp1_program_pixel_format and dpp1_cnv_setup number it in the hub and the DPP alike.
inline constexpr uint32_t kSurfaceFormatArgb2101010 = 10;
inline constexpr Register kHubp0AddrConfig{Block::kDce, 2, 0x055a, "HUBP0_DCSURF_ADDR_CONFIG"};
inline constexpr Register kHubp0TilingConfig{Block::kDce, 2, 0x055b, "HUBP0_DCSURF_TILING_CONFIG"};
inline constexpr uint32_t kTilingSwModeMask = 0x0000001f;
// GFX9's swizzle modes by number (AddrSwizzleMode): 25 is 64 KB blocks, standard, XOR-ed.
inline constexpr uint32_t kSwizzle64KbSX = 25;
inline constexpr Register kHubp0RequestSizeConfig{Block::kDce, 2, 0x0564,
                                                  "HUBP0_DCHUBP_REQ_SIZE_CONFIG"};
// The rows the pipe fetches at a time, as a power of two.
inline constexpr uint32_t kSwathHeightMask = 0x00000007;
inline constexpr Register kHubp0Cntl{Block::kDce, 2, 0x0566, "HUBP0_DCHUBP_CNTL"};
inline constexpr uint32_t kHubpBlankEnable = 0x00000001;
inline constexpr uint32_t kHubpNoOutstandingRequest = 0x00000002;
inline constexpr uint32_t kHubpTtuDisable = 0x00001000;
inline constexpr uint32_t kHubpUnderflowStatus = 0x10000000;
inline constexpr uint32_t kHubpUnderflowClear = 0x80000000;
inline constexpr Register kHubp0SurfacePitch{Block::kDce, 2, 0x057b,
                                             "HUBPREQ0_DCSURF_SURFACE_PITCH"};
inline constexpr uint32_t kSurfacePitchMask = 0x00003fff;
// The pitch of the DCC metadata the pipe reads, less one, in pixels of the surface.
inline constexpr unsigned kMetaPitchShift = 16;
inline constexpr uint32_t kMetaPitchMask = 0x3fff0000;
inline constexpr Register kHubp0SurfaceAddress{Block::kDce, 2, 0x057d,
                                               "HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS"};
inline constexpr Register kHubp0SurfaceAddressHigh{Block::kDce, 2, 0x057e,
                                                   "HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH"};
// Where a compressed surface's DCC metadata is, latched with the surface's address.
inline constexpr Register kHubp0MetaAddress{Block::kDce, 2, 0x0585,
                                            "HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS"};
inline constexpr Register kHubp0MetaAddressHigh{
    Block::kDce, 2, 0x0586, "HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH"};
// Whether the pipe reads DCC metadata: the primary and secondary surfaces' DCC enables, each with
// its 64-byte independent blocks, as hubp1_dcc_control writes them for a surface that has some.
inline constexpr Register kHubp0SurfaceControl{Block::kDce, 2, 0x058d,
                                               "HUBPREQ0_DCSURF_SURFACE_CONTROL"};
inline constexpr uint32_t kSurfaceDccEnable = 0x00000002;
inline constexpr uint32_t kSurfaceDcc = 0x00000606;
inline constexpr Register kHubp0FlipControl{Block::kDce, 2, 0x058e, "HUBPREQ0_DCSURF_FLIP_CONTROL"};
inline constexpr uint32_t kFlipImmediate = 0x00000002;
inline constexpr uint32_t kFlipPending = 0x80000000;
inline constexpr Register kHubp0FlipInterrupt{Block::kDce, 2, 0x0592,
                                              "HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT"};
inline constexpr uint32_t kFlipInterruptEnable = 0x00000001;
inline constexpr uint32_t kFlipInterruptClear = 0x00000100;
inline constexpr uint32_t kFlipOccurred = 0x00010000;

// The first pipe's cursor, as drivers/amdgpu/cursor.h fills them. Double buffered like the pipe's
// surface, and taken together at the vertical update after CUR0_VUPDATE_LOCK_SET0 is released.
inline constexpr Register kCursor0Control{Block::kDce, 2, 0x05ec, "CURSOR0_CURSOR_CONTROL"};
inline constexpr Register kCursor0SurfaceAddress{Block::kDce, 2, 0x05ed,
                                                 "CURSOR0_CURSOR_SURFACE_ADDRESS"};
inline constexpr Register kCursor0SurfaceAddressHigh{Block::kDce, 2, 0x05ee,
                                                     "CURSOR0_CURSOR_SURFACE_ADDRESS_HIGH"};
inline constexpr Register kCursor0Size{Block::kDce, 2, 0x05ef, "CURSOR0_CURSOR_SIZE"};
inline constexpr Register kCursor0Position{Block::kDce, 2, 0x05f0, "CURSOR0_CURSOR_POSITION"};
inline constexpr Register kCursor0HotSpot{Block::kDce, 2, 0x05f1, "CURSOR0_CURSOR_HOT_SPOT"};
inline constexpr Register kCursor0DstOffset{Block::kDce, 2, 0x05f3, "CURSOR0_CURSOR_DST_OFFSET"};
inline constexpr Register kHubp0CursorSettings{Block::kDce, 2, 0x05cb, "HUBPREQ0_CURSOR_SETTINS"};
inline constexpr Register kHubp0CursorTtuCntl0{Block::kDce, 2, 0x05a2,
                                               "HUBPREQ0_DCN_CUR0_TTU_CNTL0"};
inline constexpr Register kHubp0CursorTtuCntl1{Block::kDce, 2, 0x05a3,
                                               "HUBPREQ0_DCN_CUR0_TTU_CNTL1"};
inline constexpr Register kCnvcCursor0Control{Block::kDce, 2, 0x0c58, "CNVC_CUR0_CURSOR0_CONTROL"};
inline constexpr Register kCursor0VupdateLock{Block::kDce, 2, 0x175d, "CUR0_VUPDATE_LOCK_SET0"};

// The first timing generator's update lock: while held, the double-buffered registers of the pipes
// it drives keep their current values, and all take the new ones at the vertical update after it
// is released. GLOBAL_CONTROL0 selects which generator the lock follows.
inline constexpr Register kOtg0MasterUpdateLock{Block::kDce, 2, 0x1b8d,
                                                "OTG0_OTG_MASTER_UPDATE_LOCK"};
inline constexpr uint32_t kOtgUpdateLock = 0x00000001;
inline constexpr uint32_t kOtgUpdateLockStatus = 0x00000100;
inline constexpr Register kOtg0GlobalControl0{Block::kDce, 2, 0x1b92, "OTG0_OTG_GLOBAL_CONTROL0"};

// The first timing generator's output blank: while BLANK_DATA_EN is set it sends BLACK_COLOR in
// place of the pipe's pixels, from the start of a frame when firmware left the blank double
// buffered. CURRENT_BLANK_STATE says whether the blank has taken effect. FRAME_COUNT counts frames.
inline constexpr Register kOtg0BlankControl{Block::kDce, 2, 0x1b42, "OTG0_OTG_BLANK_CONTROL"};
inline constexpr uint32_t kOtgCurrentBlankState = 0x00000001;
inline constexpr uint32_t kOtgBlankDataEnable = 0x00000100;
inline constexpr uint32_t kOtgBlankDeMode = 0x00010000;
inline constexpr Register kOtg0BlackColor{Block::kDce, 2, 0x1b63, "OTG0_OTG_BLACK_COLOR"};
inline constexpr Register kOtg0FrameCount{Block::kDce, 2, 0x1b4c, "OTG0_OTG_STATUS_FRAME_COUNT"};
inline constexpr uint32_t kOtgFrameCountMask = 0x00ffffff;

// The first timing generator's frame: its width in pixels and height in lines, blanking included,
// each less one.
inline constexpr Register kOtg0HTotal{Block::kDce, 2, 0x1b2a, "OTG0_OTG_H_TOTAL"};
inline constexpr Register kOtg0VTotal{Block::kDce, 2, 0x1b2f, "OTG0_OTG_V_TOTAL"};
inline constexpr uint32_t kOtgTotalMask = 0x00007fff;

// The panel's backlight PWM. The active count is a 16-bit fixed-point share of the period, whose
// integer part is the period's BITCNT bits, 16 when BITCNT is zero; the group lock holds a new
// count back until it is released. See The backlight in the README.
inline constexpr Register kBlPwmCntl{Block::kDce, 2, 0x2888, "BL_PWM_CNTL"};
inline constexpr uint32_t kBlActiveCountMask = 0x0000ffff;
inline constexpr uint32_t kBlPwmEnable = 0x80000000;
inline constexpr Register kBlPwmPeriodCntl{Block::kDce, 2, 0x288a, "BL_PWM_PERIOD_CNTL"};
inline constexpr uint32_t kBlPeriodMask = 0x0000ffff;
inline constexpr unsigned kBlPeriodBitCountShift = 16;
inline constexpr uint32_t kBlPeriodBitCountMask = 0xf;
inline constexpr Register kBlPwmGroupLock{Block::kDce, 2, 0x288b, "BL_PWM_GRP1_REG_LOCK"};
inline constexpr uint32_t kBlGroupLock = 0x00000001;
inline constexpr uint32_t kBlGroupUpdatePending = 0x00000100;
inline constexpr uint32_t kBlGroupIgnoreMasterLock = 0x80000000;

// Whether the display microcontroller's firmware is running: 1 once it is, in the laptop trace.
inline constexpr Register kDcDmcuScratch{Block::kDce, 2, 0x00f5, "DC_DMCU_SCRATCH"};

// NBIO 7.0 (nbio_7_0_offset.h, nbio_7_0_sh_mask.h).
inline constexpr Register kRccConfigMemsize{Block::kNbio, 2, 0x00c3, "RCC_CONFIG_MEMSIZE"};
inline constexpr Register kRccDev0Epf0Strap0{Block::kNbio, 2, 0x000f, "RCC_DEV0_EPF0_STRAP0"};
inline constexpr uint32_t kStrapRevisionMask = 0x0f000000;
inline constexpr unsigned kStrapRevisionShift = 24;

// The scratch word the display driver and the system BIOS share (atombios.h): VRI_BRIGHT_ENABLE
// says the driver, not the BIOS, sets the backlight.
inline constexpr Register kBiosScratch2{Block::kNbio, 1, 0x003a, "BIOS_SCRATCH_2"};
inline constexpr uint32_t kBiosDriverBrightness = 0x20000000;

// The interrupt handler's side of the bus interface: where the IH's dummy reads go, and whether its
// writes snoop.
inline constexpr Register kInterruptCntl{Block::kNbio, 2, 0x00f1, "INTERRUPT_CNTL"};
inline constexpr Register kInterruptCntl2{Block::kNbio, 2, 0x00f2, "INTERRUPT_CNTL2"};
inline constexpr uint32_t kInterruptDummyReadOverride = 0x00000001;
inline constexpr uint32_t kInterruptRequestNonSnoop = 0x00000008;

// The PCIe interface's own registers, reached by their SMN address through an index and data pair
// (nbio_v7_0_get_pcie_index_offset), and PCIE_CNTL2's light sleep for its slave, master and replay
// memories (nbio_7_0_smn.h).
inline constexpr Register kPcieIndex2{Block::kNbio, 0, 0x000e, "PCIE_INDEX2"};
inline constexpr Register kPcieData2{Block::kNbio, 0, 0x000f, "PCIE_DATA2"};
inline constexpr uint32_t kSmnPcieCntl2 = 0x11180070;
inline constexpr uint32_t kPcieCntl2MemoryLightSleep = 0x000d0000;

// HDP 4.0 (hdp_4_0_offset.h, hdp_4_0_sh_mask.h): light sleep for the host data path's memories.
inline constexpr Register kHdpMemPowerLs{Block::kHdp, 0, 0x00d4, "HDP_MEM_POWER_LS"};
inline constexpr uint32_t kHdpMemLightSleep = 0x00000001;

// ATHUB 1.0 (athub_1_0_offset.h, athub_1_0_sh_mask.h): its medium-grain clock gating and memory
// light sleep.
inline constexpr Register kAthubMiscCntl{Block::kAthub, 0, 0x000a, "ATHUB_MISC_CNTL"};
inline constexpr uint32_t kAthubClockGating = 0x00040000;
inline constexpr uint32_t kAthubMemoryLightSleep = 0x00080000;

// GC 9.1 (gc_9_1_offset.h, gc_9_1_sh_mask.h).
inline constexpr Register kGrbmStatus{Block::kGc, 0, 0x0004, "GRBM_STATUS"};
inline constexpr Register kGrbmStatus2{Block::kGc, 0, 0x0002, "GRBM_STATUS2"};
inline constexpr Register kGcGrbmSoftReset{Block::kGc, 0, 0x0008, "GRBM_SOFT_RESET"};
// A register of the graphics pipeline, which gfx_v9_0_enable_gfx_pipeline_powergating reads to wake
// it.
inline constexpr Register kGcDbRenderControl{Block::kGc, 1, 0x0000, "DB_RENDER_CONTROL"};
inline constexpr Register kCpMeCntl{Block::kGc, 0, 0x01b6, "CP_ME_CNTL"};
inline constexpr Register kCpMecCntl{Block::kGc, 0, 0x008d, "CP_MEC_CNTL"};
inline constexpr Register kGbAddrConfig{Block::kGc, 0, 0x063e, "GB_ADDR_CONFIG"};
// Its fields (gc_9_1_sh_mask.h), each the log2 of a count, which the display's ADDR_CONFIG and the
// tiled layout's DRM format modifier are derived from.
inline constexpr unsigned kAddrNumPipesShift = 0;
inline constexpr unsigned kAddrPipeInterleaveShift = 3;
inline constexpr unsigned kAddrMaxCompressedFragsShift = 6;
inline constexpr unsigned kAddrNumBanksShift = 12;
inline constexpr unsigned kAddrNumShaderEnginesShift = 19;
inline constexpr unsigned kAddrNumRbPerSeShift = 26;
inline constexpr Register kGcMcVmFbOffset{Block::kGc, 0, 0x096b, "MC_VM_FB_OFFSET"};
inline constexpr Register kRlcCntl{Block::kGc, 1, 0x4c00, "RLC_CNTL"};
// Which MEC queue is the kernel interface queue: its queue, pipe and micro engine in the low
// bits, and bit 7 to say one is set.
inline constexpr Register kRlcCpSchedulers{Block::kGc, 1, 0x4caa, "RLC_CP_SCHEDULERS"};
inline constexpr uint32_t kRlcScheduler0Mask = 0x000000ff;
inline constexpr uint32_t kRlcScheduler0Valid = 0x00000080;

// More of GC 9.1 (gc_9_1_offset.h, gc_9_1_sh_mask.h), for the graphics engines; CP_DEBUG is from
// gc_9_0_offset.h, which gc_9_1_offset.h leaves out.
// Golden settings (golden_settings_gc_9_1, _rv1, _rv2 and _9_x_common in gfx_v9_0.c).
inline constexpr Register kGcCbHwControl{Block::kGc, 0, 0x0680, "CB_HW_CONTROL"};
inline constexpr Register kGcCbHwControl2{Block::kGc, 0, 0x0682, "CB_HW_CONTROL_2"};
inline constexpr Register kGcCbHwControl3{Block::kGc, 0, 0x0683, "CB_HW_CONTROL_3"};
inline constexpr Register kGcCbDccConfig{Block::kGc, 0, 0x0688, "CB_DCC_CONFIG"};
inline constexpr Register kGcCpcUtcl1Cntl{Block::kGc, 0, 0x103d, "CPC_UTCL1_CNTL"};
inline constexpr Register kGcCpfUtcl1Cntl{Block::kGc, 0, 0x103e, "CPF_UTCL1_CNTL"};
inline constexpr Register kGcCpgUtcl1Cntl{Block::kGc, 0, 0x103c, "CPG_UTCL1_CNTL"};
inline constexpr Register kGcDbDebug2{Block::kGc, 0, 0x060d, "DB_DEBUG2"};
inline constexpr Register kGcGbGpuId{Block::kGc, 0, 0x0640, "GB_GPU_ID"};
inline constexpr Register kGcGbAddrConfigRead{Block::kGc, 0, 0x0642, "GB_ADDR_CONFIG_READ"};
inline constexpr Register kGcIaUtcl1Cntl{Block::kGc, 0, 0x0246, "IA_UTCL1_CNTL"};
inline constexpr Register kGcPaScBinnerEventCntl3{Block::kGc, 0, 0x02cf,
                                                  "PA_SC_BINNER_EVENT_CNTL_3"};
inline constexpr Register kGcPaScEnhance{Block::kGc, 0, 0x02fc, "PA_SC_ENHANCE"};
inline constexpr Register kGcPaScEnhance1{Block::kGc, 0, 0x02fd, "PA_SC_ENHANCE_1"};
inline constexpr Register kGcPaScLineStippleState{Block::kGc, 1, 0x2281,
                                                  "PA_SC_LINE_STIPPLE_STATE"};
inline constexpr Register kGcPaScModeCntl1{Block::kGc, 1, 0x0293, "PA_SC_MODE_CNTL_1"};
inline constexpr Register kGcRlcGpmUtcl1Cntl0{Block::kGc, 1, 0x4cb2, "RLC_GPM_UTCL1_CNTL_0"};
inline constexpr Register kGcRlcGpmUtcl1Cntl1{Block::kGc, 1, 0x4cb3, "RLC_GPM_UTCL1_CNTL_1"};
inline constexpr Register kGcRlcGpmUtcl1Cntl2{Block::kGc, 1, 0x4cb4, "RLC_GPM_UTCL1_CNTL_2"};
inline constexpr Register kGcRlcPrewalkerUtcl1Cntl{Block::kGc, 1, 0x4ccd,
                                                   "RLC_PREWALKER_UTCL1_CNTL"};
inline constexpr Register kGcRlcSpmUtcl1Cntl{Block::kGc, 1, 0x4cb5, "RLC_SPM_UTCL1_CNTL"};
inline constexpr Register kGcRmiUtcl1Cntl2{Block::kGc, 0, 0x078c, "RMI_UTCL1_CNTL2"};
inline constexpr Register kGcTaCntlAux{Block::kGc, 0, 0x0542, "TA_CNTL_AUX"};
inline constexpr Register kGcTcpChanSteerHi{Block::kGc, 0, 0x0b04, "TCP_CHAN_STEER_HI"};
inline constexpr Register kGcTcpChanSteerLo{Block::kGc, 0, 0x0b03, "TCP_CHAN_STEER_LO"};
inline constexpr Register kGcTdCntl{Block::kGc, 0, 0x0525, "TD_CNTL"};
inline constexpr Register kGcVgtCacheInvalidation{Block::kGc, 0, 0x0231, "VGT_CACHE_INVALIDATION"};
inline constexpr Register kGcVgtGsMaxWaveId{Block::kGc, 0, 0x0269, "VGT_GS_MAX_WAVE_ID"};
inline constexpr Register kGcWdUtcl1Cntl{Block::kGc, 0, 0x0243, "WD_UTCL1_CNTL"};
inline constexpr Register kGcCpMec1F32IntDis{Block::kGc, 0, 0x10bd, "CP_MEC1_F32_INT_DIS"};
inline constexpr Register kGcCpMec2F32IntDis{Block::kGc, 0, 0x10be, "CP_MEC2_F32_INT_DIS"};
inline constexpr Register kGcCpDebug{Block::kGc, 0, 0x107f, "CP_DEBUG"};
inline constexpr Register kGcCpSdCntl{Block::kGc, 0, 0x11b7, "CP_SD_CNTL"};
inline constexpr Register kGcGrbmCamIndex{Block::kGc, 1, 0x5a04, "GRBM_CAM_INDEX"};
inline constexpr Register kGcGrbmCamData{Block::kGc, 1, 0x5a05, "GRBM_CAM_DATA"};

// Constants, selection of the queue or VMID and of the shader engine a register access reaches, and
// the shader array's disabled CUs.
inline constexpr Register kGcGrbmCntl{Block::kGc, 0, 0x0000, "GRBM_CNTL"};
inline constexpr Register kGcGrbmGfxCntl{Block::kGc, 0, 0x0022, "GRBM_GFX_CNTL"};
inline constexpr Register kGcGrbmGfxIndex{Block::kGc, 1, 0x2200, "GRBM_GFX_INDEX"};
inline constexpr Register kGcShMemConfig{Block::kGc, 0, 0x030d, "SH_MEM_CONFIG"};
inline constexpr Register kGcShMemBases{Block::kGc, 0, 0x030a, "SH_MEM_BASES"};
inline constexpr Register kGcCcGcShaderArrayConfig{Block::kGc, 0, 0x026f,
                                                   "CC_GC_SHADER_ARRAY_CONFIG"};
inline constexpr Register kGcGcUserShaderArrayConfig{Block::kGc, 0, 0x0270,
                                                     "GC_USER_SHADER_ARRAY_CONFIG"};
// The render backends harvested and disabled, and the RLC's GPU clock counter, for describing the
// device to clients.
inline constexpr Register kGcCcRbBackendDisable{Block::kGc, 0, 0x063d, "CC_RB_BACKEND_DISABLE"};
inline constexpr Register kGcGcUserRbBackendDisable{Block::kGc, 0, 0x06df,
                                                    "GC_USER_RB_BACKEND_DISABLE"};
inline constexpr Register kGcRlcCaptureGpuClockCount{Block::kGc, 1, 0x4c26,
                                                     "RLC_CAPTURE_GPU_CLOCK_COUNT"};
inline constexpr Register kGcRlcGpuClockCountLsb{Block::kGc, 1, 0x4c24, "RLC_GPU_CLOCK_COUNT_LSB"};
inline constexpr Register kGcRlcGpuClockCountMsb{Block::kGc, 1, 0x4c25, "RLC_GPU_CLOCK_COUNT_MSB"};

// The RLC.
inline constexpr Register kGcRlcSerdesCuMasterBusy{Block::kGc, 1, 0x4c61,
                                                   "RLC_SERDES_CU_MASTER_BUSY"};
inline constexpr Register kGcRlcSerdesNoncuMasterBusy{Block::kGc, 1, 0x4c62,
                                                      "RLC_SERDES_NONCU_MASTER_BUSY"};
inline constexpr Register kGcRlcCgcgCglsCtrl{Block::kGc, 1, 0x4c49, "RLC_CGCG_CGLS_CTRL"};
inline constexpr Register kGcRlcCgcgCglsCtrl3d{Block::kGc, 1, 0x4cc5, "RLC_CGCG_CGLS_CTRL_3D"};
inline constexpr Register kGcRlcCgttMgcgOverride{Block::kGc, 1, 0x4c48, "RLC_CGTT_MGCG_OVERRIDE"};
inline constexpr Register kGcCpMemSlpCntl{Block::kGc, 0, 0x1079, "CP_MEM_SLP_CNTL"};
inline constexpr Register kGcRlcCsibAddrHi{Block::kGc, 1, 0x4ca3, "RLC_CSIB_ADDR_HI"};
inline constexpr Register kGcRlcCsibAddrLo{Block::kGc, 1, 0x4ca2, "RLC_CSIB_ADDR_LO"};
inline constexpr Register kGcRlcCsibLength{Block::kGc, 1, 0x4ca4, "RLC_CSIB_LENGTH"};
inline constexpr Register kGcRlcSrmCntl{Block::kGc, 1, 0x4c80, "RLC_SRM_CNTL"};
inline constexpr Register kGcRlcJumpTableRestore{Block::kGc, 1, 0x4c1e, "RLC_JUMP_TABLE_RESTORE"};
inline constexpr Register kGcRlcPgCntl{Block::kGc, 1, 0x4c43, "RLC_PG_CNTL"};
// RLC_PG_CNTL's GFX_POWER_GATING_ENABLE, which the SMU sets on SetGfxCGPG and GFXOFF needs.
inline constexpr uint32_t kRlcPgGfxPowerGatingEnable = 0x00000001;
inline constexpr uint32_t kRlcPgGfxPipelinePgEnable = 0x00000010;
inline constexpr Register kGcRlcPgDelay{Block::kGc, 1, 0x4c4d, "RLC_PG_DELAY"};
inline constexpr Register kGcRlcPgDelay2{Block::kGc, 1, 0x4c1f, "RLC_PG_DELAY_2"};
inline constexpr Register kGcRlcPgDelay3{Block::kGc, 1, 0x4c78, "RLC_PG_DELAY_3"};
inline constexpr Register kGcRlcAutoPgCtrl{Block::kGc, 1, 0x4c55, "RLC_AUTO_PG_CTRL"};
inline constexpr Register kGcRlcLbThrConfig1{Block::kGc, 1, 0x4cbf, "RLC_LB_THR_CONFIG_1"};
inline constexpr Register kGcRlcLbThrConfig2{Block::kGc, 1, 0x4cb8, "RLC_LB_THR_CONFIG_2"};
inline constexpr Register kGcRlcLbThrConfig3{Block::kGc, 1, 0x4cb9, "RLC_LB_THR_CONFIG_3"};
inline constexpr Register kGcRlcLbThrConfig4{Block::kGc, 1, 0x4cba, "RLC_LB_THR_CONFIG_4"};
inline constexpr Register kGcRlcLbCntrInit{Block::kGc, 1, 0x4c1b, "RLC_LB_CNTR_INIT"};
inline constexpr Register kGcRlcLbCntrMax{Block::kGc, 1, 0x4c12, "RLC_LB_CNTR_MAX"};
inline constexpr Register kGcRlcLbInitCuMask{Block::kGc, 1, 0x4c4f, "RLC_LB_INIT_CU_MASK"};
inline constexpr Register kGcRlcLbParams{Block::kGc, 1, 0x4c51, "RLC_LB_PARAMS"};
inline constexpr Register kGcRlcLbCntl{Block::kGc, 1, 0x4c19, "RLC_LB_CNTL"};
inline constexpr Register kGcRlcGpmGeneral7{Block::kGc, 1, 0x4c6a, "RLC_GPM_GENERAL_7"};
inline constexpr Register kGcRlcPgAlwaysOnCuMask{Block::kGc, 1, 0x4c53, "RLC_PG_ALWAYS_ON_CU_MASK"};
inline constexpr Register kGcRlcLbAlwaysActiveCuMask{Block::kGc, 1, 0x4c50,
                                                     "RLC_LB_ALWAYS_ACTIVE_CU_MASK"};
inline constexpr Register kGcRlcSpmMcCntl{Block::kGc, 1, 0x4c71, "RLC_SPM_MC_CNTL"};
inline constexpr Register kGcRlcGpmStat{Block::kGc, 1, 0x4c40, "RLC_GPM_STAT"};

// The CP's graphics ring and its state.
inline constexpr Register kGcCpIntCntlRing0{Block::kGc, 0, 0x106a, "CP_INT_CNTL_RING0"};
inline constexpr Register kGcCpRbWptrPollCntl{Block::kGc, 0, 0x01c2, "CP_RB_WPTR_POLL_CNTL"};
inline constexpr Register kGcCpRbWptrDelay{Block::kGc, 0, 0x01c1, "CP_RB_WPTR_DELAY"};
inline constexpr Register kGcCpRbVmid{Block::kGc, 0, 0x1051, "CP_RB_VMID"};
inline constexpr Register kGcCpRb0Cntl{Block::kGc, 0, 0x1041, "CP_RB0_CNTL"};
inline constexpr Register kGcCpRb0Base{Block::kGc, 0, 0x1040, "CP_RB0_BASE"};
inline constexpr Register kGcCpRb0BaseHi{Block::kGc, 0, 0x10b1, "CP_RB0_BASE_HI"};
inline constexpr Register kGcCpRb0Rptr{Block::kGc, 0, 0x01c0, "CP_RB0_RPTR"};
inline constexpr Register kGcCpRb0RptrAddr{Block::kGc, 0, 0x1043, "CP_RB0_RPTR_ADDR"};
inline constexpr Register kGcCpRb0RptrAddrHi{Block::kGc, 0, 0x1044, "CP_RB0_RPTR_ADDR_HI"};
inline constexpr Register kGcCpRb0Wptr{Block::kGc, 0, 0x1054, "CP_RB0_WPTR"};
inline constexpr Register kGcCpRb0WptrHi{Block::kGc, 0, 0x1055, "CP_RB0_WPTR_HI"};
inline constexpr Register kGcCpRbWptrPollAddrLo{Block::kGc, 0, 0x1046, "CP_RB_WPTR_POLL_ADDR_LO"};
inline constexpr Register kGcCpRbWptrPollAddrHi{Block::kGc, 0, 0x1047, "CP_RB_WPTR_POLL_ADDR_HI"};
inline constexpr Register kGcCpRbDoorbellControl{Block::kGc, 0, 0x1059, "CP_RB_DOORBELL_CONTROL"};
inline constexpr Register kGcCpRbDoorbellRangeLower{Block::kGc, 0, 0x105a,
                                                    "CP_RB_DOORBELL_RANGE_LOWER"};
inline constexpr Register kGcCpRbDoorbellRangeUpper{Block::kGc, 0, 0x105b,
                                                    "CP_RB_DOORBELL_RANGE_UPPER"};
inline constexpr Register kGcCpMaxContext{Block::kGc, 0, 0x10ae, "CP_MAX_CONTEXT"};
inline constexpr Register kGcCpDeviceId{Block::kGc, 0, 0x104b, "CP_DEVICE_ID"};
inline constexpr Register kGcCpStat{Block::kGc, 0, 0x01a0, "CP_STAT"};
inline constexpr Register kGcCpBusyStat{Block::kGc, 0, 0x019f, "CP_BUSY_STAT"};
inline constexpr Register kGcCpCpfStatus{Block::kGc, 0, 0x0087, "CP_CPF_STATUS"};
inline constexpr Register kGcScratchReg0{Block::kGc, 1, 0x2040, "SCRATCH_REG0"};
// The shader sequencer's command register, through which gfx_v9_0_ring_soft_recovery kills waves.
inline constexpr Register kGcSqCmd{Block::kGc, 0, 0x037b, "SQ_CMD"};
inline constexpr Register kGcVgtIndexType{Block::kGc, 1, 0x2243, "VGT_INDEX_TYPE"};

// Why the CP is stalled, the last packet header each of its engines read, and where each is in its
// firmware, reported when the ring stops.
inline constexpr Register kGcCpStalledStat1{Block::kGc, 0, 0x019d, "CP_STALLED_STAT1"};
inline constexpr Register kGcCpStalledStat2{Block::kGc, 0, 0x019e, "CP_STALLED_STAT2"};
inline constexpr Register kGcCpStalledStat3{Block::kGc, 0, 0x019c, "CP_STALLED_STAT3"};
inline constexpr Register kGcCpPfpHeaderDump{Block::kGc, 0, 0x01a2, "CP_PFP_HEADER_DUMP"};
inline constexpr Register kGcCpMeHeaderDump{Block::kGc, 0, 0x01a1, "CP_ME_HEADER_DUMP"};
inline constexpr Register kGcCpCeHeaderDump{Block::kGc, 0, 0x01a4, "CP_CE_HEADER_DUMP"};
inline constexpr Register kGcCpPfpInstrPntr{Block::kGc, 0, 0x01a5, "CP_PFP_INSTR_PNTR"};
inline constexpr Register kGcCpMeInstrPntr{Block::kGc, 0, 0x01a6, "CP_ME_INSTR_PNTR"};
inline constexpr Register kGcCpCeInstrPntr{Block::kGc, 0, 0x01a7, "CP_CE_INSTR_PNTR"};
// The indirect buffers the CP is in: their bases and sizes, and how far through each it is.
inline constexpr Register kGcCpIb1BaseLo{Block::kGc, 1, 0x20cc, "CP_IB1_BASE_LO"};
inline constexpr Register kGcCpIb1BaseHi{Block::kGc, 1, 0x20cd, "CP_IB1_BASE_HI"};
inline constexpr Register kGcCpIb1Bufsz{Block::kGc, 1, 0x20ce, "CP_IB1_BUFSZ"};
inline constexpr Register kGcCpIb1CmdBufsz{Block::kGc, 1, 0x20c0, "CP_IB1_CMD_BUFSZ"};
inline constexpr Register kGcCpIb1Offset{Block::kGc, 1, 0x2092, "CP_IB1_OFFSET"};
inline constexpr Register kGcCpIb2BaseLo{Block::kGc, 1, 0x20cf, "CP_IB2_BASE_LO"};
inline constexpr Register kGcCpIb2BaseHi{Block::kGc, 1, 0x20d0, "CP_IB2_BASE_HI"};
inline constexpr Register kGcCpIb2Bufsz{Block::kGc, 1, 0x20d1, "CP_IB2_BUFSZ"};
inline constexpr Register kGcCpIb2CmdBufsz{Block::kGc, 1, 0x20c1, "CP_IB2_CMD_BUFSZ"};
inline constexpr Register kGcCpIb2Offset{Block::kGc, 1, 0x2093, "CP_IB2_OFFSET"};
inline constexpr Register kGcGrbmStatusSe0{Block::kGc, 0, 0x0005, "GRBM_STATUS_SE0"};
inline constexpr Register kGcRlcStat{Block::kGc, 1, 0x4c04, "RLC_STAT"};
inline constexpr Register kGcRlcSafeMode{Block::kGc, 1, 0x4c05, "RLC_SAFE_MODE"};
inline constexpr Register kGcRlcGpmThreadEnable{Block::kGc, 1, 0x4c45, "RLC_GPM_THREAD_ENABLE"};

// A compute queue's registers (the HQD), which GRBM_GFX_CNTL selects by micro engine, pipe and
// queue, laid out in the order its MQD mirrors from CP_MQD_BASE_ADDR on; the MECs' doorbell range,
// write pointer polling and interrupt controls; and the MECs' status.
inline constexpr Register kGcCpMqdBaseAddr{Block::kGc, 0, 0x1245, "CP_MQD_BASE_ADDR"};
inline constexpr Register kGcCpMqdBaseAddrHi{Block::kGc, 0, 0x1246, "CP_MQD_BASE_ADDR_HI"};
inline constexpr Register kGcCpHqdActive{Block::kGc, 0, 0x1247, "CP_HQD_ACTIVE"};
inline constexpr Register kGcCpHqdVmid{Block::kGc, 0, 0x1248, "CP_HQD_VMID"};
inline constexpr Register kGcCpHqdPersistentState{Block::kGc, 0, 0x1249, "CP_HQD_PERSISTENT_STATE"};
inline constexpr Register kGcCpHqdQuantum{Block::kGc, 0, 0x124c, "CP_HQD_QUANTUM"};
inline constexpr Register kGcCpHqdPqBase{Block::kGc, 0, 0x124d, "CP_HQD_PQ_BASE"};
inline constexpr Register kGcCpHqdPqBaseHi{Block::kGc, 0, 0x124e, "CP_HQD_PQ_BASE_HI"};
inline constexpr Register kGcCpHqdPqRptr{Block::kGc, 0, 0x124f, "CP_HQD_PQ_RPTR"};
inline constexpr Register kGcCpHqdPqRptrReportAddr{Block::kGc, 0, 0x1250,
                                                   "CP_HQD_PQ_RPTR_REPORT_ADDR"};
inline constexpr Register kGcCpHqdPqRptrReportAddrHi{Block::kGc, 0, 0x1251,
                                                     "CP_HQD_PQ_RPTR_REPORT_ADDR_HI"};
inline constexpr Register kGcCpHqdPqWptrPollAddr{Block::kGc, 0, 0x1252, "CP_HQD_PQ_WPTR_POLL_ADDR"};
inline constexpr Register kGcCpHqdPqWptrPollAddrHi{Block::kGc, 0, 0x1253,
                                                   "CP_HQD_PQ_WPTR_POLL_ADDR_HI"};
inline constexpr Register kGcCpHqdPqDoorbellControl{Block::kGc, 0, 0x1254,
                                                    "CP_HQD_PQ_DOORBELL_CONTROL"};
inline constexpr Register kGcCpHqdPqControl{Block::kGc, 0, 0x1256, "CP_HQD_PQ_CONTROL"};
inline constexpr Register kGcCpHqdIbControl{Block::kGc, 0, 0x125a, "CP_HQD_IB_CONTROL"};
inline constexpr Register kGcCpHqdDequeueRequest{Block::kGc, 0, 0x125d, "CP_HQD_DEQUEUE_REQUEST"};
inline constexpr Register kGcCpMqdControl{Block::kGc, 0, 0x1267, "CP_MQD_CONTROL"};
inline constexpr Register kGcCpHqdEopBaseAddr{Block::kGc, 0, 0x126a, "CP_HQD_EOP_BASE_ADDR"};
inline constexpr Register kGcCpHqdEopBaseAddrHi{Block::kGc, 0, 0x126b, "CP_HQD_EOP_BASE_ADDR_HI"};
inline constexpr Register kGcCpHqdEopControl{Block::kGc, 0, 0x126c, "CP_HQD_EOP_CONTROL"};
inline constexpr Register kGcCpHqdPqWptrLo{Block::kGc, 0, 0x127b, "CP_HQD_PQ_WPTR_LO"};
inline constexpr Register kGcCpHqdPqWptrHi{Block::kGc, 0, 0x127c, "CP_HQD_PQ_WPTR_HI"};
inline constexpr Register kGcCpMecDoorbellRangeLower{Block::kGc, 0, 0x105c,
                                                     "CP_MEC_DOORBELL_RANGE_LOWER"};
inline constexpr Register kGcCpMecDoorbellRangeUpper{Block::kGc, 0, 0x105d,
                                                     "CP_MEC_DOORBELL_RANGE_UPPER"};
inline constexpr Register kGcCpPqWptrPollCntl{Block::kGc, 0, 0x1083, "CP_PQ_WPTR_POLL_CNTL"};
inline constexpr Register kGcCpMe1Pipe0IntCntl{Block::kGc, 0, 0x1085, "CP_ME1_PIPE0_INT_CNTL"};
inline constexpr Register kGcCpPqStatus{Block::kGc, 0, 0x10b8, "CP_PQ_STATUS"};
inline constexpr Register kGcCpCpcStatus{Block::kGc, 0, 0x0084, "CP_CPC_STATUS"};
inline constexpr Register kGcCpCpcBusyStat{Block::kGc, 0, 0x0085, "CP_CPC_BUSY_STAT"};
inline constexpr Register kGcCpCpcStalledStat1{Block::kGc, 0, 0x0086, "CP_CPC_STALLED_STAT1"};
inline constexpr Register kGcCpMecMe1HeaderDump{Block::kGc, 0, 0x008e, "CP_MEC_ME1_HEADER_DUMP"};
// The CPC's translation cache: whether it has seen a fault, retry or PRT access, and the error it
// latched.
inline constexpr Register kGcCpcUtcl1Status{Block::kGc, 0, 0x11b5, "CPC_UTCL1_STATUS"};
inline constexpr Register kGcCpcUtcl1Error{Block::kGc, 0, 0x105f, "CPC_UTCL1_ERROR"};
inline constexpr Register kGcCpMec1InstrPntr{Block::kGc, 0, 0x01a8, "CP_MEC1_INSTR_PNTR"};

inline constexpr uint32_t kCpHqdQueueSizeMask = 0x0000003f;
inline constexpr uint32_t kCpHqdRptrBlockSizeMask = 0x00003f00;
inline constexpr uint32_t kCpHqdRptrBlockSizeShift = 8;
inline constexpr uint32_t kCpHqdUnorderedDispatch = 0x10000000;
inline constexpr uint32_t kCpHqdRoqPqIbFlip = 0x20000000;
inline constexpr uint32_t kCpHqdPrivState = 0x40000000;
inline constexpr uint32_t kCpHqdKmdQueue = 0x80000000;
inline constexpr uint32_t kCpHqdDoorbellOffsetShift = 2;
inline constexpr uint32_t kCpHqdDoorbellOffsetMask = 0x0ffffffc;
inline constexpr uint32_t kCpHqdDoorbellEnable = 0x40000000;
inline constexpr uint32_t kCpHqdDoorbellSourceAndHit = 0x90000000;
inline constexpr uint32_t kCpHqdEopSizeMask = 0x0000003f;
inline constexpr uint32_t kCpHqdPreloadSizeMask = 0x0003ff00;
inline constexpr uint32_t kCpHqdPreloadSizeShift = 8;
inline constexpr uint32_t kCpMqdVmidMask = 0x0000000f;
inline constexpr uint32_t kCpPqWptrPollEnable = 0x80000000;
inline constexpr uint32_t kCpPqWptrPollPeriodMask = 0x000000ff;
inline constexpr uint32_t kCpPqStatusDoorbellEnable = 0x00000002;
inline constexpr uint32_t kCpMecIntTimeStamp = 0x04000000;
inline constexpr uint32_t kCpMecIntPrivReg = 0x00800000;
inline constexpr uint32_t kCpMecIntOpcodeError = 0x01000000;

inline constexpr uint32_t kGrbmReadTimeoutMask = 0x000000ff;
inline constexpr uint32_t kGrbmIndexBroadcast = 0xe0000000;
inline constexpr uint32_t kGrbmIndexFirstShaderArray = 0x40000000;
inline constexpr uint32_t kShMemAlignmentUnaligned = 0x00000018;
inline constexpr uint32_t kInactiveCuShift = 16;
inline constexpr uint32_t kRlcEnable = 0x00000001;
inline constexpr uint32_t kRlcSrmEnable = 0x00000001;
inline constexpr uint32_t kRlcNonCuBusyMask = 0x000dffff;
inline constexpr uint32_t kRlcLoadBalanceEnable = 0x00000001;
inline constexpr uint32_t kRlcSpmVmidMask = 0x0000000f;
inline constexpr uint32_t kRlcPgDelay2SerdesMask = 0x0000ff00;
inline constexpr uint32_t kRlcPgDelay3CgcgMask = 0x000000ff;
inline constexpr uint32_t kRlcAutoPgThresholdMask = 0x0007fff8;
inline constexpr uint32_t kCpWptrIdlePollCountMask = 0xffff0000;
inline constexpr uint32_t kCpIntGuiIdleMask = 0x003c0000;
inline constexpr uint32_t kCpIntPrivInstr = 0x00400000;
inline constexpr uint32_t kCpIntPrivReg = 0x00800000;
inline constexpr uint32_t kCpIntOpcodeError = 0x01000000;
inline constexpr uint32_t kCpIntTimeStamp = 0x04000000;
inline constexpr uint32_t kCpRbBufSizeMask = 0x0000003f;
inline constexpr uint32_t kCpRbBlockSizeShift = 8;
inline constexpr uint32_t kCpRbDoorbellEnable = 0x40000000;
inline constexpr uint32_t kCpRbDoorbellHit = 0x80000000;
inline constexpr uint32_t kCpRbDoorbellRangeUpperMask = 0x0ffffffc;
// CP_ME_CNTL: halting the CE, PFP and ME, resetting their pipes and invalidating their instruction
// caches; and CP_MEC_CNTL's equivalent for both compute micro engines.
inline constexpr uint32_t kCpMeHaltAll = 0x153f0150;
inline constexpr uint32_t kCpMecHaltAll = 0x503f0010;

// NBIO 7.0's doorbell aperture: whether writes to the doorbell BAR reach the engines.
inline constexpr Register kRccDoorbellAperEn{Block::kNbio, 2, 0x00c0, "RCC_DOORBELL_APER_EN"};
inline constexpr uint32_t kDoorbellApertureEnable = 0x00000001;

// THM 10.0 (thm_10_0_offset.h): the chip's temperature, which smu10_thermal_get_temperature and
// Linux's k10temp read. In eighths of a degree Celsius, counted from -49 rather than zero while
// either of two fields says so, as k10temp reads them.
inline constexpr Register kThmTconCurTmp{Block::kThm, 0, 0x0000, "THM_TCON_CUR_TMP"};
constexpr int64_t chipMillicelsius(uint32_t value) {
  constexpr uint32_t kRangeSelect = 1u << 19;
  constexpr uint32_t kJunctionSelect = 3u << 16;
  auto offset = (value & kRangeSelect) || ((value & kJunctionSelect) == kJunctionSelect);
  return int64_t{value >> 21} * 125 - (offset ? 49'000 : 0);
}
static_assert(chipMillicelsius(400u << 21) == 50'000);
static_assert(chipMillicelsius((792u << 21) | (1u << 19)) == 50'000);

// PWR 10.0 (pwr_10_0_offset.h): whether the RLC controls graphics power gating.
inline constexpr Register kPwrMiscCntlStatus{Block::kPwr, 0, 0x0183, "PWR_MISC_CNTL_STATUS"};
inline constexpr uint32_t kPwrGfxRlcCgpgEnable = 0x00000001;

// And whether the graphics engine is powered: PWR_GFXOFF_STATUS reads 2 when it is on, as
// smu10_is_gfx_on checks.
inline constexpr uint32_t kPwrGfxOffStatusMask = 0x00000006;
inline constexpr unsigned kPwrGfxOffStatusShift = 1;
inline constexpr uint32_t kPwrGfxOffStatusOn = 2;

// The graphics hub's side of the memory controller, reported to show what firmware left it set to.
// Aperture addresses are in 256 KB units.
inline constexpr Register kGcSystemApertureLow{Block::kGc, 0, 0x0985,
                                               "GC MC_VM_SYSTEM_APERTURE_LOW"};
inline constexpr Register kGcSystemApertureHigh{Block::kGc, 0, 0x0986,
                                                "GC MC_VM_SYSTEM_APERTURE_HIGH"};
inline constexpr Register kGcMxL1TlbCntl{Block::kGc, 0, 0x0987, "GC MC_VM_MX_L1_TLB_CNTL"};
inline constexpr Register kGcVmL2Cntl{Block::kGc, 0, 0x0840, "GC VM_L2_CNTL"};
inline constexpr Register kGcVmContext0Cntl{Block::kGc, 0, 0x0880, "GC VM_CONTEXT0_CNTL"};
// The rest of the GFXHUB's VMID 0 setup (gc_9_1_offset.h), the same registers as the MMHUB's below.
inline constexpr Register kGcContext1Cntl{Block::kGc, 0, 0x0881, "GC VM_CONTEXT1_CNTL"};
inline constexpr Register kGcContext1TableBaseLo{Block::kGc, 0, 0x08ed,
                                                 "GC VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32"};
inline constexpr Register kGcContext1TableBaseHi{Block::kGc, 0, 0x08ee,
                                                 "GC VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_HI32"};
inline constexpr Register kGcContext1TableStartLo{Block::kGc, 0, 0x090d,
                                                  "GC VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32"};
inline constexpr Register kGcContext1TableStartHi{Block::kGc, 0, 0x090e,
                                                  "GC VM_CONTEXT1_PAGE_TABLE_START_ADDR_HI32"};
inline constexpr Register kGcContext1TableEndLo{Block::kGc, 0, 0x092d,
                                                "GC VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32"};
inline constexpr Register kGcContext1TableEndHi{Block::kGc, 0, 0x092e,
                                                "GC VM_CONTEXT1_PAGE_TABLE_END_ADDR_HI32"};
inline constexpr Register kGcFaultCntl{Block::kGc, 0, 0x0847, "GC VM_L2_PROTECTION_FAULT_CNTL"};
inline constexpr Register kGcAgpTop{Block::kGc, 0, 0x0982, "GC MC_VM_AGP_TOP"};
inline constexpr Register kGcAgpBot{Block::kGc, 0, 0x0983, "GC MC_VM_AGP_BOT"};
inline constexpr Register kGcAgpBase{Block::kGc, 0, 0x0984, "GC MC_VM_AGP_BASE"};
inline constexpr Register kGcSystemApertureDefaultLsb{Block::kGc, 0, 0x096c,
                                                      "GC MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB"};
inline constexpr Register kGcSystemApertureDefaultMsb{Block::kGc, 0, 0x096d,
                                                      "GC MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB"};
inline constexpr Register kGcVmL2Cntl2{Block::kGc, 0, 0x0841, "GC VM_L2_CNTL2"};
inline constexpr Register kGcVmL2Cntl3{Block::kGc, 0, 0x0842, "GC VM_L2_CNTL3"};
inline constexpr Register kGcVmL2Cntl4{Block::kGc, 0, 0x0857, "GC VM_L2_CNTL4"};
inline constexpr Register kGcFaultCntl2{Block::kGc, 0, 0x0848, "GC VM_L2_PROTECTION_FAULT_CNTL2"};
inline constexpr Register kGcFaultStatus{Block::kGc, 0, 0x084b, "GC VM_L2_PROTECTION_FAULT_STATUS"};
inline constexpr Register kGcFaultAddrLo{Block::kGc, 0, 0x084c,
                                         "GC VM_L2_PROTECTION_FAULT_ADDR_LO32"};
inline constexpr Register kGcFaultAddrHi{Block::kGc, 0, 0x084d,
                                         "GC VM_L2_PROTECTION_FAULT_ADDR_HI32"};
inline constexpr Register kGcFaultDefaultLo{Block::kGc, 0, 0x084e,
                                            "GC VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32"};
inline constexpr Register kGcFaultDefaultHi{Block::kGc, 0, 0x084f,
                                            "GC VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32"};
inline constexpr Register kGcContext0TableBaseLo{Block::kGc, 0, 0x08eb,
                                                 "GC VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32"};
inline constexpr Register kGcContext0TableBaseHi{Block::kGc, 0, 0x08ec,
                                                 "GC VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32"};
inline constexpr Register kGcContext0TableStartLo{Block::kGc, 0, 0x090b,
                                                  "GC VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32"};
inline constexpr Register kGcContext0TableStartHi{Block::kGc, 0, 0x090c,
                                                  "GC VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32"};
inline constexpr Register kGcContext0TableEndLo{Block::kGc, 0, 0x092b,
                                                "GC VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32"};
inline constexpr Register kGcContext0TableEndHi{Block::kGc, 0, 0x092c,
                                                "GC VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32"};
inline constexpr Register kGcInvalidateEng17Req{Block::kGc, 0, 0x08b4,
                                                "GC VM_INVALIDATE_ENG17_REQ"};
inline constexpr Register kGcInvalidateEng17Ack{Block::kGc, 0, 0x08c6,
                                                "GC VM_INVALIDATE_ENG17_ACK"};
inline constexpr Register kGcInvalidateEng0RangeLo{Block::kGc, 0, 0x08c7,
                                                   "GC VM_INVALIDATE_ENG0_ADDR_RANGE_LO32"};
inline constexpr Register kGcInvalidateEng0RangeHi{Block::kGc, 0, 0x08c8,
                                                   "GC VM_INVALIDATE_ENG0_ADDR_RANGE_HI32"};

// MMHUB 9.1 (mmhub_9_1_offset.h). Location fields are in 16 MB units, 24 bits wide.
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

// The MMHUB's clock gating (mmhub_9_1_offset.h, mmhub_1_0_sh_mask.h): the address translation
// cache's medium-grain gating and memory light sleep, and the bits that keep the arbiter's request
// and return paths ungated, which mmhub_v1_0.c reaches on Raven as DAGB0_CNTL_MISC2_RV.
inline constexpr Register kMmAtcL2MiscCg{Block::kMmhub, 0, 0x064a, "ATC_L2_MISC_CG"};
inline constexpr Register kMmDagb0CntlMisc2{Block::kMmhub, 0, 0x008f, "DAGB0_CNTL_MISC2"};
inline constexpr uint32_t kAtcL2ClockGating = 0x00040000;
inline constexpr uint32_t kAtcL2MemoryLightSleep = 0x00080000;
inline constexpr uint32_t kDagbClockGatingDisables = 0x000000fc;

// The rest of the MMHUB's VMID 0 setup, as mmhub_v1_0.c's gart_enable programs it
// (mmhub_9_1_offset.h, mmhub_9_1_sh_mask.h). The AGP window is in 16 MB units and the default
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
inline constexpr Register kMmContext1Cntl{Block::kMmhub, 0, 0x06c1, "MM VM_CONTEXT1_CNTL"};
inline constexpr Register kMmContext1TableBaseLo{Block::kMmhub, 0, 0x072d,
                                                 "MM VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32"};
inline constexpr Register kMmContext1TableBaseHi{Block::kMmhub, 0, 0x072e,
                                                 "MM VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_HI32"};
inline constexpr Register kMmContext1TableStartLo{Block::kMmhub, 0, 0x074d,
                                                  "MM VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32"};
inline constexpr Register kMmContext1TableStartHi{Block::kMmhub, 0, 0x074e,
                                                  "MM VM_CONTEXT1_PAGE_TABLE_START_ADDR_HI32"};
inline constexpr Register kMmContext1TableEndLo{Block::kMmhub, 0, 0x076d,
                                                "MM VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32"};
inline constexpr Register kMmContext1TableEndHi{Block::kMmhub, 0, 0x076e,
                                                "MM VM_CONTEXT1_PAGE_TABLE_END_ADDR_HI32"};
inline constexpr Register kMmFaultCntl{Block::kMmhub, 0, 0x0687, "MM VM_L2_PROTECTION_FAULT_CNTL"};
inline constexpr Register kMmInvalidateEng17Req{Block::kMmhub, 0, 0x06f4,
                                                "MM VM_INVALIDATE_ENG17_REQ"};
inline constexpr Register kMmInvalidateEng17Ack{Block::kMmhub, 0, 0x0706,
                                                "MM VM_INVALIDATE_ENG17_ACK"};
inline constexpr Register kMmInvalidateEng0RangeLo{Block::kMmhub, 0, 0x0707,
                                                   "MM VM_INVALIDATE_ENG0_ADDR_RANGE_LO32"};
inline constexpr Register kMmInvalidateEng0RangeHi{Block::kMmhub, 0, 0x0708,
                                                   "MM VM_INVALIDATE_ENG0_ADDR_RANGE_HI32"};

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
inline constexpr uint32_t kContextPageTableDepthShift = 1;
inline constexpr uint32_t kContextBlockSizeMask = 0x00000078;
inline constexpr uint32_t kFaultClearStatus = 0x00000001;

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

// VCN 1.0 (vcn_1_0_offset.h, vcn_1_0_sh_mask.h, and amdgpu_vcn.h's engine_status_constants), all
// in the UVD block's second segment. See vcn.h.
inline constexpr Register kUvdPgfsmConfig{Block::kUvd, 1, 0x00c0, "UVD_PGFSM_CONFIG"};
inline constexpr Register kUvdPgfsmStatus{Block::kUvd, 1, 0x00c1, "UVD_PGFSM_STATUS"};
inline constexpr Register kUvdPowerStatus{Block::kUvd, 1, 0x00c4, "UVD_POWER_STATUS"};
inline constexpr uint32_t kUvdPowerStatusMask = 0x00000003;
inline constexpr uint32_t kUvdPowerStatusTilesOff = 0x00000001;
inline constexpr uint32_t kUvdPowerStatusPgEnable = 0x00000100;
// UVD_PGFSM_CONFIG__UVDM_UVDU_PWR_ON, which vcn_1_0_disable_static_power_gating also writes into
// UVD_POWER_STATUS.
inline constexpr uint32_t kUvdPgfsmConfigPowerOn = 0x00000002;
inline constexpr Register kUvdScratch2{Block::kUvd, 1, 0x00d6, "UVD_SCRATCH2"};
inline constexpr Register kUvdScratch9{Block::kUvd, 1, 0x00dd, "UVD_SCRATCH9"};
inline constexpr Register kUvdMifCurrUvAddrConfig{Block::kUvd, 1, 0x0184,
                                                  "UVD_MIF_CURR_UV_ADDR_CONFIG"};
inline constexpr Register kUvdMifRefUvAddrConfig{Block::kUvd, 1, 0x0185,
                                                 "UVD_MIF_REF_UV_ADDR_CONFIG"};
inline constexpr Register kUvdMifRecon1UvAddrConfig{Block::kUvd, 1, 0x0186,
                                                    "UVD_MIF_RECON1_UV_ADDR_CONFIG"};
inline constexpr Register kUvdMifCurrAddrConfig{Block::kUvd, 1, 0x0192, "UVD_MIF_CURR_ADDR_CONFIG"};
inline constexpr Register kUvdMifRefAddrConfig{Block::kUvd, 1, 0x0193, "UVD_MIF_REF_ADDR_CONFIG"};
inline constexpr Register kUvdMifRecon1AddrConfig{Block::kUvd, 1, 0x01c5,
                                                  "UVD_MIF_RECON1_ADDR_CONFIG"};
inline constexpr Register kUvdJpegAddrConfig{Block::kUvd, 1, 0x021f, "UVD_JPEG_ADDR_CONFIG"};
inline constexpr Register kUvdJpegUvAddrConfig{Block::kUvd, 1, 0x0238, "UVD_JPEG_UV_ADDR_CONFIG"};
inline constexpr Register kUvdGpcomVcpuCmd{Block::kUvd, 1, 0x03c3, "UVD_GPCOM_VCPU_CMD"};
inline constexpr Register kUvdGpcomVcpuData0{Block::kUvd, 1, 0x03c4, "UVD_GPCOM_VCPU_DATA0"};
inline constexpr Register kUvdGpcomVcpuData1{Block::kUvd, 1, 0x03c5, "UVD_GPCOM_VCPU_DATA1"};
inline constexpr Register kUvdUdecDbwUvAddrConfig{Block::kUvd, 1, 0x03d2,
                                                  "UVD_UDEC_DBW_UV_ADDR_CONFIG"};
inline constexpr Register kUvdUdecAddrConfig{Block::kUvd, 1, 0x03d3, "UVD_UDEC_ADDR_CONFIG"};
inline constexpr Register kUvdUdecDbAddrConfig{Block::kUvd, 1, 0x03d4, "UVD_UDEC_DB_ADDR_CONFIG"};
inline constexpr Register kUvdUdecDbwAddrConfig{Block::kUvd, 1, 0x03d5, "UVD_UDEC_DBW_ADDR_CONFIG"};
inline constexpr Register kUvdSuvdCgcGate{Block::kUvd, 1, 0x03e4, "UVD_SUVD_CGC_GATE"};
inline constexpr Register kUvdSuvdCgcCtrl{Block::kUvd, 1, 0x03e6, "UVD_SUVD_CGC_CTRL"};
inline constexpr Register kUvdVcpuCache1BarLow{Block::kUvd, 1, 0x03ec,
                                               "UVD_LMI_VCPU_CACHE1_64BIT_BAR_LOW"};
inline constexpr Register kUvdVcpuCache1BarHigh{Block::kUvd, 1, 0x03ed,
                                                "UVD_LMI_VCPU_CACHE1_64BIT_BAR_HIGH"};
inline constexpr Register kUvdVcpuCache2BarLow{Block::kUvd, 1, 0x03f0,
                                               "UVD_LMI_VCPU_CACHE2_64BIT_BAR_LOW"};
inline constexpr Register kUvdVcpuCache2BarHigh{Block::kUvd, 1, 0x03f1,
                                                "UVD_LMI_VCPU_CACHE2_64BIT_BAR_HIGH"};
inline constexpr Register kUvdNoOp{Block::kUvd, 1, 0x03ff, "UVD_NO_OP"};
inline constexpr Register kUvdGpScratch8{Block::kUvd, 1, 0x040a, "UVD_GP_SCRATCH8"};
// The encode rings: the first's registers, then the second's, which amdgpu numbers 2.
inline constexpr Register kUvdRbBaseLo2{Block::kUvd, 1, 0x0421, "UVD_RB_BASE_LO2"};
inline constexpr Register kUvdRbBaseHi2{Block::kUvd, 1, 0x0422, "UVD_RB_BASE_HI2"};
inline constexpr Register kUvdRbSize2{Block::kUvd, 1, 0x0423, "UVD_RB_SIZE2"};
inline constexpr Register kUvdRbRptr2{Block::kUvd, 1, 0x0424, "UVD_RB_RPTR2"};
inline constexpr Register kUvdRbWptr2{Block::kUvd, 1, 0x0425, "UVD_RB_WPTR2"};
inline constexpr Register kUvdRbBaseLo{Block::kUvd, 1, 0x0426, "UVD_RB_BASE_LO"};
inline constexpr Register kUvdRbBaseHi{Block::kUvd, 1, 0x0427, "UVD_RB_BASE_HI"};
inline constexpr Register kUvdRbSize{Block::kUvd, 1, 0x0428, "UVD_RB_SIZE"};
inline constexpr Register kUvdRbRptr{Block::kUvd, 1, 0x0429, "UVD_RB_RPTR"};
inline constexpr Register kUvdRbWptr{Block::kUvd, 1, 0x042a, "UVD_RB_WPTR"};
inline constexpr Register kUvdJrbcRbRptr{Block::kUvd, 1, 0x0457, "UVD_JRBC_RB_RPTR"};
inline constexpr Register kUvdVcpuCacheBarHigh{Block::kUvd, 1, 0x045e,
                                               "UVD_LMI_VCPU_CACHE_64BIT_BAR_HIGH"};
inline constexpr Register kUvdVcpuCacheBarLow{Block::kUvd, 1, 0x045f,
                                              "UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW"};
inline constexpr Register kUvdRbcIbBarHigh{Block::kUvd, 1, 0x0466, "UVD_LMI_RBC_IB_64BIT_BAR_HIGH"};
inline constexpr Register kUvdRbcIbBarLow{Block::kUvd, 1, 0x0467, "UVD_LMI_RBC_IB_64BIT_BAR_LOW"};
inline constexpr Register kUvdRbcRbBarHigh{Block::kUvd, 1, 0x0468, "UVD_LMI_RBC_RB_64BIT_BAR_HIGH"};
inline constexpr Register kUvdRbcRbBarLow{Block::kUvd, 1, 0x0469, "UVD_LMI_RBC_RB_64BIT_BAR_LOW"};
inline constexpr Register kUvdJrbcRbBarLow{Block::kUvd, 1, 0x0503, "UVD_LMI_JRBC_RB_64BIT_BAR_LOW"};
inline constexpr Register kUvdJrbcRbBarHigh{Block::kUvd, 1, 0x0504,
                                            "UVD_LMI_JRBC_RB_64BIT_BAR_HIGH"};
inline constexpr Register kUvdJrbcRbVmid{Block::kUvd, 1, 0x0508, "UVD_LMI_JRBC_RB_VMID"};
inline constexpr Register kUvdJrbcRbWptr{Block::kUvd, 1, 0x0509, "UVD_JRBC_RB_WPTR"};
inline constexpr Register kUvdJrbcRbCntl{Block::kUvd, 1, 0x050a, "UVD_JRBC_RB_CNTL"};
inline constexpr uint32_t kUvdJrbcNoFetch = 0x00000001;
inline constexpr uint32_t kUvdJrbcRptrWriteEnable = 0x00000002;
inline constexpr Register kJpegCgcGate{Block::kUvd, 1, 0x0526, "JPEG_CGC_GATE"};
// JPEG_CGC_GATE's JPEG and JPEG2.
inline constexpr uint32_t kJpegCgcGateBoth = 0x00300000;
inline constexpr Register kUvdCgcGate{Block::kUvd, 1, 0x052a, "UVD_CGC_GATE"};
inline constexpr Register kUvdCgcCtrl{Block::kUvd, 1, 0x052c, "UVD_CGC_CTRL"};
inline constexpr Register kUvdLmiCtrl2{Block::kUvd, 1, 0x053d, "UVD_LMI_CTRL2"};
inline constexpr uint32_t kUvdLmiStallArbUmc = 0x00000100;
inline constexpr Register kUvdMasterInterruptEnable{Block::kUvd, 1, 0x0540, "UVD_MASTINT_EN"};
inline constexpr uint32_t kUvdMasterInterruptVcpu = 0x00000002;
inline constexpr Register kUvdSystemInterruptEnable{Block::kUvd, 1, 0x0541, "UVD_SYS_INT_EN"};
inline constexpr uint32_t kUvdSystemInterruptJrbc = 0x00000010;
inline constexpr Register kJpegCgcCtrl{Block::kUvd, 1, 0x0565, "JPEG_CGC_CTRL"};
inline constexpr Register kUvdLmiCtrl{Block::kUvd, 1, 0x0566, "UVD_LMI_CTRL"};
inline constexpr uint32_t kUvdLmiWriteCleanTimerEnable = 0x00000100;
inline constexpr uint32_t kUvdLmiMaskMcUrgent = 0x00001000;
inline constexpr uint32_t kUvdLmiDataCoherency = 0x00002000;
inline constexpr uint32_t kUvdLmiVcpuDataCoherency = 0x00200000;
inline constexpr Register kUvdLmiStatus{Block::kUvd, 1, 0x0567, "UVD_LMI_STATUS"};
inline constexpr uint32_t kUvdLmiReadClean = 0x00000001;
inline constexpr uint32_t kUvdLmiWriteClean = 0x00000002;
inline constexpr uint32_t kUvdLmiWriteCleanRaw = 0x00000004;
inline constexpr uint32_t kUvdLmiVcpuWriteClean = 0x00000008;
inline constexpr uint32_t kUvdLmiUmcWriteCleanRaw = 0x00000040;
inline constexpr uint32_t kUvdLmiUmcReadCleanRaw = 0x00000200;
inline constexpr Register kUvdLmiSwapCntl{Block::kUvd, 1, 0x056d, "UVD_LMI_SWAP_CNTL"};
inline constexpr Register kUvdMpcCntl{Block::kUvd, 1, 0x0577, "UVD_MPC_CNTL"};
inline constexpr uint32_t kUvdMpcReplacementModeMask = 0x00000038;
inline constexpr unsigned kUvdMpcReplacementModeShift = 3;
inline constexpr Register kUvdMpcSetMuxA0{Block::kUvd, 1, 0x0579, "UVD_MPC_SET_MUXA0"};
inline constexpr Register kUvdMpcSetMuxB0{Block::kUvd, 1, 0x057b, "UVD_MPC_SET_MUXB0"};
inline constexpr Register kUvdMpcSetMux{Block::kUvd, 1, 0x057d, "UVD_MPC_SET_MUX"};
inline constexpr Register kUvdVcpuCacheOffset0{Block::kUvd, 1, 0x0582, "UVD_VCPU_CACHE_OFFSET0"};
inline constexpr Register kUvdVcpuCacheSize0{Block::kUvd, 1, 0x0583, "UVD_VCPU_CACHE_SIZE0"};
inline constexpr Register kUvdVcpuCacheOffset1{Block::kUvd, 1, 0x0584, "UVD_VCPU_CACHE_OFFSET1"};
inline constexpr Register kUvdVcpuCacheSize1{Block::kUvd, 1, 0x0585, "UVD_VCPU_CACHE_SIZE1"};
inline constexpr Register kUvdVcpuCacheOffset2{Block::kUvd, 1, 0x0586, "UVD_VCPU_CACHE_OFFSET2"};
inline constexpr Register kUvdVcpuCacheSize2{Block::kUvd, 1, 0x0587, "UVD_VCPU_CACHE_SIZE2"};
inline constexpr Register kUvdVcpuCntl{Block::kUvd, 1, 0x0598, "UVD_VCPU_CNTL"};
inline constexpr uint32_t kUvdVcpuClockEnable = 0x00000200;
inline constexpr Register kUvdSoftReset{Block::kUvd, 1, 0x05a0, "UVD_SOFT_RESET"};
inline constexpr uint32_t kUvdSoftResetLmi = 0x00000004;
inline constexpr uint32_t kUvdSoftResetVcpu = 0x00000008;
inline constexpr uint32_t kUvdSoftResetLmiUmc = 0x00002000;
inline constexpr Register kUvdRbcIbVmid{Block::kUvd, 1, 0x05a1, "UVD_LMI_RBC_IB_VMID"};
inline constexpr Register kUvdRbcIbSize{Block::kUvd, 1, 0x05a2, "UVD_RBC_IB_SIZE"};
inline constexpr Register kUvdRbcRbRptr{Block::kUvd, 1, 0x05a4, "UVD_RBC_RB_RPTR"};
inline constexpr Register kUvdRbcRbWptr{Block::kUvd, 1, 0x05a5, "UVD_RBC_RB_WPTR"};
inline constexpr Register kUvdRbcRbWptrCntl{Block::kUvd, 1, 0x05a6, "UVD_RBC_RB_WPTR_CNTL"};
inline constexpr Register kUvdRbcRbCntl{Block::kUvd, 1, 0x05a9, "UVD_RBC_RB_CNTL"};
inline constexpr unsigned kUvdRbcBufferSizeShift = 0;
inline constexpr unsigned kUvdRbcBlockSizeShift = 8;
inline constexpr uint32_t kUvdRbcNoFetch = 0x00010000;
inline constexpr uint32_t kUvdRbcNoUpdate = 0x01000000;
inline constexpr uint32_t kUvdRbcRptrWriteEnable = 0x10000000;
inline constexpr Register kUvdRbcRbRptrAddr{Block::kUvd, 1, 0x05aa, "UVD_RBC_RB_RPTR_ADDR"};
// vcn_v1_0.c's mmUVD_RBC_XX_IB_REG_CHECK_1_0 and mmUVD_REG_XX_MASK_1_0, which limit the registers
// an indirect buffer may write.
inline constexpr Register kUvdRbcIbRegCheck{Block::kUvd, 1, 0x05ab, "UVD_RBC_XX_IB_REG_CHECK"};
inline constexpr Register kUvdRegMask{Block::kUvd, 1, 0x05ac, "UVD_REG_XX_MASK"};
inline constexpr Register kUvdStatus{Block::kUvd, 1, 0x05af, "UVD_STATUS"};
inline constexpr uint32_t kUvdStatusIdle = 0x00000002;
inline constexpr uint32_t kUvdStatusBusy = 0x00000004;
inline constexpr Register kUvdContextId{Block::kUvd, 1, 0x05bd, "UVD_CONTEXT_ID"};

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
inline constexpr uint16_t kGetGfxclkFrequency = 0x2a;
inline constexpr uint16_t kGetFclkFrequency = 0x2b;
inline constexpr uint16_t kGetMinGfxclkFrequency = 0x2c;
inline constexpr uint16_t kGetMaxGfxclkFrequency = 0x2d;
inline constexpr uint16_t kAllowGfxOff = 0x07;
inline constexpr uint16_t kDisallowGfxOff = 0x08;
// SDMA's power, which smu10_powergate_sdma switches on before the engine starts and off once it
// has stopped.
inline constexpr uint16_t kPowerDownSdma = 0x0d;
inline constexpr uint16_t kPowerUpSdma = 0x0e;
// VCN's power, which smu10_powergate_vcn switches around the engine's start and stop.
inline constexpr uint16_t kPowerDownVcn = 0x0b;
inline constexpr uint16_t kPowerUpVcn = 0x0c;
// The floor and ceiling on VCN's clocks, and amdgpu's values for them (smu10_hwmgr.h): the lowest
// it sets (SMU10_UMD_PSTATE_MIN_VCE), which its automatic level makes the floor, and the ceiling
// that level sets (SMU10_UMD_PSTATE_VCE).
inline constexpr uint16_t kSetHardMinVcn = 0x10;
inline constexpr uint16_t kSetSoftMaxVcn = 0x34;
inline constexpr uint32_t kVcnClocksLowest = 0x0190012c;
inline constexpr uint32_t kVcnClocksAutomatic = 0x03c00320;
// The other floors and ceilings amdgpu's automatic level sets (smu10_dpm_force_dpm_level), in MHz,
// and the oldest SMU firmware it sets them on.
inline constexpr uint16_t kSetHardMinGfxClk = 0x31;
inline constexpr uint16_t kSetSoftMaxGfxClk = 0x30;
inline constexpr uint16_t kSetHardMinSocclkByFreq = 0x21;
inline constexpr uint16_t kSetSoftMaxSocclkByFreq = 0x32;
inline constexpr uint16_t kSetSoftMaxFclkByFreq = 0x33;
inline constexpr uint32_t kClockLimitsVersion = 0x001e3700;
// Copying one of the SMU's tables to memory (smu10_copy_table_from_smc): the buffer's GPU address
// in two halves, then the table's number (smu10.h's TABLE_*).
inline constexpr uint16_t kSetDriverDramAddrHigh = 0x1a;
inline constexpr uint16_t kSetDriverDramAddrLow = 0x1b;
inline constexpr uint16_t kTransferTableSmu2Dram = 0x1c;
inline constexpr uint32_t kTableDpmClocks = 4;
// The graphics engine's recent activity, in percent (smu10_read_sensor's
// AMDGPU_PP_SENSOR_GPU_LOAD), and the oldest firmware that answers it: Picasso's 4.30.59 and
// Raven's 30.85.0. amdgpu does not ask Raven2.
inline constexpr uint16_t kGetGfxBusy = 0x3d;
inline constexpr uint32_t kGfxBusyVersionPicasso = 0x041e3b00;
inline constexpr uint32_t kGfxBusyVersionRaven = 0x001e5500;
inline constexpr uint16_t kSetGfxCgpg = 0x2f;
// smu10_asic_reset's message, and the mode amdgpu_dpm_mode2_reset asks for: the graphics, SDMA and
// video engines reset, with the memory controller and the carve-out's contents kept.
inline constexpr uint16_t kDeviceDriverReset = 0x1e;
inline constexpr uint32_t kResetMode2 = 2;
// What the display needs of the data fabric and the display controller's clock (rv_ppsmc.h), as
// amdgpu's display core asks through pp_smu. The automatic level sets the fabric's floor too.
inline constexpr uint16_t kSetHardMinFclkByFreq = 0x12;
inline constexpr uint16_t kSetDisplayCount = 0x18;
inline constexpr uint16_t kSetHardMinDcefclkByFreq = 0x20;
inline constexpr uint16_t kSetMinDeepSleepDcefclk = 0x24;
// The display clocks, through the second mailbox (rv1_clk_mgr_vbios_smu.c's VBIOSSMC_MSG_*).
inline constexpr uint16_t kSetDispclkFreq = 0x04;
inline constexpr uint16_t kSetDprefclkFreq = 0x05;
// What amdgpu's display core sends before each enabling of an audio endpoint (rv1_enable_pme_wa,
// "wake AZ from D3 first before access az endpoint"): the SMU restores the PME register of the
// GPU's HDA function.
inline constexpr uint16_t kSetRccPfcPmeRestoreRegister = 0x36;

inline constexpr uint32_t kResultOk = 0x01;
inline constexpr uint32_t kResultFailed = 0xff;
inline constexpr uint32_t kResultUnknownCommand = 0xfe;
inline constexpr uint32_t kResultRejectedPrerequisite = 0xfd;
inline constexpr uint32_t kResultRejectedBusy = 0xfc;
} // namespace smu10
} // namespace desktop::amdgpu
