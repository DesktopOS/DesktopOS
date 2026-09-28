/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
inline constexpr uint32_t kOpUnmapQueues = 0xa3;

// UNMAP_QUEUES' action (amdgpu_unmap_queues_action) for a queue that is stuck: remove it without
// waiting for its work.
inline constexpr uint32_t kUnmapResetQueues = 1;
inline constexpr uint32_t kUnmapOneQueue = 1u << 29;
inline constexpr uint32_t kUnmapDoorbellOffsetShift = 2;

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

// WRITE_DATA's destination for memory, and its wait for the write to be confirmed.
inline constexpr uint32_t kWriteDataDstMemory = 5u << 8;
inline constexpr uint32_t kWriteDataConfirm = 1u << 20;

// gfx_v9_0_ring_emit_fence_kiq: a 32-bit fence written straight to memory, with no end-of-pipe
// event and no interrupt, as the kernel interface queue fences.
template <typename Emit> void writeData(Emit &&emit, uint64_t address, uint32_t value) {
  emit(packet3(kOpWriteData, 3));
  emit(kWriteDataDstMemory | kWriteDataConfirm);
  emit(static_cast<uint32_t>(address));
  emit(static_cast<uint32_t>(address >> 32));
  emit(value);
}

// gfx_v9_0_kiq_unmap_queues for one compute queue, named by its doorbell offset in dwords.
template <typename Emit> void unmapQueue(Emit &&emit, uint32_t action, uint32_t doorbellIndex) {
  emit(packet3(kOpUnmapQueues, 4));
  emit(action | kUnmapOneQueue);
  emit(doorbellIndex << kUnmapDoorbellOffsetShift);
  emit(0);
  emit(0);
  emit(0);
}
} // namespace desktop::amdgpu::pm4
