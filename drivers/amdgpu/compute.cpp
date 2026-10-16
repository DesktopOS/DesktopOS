/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU compute queue
 *   Desktop Drivers
 **********************************************************/
#include "compute.h"

#include "pm4.h"

#include <bit>
#include <chrono>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {
using namespace pm4;

// v9_structs.h's v9_mqd: a few fields before the HQD's, then from byte 0x200 an image of the HQD's
// registers from CP_MQD_BASE_ADDR on, so a register's place follows from its offset.
constexpr size_t kMqdHeader = 0x000;
constexpr size_t kMqdPipelineStatEnable = 0x02c;
constexpr size_t kMqdStaticThreadMgmt[] = {0x05c, 0x060, 0x068, 0x06c, 0x09c, 0x0a0, 0x0a4, 0x0a8};
constexpr size_t kMqdMiscReserved = 0x080;
constexpr size_t kMqdDynamicCuMaskAddrLo = 0x1f8;
constexpr size_t kMqdDynamicCuMaskAddrHi = 0x1fc;
constexpr size_t kMqdRegisters = 0x200;
// v9_mqd_allocation's words after the MQD.
constexpr size_t kMqdDynamicCuMask = 0x808;
constexpr size_t kMqdDynamicRbMask = 0x80c;

// gfx_v9_0_mqd_init's constants.
constexpr uint32_t kMqdHeaderValue = 0xc0310800;
constexpr uint32_t kMqdMiscReservedValue = 3;
constexpr uint32_t kAllCus = 0xffffffff;
constexpr uint32_t kPreloadSize = 0x53;
constexpr uint32_t kMinIbAvailSize = 3u << 20;
constexpr uint32_t kMinIbAvailSizeMask = 0x00300000;
constexpr uint32_t kQuantum = 1 | (1 << 4) | (1 << 8);
constexpr uint32_t kQuantumMask = 0x00003f11;

// The MECs' doorbell range, in bytes of the doorbell BAR, as amdgpu sets it for its kernel
// interface queue on this chip.
constexpr uint32_t kMecDoorbellRangeLower = 0;
constexpr uint32_t kMecDoorbellRangeUpper = 0x450;

// How often the MECs poll write pointers once polling is on; amdgpu leaves polling off, so this is
// the smallest nonzero period.
constexpr uint32_t kPollPeriod = 1;

// Where in the writeback page the CP reports the read pointer and polls the write pointer, both 64
// bits, and fences land.
constexpr size_t kRptrOffset = 0x00;
constexpr size_t kWptrPollOffset = 0x20;
constexpr size_t kFenceOffset = 0x40;

constexpr auto kDequeueTimeout = std::chrono::milliseconds(100);

uint32_t log2(size_t value) { return static_cast<uint32_t>(std::countr_zero(value)); }
} // namespace

void ComputeQueue::select() const {
  mmio_.write(kGcGrbmGfxCntl, (queue_ << 8) | (me_ << 2) | pipe_);
}

void ComputeQueue::deselect() const { mmio_.write(kGcGrbmGfxCntl, 0); }

void ComputeQueue::start() {
  mmio_.modify(kRccDoorbellAperEn, 0, kDoorbellApertureEnable);

  memset(const_cast<uint8_t *>(memory_.ring.cpu), 0, memory_.ring.size);
  memset(const_cast<uint8_t *>(memory_.writeback.cpu), 0, memory_.writeback.size);
  // Every fence up to the last one handed out has landed or been abandoned; the next pipeline
  // synchronization waits for the last value, so a restarted ring starts its fence there.
  write32(memory_.writeback.cpu + kFenceOffset, fenceValue_);
  memset(const_cast<uint8_t *>(memory_.mqd.cpu), 0, memory_.mqd.size);
  memset(const_cast<uint8_t *>(memory_.eop.cpu), 0, memory_.eop.size);
  wptr_ = 0;

  select();

  // gfx_v9_0_mqd_init: each HQD register's value, from what the HQD holds now where amdgpu keeps
  // part of it.
  auto eopBase = memory_.eop.gpu >> 8;
  auto eopControl =
      (mmio_.read(kGcCpHqdEopControl) & ~kCpHqdEopSizeMask) | (log2(kEopSize / 4) - 1);
  auto doorbellControl =
      (mmio_.read(kGcCpHqdPqDoorbellControl) &
       ~(kCpHqdDoorbellOffsetMask | kCpHqdDoorbellSourceAndHit)) |
      ((doorbellIndex_ << kCpHqdDoorbellOffsetShift) & kCpHqdDoorbellOffsetMask) |
      kCpHqdDoorbellEnable;
  auto mqdControl = mmio_.read(kGcCpMqdControl) & ~kCpMqdVmidMask;
  auto ringBase = memory_.ring.gpu >> 8;
  auto pqControl =
      (mmio_.read(kGcCpHqdPqControl) & ~(kCpHqdQueueSizeMask | kCpHqdRptrBlockSizeMask |
                                         kCpHqdUnorderedDispatch | kCpHqdRoqPqIbFlip)) |
      (log2(memory_.ring.size / 4) - 1) | ((log2(4096 / 4) - 1) << kCpHqdRptrBlockSizeShift) |
      kCpHqdPrivState | kCpHqdKmdQueue;
  auto rptrReport = memory_.writeback.gpu + kRptrOffset;
  auto wptrPoll = memory_.writeback.gpu + kWptrPollOffset;
  auto persistentState = (mmio_.read(kGcCpHqdPersistentState) & ~kCpHqdPreloadSizeMask) |
                         (kPreloadSize << kCpHqdPreloadSizeShift);
  auto ibControl = (mmio_.read(kGcCpHqdIbControl) & ~kMinIbAvailSizeMask) | kMinIbAvailSize;
  auto quantum = (mmio_.read(kGcCpHqdQuantum) & ~kQuantumMask) | kQuantum;

  auto *mqd = memory_.mqd.cpu;
  auto field = [&](const Register &reg, uint32_t value) {
    write32(mqd + kMqdRegisters + size_t{reg.offset - kGcCpMqdBaseAddr.offset} * 4, value);
  };
  write32(mqd + kMqdHeader, kMqdHeaderValue);
  write32(mqd + kMqdPipelineStatEnable, 1);
  for (auto offset : kMqdStaticThreadMgmt) {
    write32(mqd + offset, kAllCus);
  }
  write32(mqd + kMqdMiscReserved, kMqdMiscReservedValue);
  write32(mqd + kMqdDynamicCuMaskAddrLo,
          static_cast<uint32_t>(memory_.mqd.gpu + kMqdDynamicCuMask));
  write32(mqd + kMqdDynamicCuMaskAddrHi,
          static_cast<uint32_t>((memory_.mqd.gpu + kMqdDynamicCuMask) >> 32));
  write32(mqd + kMqdDynamicCuMask, kAllCus);
  write32(mqd + kMqdDynamicRbMask, kAllCus);
  field(kGcCpHqdEopBaseAddr, static_cast<uint32_t>(eopBase));
  field(kGcCpHqdEopBaseAddrHi, static_cast<uint32_t>(eopBase >> 32));
  field(kGcCpHqdEopControl, eopControl);
  field(kGcCpHqdPqDoorbellControl, doorbellControl);
  field(kGcCpMqdBaseAddr, static_cast<uint32_t>(memory_.mqd.gpu) & ~3u);
  field(kGcCpMqdBaseAddrHi, static_cast<uint32_t>(memory_.mqd.gpu >> 32));
  field(kGcCpMqdControl, mqdControl);
  field(kGcCpHqdPqBase, static_cast<uint32_t>(ringBase));
  field(kGcCpHqdPqBaseHi, static_cast<uint32_t>(ringBase >> 32));
  field(kGcCpHqdPqControl, pqControl);
  field(kGcCpHqdPqRptrReportAddr, static_cast<uint32_t>(rptrReport) & ~3u);
  field(kGcCpHqdPqRptrReportAddrHi, static_cast<uint32_t>(rptrReport >> 32) & 0xffff);
  field(kGcCpHqdPqWptrPollAddr, static_cast<uint32_t>(wptrPoll) & ~3u);
  field(kGcCpHqdPqWptrPollAddrHi, static_cast<uint32_t>(wptrPoll >> 32) & 0xffff);
  field(kGcCpHqdPqRptr, mmio_.read(kGcCpHqdPqRptr));
  field(kGcCpHqdPersistentState, persistentState);
  field(kGcCpHqdIbControl, ibControl);
  field(kGcCpHqdQuantum, quantum);
  field(kGcCpHqdVmid, vmid_);
  field(kGcCpHqdActive, 1);
  publish();

  // gfx_v9_0_kiq_init_register.
  mmio_.modify(kGcCpPqWptrPollCntl, kCpPqWptrPollEnable, 0);
  mmio_.write(kGcCpHqdEopBaseAddr, static_cast<uint32_t>(eopBase));
  mmio_.write(kGcCpHqdEopBaseAddrHi, static_cast<uint32_t>(eopBase >> 32));
  mmio_.write(kGcCpHqdEopControl, eopControl);
  mmio_.write(kGcCpHqdPqDoorbellControl, doorbellControl);

  if (mmio_.read(kGcCpHqdActive) & 1) {
    mmio_.write(kGcCpHqdDequeueRequest, 1);
    auto deadline = std::chrono::steady_clock::now() + kDequeueTimeout;
    while ((mmio_.read(kGcCpHqdActive) & 1) && (std::chrono::steady_clock::now() < deadline)) {
    }
    mmio_.write(kGcCpHqdDequeueRequest, 0);
    mmio_.write(kGcCpHqdPqRptr, 0);
    mmio_.write(kGcCpHqdPqWptrLo, 0);
    mmio_.write(kGcCpHqdPqWptrHi, 0);
  }

  mmio_.write(kGcCpMqdBaseAddr, static_cast<uint32_t>(memory_.mqd.gpu) & ~3u);
  mmio_.write(kGcCpMqdBaseAddrHi, static_cast<uint32_t>(memory_.mqd.gpu >> 32));
  mmio_.write(kGcCpMqdControl, mqdControl);
  mmio_.write(kGcCpHqdPqBase, static_cast<uint32_t>(ringBase));
  mmio_.write(kGcCpHqdPqBaseHi, static_cast<uint32_t>(ringBase >> 32));
  mmio_.write(kGcCpHqdPqControl, pqControl);
  mmio_.write(kGcCpHqdPqRptrReportAddr, static_cast<uint32_t>(rptrReport) & ~3u);
  mmio_.write(kGcCpHqdPqRptrReportAddrHi, static_cast<uint32_t>(rptrReport >> 32) & 0xffff);
  mmio_.write(kGcCpHqdPqWptrPollAddr, static_cast<uint32_t>(wptrPoll) & ~3u);
  mmio_.write(kGcCpHqdPqWptrPollAddrHi, static_cast<uint32_t>(wptrPoll >> 32) & 0xffff);
  mmio_.write(kGcCpMecDoorbellRangeLower, kMecDoorbellRangeLower);
  mmio_.write(kGcCpMecDoorbellRangeUpper, kMecDoorbellRangeUpper);
  mmio_.write(kGcCpHqdPqDoorbellControl, doorbellControl);
  mmio_.write(kGcCpHqdPqWptrLo, 0);
  mmio_.write(kGcCpHqdPqWptrHi, 0);
  mmio_.write(kGcCpHqdVmid, vmid_);
  mmio_.write(kGcCpHqdPersistentState, persistentState);
  mmio_.write(kGcCpHqdActive, 1);
  mmio_.modify(kGcCpPqStatus, 0, kCpPqStatusDoorbellEnable);

  deselect();
}

void ComputeQueue::makeInterfaceQueue() {
  interfaceQueue_ = true;
  mmio_.modify(kRlcCpSchedulers, kRlcScheduler0Mask,
               (me_ << 5) | (pipe_ << 3) | queue_ | kRlcScheduler0Valid);
}

void ComputeQueue::enableInterrupts() {
  mmio_.modify(kGcCpMe1Pipe0IntCntl, 0,
               kCpMecIntTimeStamp | kCpMecIntPrivReg | kCpMecIntOpcodeError);
}

void ComputeQueue::enablePolling() {
  mmio_.modify(kGcCpPqWptrPollCntl, kCpPqWptrPollPeriodMask, kCpPqWptrPollEnable | kPollPeriod);
}

void ComputeQueue::emit(uint32_t dword) {
  auto index = wptr_ % (memory_.ring.size / 4);
  write32(memory_.ring.cpu + index * 4, dword);
  ++wptr_;
}

void ComputeQueue::commit() {
  while (wptr_ % kRingAlignment) {
    emit(kNop);
  }

  write32(memory_.writeback.cpu + kWptrPollOffset, static_cast<uint32_t>(wptr_));
  write32(memory_.writeback.cpu + kWptrPollOffset + 4, static_cast<uint32_t>(wptr_ >> 32));
  publish();
  *reinterpret_cast<volatile uint64_t *>(doorbell_) = wptr_;
}

uint32_t ComputeQueue::signal() { return signalAt(memory_.writeback.gpu + kFenceOffset); }

uint32_t ComputeQueue::signalAt(uint64_t address) {
  auto emitter = [&](uint32_t dword) { emit(dword); };
  if (interfaceQueue_) {
    writeData(emitter, address, ++fenceValue_);
  } else {
    releaseMem(emitter, address, ++fenceValue_);
  }
  commit();
  return fenceValue_;
}

bool ComputeQueue::signalled(uint32_t value) const {
  return read32(memory_.writeback.cpu + kFenceOffset) == value;
}

uint32_t ComputeQueue::submit(const Submission &submission) {
  auto emitter = [&](uint32_t dword) { emit(dword); };
  auto fence = memory_.writeback.gpu + kFenceOffset;
  if (submission.flush) {
    if (fenceValue_) {
      waitFence(emitter, false, fence, fenceValue_);
    }
    vmFlush(emitter, false, *submission.flush);
  }
  for (const auto &buffer : submission.buffers) {
    indirectBuffer(emitter, false, buffer.address, buffer.dwords, submission.vmid);
  }
  releaseMem(emitter, fence, ++fenceValue_);
  commit();
  return fenceValue_;
}

uint32_t ComputeQueue::completed() const { return read32(memory_.writeback.cpu + kFenceOffset); }

ComputeQueue::State ComputeQueue::state() const {
  State found;
  select();
  found.active = mmio_.read(kGcCpHqdActive);
  found.rptr = mmio_.read(kGcCpHqdPqRptr);
  found.wptr = mmio_.read(kGcCpHqdPqWptrLo);
  found.doorbellControl = mmio_.read(kGcCpHqdPqDoorbellControl);
  found.pqControl = mmio_.read(kGcCpHqdPqControl);
  deselect();
  found.pqStatus = mmio_.read(kGcCpPqStatus);
  found.pollControl = mmio_.read(kGcCpPqWptrPollCntl);
  found.writtenBackRptr = read32(memory_.writeback.cpu + kRptrOffset);
  return found;
}
} // namespace desktop::amdgpu
