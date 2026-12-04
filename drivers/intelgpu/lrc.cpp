/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logical ring contexts and what the rings run
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2021 Intel Corporation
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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "lrc.h"

#include <algorithm>

namespace desktop::intel_gpu::lrc {
namespace {
// Instruction encodings (xe's instructions/*.h).
constexpr uint32_t mi(uint32_t opcode) { return opcode << 23; }
constexpr uint32_t numDwords(uint32_t count) { return (count - 2) & 0xff; }

constexpr uint32_t kUserInterrupt = mi(0x02);
constexpr uint32_t kArbCheck = mi(0x05);
constexpr uint32_t kArbOnOff = mi(0x08);
constexpr uint32_t kArbEnable = 1u << 0;
constexpr uint32_t kMath = mi(0x1a);
constexpr uint32_t kStoreDataImm = mi(0x20);
constexpr uint32_t kSdiGgtt = 1u << 22;
constexpr uint32_t sdiDwords(uint32_t count) { return (count + 3 - 2) & 0x3ff; }
constexpr uint32_t kLoadRegisterImm = mi(0x22);
constexpr uint32_t kLriCsMmio = 1u << 19;
constexpr uint32_t kLriForcePosted = 1u << 12;
constexpr uint32_t lriRegisters(uint32_t count) { return numDwords(2 * count + 1); }
constexpr uint32_t kStoreRegisterMem = mi(0x24) | numDwords(4);
constexpr uint32_t kSrmGgtt = 1u << 22;
constexpr uint32_t kSrmAddCsOffset = 1u << 19;
constexpr uint32_t kFlushDw = mi(0x26);
constexpr uint32_t kFlushDwStoreDword = 1u << 14;
constexpr uint32_t kFlushDwImmediate = 4 - 2;
constexpr uint32_t kFlushDwInvalidateTlb = 1u << 18;
constexpr uint32_t kFlushDwUseGtt = 1u << 2;
constexpr uint32_t kFlushDwCcs = 1u << 16;
// XY_CTRL_SURF_COPY_BLT (xe's instructions/xe_gpu_commands.h), as Xe2 lays it out.
constexpr uint32_t kCtrlSurfCopy = (2u << 29) | (0x48u << 22) | 3;
constexpr uint32_t kCtrlSurfSourceDirect = 1u << 21;
constexpr unsigned kCtrlSurfPagesShift = 9;
constexpr unsigned kCtrlSurfMocsShift = 28;
constexpr uint32_t kLoadRegisterReg = mi(0x2a) | numDwords(3);
constexpr uint32_t kLrrDestinationCsMmio = 1u << 19;
constexpr uint32_t kLrrSourceCsMmio = 1u << 18;
constexpr uint32_t kBatchBufferStart = mi(0x31);
constexpr uint32_t kBatchPpgtt = 1u << 8;

constexpr uint32_t pipeControl(uint32_t length) {
  return (0x3u << 29) | (0x3u << 27) | (0x2u << 24) | (length - 2);
}
// PIPE_CONTROL's first dword's flags, then its second's.
constexpr uint32_t kPc0L3ReadOnlyCacheInvalidate = 1u << 10;
constexpr uint32_t kPc0HdcPipelineFlush = 1u << 9;
constexpr uint32_t kPc0UntypedDataportCacheFlush = 1u << 11;
constexpr uint32_t kPcCommandCacheInvalidate = 1u << 29;
constexpr uint32_t kPcTileCacheFlush = 1u << 28;
constexpr uint32_t kPcAmfsFlush = 1u << 25;
constexpr uint32_t kPcGlobalGtt = 1u << 24;
constexpr uint32_t kPcStoreDataIndex = 1u << 21;
constexpr uint32_t kPcCsStall = 1u << 20;
constexpr uint32_t kPcGlobalSnapshotReset = 1u << 19;
constexpr uint32_t kPcTlbInvalidate = 1u << 18;
constexpr uint32_t kPcPsdSync = 1u << 17;
constexpr uint32_t kPcQwordWrite = 1u << 14;
constexpr uint32_t kPcDepthStall = 1u << 13;
constexpr uint32_t kPcRenderTargetCacheFlush = 1u << 12;
constexpr uint32_t kPcInstructionCacheInvalidate = 1u << 11;
constexpr uint32_t kPcTextureCacheInvalidate = 1u << 10;
constexpr uint32_t kPcIndirectStateDisable = 1u << 9;
constexpr uint32_t kPcFlushEnable = 1u << 7;
constexpr uint32_t kPcDcFlushEnable = 1u << 5;
constexpr uint32_t kPcVfCacheInvalidate = 1u << 4;
constexpr uint32_t kPcConstCacheInvalidate = 1u << 3;
constexpr uint32_t kPcStateCacheInvalidate = 1u << 2;
constexpr uint32_t kPcStallAtScoreboard = 1u << 1;
constexpr uint32_t kPcDepthCacheFlush = 1u << 0;
// What a compute engine, which has no 3D pipeline, may not ask for, and what a GT without a render
// engine may not either.
constexpr uint32_t k3dEngineFlags = kPcRenderTargetCacheFlush | kPcDepthCacheFlush |
                                    kPcTileCacheFlush | kPcDepthStall | kPcStallAtScoreboard |
                                    kPcPsdSync | kPcAmfsFlush | kPcVfCacheInvalidate |
                                    kPcGlobalSnapshotReset;
constexpr uint32_t k3dArchFlags = k3dEngineFlags | kPcIndirectStateDisable | kPcFlushEnable |
                                  kPcTextureCacheInvalidate | kPcDcFlushEnable;

// Engine registers, from the engine's base or as the command streamer's own (CS_MMIO).
constexpr uint32_t kEngineIdRegister = 0x8c;
constexpr uint32_t kMmioGroupInstanceSelect = 0xcc;
constexpr uint32_t kSelectiveRead = 1u << 30;
constexpr uint32_t kContextTimestampRegister = 0x3a8;
constexpr uint32_t gpr(unsigned n) { return 0x600 + n * 8; } // CS_GPR_REG(0, n)

// The ALU's instructions (xe_alu_commands.h).
constexpr uint32_t alu(uint32_t opcode, uint32_t first, uint32_t second) {
  return (opcode << 20) | (first << 10) | second;
}
constexpr uint32_t kAluLoad = 0x080;
constexpr uint32_t kAluLoadInverted = 0x480;
constexpr uint32_t kAluAnd = 0x102;
constexpr uint32_t kAluOr = 0x103;
constexpr uint32_t kAluStore = 0x180;
constexpr uint32_t kAluSourceA = 0x20;
constexpr uint32_t kAluSourceB = 0x21;
constexpr uint32_t kAluAccumulator = 0x31;

constexpr uint32_t maskedEnable(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t kInhibitSynchronousContextSwitch = 1u << 3;
constexpr uint32_t kEngineContextRestoreInhibit = 1u << 0;

// xe_lrc.c's offsets tables for Xe2 and later, in their byte encoding: NOP(n) skips n dwords;
// LRI(n, flags) starts an MI_LOAD_REGISTER_IMM of n registers, each an offset from the engine's
// base in one byte (REG, below 0x200) or two (REG16).
#define NOP(x) static_cast<uint8_t>(0x80 | (x))
#define LRI(count, flags) static_cast<uint8_t>(((flags) << 6) | (count))
#define POSTED 1
#define REG(x) static_cast<uint8_t>((x) >> 2)
#define REG16(x) static_cast<uint8_t>(((x) >> 9) | 0x80), static_cast<uint8_t>(((x) >> 2) & 0x7f)
#define XE2_CTX_COMMON                                                                             \
  NOP(1), LRI(15, POSTED), REG16(0x244), REG(0x034), REG(0x030), REG(0x038), REG(0x03c),           \
      REG(0x168), REG(0x140), REG(0x110), REG(0x1c0), REG(0x1c4), REG(0x1c8), REG(0x180),          \
      REG16(0x2b4), REG(0x120), REG(0x124), NOP(1), LRI(9, POSTED), REG16(0x3a8), REG16(0x3ac),    \
      REG(0x108), REG16(0x284), REG16(0x280), REG16(0x27c), REG16(0x278), REG16(0x274),            \
      REG16(0x270)

// CTXT_SR_CTL, the ring's head, tail, start and control, the batch's address and state, the
// per-context and indirect context pointers, CCID, the semaphore token, PRT batch state; then
// the context timestamp, indirect ring state, the access counter threshold, PASID, ASID and the
// page tables' base.
constexpr uint8_t kXe2Xcs[] = {XE2_CTX_COMMON, 0};
// Then CONTEXT_SCHEDULING_ATTRIBUTES, PREEMPTION_STATUS and R_PWR_CLK_STATE.
constexpr uint8_t kXe2Rcs[] = {XE2_CTX_COMMON, NOP(2),       LRI(2, POSTED),
                               REG16(0x5a8),   REG16(0x5ac), NOP(6),
                               LRI(1, 0),      REG(0x0c8),   0};
// Then BCS_SWCTRL and BLIT_CCTL.
constexpr uint8_t kXe2Bcs[] = {XE2_CTX_COMMON, NOP(4 + 8 + 1), LRI(2, POSTED),
                               REG16(0x200),   REG16(0x204),   0};
#undef XE2_CTX_COMMON
#undef REG16
#undef REG
#undef POSTED
#undef LRI
#undef NOP

const uint8_t *offsets(unsigned engineClass) {
  switch (engineClass) {
  case gt::kClassRender:
    return kXe2Rcs;
  case gt::kClassCopy:
    return kXe2Bcs;
  default:
    return kXe2Xcs;
  }
}

void append(std::vector<uint32_t> &out, std::initializer_list<uint32_t> dwords) {
  out.insert(out.end(), dwords);
}

uint32_t preparserDisable(bool disable) { return kArbCheck | (1u << 8) | (disable ? 1 : 0); }

void userInterrupt(std::vector<uint32_t> &out) {
  append(out, {kUserInterrupt, kArbOnOff | kArbEnable, kArbCheck});
}

void storeImmediate(std::vector<uint32_t> &out, uint32_t address, uint32_t value) {
  append(out, {kStoreDataImm | kSdiGgtt | sdiDwords(1), address, 0, value});
}

void flushImmediate(std::vector<uint32_t> &out, uint32_t address, uint32_t value, uint32_t flags) {
  append(out, {kFlushDw | kFlushDwStoreDword | kFlushDwImmediate | flags, address | kFlushDwUseGtt,
               0, value});
}

void batchStart(std::vector<uint32_t> &out, uint64_t address, bool ppgtt) {
  append(out, {kBatchBufferStart | (ppgtt ? kBatchPpgtt : 0) | numDwords(3),
               static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)});
}

void pipeControl(std::vector<uint32_t> &out, uint32_t flags0, uint32_t flags1, uint32_t offset,
                 uint32_t value) {
  append(out, {pipeControl(6) | flags0, flags1, offset, 0, value, 0});
}

void copyTimestamp(std::vector<uint32_t> &out, uint32_t address) {
  append(out,
         {kStoreRegisterMem | kSrmGgtt | kSrmAddCsOffset, kContextTimestampRegister, address, 0});
}

// MI_FLUSH_DW with no write, which waits for the engine's work before the commands after it.
void flush(std::vector<uint32_t> &out) { append(out, {kFlushDw | kFlushDwImmediate, 0, 0, 0}); }

// emit_pipe_invalidate.
void pipeInvalidate(std::vector<uint32_t> &out, uint32_t maskFlags, bool invalidateTlb) {
  uint32_t flags0 = 0;
  uint32_t flags1 = kPcCommandCacheInvalidate | kPcInstructionCacheInvalidate |
                    kPcTextureCacheInvalidate | kPcVfCacheInvalidate | kPcConstCacheInvalidate |
                    kPcStateCacheInvalidate | kPcQwordWrite | kPcStoreDataIndex | kPcCsStall;
  if (invalidateTlb) {
    flags1 |= kPcTlbInvalidate;
  }
  flags1 &= ~maskFlags;
  if (flags1 & kPcVfCacheInvalidate) {
    flags0 |= kPc0L3ReadOnlyCacheInvalidate;
  }
  pipeControl(out, flags0, flags1, kFlushScratch, 0);
}

// emit_render_cache_flush from Xe2.
void renderCacheFlush(std::vector<uint32_t> &out, bool compute, bool lacksRender) {
  uint32_t flags0 = kPc0HdcPipelineFlush | kPc0UntypedDataportCacheFlush;
  uint32_t flags1 = kPcTileCacheFlush | kPcRenderTargetCacheFlush | kPcDepthCacheFlush |
                    kPcDcFlushEnable | kPcFlushEnable;
  if (lacksRender) {
    flags1 &= ~k3dArchFlags;
  } else if (compute) {
    flags1 &= ~k3dEngineFlags;
  }
  pipeControl(out, flags0, flags1 | kPcCsStall, 0, 0);
}
} // namespace

Layout layout(unsigned engineClass) {
  Layout result;
  result.ring = 0;
  result.statusPage = kRingSize;
  result.registers = result.statusPage + kStatusPageSize;
  result.workaroundBatch = result.statusPage + gt::contextSize(engineClass);
  result.size = result.workaroundBatch + kWorkaroundBatchSize;
  return result;
}

void emptyRegisters(unsigned engineClass, uint32_t base, std::span<uint32_t> registers) {
  std::fill(registers.begin(), registers.end(), 0);
  auto *regs = registers.data();
  for (const uint8_t *data = offsets(engineClass); *data;) {
    if (*data & 0x80) {
      regs += *data++ & 0x7f;
      continue;
    }
    unsigned count = *data & 0x3f;
    unsigned flags = *data >> 6;
    ++data;
    *regs++ =
        kLoadRegisterImm | lriRegisters(count) | ((flags & 1) ? kLriForcePosted : 0) | kLriCsMmio;
    do {
      uint32_t offset = 0;
      uint8_t byte = 0;
      do {
        byte = *data++;
        offset = (offset << 7) | (byte & 0x7f);
      } while (byte & 0x80);
      regs[0] = base + (offset << 2);
      regs += 2;
    } while (--count);
  }
  *regs = kBatchBufferEnd | 1;
  registers[kContextControl] =
      maskedEnable(kInhibitSynchronousContextSwitch | kEngineContextRestoreInhibit);
}

void initRegisters(std::span<uint32_t> registers, uint32_t ringAddress, uint32_t workaroundBatch) {
  constexpr uint32_t kRingValid = 1;
  registers[kRingStart] = ringAddress;
  registers[kRingHead] = 0;
  registers[kRingTail] = 0;
  registers[kRingControl] = static_cast<uint32_t>(kRingSize - 4096) | kRingValid;
  registers[kTimestamp] = 0;
  registers[kTimestampUpper] = 0;
  registers[kBatchPerContextPointer] = workaroundBatch | 1;
}

uint64_t descriptor(uint32_t address, bool ppgtt) {
  constexpr uint64_t kValid = 1u << 0;
  constexpr uint64_t kLegacy64BitContext = 3u << 3;
  constexpr uint64_t kPrivilege = 1u << 8;
  return kValid | kLegacy64BitContext | (ppgtt ? kPrivilege : 0) | address;
}

void setVm(std::span<uint32_t> registers, uint64_t rootEntry, uint32_t asid) {
  registers[kPdp0Upper] = static_cast<uint32_t>(rootEntry >> 32);
  registers[kPdp0Lower] = static_cast<uint32_t>(rootEntry);
  registers[kAsid] = asid;
}

std::vector<uint32_t> workaroundBatch(uint32_t engineIdAddress, uint32_t timestampAddress,
                                      uint32_t timestampUpperAddress) {
  // XE_LRC_CTX_TIMESTAMP_ACTIVE, the context timestamp's value while the context runs.
  constexpr uint64_t kActive = 1;
  std::vector<uint32_t> out;
  append(out,
         {kStoreRegisterMem | kSrmGgtt | kSrmAddCsOffset, kEngineIdRegister, engineIdAddress, 0});
  storeImmediate(out, timestampAddress, static_cast<uint32_t>(kActive));
  storeImmediate(out, timestampUpperAddress, static_cast<uint32_t>(kActive >> 32));
  out.push_back(kBatchBufferEnd);
  return out;
}

std::vector<uint32_t> emitJob(unsigned engineClass, const Job &job) {
  std::vector<uint32_t> out;
  copyTimestamp(out, job.jobTimestampAddress);
  switch (engineClass) {
  case gt::kClassRender:
  case gt::kClassCompute: {
    bool compute = engineClass == gt::kClassCompute;
    out.push_back(preparserDisable(true));
    uint32_t mask = job.lacksRender ? k3dArchFlags : (compute ? k3dEngineFlags : 0);
    pipeInvalidate(out, mask, job.flushTlb);
    out.push_back(preparserDisable(false));
    storeImmediate(out, job.startSeqnoAddress, job.seqno);
    batchStart(out, job.batch, job.ppgtt);
    out.push_back(kArbOnOff);                        // don't preempt the fence's signaling
    renderCacheFlush(out, compute, job.lacksRender); // stalls until the batch's work is done
    copyTimestamp(out, job.endTimestampAddress);
    pipeControl(out, 0,
                kPcGlobalGtt | kPcQwordWrite | (job.lacksRender ? 0 : kPcFlushEnable) | kPcCsStall,
                job.seqnoAddress, job.seqno);
    break;
  }
  case gt::kClassVideoDecode:
  case gt::kClassVideoEnhance:
    out.push_back(preparserDisable(true));
    if (job.flushTlb) {
      flushImmediate(out, job.startSeqnoAddress, job.seqno, kFlushDwInvalidateTlb);
    }
    out.push_back(preparserDisable(false));
    if (!job.flushTlb) {
      storeImmediate(out, job.startSeqnoAddress, job.seqno);
    }
    batchStart(out, job.batch, job.ppgtt);
    out.push_back(kArbOnOff);
    flush(out);
    copyTimestamp(out, job.endTimestampAddress);
    flushImmediate(out, job.seqnoAddress, job.seqno, 0);
    break;
  default: // copy, and the GSC's
    if (job.flushTlb) {
      out.push_back(preparserDisable(true));
      flushImmediate(out, job.startSeqnoAddress, job.seqno, kFlushDwInvalidateTlb);
      out.push_back(preparserDisable(false));
    } else {
      storeImmediate(out, job.startSeqnoAddress, job.seqno);
    }
    batchStart(out, job.batch, job.ppgtt);
    out.push_back(kArbOnOff);
    flush(out);
    copyTimestamp(out, job.endTimestampAddress);
    flushImmediate(out, job.seqnoAddress, job.seqno, 0);
    break;
  }
  userInterrupt(out);
  return out;
}

uint32_t arbitrationEnable() { return kArbOnOff | kArbEnable; }

std::vector<uint32_t> contextWorkaroundBatch(const gt::Engine &engine) {
  std::vector<uint32_t> out;
  auto whole = [](const gt::Setting &setting) { return setting.masked || (setting.clear == ~0u); };
  auto count = std::count_if(engine.contextSettings.begin(), engine.contextSettings.end(), whole);
  if (count) {
    out.push_back(kLoadRegisterImm | lriRegisters(static_cast<uint32_t>(count)));
    for (const auto &setting : engine.contextSettings) {
      if (whole(setting)) {
        append(out,
               {setting.reg, setting.masked ? (setting.clear << 16) | setting.set : setting.set});
      }
    }
  }
  bool readModifyWrite = false;
  bool steered = false;
  for (const auto &setting : engine.contextSettings) {
    if (whole(setting)) {
      continue;
    }
    readModifyWrite = true;
    if (setting.mcr) {
      steered = true;
      append(out, {kLoadRegisterImm | lriRegisters(1), engine.base + kMmioGroupInstanceSelect,
                   kSelectiveRead | ((setting.group & 0x7fu) << 23) |
                       ((setting.instance & 0x7fu) << 16)});
    }
    append(out, {kLoadRegisterReg | kLrrDestinationCsMmio, setting.reg, gpr(0)});
    append(out, {kLoadRegisterImm | lriRegisters(2) | kLriCsMmio, gpr(1), setting.clear, gpr(2),
                 setting.set});
    append(out,
           {kMath | numDwords(9), alu(kAluLoad, kAluSourceA, 0),
            alu(kAluLoadInverted, kAluSourceB, 1), alu(kAluAnd, 0, 0),
            alu(kAluStore, 0, kAluAccumulator), alu(kAluLoad, kAluSourceA, 0),
            alu(kAluLoad, kAluSourceB, 2), alu(kAluOr, 0, 0), alu(kAluStore, 0, kAluAccumulator)});
    append(out, {kLoadRegisterReg | kLrrSourceCsMmio, gpr(0), setting.reg});
  }
  if (readModifyWrite) {
    append(out, {kLoadRegisterImm | lriRegisters(3) | kLriCsMmio, gpr(0), 0, gpr(1), 0, gpr(2), 0});
    if (steered) {
      append(out, {kLoadRegisterImm | lriRegisters(1), engine.base + kMmioGroupInstanceSelect, 0});
    }
  }
  out.push_back(kBatchBufferEnd);
  return out;
}

std::vector<uint32_t> storeBatch(uint32_t address, uint32_t value) {
  std::vector<uint32_t> out;
  storeImmediate(out, address, value);
  out.push_back(kBatchBufferEnd);
  return out;
}

void storeThroughVm(std::vector<uint32_t> &out, uint64_t address, uint32_t value) {
  append(out, {kStoreDataImm | sdiDwords(1), static_cast<uint32_t>(address),
               static_cast<uint32_t>(address >> 32), value});
}

std::vector<uint32_t> nopBatch() { return {kBatchBufferEnd}; }

std::vector<uint32_t> clearCcsBatch(uint64_t target, uint64_t pages, uint64_t zeros,
                                    unsigned mocs) {
  constexpr uint64_t kPage = 4096;
  std::vector<uint32_t> out;
  auto mocsBits = mocs << kCtrlSurfMocsShift;
  for (uint64_t first = 0; first < pages; first += kCcsPagesPerCopy) {
    auto count = static_cast<uint32_t>(std::min(pages - first, kCcsPagesPerCopy));
    auto address = target + first * kPage;
    // The source's metadata is read as it is; the destination's is that of the pages there.
    append(out, {kCtrlSurfCopy | kCtrlSurfSourceDirect | ((count - 1) << kCtrlSurfPagesShift),
                 static_cast<uint32_t>(zeros), static_cast<uint32_t>(zeros >> 32) | mocsBits,
                 static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32) | mocsBits});
  }
  append(out, {kFlushDw | kFlushDwCcs | kFlushDwImmediate, 0, 0, 0, kBatchBufferEnd});
  return out;
}
} // namespace desktop::intel_gpu::lrc
