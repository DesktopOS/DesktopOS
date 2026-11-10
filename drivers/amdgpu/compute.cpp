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
#include <cstdio>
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

// The HQD's register block in GC segment 0 (gc_9_1_offset.h), each named once; two pairs share an
// offset, and the names are the first of each. Offsets not listed are not registers.
struct HqdRegister {
  uint32_t offset;
  const char *name;
};
constexpr uint32_t kHqdFirst = 0x1245;
constexpr HqdRegister kHqdRegisterNames[] = {
    {0x1245, "CP_MQD_BASE_ADDR"},
    {0x1246, "CP_MQD_BASE_ADDR_HI"},
    {0x1247, "CP_HQD_ACTIVE"},
    {0x1248, "CP_HQD_VMID"},
    {0x1249, "CP_HQD_PERSISTENT_STATE"},
    {0x124a, "CP_HQD_PIPE_PRIORITY"},
    {0x124b, "CP_HQD_QUEUE_PRIORITY"},
    {0x124c, "CP_HQD_QUANTUM"},
    {0x124d, "CP_HQD_PQ_BASE"},
    {0x124e, "CP_HQD_PQ_BASE_HI"},
    {0x124f, "CP_HQD_PQ_RPTR"},
    {0x1250, "CP_HQD_PQ_RPTR_REPORT_ADDR"},
    {0x1251, "CP_HQD_PQ_RPTR_REPORT_ADDR_HI"},
    {0x1252, "CP_HQD_PQ_WPTR_POLL_ADDR"},
    {0x1253, "CP_HQD_PQ_WPTR_POLL_ADDR_HI"},
    {0x1254, "CP_HQD_PQ_DOORBELL_CONTROL"},
    {0x1256, "CP_HQD_PQ_CONTROL"},
    {0x1257, "CP_HQD_IB_BASE_ADDR"},
    {0x1258, "CP_HQD_IB_BASE_ADDR_HI"},
    {0x1259, "CP_HQD_IB_RPTR"},
    {0x125a, "CP_HQD_IB_CONTROL"},
    {0x125b, "CP_HQD_IQ_TIMER"},
    {0x125c, "CP_HQD_IQ_RPTR"},
    {0x125d, "CP_HQD_DEQUEUE_REQUEST"},
    {0x125e, "CP_HQD_DMA_OFFLOAD"},
    {0x125f, "CP_HQD_SEMA_CMD"},
    {0x1260, "CP_HQD_MSG_TYPE"},
    {0x1261, "CP_HQD_ATOMIC0_PREOP_LO"},
    {0x1262, "CP_HQD_ATOMIC0_PREOP_HI"},
    {0x1263, "CP_HQD_ATOMIC1_PREOP_LO"},
    {0x1264, "CP_HQD_ATOMIC1_PREOP_HI"},
    {0x1265, "CP_HQD_HQ_STATUS0"},
    {0x1266, "CP_HQD_HQ_CONTROL0"},
    {0x1267, "CP_MQD_CONTROL"},
    {0x1268, "CP_HQD_HQ_STATUS1"},
    {0x1269, "CP_HQD_HQ_CONTROL1"},
    {0x126a, "CP_HQD_EOP_BASE_ADDR"},
    {0x126b, "CP_HQD_EOP_BASE_ADDR_HI"},
    {0x126c, "CP_HQD_EOP_CONTROL"},
    {0x126d, "CP_HQD_EOP_RPTR"},
    {0x126e, "CP_HQD_EOP_WPTR"},
    {0x126f, "CP_HQD_EOP_EVENTS"},
    {0x1270, "CP_HQD_CTX_SAVE_BASE_ADDR_LO"},
    {0x1271, "CP_HQD_CTX_SAVE_BASE_ADDR_HI"},
    {0x1272, "CP_HQD_CTX_SAVE_CONTROL"},
    {0x1273, "CP_HQD_CNTL_STACK_OFFSET"},
    {0x1274, "CP_HQD_CNTL_STACK_SIZE"},
    {0x1275, "CP_HQD_WG_STATE_OFFSET"},
    {0x1276, "CP_HQD_CTX_SAVE_SIZE"},
    {0x1277, "CP_HQD_GDS_RESOURCE_STATE"},
    {0x1278, "CP_HQD_ERROR"},
    {0x1279, "CP_HQD_EOP_WPTR_MEM"},
    {0x127a, "CP_HQD_AQL_CONTROL"},
    {0x127b, "CP_HQD_PQ_WPTR_LO"},
    {0x127c, "CP_HQD_PQ_WPTR_HI"},
};

Register hqdRegister(const HqdRegister &entry) {
  return Register{Block::kGc, 0, entry.offset, entry.name};
}

uint32_t log2(size_t value) { return static_cast<uint32_t>(std::countr_zero(value)); }
} // namespace

void ComputeQueue::select() const {
  mmio_.write(kGcGrbmGfxCntl, (queue_ << 8) | (me_ << 2) | pipe_);
}

void ComputeQueue::deselect() const { mmio_.write(kGcGrbmGfxCntl, 0); }

void ComputeQueue::start() {
  if (!booted_) {
    select();
    for (const auto &entry : kHqdRegisterNames) {
      boot_[entry.offset - kHqdFirst] = mmio_.read(hqdRegister(entry));
    }
    deselect();
    booted_ = true;
  }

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

void ComputeQueue::stop() {
  select();
  if (mmio_.read(kGcCpHqdActive) & 1) {
    mmio_.write(kGcCpHqdDequeueRequest, 1);
    auto deadline = std::chrono::steady_clock::now() + kDequeueTimeout;
    while ((mmio_.read(kGcCpHqdActive) & 1) && (std::chrono::steady_clock::now() < deadline)) {
    }
    if (mmio_.read(kGcCpHqdActive) & 1) {
      mmio_.write(kGcCpHqdActive, 0);
    }
    mmio_.write(kGcCpHqdDequeueRequest, 0);
  }
  deselect();
  forget();
}

void ComputeQueue::forget() {
  if (!booted_) {
    return;
  }
  select();
  for (const auto &entry : kHqdRegisterNames) {
    if ((entry.offset != kGcCpHqdActive.offset) &&
        (entry.offset != kGcCpHqdDequeueRequest.offset)) {
      mmio_.write(hqdRegister(entry), boot_[entry.offset - kHqdFirst]);
    }
  }
  deselect();
}

void ComputeQueue::changedSinceBoot(
    const std::function<void(const char *name, uint32_t now, uint32_t boot)> &report) const {
  if (!booted_) {
    return;
  }
  select();
  std::array<uint32_t, kHqdRegisters> now{};
  for (const auto &entry : kHqdRegisterNames) {
    now[entry.offset - kHqdFirst] = mmio_.read(hqdRegister(entry));
  }
  deselect();
  for (const auto &entry : kHqdRegisterNames) {
    auto index = entry.offset - kHqdFirst;
    if (now[index] != boot_[index]) {
      report(entry.name, now[index], boot_[index]);
    }
  }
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

bool ComputeQueue::active() const {
  select();
  auto active = (mmio_.read(kGcCpHqdActive) & 1) != 0;
  deselect();
  return active;
}

ComputeQueue::State ComputeQueue::state() const {
  State found;
  select();
  found.active = mmio_.read(kGcCpHqdActive);
  found.rptr = mmio_.read(kGcCpHqdPqRptr);
  found.wptr = mmio_.read(kGcCpHqdPqWptrLo);
  found.doorbellControl = mmio_.read(kGcCpHqdPqDoorbellControl);
  found.pqControl = mmio_.read(kGcCpHqdPqControl);
  found.vmid = mmio_.read(kGcCpHqdVmid);
  found.mqdControl = mmio_.read(kGcCpMqdControl);
  deselect();
  found.pqStatus = mmio_.read(kGcCpPqStatus);
  found.pollControl = mmio_.read(kGcCpPqWptrPollCntl);
  found.writtenBackRptr = read32(memory_.writeback.cpu + kRptrOffset);
  found.fence = read32(memory_.writeback.cpu + kFenceOffset);
  return found;
}

void ComputeQueue::reportMemory(const std::function<void(const char *line)> &report) const {
  // `count` dwords from dword `first` of `base`, which wraps after `size` dwords, eight a line.
  auto dump = [&](const char *what, const volatile uint8_t *base, uint64_t first, size_t count,
                  size_t size) {
    for (size_t at = 0; at < count; at += 8) {
      char line[128];
      auto used = snprintf(line, sizeof(line), "%s %03llx:", what,
                           static_cast<unsigned long long>((first + at) % size));
      for (size_t index = at; (index < count) && (index < at + 8); ++index) {
        used += snprintf(line + used, sizeof(line) - used, " %08x",
                         read32(base + ((first + index) % size) * 4));
      }
      report(line);
    }
  };
  dump("writeback", memory_.writeback.cpu, 0, (kFenceOffset / 4) + 4, memory_.writeback.size / 4);

  select();
  auto eopWptr = mmio_.read(hqdRegister({0x126e, "CP_HQD_EOP_WPTR"})) & 0x1fff;
  deselect();
  constexpr size_t kEopDwords = kEopSize / 4;
  dump("end-of-pipe buffer", memory_.eop.cpu, (eopWptr + kEopDwords - 16) % kEopDwords, 32,
       kEopDwords);

  auto ringDwords = memory_.ring.size / 4;
  for (auto at = (wptr_ >= kRingAlignment) ? wptr_ - kRingAlignment : 0; at < wptr_; ++at) {
    if (read32(memory_.ring.cpu + (at % ringDwords) * 4) == packet3(kOpReleaseMem, 6)) {
      dump("RELEASE_MEM in the ring at", memory_.ring.cpu, at, 8, ringDwords);
    }
  }
}
} // namespace desktop::amdgpu
