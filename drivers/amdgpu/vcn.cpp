/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU video engine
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
#include "vcn.h"

#include <bit>
#include <chrono>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// amdgpu_vcn.h's commands to the VCPU, which the decode ring writes to UVD_GPCOM_VCPU_CMD shifted
// left by one, with their arguments in DATA0 and DATA1.
constexpr uint32_t kDecodeFence = 0x0;
constexpr uint32_t kDecodeTrap = 0x1;
constexpr uint32_t kDecodeWriteRegister = 0x4;
constexpr uint32_t kDecodeRegisterWait = 0x6;
constexpr uint32_t kDecodePacketStart = 0xa;
constexpr uint32_t kDecodePacketEnd = 0xb;

// And the encode rings' commands, which are dwords of their own.
constexpr uint32_t kEncodeNop = 0x0;
constexpr uint32_t kEncodeEnd = 0x1;
constexpr uint32_t kEncodeIndirect = 0x2;
constexpr uint32_t kEncodeFence = 0x3;
constexpr uint32_t kEncodeTrap = 0x4;
constexpr uint32_t kEncodeRegisterWrite = 0xb;
constexpr uint32_t kEncodeRegisterWait = 0xc;

// soc15d.h's PACKET0, a type-0 packet writing one register by its dword index.
constexpr uint32_t packet0(uint32_t index) { return index & 0xffff; }

// The rings' alignment (amdgpu_ring_funcs' align_mask plus one), in dwords: the decode ring pads
// with register-write NOPs of two dwords, the encode rings with one-dword NOPs.
constexpr uint64_t kDecodeAlignment = 16;
constexpr uint64_t kEncodeAlignment = 64;

// Where each ring's fence is in the fence page.
constexpr size_t kDecodeFenceOffset = 0x00;
constexpr size_t kEncodeFenceOffset = 0x10;
constexpr size_t kEncodeFenceStride = 0x10;

// What the decode ring writes to UVD_SCRATCH9, over what the driver wrote first.
constexpr uint32_t kTestSeed = 0xcafedead;
constexpr uint32_t kTestValue = 0xdeadbeef;

// amdgpu's usual register wait (adev->usec_timeout), and the VCPU's boot: up to ten tries of
// 100 polls 10 ms apart, with a VCPU reset between tries.
constexpr auto kTimeout = std::chrono::milliseconds(100);
constexpr unsigned kBootTries = 10;
constexpr unsigned kBootPolls = 100;
constexpr useconds_t kBootPollMicroseconds = 10000;

// vcn_1_0_disable_static_power_gating and _enable_: UVD_PGFSM_CONFIG's eleven power domains, each
// two bits. With VCN power gating supported, the M and U domains are powered on (1) and the rest
// left to the hardware (2) to start; all go to 2 to stop. UVD_PGFSM_STATUS reads the same once the
// tiles have followed: the M and U domains then read 0, on.
constexpr uint32_t kPgfsmStart = 0x002aaaa5;
constexpr uint32_t kPgfsmStatusStarted = 0x002aaaa0;
constexpr uint32_t kPgfsmStartMask = 0x00ffffff;
constexpr uint32_t kPgfsmStop = 0x002aaaaa;

// The clock gating fields vcn_v1_0_disable_clock_gating and _enable_ change, on a chip with VCN
// medium-grain clock gating (AMD_CG_SUPPORT_VCN_MGCG, which Picasso has): dynamic clock mode, the
// gate delay timer and the clock-off delay in UVD_CGC_CTRL and JPEG_CGC_CTRL, ORed in; every
// block's gate in UVD_CGC_GATE; every block's mode in UVD_CGC_CTRL; every SUVD block's gate and
// mode in UVD_SUVD_CGC_GATE and UVD_SUVD_CGC_CTRL.
constexpr uint32_t kCgcDynamicClock = 1u << 0;
constexpr uint32_t kCgcGateDelay = 1u << 2;
constexpr uint32_t kCgcOffDelay = 4u << 6;
constexpr uint32_t kCgcCtrl = kCgcDynamicClock | kCgcGateDelay | kCgcOffDelay;
constexpr uint32_t kUvdCgcGateAll = 0x000fffff;
constexpr uint32_t kUvdCgcModesAll = 0x7ffff800;
constexpr uint32_t kSuvdCgcGateAll = 0x01feffff;
constexpr uint32_t kSuvdCgcModesAll = 0x000003ff;

// vcn_v1_0_start_spg_mode's memory path cache settings: replacement mode 2, and the four
// read and write multiplexers in order.
constexpr uint32_t kMpcReplacementMode = 2;
constexpr uint32_t kMpcMuxA0 = (1u << 6) | (2u << 12) | (3u << 18) | (4u << 24);
constexpr uint32_t kMpcMuxB0 = kMpcMuxA0;
constexpr uint32_t kMpcMux = (0u << 0) | (1u << 3) | (2u << 6);

// The registers an indirect buffer may write: vcn_v1_0_start_spg_mode's mask and checks.
constexpr uint32_t kRegisterMask = 0x10;
constexpr uint32_t kIbRegisterCheck = 0x3;
} // namespace

Vcn::Vcn(const Mmio &mmio, const Memory &memory, uint32_t gbAddrConfig)
    : mmio_(mmio), memory_(memory), gbAddrConfig_(gbAddrConfig),
      decode_(mmio, memory.decodeRing,
              {memory.fences.cpu + kDecodeFenceOffset, memory.fences.gpu + kDecodeFenceOffset,
               memory.fences.physical + kDecodeFenceOffset, 4}),
      encode_{EncodeRing(mmio, memory.encodeRings[0],
                         {memory.fences.cpu + kEncodeFenceOffset,
                          memory.fences.gpu + kEncodeFenceOffset,
                          memory.fences.physical + kEncodeFenceOffset, 4},
                         0),
              EncodeRing(mmio, memory.encodeRings[1],
                         {memory.fences.cpu + kEncodeFenceOffset + kEncodeFenceStride,
                          memory.fences.gpu + kEncodeFenceOffset + kEncodeFenceStride,
                          memory.fences.physical + kEncodeFenceOffset + kEncodeFenceStride, 4},
                         1)} {
  memset(const_cast<uint8_t *>(memory.fences.cpu), 0, memory.fences.size);
  for (const auto *ring :
       {&memory.decodeRing, &memory.encodeRings[0], &memory.encodeRings[1], &memory.jpegRing}) {
    memset(const_cast<uint8_t *>(ring->cpu), 0, ring->size);
  }
  publish();
}

bool Vcn::waitFor(const Register &reg, uint32_t value, uint32_t mask) const {
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  do {
    if ((mmio_.read(reg) & mask) == value) {
      return true;
    }
    usleep(1);
  } while (std::chrono::steady_clock::now() < deadline);
  return (mmio_.read(reg) & mask) == value;
}

void Vcn::disableClockGating() {
  mmio_.write(kJpegCgcCtrl, mmio_.read(kJpegCgcCtrl) | kCgcCtrl);
  mmio_.modify(kJpegCgcGate, kJpegCgcGateBoth, 0);
  mmio_.write(kUvdCgcCtrl, mmio_.read(kUvdCgcCtrl) | kCgcCtrl);
  mmio_.modify(kUvdCgcGate, kUvdCgcGateAll, 0);
  mmio_.modify(kUvdCgcCtrl, kUvdCgcModesAll, 0);
  mmio_.modify(kUvdSuvdCgcGate, 0, kSuvdCgcGateAll);
  mmio_.modify(kUvdSuvdCgcCtrl, kSuvdCgcModesAll, 0);
}

void Vcn::enableClockGating() {
  mmio_.write(kJpegCgcCtrl, mmio_.read(kJpegCgcCtrl) | kCgcCtrl);
  mmio_.modify(kJpegCgcGate, 0, kJpegCgcGateBoth);
  mmio_.write(kUvdCgcCtrl, mmio_.read(kUvdCgcCtrl) | kCgcCtrl);
  mmio_.modify(kUvdCgcCtrl, 0, kUvdCgcModesAll);
  mmio_.modify(kUvdSuvdCgcCtrl, 0, kSuvdCgcModesAll);
}

bool Vcn::start() {
  // vcn_1_0_disable_static_power_gating.
  mmio_.write(kUvdPgfsmConfig, kPgfsmStart);
  (void)waitFor(kUvdPgfsmStatus, kPgfsmStatusStarted, kPgfsmStartMask);
  mmio_.modify(kUvdPowerStatus, kUvdPowerStatusMask | kUvdPowerStatusPgEnable,
               kUvdPgfsmConfigPowerOn | kUvdPowerStatusPgEnable);

  mmio_.modify(kUvdStatus, 0, kUvdStatusBusy);
  disableClockGating();
  mmio_.modify(kUvdMasterInterruptEnable, kUvdMasterInterruptVcpu, 0);

  // The memory interface, byte swapping off, and the memory path's cache.
  mmio_.modify(kUvdLmiCtrl, 0,
               kUvdLmiWriteCleanTimerEnable | kUvdLmiMaskMcUrgent | kUvdLmiDataCoherency |
                   kUvdLmiVcpuDataCoherency);
  mmio_.write(kUvdLmiSwapCntl, 0);
  mmio_.modify(kUvdMpcCntl, kUvdMpcReplacementModeMask,
               kMpcReplacementMode << kUvdMpcReplacementModeShift);
  mmio_.write(kUvdMpcSetMuxA0, kMpcMuxA0);
  mmio_.write(kUvdMpcSetMuxB0, kMpcMuxB0);
  mmio_.write(kUvdMpcSetMux, kMpcMux);

  // vcn_v1_0_mc_resume_spg_mode with PSP loading: window 0 over the firmware where the PSP put it,
  // window 1 the stack and window 2 the context, each from its start, and the tiling configuration
  // for every unit that reads or writes surfaces.
  mmio_.write(kUvdVcpuCacheBarLow, static_cast<uint32_t>(memory_.firmware));
  mmio_.write(kUvdVcpuCacheBarHigh, static_cast<uint32_t>(memory_.firmware >> 32));
  mmio_.write(kUvdVcpuCacheOffset0, 0);
  mmio_.write(kUvdVcpuCacheSize0, memory_.firmwareSize);
  mmio_.write(kUvdVcpuCache1BarLow, static_cast<uint32_t>(memory_.stack.gpu));
  mmio_.write(kUvdVcpuCache1BarHigh, static_cast<uint32_t>(memory_.stack.gpu >> 32));
  mmio_.write(kUvdVcpuCacheOffset1, 0);
  mmio_.write(kUvdVcpuCacheSize1, static_cast<uint32_t>(memory_.stack.size));
  mmio_.write(kUvdVcpuCache2BarLow, static_cast<uint32_t>(memory_.context.gpu));
  mmio_.write(kUvdVcpuCache2BarHigh, static_cast<uint32_t>(memory_.context.gpu >> 32));
  mmio_.write(kUvdVcpuCacheOffset2, 0);
  mmio_.write(kUvdVcpuCacheSize2, static_cast<uint32_t>(memory_.context.size));
  for (const auto *reg :
       {&kUvdUdecAddrConfig, &kUvdUdecDbAddrConfig, &kUvdUdecDbwAddrConfig,
        &kUvdUdecDbwUvAddrConfig, &kUvdMifCurrAddrConfig, &kUvdMifCurrUvAddrConfig,
        &kUvdMifRecon1AddrConfig, &kUvdMifRecon1UvAddrConfig, &kUvdMifRefAddrConfig,
        &kUvdMifRefUvAddrConfig, &kUvdJpegAddrConfig, &kUvdJpegUvAddrConfig}) {
    mmio_.write(*reg, gbAddrConfig_);
  }

  mmio_.write(kUvdRegMask, kRegisterMask);
  mmio_.modify(kUvdRbcIbRegCheck, 0, kIbRegisterCheck);

  // The VCPU's clock on, the VCPU out of reset, the memory interface unstalled and out of reset.
  mmio_.write(kUvdVcpuCntl, kUvdVcpuClockEnable);
  mmio_.modify(kUvdSoftReset, kUvdSoftResetVcpu, 0);
  mmio_.modify(kUvdLmiCtrl2, kUvdLmiStallArbUmc, 0);
  mmio_.modify(kUvdSoftReset, kUvdSoftResetLmi | kUvdSoftResetLmiUmc, 0);

  bool idle = false;
  for (unsigned attempt = 0; attempt < kBootTries; ++attempt) {
    for (unsigned poll = 0; poll < kBootPolls; ++poll) {
      if (mmio_.read(kUvdStatus) & kUvdStatusIdle) {
        idle = true;
        break;
      }
      usleep(kBootPollMicroseconds);
    }
    if (idle) {
      break;
    }
    mmio_.modify(kUvdSoftReset, kUvdSoftResetVcpu, kUvdSoftResetVcpu);
    usleep(kBootPollMicroseconds);
    mmio_.modify(kUvdSoftReset, kUvdSoftResetVcpu, 0);
    usleep(kBootPollMicroseconds);
  }
  if (!idle) {
    return false;
  }

  mmio_.modify(kUvdMasterInterruptEnable, kUvdMasterInterruptVcpu, kUvdMasterInterruptVcpu);
  mmio_.modify(kUvdSystemInterruptEnable, kUvdSystemInterruptJrbc, kUvdSystemInterruptJrbc);
  mmio_.modify(kUvdStatus, kUvdStatusBusy, 0);

  // The decode ring: idle while it is set up, no read pointer writeback, its pointers at zero.
  // amdgpu also names a writeback address, which RB_NO_UPDATE leaves unused.
  auto bufferSize = static_cast<uint32_t>(std::countr_zero(memory_.decodeRing.size));
  mmio_.write(kUvdRbcRbCntl, (bufferSize << kUvdRbcBufferSizeShift) |
                                 (1u << kUvdRbcBlockSizeShift) | kUvdRbcNoFetch | kUvdRbcNoUpdate |
                                 kUvdRbcRptrWriteEnable);
  mmio_.write(kUvdRbcRbWptrCntl, 0);
  mmio_.write(kUvdRbcRbRptrAddr, static_cast<uint32_t>(memory_.decodeRing.gpu >> 32) >> 2);
  mmio_.write(kUvdRbcRbBarLow, static_cast<uint32_t>(memory_.decodeRing.gpu));
  mmio_.write(kUvdRbcRbBarHigh, static_cast<uint32_t>(memory_.decodeRing.gpu >> 32));
  mmio_.write(kUvdRbcRbRptr, 0);
  mmio_.write(kUvdScratch2, 0);
  decode_.restart();
  mmio_.write(kUvdRbcRbWptr, decode_.position());
  mmio_.modify(kUvdRbcRbCntl, kUvdRbcNoFetch, 0);

  // The encode rings, from their first dword.
  for (unsigned index = 0; index < kEncodeRings; ++index) {
    auto &ring = encode_[index];
    ring.restart();
    auto first = index == 0;
    mmio_.write(first ? kUvdRbRptr : kUvdRbRptr2, ring.position());
    mmio_.write(first ? kUvdRbWptr : kUvdRbWptr2, ring.position());
    mmio_.write(first ? kUvdRbBaseLo : kUvdRbBaseLo2, static_cast<uint32_t>(ring.ring_.gpu));
    mmio_.write(first ? kUvdRbBaseHi : kUvdRbBaseHi2, static_cast<uint32_t>(ring.ring_.gpu >> 32));
    mmio_.write(first ? kUvdRbSize : kUvdRbSize2, static_cast<uint32_t>(ring.ring_.size / 4));
  }

  // jpeg_v1_0_start in mode 0: the JPEG ring set up over its page and left empty.
  mmio_.write(kUvdJrbcRbVmid, 0);
  mmio_.write(kUvdJrbcRbCntl, kUvdJrbcNoFetch | kUvdJrbcRptrWriteEnable);
  mmio_.write(kUvdJrbcRbBarLow, static_cast<uint32_t>(memory_.jpegRing.gpu));
  mmio_.write(kUvdJrbcRbBarHigh, static_cast<uint32_t>(memory_.jpegRing.gpu >> 32));
  mmio_.write(kUvdJrbcRbRptr, 0);
  mmio_.write(kUvdJrbcRbWptr, 0);
  mmio_.write(kUvdJrbcRbCntl, kUvdJrbcRptrWriteEnable);

  // vcn_v1_0_start_spg_mode's read back, so every write has landed.
  (void)mmio_.read(kUvdStatus);
  running_ = true;
  return true;
}

bool Vcn::stop() {
  running_ = false;
  bool waited = waitFor(kUvdStatus, kUvdStatusIdle, 0x7);
  auto clean = kUvdLmiVcpuWriteClean | kUvdLmiReadClean | kUvdLmiWriteClean | kUvdLmiWriteCleanRaw;
  waited = waitFor(kUvdLmiStatus, clean, clean) && waited;

  // The memory interface's channel to memory stalled once its traffic has drained.
  mmio_.modify(kUvdLmiCtrl2, kUvdLmiStallArbUmc, kUvdLmiStallArbUmc);
  auto umcClean = kUvdLmiUmcReadCleanRaw | kUvdLmiUmcWriteCleanRaw;
  waited = waitFor(kUvdLmiStatus, umcClean, umcClean) && waited;

  // The VCPU's clock off, then the memory interface and the VCPU in reset.
  mmio_.modify(kUvdVcpuCntl, kUvdVcpuClockEnable, 0);
  mmio_.modify(kUvdSoftReset, kUvdSoftResetLmiUmc, kUvdSoftResetLmiUmc);
  mmio_.modify(kUvdSoftReset, kUvdSoftResetLmi, kUvdSoftResetLmi);
  mmio_.modify(kUvdSoftReset, kUvdSoftResetVcpu, kUvdSoftResetVcpu);
  mmio_.write(kUvdStatus, 0);

  enableClockGating();

  // vcn_1_0_enable_static_power_gating: the indicator that the tiles are going off, then every
  // domain handed to the hardware, which powers them down.
  mmio_.modify(kUvdPowerStatus, kUvdPowerStatusMask, kUvdPowerStatusTilesOff);
  mmio_.write(kUvdPgfsmConfig, kPgfsmStop);
  waited = waitFor(kUvdPgfsmStatus, kPgfsmStop, 0xffffffff) && waited;

  (void)mmio_.read(kUvdStatus);
  return waited;
}

bool Vcn::testDecodeRing() {
  mmio_.write(kUvdScratch9, kTestSeed);
  decode_.writeRegister(kUvdScratch9, kTestValue);
  decode_.commit();
  return waitFor(kUvdScratch9, kTestValue, 0xffffffff);
}

bool Vcn::testEncodeRing(unsigned index) {
  auto &ring = encode_[index];
  auto before = ring.readPointer();
  ring.emit(kEncodeEnd);
  ring.commit();
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  do {
    if (ring.readPointer() != before) {
      return true;
    }
    usleep(1);
  } while (std::chrono::steady_clock::now() < deadline);
  return ring.readPointer() != before;
}

std::array<uint32_t, 14> Vcn::decodeCreateMessage(uint32_t session) {
  return {0x28, 0x38, 0x1, 0x0, session, 0x0, 0x1, 0x28, 0x10, 0x0, 0x7, 0x0, 0x780, 0x440};
}

std::array<uint32_t, 6> Vcn::decodeDestroyMessage(uint32_t session) {
  return {0x28, 0x18, 0x0, 0x2, session, 0x0};
}

std::array<uint32_t, 16> Vcn::decodeIndirect(uint64_t message) const {
  // The message's address, command 0 (a message), then NOPs to 16 dwords.
  std::array<uint32_t, 16> dwords = {
      packet0(mmio_.index(kUvdGpcomVcpuData0)), static_cast<uint32_t>(message),
      packet0(mmio_.index(kUvdGpcomVcpuData1)), static_cast<uint32_t>(message >> 32),
      packet0(mmio_.index(kUvdGpcomVcpuCmd)),   0,
  };
  for (size_t i = 6; i < dwords.size(); i += 2) {
    dwords[i] = packet0(mmio_.index(kUvdNoOp));
  }
  return dwords;
}

std::array<uint32_t, 13> Vcn::encodeIndirect(uint32_t session, uint64_t buffer,
                                             uint32_t operation) {
  // Session information naming the buffer, task information, then the operation.
  return {0x18,
          0x1,
          session,
          static_cast<uint32_t>(buffer >> 32),
          static_cast<uint32_t>(buffer),
          0x0,
          0x14,
          0x2,
          0x1c,
          0x0,
          0x0,
          0x8,
          operation};
}

uint32_t Vcn::Ring::completed() const { return read32(fence_.cpu); }

uint32_t Vcn::Ring::at(uint64_t position) const {
  return read32(ring_.cpu + (position % (ring_.size / 4)) * 4);
}

void Vcn::Ring::emit(uint32_t dword) {
  write32(ring_.cpu + size_t{position()} * 4, dword);
  ++wptr_;
}

void Vcn::Ring::pad(uint64_t alignment, uint32_t nop, unsigned dwordsPerNop) {
  while ((wptr_ - origin_) % alignment) {
    emit(nop);
    for (unsigned extra = 1; extra < dwordsPerNop; ++extra) {
      emit(0);
    }
  }
  publish();
}

void Vcn::DecodeRing::writeRegister(const Register &reg, uint32_t value) {
  emit(packet0(mmio_.index(reg)));
  emit(value);
}

void Vcn::DecodeRing::vcpuWrite(uint32_t index, uint32_t value) {
  // vcn_v1_0_dec_ring_emit_wreg: the VCPU takes the register's byte address.
  writeRegister(kUvdGpcomVcpuData0, index << 2);
  writeRegister(kUvdGpcomVcpuData1, value);
  writeRegister(kUvdGpcomVcpuCmd, kDecodeWriteRegister << 1);
}

void Vcn::DecodeRing::vcpuWait(uint32_t index, uint32_t value, uint32_t mask) {
  writeRegister(kUvdGpcomVcpuData0, index << 2);
  writeRegister(kUvdGpcomVcpuData1, value);
  writeRegister(kUvdGpScratch8, mask);
  writeRegister(kUvdGpcomVcpuCmd, kDecodeRegisterWait << 1);
}

void Vcn::DecodeRing::commit() {
  // vcn_v1_0_dec_ring_insert_nop: pairs of a write to UVD_NO_OP and its value.
  pad(kDecodeAlignment, packet0(mmio_.index(kUvdNoOp)), 2);
  mmio_.write(kUvdRbcRbWptr, position());
}

uint64_t Vcn::DecodeRing::submissionDwords(size_t buffers) const {
  // The start (4), a VM flush through the VCPU (three writes of 6 and two waits of 8), each
  // buffer (8), the fence and trap (14) and the end (2), padded to the ring's alignment.
  constexpr uint64_t kFrame = 4 + 3 * 6 + 2 * 8 + 14 + 2;
  auto dwords = kFrame + 8 * uint64_t{buffers};
  return (dwords + kDecodeAlignment - 1) & ~(kDecodeAlignment - 1);
}

uint32_t Vcn::DecodeRing::submit(const Submission &submission) {
  // amdgpu_ib_schedule's order: the VM flush, the start, the buffers, the fence, the end.
  if (submission.flush) {
    // gmc_v9_0_emit_flush_gpu_tlb, which on Picasso's MMHUB takes no invalidation semaphore, then
    // vcn_v1_0_dec_ring_emit_vm_flush's wait for the table base to have been written.
    const auto &flush = *submission.flush;
    vcpuWrite(flush.tableBaseLo, static_cast<uint32_t>(flush.tableBase));
    vcpuWrite(flush.tableBaseHi, static_cast<uint32_t>(flush.tableBase >> 32));
    vcpuWrite(flush.request, flush.requestValue);
    vcpuWait(flush.acknowledge, 1u << flush.vmid, 1u << flush.vmid);
    vcpuWait(flush.tableBaseLo, static_cast<uint32_t>(flush.tableBase), 0xffffffff);
  }

  writeRegister(kUvdGpcomVcpuData0, 0);
  writeRegister(kUvdGpcomVcpuCmd, kDecodePacketStart << 1);

  for (const auto &buffer : submission.buffers) {
    writeRegister(kUvdRbcIbVmid, submission.vmid);
    writeRegister(kUvdRbcIbBarLow, static_cast<uint32_t>(buffer.address));
    writeRegister(kUvdRbcIbBarHigh, static_cast<uint32_t>(buffer.address >> 32));
    writeRegister(kUvdRbcIbSize, buffer.dwords);
  }

  // vcn_v1_0_dec_ring_emit_fence: the fence's value in UVD_CONTEXT_ID and its 40-bit address,
  // then a trap, which raises the system message interrupt once the fence is written.
  auto fence = ++fenceValue_;
  writeRegister(kUvdContextId, fence);
  writeRegister(kUvdGpcomVcpuData0, static_cast<uint32_t>(fence_.gpu));
  writeRegister(kUvdGpcomVcpuData1, static_cast<uint32_t>(fence_.gpu >> 32) & 0xff);
  writeRegister(kUvdGpcomVcpuCmd, kDecodeFence << 1);
  writeRegister(kUvdGpcomVcpuData0, 0);
  writeRegister(kUvdGpcomVcpuData1, 0);
  writeRegister(kUvdGpcomVcpuCmd, kDecodeTrap << 1);

  writeRegister(kUvdGpcomVcpuCmd, kDecodePacketEnd << 1);
  commit();
  return fence;
}

uint64_t Vcn::DecodeRing::readPointer() const { return mmio_.read(kUvdRbcRbRptr); }

void Vcn::EncodeRing::commit() {
  pad(kEncodeAlignment, kEncodeNop, 1);
  mmio_.write((index_ == 0) ? kUvdRbWptr : kUvdRbWptr2, position());
}

uint64_t Vcn::EncodeRing::submissionDwords(size_t buffers) const {
  // A VM flush (three writes of 3 and two waits of 4), each buffer (5), the fence and trap (5) and
  // the end (1), padded to the ring's alignment.
  constexpr uint64_t kFrame = 3 * 3 + 2 * 4 + 5 + 1;
  auto dwords = kFrame + 5 * uint64_t{buffers};
  return (dwords + kEncodeAlignment - 1) & ~(kEncodeAlignment - 1);
}

uint32_t Vcn::EncodeRing::submit(const Submission &submission) {
  if (submission.flush) {
    // vcn_v1_0_enc_ring_emit_vm_flush: the encode ring's own register write and wait commands,
    // whose wait takes its mask before its value.
    const auto &flush = *submission.flush;
    auto write = [this](uint32_t index, uint32_t value) {
      emit(kEncodeRegisterWrite);
      emit(index << 2);
      emit(value);
    };
    auto wait = [this](uint32_t index, uint32_t value, uint32_t mask) {
      emit(kEncodeRegisterWait);
      emit(index << 2);
      emit(mask);
      emit(value);
    };
    write(flush.tableBaseLo, static_cast<uint32_t>(flush.tableBase));
    write(flush.tableBaseHi, static_cast<uint32_t>(flush.tableBase >> 32));
    write(flush.request, flush.requestValue);
    wait(flush.acknowledge, 1u << flush.vmid, 1u << flush.vmid);
    wait(flush.tableBaseLo, static_cast<uint32_t>(flush.tableBase), 0xffffffff);
  }

  for (const auto &buffer : submission.buffers) {
    emit(kEncodeIndirect);
    emit(submission.vmid);
    emit(static_cast<uint32_t>(buffer.address));
    emit(static_cast<uint32_t>(buffer.address >> 32));
    emit(buffer.dwords);
  }

  auto fence = ++fenceValue_;
  emit(kEncodeFence);
  emit(static_cast<uint32_t>(fence_.gpu));
  emit(static_cast<uint32_t>(fence_.gpu >> 32));
  emit(fence);
  emit(kEncodeTrap);
  emit(kEncodeEnd);
  commit();
  return fence;
}

uint64_t Vcn::EncodeRing::readPointer() const {
  return mmio_.read((index_ == 0) ? kUvdRbRptr : kUvdRbRptr2);
}
} // namespace desktop::amdgpu
