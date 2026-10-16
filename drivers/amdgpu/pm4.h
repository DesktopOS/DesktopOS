/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU command processor packets
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>

// The PM4 type-3 packets the graphics and compute rings use (soc15d.h): the opcode in bits 8-15 and
// one less than the body's dwords in bits 16-29.
namespace desktop::amdgpu::pm4 {

constexpr uint32_t packet3(uint32_t op, uint32_t count) {
  return (3u << 30) | ((op & 0xff) << 8) | ((count & 0x3fff) << 16);
}

inline constexpr uint32_t kOpNop = 0x10;
inline constexpr uint32_t kOpSetBase = 0x11;
inline constexpr uint32_t kOpClearState = 0x12;
inline constexpr uint32_t kOpContextControl = 0x28;
inline constexpr uint32_t kOpReleaseMem = 0x49;
inline constexpr uint32_t kOpPreambleCntl = 0x4a;
inline constexpr uint32_t kOpSetContextReg = 0x69;
inline constexpr uint32_t kOpSetUconfigReg = 0x79;
inline constexpr uint32_t kOpWriteData = 0x37;
inline constexpr uint32_t kOpWaitRegMem = 0x3c;
inline constexpr uint32_t kOpIndirectBuffer = 0x3f;
inline constexpr uint32_t kOpPfpSyncMe = 0x42;

// A NOP of one dword, the count the CP treats as a header alone.
inline constexpr uint32_t kNop = packet3(kOpNop, 0x3fff);

// amdgpu pads every commit to both rings to this many dwords.
inline constexpr uint64_t kRingAlignment = 256;

// RELEASE_MEM's cache actions, event and selections as gfx_v9_0_ring_emit_fence writes them: flush
// and invalidate the L1 and L2 and their metadata, write back the L2, on
// CACHE_FLUSH_AND_INV_TS_EVENT; write the low 32 bits of the fence, and interrupt once the write is
// confirmed.
inline constexpr uint32_t kEopTcWriteback = 1u << 15;
inline constexpr uint32_t kEopTcl1Action = 1u << 16;
inline constexpr uint32_t kEopTcAction = 1u << 17;
inline constexpr uint32_t kEopTcMetadataAction = 1u << 21;
inline constexpr uint32_t kEventCacheFlushAndInvalidateTs = 0x14;
inline constexpr uint32_t kEventIndexEop = 5u << 8;
inline constexpr uint32_t kDataSelLow32 = 1u << 29;
inline constexpr uint32_t kIntSelAfterWrite = 2u << 24;

// gfx_v9_0_ring_emit_fence for a 32-bit fence that raises an end-of-pipe interrupt.
template <typename Emit> void releaseMem(Emit &&emit, uint64_t address, uint32_t value) {
  emit(packet3(kOpReleaseMem, 6));
  emit(kEopTcl1Action | kEopTcAction | kEopTcMetadataAction | kEopTcWriteback |
       kEventCacheFlushAndInvalidateTs | kEventIndexEop);
  emit(kDataSelLow32 | kIntSelAfterWrite);
  emit(static_cast<uint32_t>(address));
  emit(static_cast<uint32_t>(address >> 32));
  emit(value);
  emit(0);
  emit(0);
}

// WRITE_DATA's destination for memory, its wait for the write to be confirmed, and its engine
// select for the PFP; the destination for a register is 0, and the engine the ME.
inline constexpr uint32_t kWriteDataDstMemory = 5u << 8;
inline constexpr uint32_t kWriteDataConfirm = 1u << 20;
inline constexpr uint32_t kWriteDataEnginePfp = 1u << 30;

// gfx_v9_0_ring_emit_fence_kiq: a 32-bit fence written straight to memory, with no end-of-pipe
// event and no interrupt, as the kernel interface queue fences.
template <typename Emit> void writeData(Emit &&emit, uint64_t address, uint32_t value) {
  emit(packet3(kOpWriteData, 3));
  emit(kWriteDataDstMemory | kWriteDataConfirm);
  emit(static_cast<uint32_t>(address));
  emit(static_cast<uint32_t>(address >> 32));
  emit(value);
}

// gfx_v9_0_ring_emit_wreg: writes `value` to the register at dword index `reg`. The graphics ring
// writes from the PFP, so the packets it fetches next see the write; the compute queues from their
// only engine.
template <typename Emit> void writeRegister(Emit &&emit, bool pfp, uint32_t reg, uint32_t value) {
  emit(packet3(kOpWriteData, 3));
  emit((pfp ? kWriteDataEnginePfp : 0) | kWriteDataConfirm);
  emit(reg);
  emit(0);
  emit(value);
}

// WAIT_REG_MEM's function "equal", its memory space, its operation that writes one register before
// waiting on another, and its engine select for the PFP.
inline constexpr uint32_t kWaitEqual = 3;
inline constexpr uint32_t kWaitMemory = 1u << 4;
inline constexpr uint32_t kWaitWriteFirst = 1u << 6;
inline constexpr uint32_t kWaitEnginePfp = 1u << 8;
// Poll intervals, as amdgpu gives them for a register and a fence.
inline constexpr uint32_t kWaitRegisterInterval = 0x20;
inline constexpr uint32_t kWaitMemoryInterval = 4;

// gfx_v9_0_ring_emit_pipeline_sync: waits until the ring's fence at `address` reads `value`, that
// is, until everything submitted before has completed. The graphics ring waits in the PFP.
template <typename Emit> void waitFence(Emit &&emit, bool pfp, uint64_t address, uint32_t value) {
  emit(packet3(kOpWaitRegMem, 5));
  emit(kWaitEqual | kWaitMemory | (pfp ? kWaitEnginePfp : 0));
  emit(static_cast<uint32_t>(address));
  emit(static_cast<uint32_t>(address >> 32));
  emit(value);
  emit(0xffffffff);
  emit(kWaitMemoryInterval);
}

// Invalidating one VMID's translations from a ring: the dword indices of its page table base
// registers and of the ring's invalidation engine's request and acknowledge registers, with what
// to write to each.
struct VmFlush {
  uint32_t vmid;
  uint32_t tableBaseLo;
  uint32_t tableBaseHi;
  uint64_t tableBase;
  uint32_t request;
  uint32_t acknowledge;
  uint32_t requestValue;
};

// gfx_v9_0_ring_emit_vm_flush through gmc_v9_0_emit_flush_gpu_tlb on the GFXHUB, which needs no
// invalidation semaphore: the table base written again, then an invalidation requested and its
// acknowledgement awaited, both in one WAIT_REG_MEM, as amdgpu does once its firmware is new enough
// (gfx_v9_0_check_fw_write_wait; see kWriteWaitFirmware in amdgpu.cpp). amdgpu's fallback of a
// separate write and wait does not work on this GFXHUB: the acknowledgement read right after the
// request can be the last invalidation's, and on Picasso the next packets then ran through the old
// translations. The graphics ring then has the PFP wait for the ME, so it fetches nothing through
// them either.
template <typename Emit> void vmFlush(Emit &&emit, bool graphics, const VmFlush &flush) {
  writeRegister(emit, graphics, flush.tableBaseLo, static_cast<uint32_t>(flush.tableBase));
  writeRegister(emit, graphics, flush.tableBaseHi, static_cast<uint32_t>(flush.tableBase >> 32));
  emit(packet3(kOpWaitRegMem, 5));
  emit(kWaitEqual | kWaitWriteFirst | (graphics ? kWaitEnginePfp : 0));
  emit(flush.request);
  emit(flush.acknowledge);
  emit(flush.requestValue);
  emit(1u << flush.vmid);
  emit(kWaitRegisterInterval);
  if (graphics) {
    emit(packet3(kOpPfpSyncMe, 0));
    emit(0);
  }
}

// INDIRECT_BUFFER's valid bit, which amdgpu sets for compute queues and not the graphics ring, and
// where its control word holds the VMID.
inline constexpr uint32_t kIndirectBufferValid = 1u << 23;
inline constexpr unsigned kIndirectBufferVmidShift = 24;
inline constexpr uint32_t kIndirectBufferMaxDwords = 0xfffff;

// gfx_v9_0_ring_emit_ib_gfx and gfx_v9_0_ring_emit_ib_compute: runs `dwords` dwords at `address`,
// dword-aligned, in `vmid`'s address space.
template <typename Emit>
void indirectBuffer(Emit &&emit, bool graphics, uint64_t address, uint32_t dwords, uint32_t vmid) {
  emit(packet3(kOpIndirectBuffer, 2));
  emit(static_cast<uint32_t>(address));
  emit(static_cast<uint32_t>(address >> 32) & 0xffff);
  emit((graphics ? 0 : kIndirectBufferValid) | dwords | (vmid << kIndirectBufferVmidShift));
}

} // namespace desktop::amdgpu::pm4
