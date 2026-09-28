/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU graphics engines
 *   Desktop Drivers
 **********************************************************/
#include "gfx.h"

#include <bit>
#include <chrono>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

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

// PM4 type-3 packets (soc15d.h): the opcode in bits 8-15 and one less than the body's dwords in
// bits 16-29.
constexpr uint32_t packet3(uint32_t op, uint32_t count) {
  return (3u << 30) | ((op & 0xff) << 8) | ((count & 0x3fff) << 16);
}
constexpr uint32_t kOpNop = 0x10;
constexpr uint32_t kOpSetBase = 0x11;
constexpr uint32_t kOpClearState = 0x12;
constexpr uint32_t kOpContextControl = 0x28;
constexpr uint32_t kOpReleaseMem = 0x49;
constexpr uint32_t kOpPreambleCntl = 0x4a;
constexpr uint32_t kOpSetContextReg = 0x69;
constexpr uint32_t kOpSetUconfigReg = 0x79;

// A NOP of one dword, the count the CP treats as a header alone.
constexpr uint32_t kNop = packet3(kOpNop, 0x3fff);
constexpr uint32_t kPreambleBeginClearState = 2u << 28;
constexpr uint32_t kPreambleEndClearState = 3u << 28;
constexpr uint32_t kContextControlLoad = 0x80000000;
constexpr uint32_t kSetContextRegStart = 0xa000;
constexpr uint32_t kSetUconfigRegStart = 0xc000;
constexpr uint32_t kSetUconfigIndexType = 2u << 28;
constexpr uint32_t kCePartitionBase = 3;
constexpr uint32_t kCePartitionSize = 0x8000;

// RELEASE_MEM's cache actions, event and selections as gfx_v9_0_ring_emit_fence writes them: flush
// and invalidate the L1 and L2 and their metadata, write back the L2, on
// CACHE_FLUSH_AND_INV_TS_EVENT; write the low 32 bits of the fence, and interrupt once the write is
// confirmed.
constexpr uint32_t kEopTcWriteback = 1u << 15;
constexpr uint32_t kEopTcl1Action = 1u << 16;
constexpr uint32_t kEopTcAction = 1u << 17;
constexpr uint32_t kEopTcMetadataAction = 1u << 21;
constexpr uint32_t kEventCacheFlushAndInvalidateTs = 0x14;
constexpr uint32_t kEventIndexEop = 5u << 8;
constexpr uint32_t kDataSelLow32 = 1u << 29;
constexpr uint32_t kIntSelAfterWrite = 2u << 24;

// amdgpu pads every commit to this many dwords.
constexpr uint64_t kRingAlignment = 256;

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

void Graphics::startRing() {
  // gfx_v9_0_cp_gfx_enable(false) and gfx_v9_0_cp_compute_enable(false).
  mmio_.modify(kCpMeCntl, 0, kCpMeHaltAll);
  usleep(50);
  mmio_.write(kCpMecCntl, kCpMecHaltAll);
  usleep(50);

  // gfx_v9_0_cp_gfx_resume, with the doorbell off.
  memset(const_cast<uint8_t *>(memory_.ring.cpu), 0, memory_.ring.size);
  memset(const_cast<uint8_t *>(memory_.writeback.cpu), 0, memory_.writeback.size);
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
  mmio_.modify(kGcCpRbDoorbellControl, kCpRbDoorbellEnable, 0);
  mmio_.write(kGcCpRbDoorbellRangeLower, 0);
  mmio_.write(kGcCpRbDoorbellRangeUpper, kCpRbDoorbellRangeUpperMask);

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
  publish();

  // gfx_v9_0_ring_set_wptr_gfx without a doorbell: the pointer in dwords.
  mmio_.write(kGcCpRb0Wptr, static_cast<uint32_t>(wptr_));
  mmio_.write(kGcCpRb0WptrHi, static_cast<uint32_t>(wptr_ >> 32));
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
  auto fence = memory_.writeback.gpu + kFenceOffset;
  emit(packet3(kOpReleaseMem, 6));
  emit(kEopTcl1Action | kEopTcAction | kEopTcMetadataAction | kEopTcWriteback |
       kEventCacheFlushAndInvalidateTs | kEventIndexEop);
  emit(kDataSelLow32 | kIntSelAfterWrite);
  emit(static_cast<uint32_t>(fence));
  emit(static_cast<uint32_t>(fence >> 32));
  emit(++fenceValue_);
  emit(0);
  emit(0);
  commit();
  return fenceValue_;
}

bool Graphics::signalled(uint32_t value) const {
  return read32(memory_.writeback.cpu + kFenceOffset) == value;
}

uint64_t Graphics::readPointer() const { return mmio_.read(kGcCpRb0Rptr); }

uint64_t Graphics::writtenBackReadPointer() const {
  return (uint64_t{read32(memory_.writeback.cpu + kRptrOffset + 4)} << 32) |
         read32(memory_.writeback.cpu + kRptrOffset);
}
} // namespace desktop::amdgpu
