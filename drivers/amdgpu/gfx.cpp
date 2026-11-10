/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU graphics engines
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright 2016 Advanced Micro Devices, Inc.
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
#include "gfx.h"

#include "pm4.h"

#include <bit>
#include <chrono>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {
using namespace pm4;

// clearstate_defs.h's types, which clearstate_gfx9.h's table uses.
enum section_id { SECT_NONE, SECT_CONTEXT, SECT_CLEAR, SECT_CTRLCONST };
struct cs_extent_def {
  const unsigned int *extent;
  const unsigned int reg_index;
  const unsigned int reg_count;
};
struct cs_section_def {
  const struct cs_extent_def *section;
  const enum section_id id;
};

// gfx9_cs_data: the default of every context register, which the clear-state buffer and the ring's
// first submission both load.
#include "clearstate_gfx9.h"

constexpr uint32_t kPreambleBeginClearState = 2u << 28;
constexpr uint32_t kPreambleEndClearState = 3u << 28;
constexpr uint32_t kContextControlLoad = 0x80000000;
constexpr uint32_t kSetContextRegStart = 0xa000;
constexpr uint32_t kSetUconfigRegStart = 0xc000;
constexpr uint32_t kSetUconfigIndexType = 2u << 28;
constexpr uint32_t kCePartitionBase = 3;
constexpr uint32_t kCePartitionSize = 0x8000;

// Where in the writeback page the CP writes its read pointer (64 bits) and fences land; the write
// pointer poll address is set, as amdgpu sets it, though polling is off.
constexpr size_t kRptrOffset = 0x00;
constexpr size_t kWptrPollOffset = 0x20;
constexpr size_t kFenceOffset = 0x40;

constexpr uint32_t kTestSeed = 0xcafedead;
constexpr uint32_t kTestValue = 0xdeadbeef;
constexpr auto kTimeout = std::chrono::milliseconds(100);

// golden_settings_gc_9_1, then _rv1 or _rv2, then _9_x_common, in amdgpu's order.
constexpr Golden kGolden91[] = {
    {&kGcCbHwControl, 0xfffdf3cf, 0x00014104},
    {&kGcCpcUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcCpfUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcCpgUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcDbDebug2, 0xf00fffff, 0x00000420},
    {&kGcGbGpuId, 0x0000000f, 0x00000000},
    {&kGcIaUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcPaScBinnerEventCntl3, 0x00000003, 0x82400024},
    {&kGcPaScEnhance, 0x3fffffff, 0x00000001},
    {&kGcPaScLineStippleState, 0x0000ff0f, 0x00000000},
    {&kGcRlcGpmUtcl1Cntl0, 0x08000000, 0x08000080},
    {&kGcRlcGpmUtcl1Cntl1, 0x08000000, 0x08000080},
    {&kGcRlcGpmUtcl1Cntl2, 0x08000000, 0x08000080},
    {&kGcRlcPrewalkerUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcRlcSpmUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcTaCntlAux, 0xfffffeef, 0x010b0000},
    {&kGcTcpChanSteerHi, 0xffffffff, 0x00000000},
    {&kGcTcpChanSteerLo, 0xffffffff, 0x00003120},
    {&kGcVgtCacheInvalidation, 0x3fff3af3, 0x19200000},
    {&kGcVgtGsMaxWaveId, 0x00000fff, 0x000000ff},
    {&kGcWdUtcl1Cntl, 0x08000000, 0x08000080},
    {&kGcCpMec1F32IntDis, 0x00000800, 0x00000800},
    {&kGcCpMec2F32IntDis, 0x00000800, 0x00000800},
    {&kGcCpDebug, 0x00008000, 0x00008000},
};
constexpr Golden kGoldenRaven[] = {
    {&kGcCbHwControl3, 0x30000000, 0x10000000},     {&kGbAddrConfig, 0xffff77ff, 0x24000042},
    {&kGcGbAddrConfigRead, 0xffff77ff, 0x24000042}, {&kGcPaScEnhance1, 0xffffffff, 0x04048000},
    {&kGcPaScModeCntl1, 0x06000000, 0x06000000},    {&kGcRmiUtcl1Cntl2, 0x00030000, 0x00020000},
    {&kGcTdCntl, 0x01bd9f33, 0x00000800},
};
constexpr Golden kGoldenRaven2[] = {
    {&kGcCbDccConfig, 0xff7fffff, 0x04000000},
    {&kGcCbHwControl, 0xfffdf3cf, 0x00014104},
    {&kGcCbHwControl2, 0xff7fffff, 0x0a000000},
    {&kGcCpcUtcl1Cntl, 0x7f0fffff, 0x08000080},
    {&kGcCpfUtcl1Cntl, 0xff8fffff, 0x08000080},
    {&kGcCpgUtcl1Cntl, 0x7f8fffff, 0x08000080},
    {&kGbAddrConfig, 0xffff77ff, 0x26013041},
    {&kGcGbAddrConfigRead, 0xffff77ff, 0x26013041},
    {&kGcIaUtcl1Cntl, 0x3f8fffff, 0x08000080},
    {&kGcPaScEnhance1, 0xffffffff, 0x04040000},
    {&kGcRlcGpmUtcl1Cntl0, 0xff0fffff, 0x08000080},
    {&kGcRlcGpmUtcl1Cntl1, 0xff0fffff, 0x08000080},
    {&kGcRlcGpmUtcl1Cntl2, 0xff0fffff, 0x08000080},
    {&kGcRlcPrewalkerUtcl1Cntl, 0xff0fffff, 0x08000080},
    {&kGcRlcSpmUtcl1Cntl, 0xff0fffff, 0x08000080},
    {&kGcTcpChanSteerHi, 0xffffffff, 0x00000000},
    {&kGcTcpChanSteerLo, 0xffffffff, 0x00000010},
    {&kGcTdCntl, 0x01bd9f33, 0x01000000},
    {&kGcWdUtcl1Cntl, 0x3f8fffff, 0x08000080},
};
constexpr Golden kGoldenCommon[] = {
    {&kGcCpSdCntl, 0xffffffff, 0x000001ff},
    {&kGcGrbmCamIndex, 0xffffffff, 0x00000000},
    {&kGcGrbmCamData, 0xffffffff, 0x2544c382},
};

// gfx_v9_0_init_gfx_power_gating's values, and gfx_v9_0_init_lbpw's for Raven. RLC_LB_PARAMS and
// RLC_LB_CNTL are the values its field sets produce.
constexpr uint32_t kCpIdlePollCount = 0x60u << 16;
constexpr uint32_t kRlcPgDelay = 0x10 | (0x10 << 8) | (0x10 << 16) | (0x40u << 24);
constexpr uint32_t kRlcPgDelay2Serdes = 0x4 << 8;
constexpr uint32_t kRlcPgDelay3Cgcg = 0xff;
constexpr uint32_t kRlcAutoPgThreshold = 0x55f0 << 3;

// RLC_PG_CNTL's SMU_CLK_SLOWDOWN_ON_PU_ENABLE and _ON_PD_ENABLE: the RLC and SMU slow the clock
// around powering the graphics engine up and down. amdgpu sets both on this laptop right after the
// power-gating delays (trace line 10753).
constexpr uint32_t kRlcPgSmuClockSlowdown = 0x00060000;

// RLC_SAFE_MODE: CMD asks the RLC to enter or leave safe mode, MESSAGE says which (1 enter), and
// CMD reads back zero once the RLC has done it.
constexpr uint32_t kRlcSafeModeCommand = 0x00000001;
constexpr uint32_t kRlcSafeModeEnter = 0x00000002;

// GRBM_SOFT_RESET's SOFT_RESET_CP, _RLC, _GFX, _CPF, _CPC and _CPG.
constexpr uint32_t kGrbmSoftResetEngines = 0x1u | 0x4u | (0xfu << 16);

// SQ_CMD as gfx_v9_0_ring_soft_recovery writes it: CMD 3 kills waves, MODE 1 broadcasts it to every
// SIMD, and CHECK_VMID limits it to waves of VM_ID.
constexpr uint32_t kSqCmdKill = 0x3;
constexpr uint32_t kSqCmdBroadcast = 0x1u << 4;
constexpr uint32_t kSqCmdCheckVmid = 0x1u << 7;
constexpr uint32_t kSqCmdVmidShift = 28;

// gfx_v9_0_update_gfx_clock_gating's values on this laptop (trace lines 14958-14975): medium-grain
// gating's overrides cleared in two steps, the CP's memory light sleep, 3D light sleep with the
// idle threshold amdgpu uses, the CP's idle poll count for coarse-grain gating, and coarse-grain
// gating and light sleep with a 0x36 idle threshold.
constexpr uint32_t kMgcgOverrideFirst = 0x00000065;
constexpr uint32_t kMgcgOverrideRlc = 0x00000080;
constexpr uint32_t kMgcgOverrideCgcg = 0x00000018;
constexpr uint32_t kCpMemLightSleep = 0x00000001;
constexpr uint32_t kCgcg3d = 0x0000003e;
constexpr uint32_t kCpWptrPollForCgcg = 0x00900100;
constexpr uint32_t kCgcg = 0x0000363f;
// RLC_CGCG_CGLS_CTRL's and RLC_CGCG_CGLS_CTRL_3D's CGCG_EN and CGLS_EN.
constexpr uint32_t kCgcgCglsEnable = 0x00000003;

// CP_RB_DOORBELL_CONTROL's offset field, the same bits as the range registers': the doorbell's
// byte offset in the doorbell BAR. The upper bound amdgpu writes is the field's whole mask (trace
// line 10596).
constexpr uint32_t kCpRbDoorbellOffsetMask = kCpRbDoorbellRangeUpperMask;
constexpr uint32_t kRlcLbThrConfig1 = 0x0000007f;
constexpr uint32_t kRlcLbThrConfig2 = 0x0333a5a7;
constexpr uint32_t kRlcLbThrConfig3 = 0x00000077;
constexpr uint32_t kRlcLbThrConfig4 = 0x30 | (0x40 << 8) | (0x02fa << 16);
constexpr uint32_t kRlcLbCntrMax = 0x00000500;
constexpr uint32_t kRlcLbParams = 0x033f1006;
constexpr uint32_t kRlcGpmGeneral7High = 0x00c00000;
constexpr uint32_t kRlcLbCntl = 0x80000094;
constexpr uint32_t kRlcSpmVmid = 0xf;

// gfx_v9_0_init_always_on_cu_mask for an APU: the first two active CUs are never power gated, and
// the first four are always active for load balancing. The Raven family has one shader engine with
// one shader array.
constexpr unsigned kPgAlwaysOnCus = 2;
constexpr unsigned kLbAlwaysActiveCus = 4;

// adev->gfx.config.max_hw_contexts on GFX 9.
constexpr uint32_t kMaxHwContexts = 8;

template <typename Emit> void emitClearState(Emit &&emit) {
  // amdgpu_gfx_csb_preamble_start, amdgpu_gfx_csb_data_parser and amdgpu_gfx_csb_preamble_end.
  emit(packet3(kOpPreambleCntl, 0));
  emit(kPreambleBeginClearState);
  emit(packet3(kOpContextControl, 1));
  emit(kContextControlLoad);
  emit(kContextControlLoad);
  for (const auto *section = gfx9_cs_data; section->section; ++section) {
    for (const auto *extent = section->section; extent->extent; ++extent) {
      if (section->id != SECT_CONTEXT) {
        continue;
      }
      emit(packet3(kOpSetContextReg, extent->reg_count));
      emit(extent->reg_index - kSetContextRegStart);
      for (unsigned i = 0; i < extent->reg_count; ++i) {
        emit(extent->extent[i]);
      }
    }
  }
  emit(packet3(kOpPreambleCntl, 0));
  emit(kPreambleEndClearState);
  emit(packet3(kOpClearState, 0));
  emit(0);
}

bool poll(const Mmio &mmio, const Register &reg, uint32_t mask, uint32_t wanted) {
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  do {
    if ((mmio.read(reg) & mask) == wanted) {
      return true;
    }
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}

// The lowest `count` set bits of `bits`.
uint32_t lowestBits(uint32_t bits, unsigned count) {
  uint32_t kept = 0;
  for (unsigned i = 0; (i < count) && bits; ++i) {
    auto lowest = bits & (~bits + 1);
    kept |= lowest;
    bits &= ~lowest;
  }
  return kept;
}
} // namespace

size_t Graphics::clearStateSize() {
  size_t dwords = 0;
  emitClearState([&](uint32_t) { ++dwords; });
  return dwords * 4;
}

void Graphics::select(uint32_t index) const { mmio_.write(kGcGrbmGfxIndex, index); }

void Graphics::configure(bool raven2) {
  programGolden(mmio_, kGolden91);
  if (raven2) {
    programGolden(mmio_, kGoldenRaven2);
  } else {
    programGolden(mmio_, kGoldenRaven);
  }
  programGolden(mmio_, kGoldenCommon);

  // gfx_v9_0_constants_init: the GRBM's read timeout, and VMID 0's shader memory, which CP and
  // shader accesses in VMID 0 use. The other VMIDs wait for per-process address spaces.
  mmio_.modify(kGcGrbmCntl, kGrbmReadTimeoutMask, kGrbmReadTimeoutMask);
  mmio_.write(kGcGrbmGfxCntl, 0);
  mmio_.write(kGcShMemConfig, kShMemAlignmentUnaligned);
  mmio_.write(kGcShMemBases, 0);
}

bool Graphics::startRlc(std::span<const std::span<const uint8_t>> jumpTables) {
  size_t tableBytes = 0;
  for (const auto &table : jumpTables) {
    tableBytes += table.size();
  }
  if ((tableBytes > kJumpTableSize) || (tableBytes > memory_.jumpTable.size) ||
      (clearStateSize() > memory_.clearState.size)) {
    return false;
  }

  // gfx_v9_0_rlc_stop: the RLC halted, the CP's idle interrupts off, and the serdes idle.
  mmio_.modify(kRlcCntl, kRlcEnable, 0);
  mmio_.modify(kGcCpIntCntlRing0, kCpIntGuiIdleMask, 0);
  select(kGrbmIndexFirstShaderArray);
  poll(mmio_, kGcRlcSerdesCuMasterBusy, 0xffffffff, 0);
  select(kGrbmIndexBroadcast);
  poll(mmio_, kGcRlcSerdesNoncuMasterBusy, kRlcNonCuBusyMask, 0);

  // Clock gating off.
  mmio_.write(kGcRlcCgcgCglsCtrl, 0);

  // gfx_v9_0_init_pg: the clear-state buffer, the save/restore machine, and the jump tables and
  // delays for power gating.
  size_t at = 0;
  emitClearState([&](uint32_t dword) {
    write32(memory_.clearState.cpu + at, dword);
    at += 4;
  });

  at = 0;
  for (const auto &table : jumpTables) {
    memcpy(const_cast<uint8_t *>(memory_.jumpTable.cpu + at), table.data(), table.size());
    at += table.size();
  }
  publish();

  mmio_.write(kGcRlcCsibAddrHi, static_cast<uint32_t>(memory_.clearState.gpu >> 32));
  mmio_.write(kGcRlcCsibAddrLo, static_cast<uint32_t>(memory_.clearState.gpu) & ~3u);
  mmio_.write(kGcRlcCsibLength, static_cast<uint32_t>(clearStateSize() / 4));
  mmio_.modify(kGcRlcSrmCntl, 0, kRlcSrmEnable);
  mmio_.write(kGcRlcJumpTableRestore, static_cast<uint32_t>(memory_.jumpTable.gpu >> 8));

  mmio_.modify(kGcCpRbWptrPollCntl, kCpWptrIdlePollCountMask, kCpIdlePollCount);
  mmio_.write(kGcRlcPgDelay, kRlcPgDelay);
  mmio_.modify(kGcRlcPgDelay2, kRlcPgDelay2SerdesMask, kRlcPgDelay2Serdes);
  mmio_.modify(kGcRlcPgDelay3, kRlcPgDelay3CgcgMask, kRlcPgDelay3Cgcg);
  mmio_.modify(kGcRlcAutoPgCtrl, kRlcAutoPgThresholdMask, kRlcAutoPgThreshold);
  mmio_.modify(kGcRlcPgCntl, 0, kRlcPgSmuClockSlowdown);
  // pwr_10_0_gfxip_control_over_cgpg, which writes only a change.
  auto power = mmio_.read(kPwrMiscCntlStatus);
  if (!(power & kPwrGfxRlcCgpgEnable)) {
    mmio_.write(kPwrMiscCntlStatus, power | kPwrGfxRlcCgpgEnable);
  }

  // gfx_v9_0_init_lbpw and gfx_v9_0_enable_lbpw, as amdgpu does on Raven by default.
  mmio_.write(kGcRlcLbThrConfig1, kRlcLbThrConfig1);
  mmio_.write(kGcRlcLbThrConfig2, kRlcLbThrConfig2);
  mmio_.write(kGcRlcLbThrConfig3, kRlcLbThrConfig3);
  mmio_.write(kGcRlcLbThrConfig4, kRlcLbThrConfig4);
  mmio_.write(kGcRlcLbCntrInit, 0);
  mmio_.write(kGcRlcLbCntrMax, kRlcLbCntrMax);
  select(kGrbmIndexBroadcast);
  mmio_.write(kGcRlcLbInitCuMask, 0xffffffff);
  mmio_.write(kGcRlcLbParams, kRlcLbParams);
  mmio_.modify(kGcRlcGpmGeneral7, 0xffff0000, kRlcGpmGeneral7High);
  mmio_.write(kGcRlcLbCntl, kRlcLbCntl);

  select(kGrbmIndexFirstShaderArray);
  auto inactive = (mmio_.read(kGcCcGcShaderArrayConfig) | mmio_.read(kGcGcUserShaderArrayConfig)) >>
                  kInactiveCuShift;
  auto active = ~inactive & 0xffff;
  mmio_.write(kGcRlcPgAlwaysOnCuMask, lowestBits(active, kPgAlwaysOnCus));
  mmio_.write(kGcRlcLbAlwaysActiveCuMask, lowestBits(active, kLbAlwaysActiveCus));
  select(kGrbmIndexBroadcast);
  mmio_.modify(kGcRlcLbCntl, 0, kRlcLoadBalanceEnable);

  // gfx_v9_0_update_spm_vmid_internal, then gfx_v9_0_rlc_start.
  mmio_.modify(kGcRlcSpmMcCntl, kRlcSpmVmidMask, kRlcSpmVmid);
  mmio_.modify(kRlcCntl, 0, kRlcEnable);
  usleep(50);
  return true;
}

void Graphics::stop() {
  mmio_.modify(kCpMeCntl, 0, kCpMeHaltAll);
  usleep(50);
  mmio_.write(kCpMecCntl, kCpMecHaltAll);
  usleep(50);
  mmio_.modify(kGcCpIntCntlRing0, kCpIntGuiIdleMask, 0);
  mmio_.modify(kRlcCntl, kRlcEnable, 0);
}

void Graphics::softReset() {
  mmio_.modify(kGcGrbmSoftReset, 0, kGrbmSoftResetEngines);
  (void)mmio_.read(kGcGrbmSoftReset);
  usleep(50);
  mmio_.modify(kGcGrbmSoftReset, kGrbmSoftResetEngines, 0);
  (void)mmio_.read(kGcGrbmSoftReset);
  usleep(50);
}

void Graphics::startRing(volatile uint8_t *doorbell, uint32_t index) {
  doorbell_ = nullptr;

  // gfx_v9_0_cp_gfx_enable(false) and gfx_v9_0_cp_compute_enable(false).
  mmio_.modify(kCpMeCntl, 0, kCpMeHaltAll);
  usleep(50);
  mmio_.write(kCpMecCntl, kCpMecHaltAll);
  usleep(50);

  // gfx_v9_0_cp_gfx_resume, with the doorbell off.
  memset(const_cast<uint8_t *>(memory_.ring.cpu), 0, memory_.ring.size);
  memset(const_cast<uint8_t *>(memory_.writeback.cpu), 0, memory_.writeback.size);
  // Every fence up to the last one handed out has landed or been abandoned; the next pipeline
  // synchronization waits for the last value, so a restarted ring starts its fence there.
  write32(memory_.writeback.cpu + kFenceOffset, fenceValue_);
  publish();

  mmio_.write(kGcCpRbWptrDelay, 0);
  mmio_.write(kGcCpRbVmid, 0);
  auto size = static_cast<uint32_t>(std::countr_zero(memory_.ring.size / 8));
  auto control = size | ((size - 2) << kCpRbBlockSizeShift);
  mmio_.write(kGcCpRb0Cntl, control);
  wptr_ = 0;
  mmio_.write(kGcCpRb0Wptr, 0);
  mmio_.write(kGcCpRb0WptrHi, 0);

  auto rptrAddress = memory_.writeback.gpu + kRptrOffset;
  mmio_.write(kGcCpRb0RptrAddr, static_cast<uint32_t>(rptrAddress));
  mmio_.write(kGcCpRb0RptrAddrHi, static_cast<uint32_t>(rptrAddress >> 32) & 0xffff);
  auto pollAddress = memory_.writeback.gpu + kWptrPollOffset;
  mmio_.write(kGcCpRbWptrPollAddrLo, static_cast<uint32_t>(pollAddress));
  mmio_.write(kGcCpRbWptrPollAddrHi, static_cast<uint32_t>(pollAddress >> 32));
  usleep(1000);
  mmio_.write(kGcCpRb0Cntl, control);

  auto base = memory_.ring.gpu >> 8;
  mmio_.write(kGcCpRb0Base, static_cast<uint32_t>(base));
  mmio_.write(kGcCpRb0BaseHi, static_cast<uint32_t>(base >> 32));
  auto rung = (mmio_.read(kGcCpRbDoorbellControl) & kCpRbDoorbellHit) != 0;
  mmio_.modify(kGcCpRbDoorbellControl, kCpRbDoorbellEnable, 0);
  mmio_.write(kGcCpRbDoorbellRangeLower, 0);
  mmio_.write(kGcCpRbDoorbellRangeUpper, kCpRbDoorbellRangeUpperMask);
  if (rung && doorbell) {
    useDoorbell(doorbell, index);
  }

  // gfx_v9_0_cp_gfx_start.
  mmio_.write(kGcCpMaxContext, kMaxHwContexts - 1);
  mmio_.write(kGcCpDeviceId, 1);
  mmio_.modify(kCpMeCntl, kCpMeHaltAll, 0);
  usleep(50);

  emitClearState([&](uint32_t dword) { emit(dword); });
  emit(packet3(kOpSetBase, 2));
  emit(kCePartitionBase);
  emit(kCePartitionSize);
  emit(kCePartitionSize);
  emit(packet3(kOpSetUconfigReg, 1));
  emit(kSetUconfigIndexType | (mmio_.index(kGcVgtIndexType) - kSetUconfigRegStart));
  emit(0);
  commit();

  // gfx_v9_0_kcq_resume's gfx_v9_0_cp_compute_enable(true), which amdgpu runs next: the MECs out
  // of reset and running, with no queue active. With them held in reset, the PFP never parsed a
  // packet: a register read it makes as it starts stayed pending (PFP_RCIU_READ_PENDING).
  mmio_.write(kCpMecCntl, 0);
  usleep(50);
}

void Graphics::emit(uint32_t dword) {
  auto index = wptr_ % (memory_.ring.size / 4);
  write32(memory_.ring.cpu + index * 4, dword);
  ++wptr_;
}

void Graphics::commit() {
  while (wptr_ % kRingAlignment) {
    emit(kNop);
  }

  // gfx_v9_0_ring_set_wptr_gfx: the pointer in dwords, in the memory the CP polls and through the
  // doorbell, which wakes a CP the RLC has power-gated; or, before useDoorbell, in the register.
  if (doorbell_) {
    write32(memory_.writeback.cpu + kWptrPollOffset, static_cast<uint32_t>(wptr_));
    write32(memory_.writeback.cpu + kWptrPollOffset + 4, static_cast<uint32_t>(wptr_ >> 32));
    publish();
    *reinterpret_cast<volatile uint64_t *>(doorbell_) = wptr_;
    return;
  }

  publish();
  mmio_.write(kGcCpRb0Wptr, static_cast<uint32_t>(wptr_));
  mmio_.write(kGcCpRb0WptrHi, static_cast<uint32_t>(wptr_ >> 32));
}

void Graphics::useDoorbell(volatile uint8_t *doorbell, uint32_t index) {
  // The poll memory first, so the CP never reads a pointer behind the one it already has.
  write32(memory_.writeback.cpu + kWptrPollOffset, static_cast<uint32_t>(wptr_));
  write32(memory_.writeback.cpu + kWptrPollOffset + 4, static_cast<uint32_t>(wptr_ >> 32));
  publish();

  auto offset = (index * 4) & kCpRbDoorbellOffsetMask;
  mmio_.modify(kGcCpRbDoorbellControl, kCpRbDoorbellOffsetMask | kCpRbDoorbellEnable,
               offset | kCpRbDoorbellEnable);
  mmio_.write(kGcCpRbDoorbellRangeLower, offset);
  mmio_.write(kGcCpRbDoorbellRangeUpper, kCpRbDoorbellOffsetMask);
  doorbell_ = doorbell;
}

bool Graphics::enableClockGating() {
  if (!(mmio_.read(kRlcCntl) & kRlcEnable)) {
    return false;
  }

  // gfx_v9_0_enable_gui_idle_interrupt, which amdgpu runs on an APU once the CP is going (trace
  // line 10996): the context busy and empty signals, by which the RLC knows the engine is idle and
  // may gate the CP and power the engine off. startRlc clears them while the RLC is stopped. Not
  // before useDoorbell: a gated CP misses a write pointer moved by register, which stopped the
  // bring-up checks on the laptop when these came on with the other interrupts.
  mmio_.modify(kGcCpIntCntlRing0, 0, kCpIntGuiIdleMask);

  // amdgpu_gfx_rlc_enter_safe_mode: the RLC stops changing gating state while it is reprogrammed.
  mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand | kRlcSafeModeEnter);
  if (!poll(mmio_, kGcRlcSafeMode, kRlcSafeModeCommand, 0)) {
    return false;
  }

  if (!ungated_) {
    ungated_ = Ungated{mmio_.read(kGcRlcCgttMgcgOverride), mmio_.read(kGcCpMemSlpCntl),
                       mmio_.read(kGcRlcCgcgCglsCtrl3d), mmio_.read(kGcCpRbWptrPollCntl),
                       mmio_.read(kGcRlcCgcgCglsCtrl)};
  }

  mmio_.modify(kGcRlcCgttMgcgOverride, kMgcgOverrideFirst, 0);
  mmio_.modify(kGcCpMemSlpCntl, 0, kCpMemLightSleep);
  mmio_.modify(kGcRlcCgttMgcgOverride, kMgcgOverrideRlc, 0);
  mmio_.write(kGcRlcCgcgCglsCtrl3d, kCgcg3d);
  mmio_.write(kGcCpRbWptrPollCntl, kCpWptrPollForCgcg);
  mmio_.modify(kGcRlcCgttMgcgOverride, kMgcgOverrideCgcg, 0);
  mmio_.write(kGcRlcCgcgCglsCtrl, kCgcg);

  // amdgpu_gfx_rlc_exit_safe_mode, which does not wait.
  mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand);
  return true;
}

bool Graphics::disableClockGating() {
  if (!(mmio_.read(kRlcCntl) & kRlcEnable)) {
    return false;
  }
  mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand | kRlcSafeModeEnter);
  if (!poll(mmio_, kGcRlcSafeMode, kRlcSafeModeCommand, 0)) {
    return false;
  }

  // Coarse-grain gating before medium-grain, as amdgpu orders it.
  if (ungated_) {
    mmio_.write(kGcRlcCgcgCglsCtrl, ungated_->cgcg);
    mmio_.write(kGcRlcCgcgCglsCtrl3d, ungated_->cgcg3d);
    mmio_.write(kGcRlcCgttMgcgOverride, ungated_->mgcgOverride);
    mmio_.write(kGcCpMemSlpCntl, ungated_->memorySleep);
    mmio_.write(kGcCpRbWptrPollCntl, ungated_->wptrPoll);
  } else {
    mmio_.modify(kGcRlcCgcgCglsCtrl, kCgcgCglsEnable, 0);
    mmio_.modify(kGcRlcCgcgCglsCtrl3d, kCgcgCglsEnable, 0);
    mmio_.modify(kGcRlcCgttMgcgOverride, 0, kMgcgOverrideFirst | kMgcgOverrideRlc);
    mmio_.modify(kGcCpMemSlpCntl, kCpMemLightSleep, 0);
  }

  mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand);
  return true;
}

bool Graphics::enablePowerGating() {
  if (!(mmio_.read(kRlcCntl) & kRlcEnable)) {
    return false;
  }
  mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand | kRlcSafeModeEnter);
  if (!poll(mmio_, kGcRlcSafeMode, kRlcSafeModeCommand, 0)) {
    return false;
  }
  mmio_.modify(kGcRlcPgCntl, 0, kRlcPgGfxPowerGatingEnable);
  mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand);
  return true;
}

void Graphics::killWaves(uint32_t vmid) {
  // amdgpu_gfx_rlc_enter_safe_mode, which does nothing while the RLC is stopped, and goes on
  // whether or not the RLC answers.
  auto safe = (mmio_.read(kRlcCntl) & kRlcEnable) != 0;
  if (safe) {
    mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand | kRlcSafeModeEnter);
    (void)poll(mmio_, kGcRlcSafeMode, kRlcSafeModeCommand, 0);
  }
  mmio_.write(kGcSqCmd, kSqCmdKill | kSqCmdBroadcast | kSqCmdCheckVmid | (vmid << kSqCmdVmidShift));
  if (safe) {
    mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand);
  }
}

bool Graphics::disablePowerGating() {
  auto safe = (mmio_.read(kRlcCntl) & kRlcEnable) != 0;
  if (safe) {
    mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand | kRlcSafeModeEnter);
    safe = poll(mmio_, kGcRlcSafeMode, kRlcSafeModeCommand, 0);
  }
  mmio_.modify(kGcRlcPgCntl, kRlcPgGfxPowerGatingEnable | kRlcPgGfxPipelinePgEnable, 0);
  (void)mmio_.read(kGcDbRenderControl);
  if (safe) {
    mmio_.write(kGcRlcSafeMode, kRlcSafeModeCommand);
  }
  return safe;
}

bool Graphics::testRing() {
  mmio_.write(kGcScratchReg0, kTestSeed);
  emit(packet3(kOpSetUconfigReg, 1));
  emit(mmio_.index(kGcScratchReg0) - kSetUconfigRegStart);
  emit(kTestValue);
  commit();
  return poll(mmio_, kGcScratchReg0, 0xffffffff, kTestValue);
}

void Graphics::enableInterrupts() {
  mmio_.modify(kGcCpIntCntlRing0, 0,
               kCpIntTimeStamp | kCpIntPrivReg | kCpIntPrivInstr | kCpIntOpcodeError);
}

uint32_t Graphics::signal() {
  releaseMem([&](uint32_t dword) { emit(dword); }, memory_.writeback.gpu + kFenceOffset,
             ++fenceValue_);
  commit();
  return fenceValue_;
}

bool Graphics::signalled(uint32_t value) const {
  return read32(memory_.writeback.cpu + kFenceOffset) == value;
}

uint32_t Graphics::submit(const Submission &submission) {
  auto emitter = [&](uint32_t dword) { emit(dword); };
  auto fence = memory_.writeback.gpu + kFenceOffset;
  if (submission.flush) {
    if (fenceValue_) {
      waitFence(emitter, true, fence, fenceValue_);
    }
    vmFlush(emitter, true, *submission.flush);
  }
  for (const auto &buffer : submission.buffers) {
    indirectBuffer(emitter, true, buffer.address, buffer.dwords, submission.vmid);
  }
  releaseMem(emitter, fence, ++fenceValue_);
  commit();
  return fenceValue_;
}

uint32_t Graphics::completed() const { return read32(memory_.writeback.cpu + kFenceOffset); }

uint32_t Graphics::ringDword(uint64_t index) const {
  return read32(memory_.ring.cpu + (index % capacity()) * 4);
}

uint64_t Graphics::readPointer() const { return mmio_.read(kGcCpRb0Rptr); }

uint64_t Graphics::writtenBackReadPointer() const {
  return (uint64_t{read32(memory_.writeback.cpu + kRptrOffset + 4)} << 32) |
         read32(memory_.writeback.cpu + kRptrOffset);
}
} // namespace desktop::amdgpu
