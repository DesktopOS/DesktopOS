/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU system DMA engine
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
#include "sdma.h"

#include <bit>
#include <chrono>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// vega10_sdma_pkt_open.h: a packet's header holds its opcode in bits 0-7 and sub-opcode in 8-15.
constexpr uint32_t kOpNop = 0;
constexpr uint32_t kOpWrite = 2;
constexpr uint32_t kOpFence = 5;
constexpr uint32_t kOpTrap = 6;
constexpr uint32_t kOpConstFill = 11;
constexpr uint32_t kSubOpWriteLinear = 0;
// CONST_FILL's fill size, in the header's top two bits: 2 is a dword pattern, as Mesa fills.
constexpr uint32_t kFillDwords = 2u << 30;
constexpr size_t kMaxFill = size_t{1} << 22;

constexpr uint32_t header(uint32_t op, uint32_t subOp = 0) { return op | (subOp << 8); }

// sdma_v4_0.c pads every commit to this many dwords.
constexpr uint64_t kRingAlignment = 256;

// Where in the writeback page the engine writes: its read pointer (64 bits), the ring test's
// value, and fences. The write pointer poll address is set, as amdgpu sets it, though polling is
// off.
constexpr size_t kRptrOffset = 0x00;
constexpr size_t kWptrPollOffset = 0x20;
constexpr size_t kTestOffset = 0x40;
constexpr size_t kFenceOffset = 0x60;
constexpr uint32_t kTestSeed = 0xcafedead;
constexpr uint32_t kTestValue = 0xdeadbeef;

// golden_settings_sdma_4_1, in amdgpu's order.
constexpr Golden kGolden[] = {
    {&kSdmaChickenBits, 0xfe931f07, 0x02831d07},
    {&kSdmaClkCtrl, 0xffffffff, 0x3f000100},
    {&kSdmaIbCntl, 0x800f0111, 0x00000100},
    {&kSdmaRbWptrPollCntl, 0xfffffff7, 0x00403000},
    {&kSdmaPowerCntl, 0xfc3fffff, 0x40000051},
    {&kSdmaRlc0IbCntl, 0x800f0111, 0x00000100},
    {&kSdmaRlc0RbWptrPollCntl, 0xfffffff7, 0x00403000},
    {&kSdmaRlc1IbCntl, 0x800f0111, 0x00000100},
    {&kSdmaRlc1RbWptrPollCntl, 0xfffffff7, 0x00403000},
    {&kSdmaUtcl1Page, 0x000003ff, 0x000003e0},
    {&kSdmaUtcl1Watermark, 0xfc000000, 0x00000000},
};

// golden_settings_sdma_rv1 and golden_settings_sdma_rv2, which follow: the address configuration
// the engine is told, which differs on Raven2.
constexpr uint32_t kGbAddrConfigMask = 0x0018773f;
constexpr uint32_t kGbAddrConfigRaven = 0x00000002;
constexpr uint32_t kGbAddrConfigRaven2 = 0x00003001;

// amdgpu_sdma_phase_quantum's default of 32, in SDMA0_PHASE0_QUANTUM's value field, and the UTCL1
// timeout sdma_v4_0_ctx_switch_enable sets to avoid a page fault interrupt storm.
constexpr uint32_t kPhaseQuantum = 32u << 8;
constexpr uint32_t kUtcl1Timeout = 0x00800080;

constexpr auto kTimeout = std::chrono::milliseconds(100);
} // namespace

void Sdma::start(bool raven2) {
  programGolden(mmio_, kGolden);
  auto addressConfig = raven2 ? kGbAddrConfigRaven2 : kGbAddrConfigRaven;
  mmio_.modify(kSdmaGbAddrConfig, kGbAddrConfigMask, addressConfig);
  mmio_.modify(kSdmaGbAddrConfigRead, kGbAddrConfigMask, addressConfig);

  // sdma_v4_0_enable and sdma_v4_0_ctx_switch_enable.
  mmio_.write(kSdmaF32Cntl, mmio_.read(kSdmaF32Cntl) & ~kSdmaF32Halt);
  mmio_.write(kSdmaPhase0Quantum, kPhaseQuantum);
  mmio_.write(kSdmaPhase1Quantum, kPhaseQuantum);
  mmio_.write(kSdmaPhase2Quantum, kPhaseQuantum);
  mmio_.write(kSdmaCntl, mmio_.read(kSdmaCntl) | kSdmaCntlAutoContextSwitch);
  mmio_.write(kSdmaUtcl1Timeout, kUtcl1Timeout);
  mmio_.write(kSdmaSemWaitFailTimerCntl, 0);

  // sdma_v4_0_gfx_resume, with the doorbell off so the write pointer register moves the ring.
  memset(const_cast<uint8_t *>(ring_.cpu), 0, ring_.size);
  memset(const_cast<uint8_t *>(writeback_.cpu), 0, writeback_.size);
  publish();

  auto ringDwords = ring_.size / 4;
  auto rbCntl = mmio_.read(kSdmaRbCntl);
  rbCntl = (rbCntl & ~kSdmaRbSizeMask) |
           (static_cast<uint32_t>(std::countr_zero(ringDwords)) << kSdmaRbSizeShift);
  mmio_.write(kSdmaRbCntl, rbCntl);

  mmio_.write(kSdmaRbRptr, 0);
  mmio_.write(kSdmaRbRptrHi, 0);
  mmio_.write(kSdmaRbWptr, 0);
  mmio_.write(kSdmaRbWptrHi, 0);

  auto rptrAddress = writeback_.gpu + kRptrOffset;
  mmio_.write(kSdmaRbRptrAddrHi, static_cast<uint32_t>(rptrAddress >> 32));
  mmio_.write(kSdmaRbRptrAddrLo, static_cast<uint32_t>(rptrAddress) & ~3u);
  rbCntl |= kSdmaRptrWriteback;

  mmio_.write(kSdmaRbBase, static_cast<uint32_t>(ring_.gpu >> 8));
  mmio_.write(kSdmaRbBaseHi, static_cast<uint32_t>(ring_.gpu >> 40));
  wptr_ = 0;

  mmio_.write(kSdmaMinorPtrUpdate, 1);
  mmio_.write(kSdmaDoorbell, mmio_.read(kSdmaDoorbell) & ~kSdmaDoorbellEnable);
  mmio_.write(kSdmaRbWptr, 0);
  mmio_.write(kSdmaRbWptrHi, 0);
  mmio_.write(kSdmaMinorPtrUpdate, 0);

  auto pollAddress = writeback_.gpu + kWptrPollOffset;
  mmio_.write(kSdmaRbWptrPollAddrLo, static_cast<uint32_t>(pollAddress));
  mmio_.write(kSdmaRbWptrPollAddrHi, static_cast<uint32_t>(pollAddress >> 32));
  mmio_.write(kSdmaRbWptrPollCntl, mmio_.read(kSdmaRbWptrPollCntl) & ~kSdmaWptrPollEnable);

  mmio_.write(kSdmaRbCntl, rbCntl | kSdmaRbEnable);
  mmio_.write(kSdmaIbCntl, mmio_.read(kSdmaIbCntl) | kSdmaIbEnable);

  // Back in sdma_v4_0_start: the engine's UTCL1 on, and the engine unhalted again.
  mmio_.write(kSdmaCntl, mmio_.read(kSdmaCntl) | kSdmaCntlUtcL1Enable);
  mmio_.write(kSdmaF32Cntl, mmio_.read(kSdmaF32Cntl) & ~kSdmaF32Halt);
}

void Sdma::emit(uint32_t dword) {
  auto index = wptr_ % (ring_.size / 4);
  write32(ring_.cpu + index * 4, dword);
  ++wptr_;
}

void Sdma::commit() {
  while (wptr_ % kRingAlignment) {
    emit(header(kOpNop));
  }
  publish();

  // sdma_v4_0_ring_set_wptr without a doorbell: the pointer in bytes.
  auto bytes = wptr_ * 4;
  mmio_.write(kSdmaRbWptr, static_cast<uint32_t>(bytes));
  mmio_.write(kSdmaRbWptrHi, static_cast<uint32_t>(bytes >> 32));
}

bool Sdma::await(size_t offset, uint32_t value) const {
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  do {
    if (read32(writeback_.cpu + offset) == value) {
      return true;
    }
    usleep(1);
  } while (std::chrono::steady_clock::now() < deadline);
  return read32(writeback_.cpu + offset) == value;
}

bool Sdma::testRing() {
  auto address = writeback_.gpu + kTestOffset;
  write32(writeback_.cpu + kTestOffset, kTestSeed);

  emit(header(kOpWrite, kSubOpWriteLinear));
  emit(static_cast<uint32_t>(address));
  emit(static_cast<uint32_t>(address >> 32));
  // The count is one less than the number of dwords written.
  emit(0);
  emit(kTestValue);
  commit();

  return await(kTestOffset, kTestValue);
}

bool Sdma::fill(const CarveOutRange &target, uint32_t pattern) {
  if (!target.size || (target.size % 4) || (target.size > kMaxFill)) {
    return false;
  }

  emit(header(kOpConstFill) | kFillDwords);
  emit(static_cast<uint32_t>(target.gpu));
  emit(static_cast<uint32_t>(target.gpu >> 32));
  emit(pattern);
  emit(static_cast<uint32_t>(target.size - 1));

  // sdma_v4_0_ring_emit_fence's 32-bit form, less the trap, since nothing takes interrupts yet.
  auto fence = writeback_.gpu + kFenceOffset;
  emit(header(kOpFence));
  emit(static_cast<uint32_t>(fence));
  emit(static_cast<uint32_t>(fence >> 32));
  emit(++fenceValue_);
  commit();

  return await(kFenceOffset, fenceValue_);
}

void Sdma::enableTrap() { mmio_.write(kSdmaCntl, mmio_.read(kSdmaCntl) | kSdmaCntlTrapEnable); }

bool Sdma::stop() {
  // sdma_v4_0_wait_for_idle's test.
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (!(mmio_.read(kSdmaStatus) & kSdmaStatusIdle)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    usleep(1);
  }

  // sdma_v4_0_ctx_switch_enable(false), then sdma_v4_0_enable(false), which stops the ring first.
  mmio_.modify(kSdmaCntl, kSdmaCntlAutoContextSwitch, 0);
  mmio_.modify(kSdmaRbCntl, kSdmaRbEnable, 0);
  mmio_.modify(kSdmaIbCntl, kSdmaIbEnable, 0);
  mmio_.modify(kSdmaF32Cntl, 0, kSdmaF32Halt);
  return true;
}

uint32_t Sdma::signal() {
  auto fence = writeback_.gpu + kFenceOffset;
  emit(header(kOpFence));
  emit(static_cast<uint32_t>(fence));
  emit(static_cast<uint32_t>(fence >> 32));
  emit(++fenceValue_);
  // The trap's context, which the IH entry carries back; amdgpu always uses zero.
  emit(header(kOpTrap));
  emit(0);
  commit();
  return fenceValue_;
}

bool Sdma::signalled(uint32_t value) const {
  return read32(writeback_.cpu + kFenceOffset) == value;
}

uint64_t Sdma::readPointer() const {
  return (uint64_t{mmio_.read(kSdmaRbRptrHi)} << 32) | mmio_.read(kSdmaRbRptr);
}

uint64_t Sdma::writtenBackReadPointer() const {
  return (uint64_t{read32(writeback_.cpu + kRptrOffset + 4)} << 32) |
         read32(writeback_.cpu + kRptrOffset);
}
} // namespace desktop::amdgpu
