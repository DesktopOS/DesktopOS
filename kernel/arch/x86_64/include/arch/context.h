/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saved machine state
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop {
struct ThreadVectorState;
}

namespace desktop::kernel {
// Standard XSAVE layout for XCR0 = 7: x87, SSE, and the upper halves of YMM0-15.
struct FpuState {
  uint16_t controlWord;
  uint16_t statusWord;
  uint8_t tagWord;
  uint8_t reserved0;
  uint16_t opcode;
  uint64_t instructionPointer;
  uint64_t dataPointer;
  uint32_t mxcsr;
  uint32_t mxcsrMask;
  uint128_t st[8];
  uint128_t xmm[16];
  uint8_t reserved1[96];
  uint64_t xstateBv;
  uint64_t xcompBv;
  uint64_t reservedHeader[6];
  uint128_t ymmHigh[16];
};

static_assert(sizeof(FpuState) == 832);
static_assert(offsetof(FpuState, xstateBv) == 512);
static_assert(offsetof(FpuState, ymmHigh) == 576);

// Default round-to-nearest control state, with floating point exceptions masked.
constexpr uint16_t kInitialControlWord = 0x37f;
constexpr uint32_t kInitialMxcsr = 0x1f80;

struct TrapFrame {
  uint64_t rax;
  uint64_t rcx;
  uint64_t rdx;
  uint64_t rsi;
  uint64_t rdi;
  uint64_t r8;
  uint64_t r9;
  uint64_t r10;
  uint64_t r11;

  // The callee-saved registers. Compiled handlers preserve them, so an entry would not otherwise
  // need them, but they are part of the interrupted thread's state: a thread switch happens with
  // the frame on the outgoing stack, and the thread state calls in kernel/syscall/exception.cpp
  // read and write a stopped thread's registers here.
  uint64_t rbx;
  uint64_t rbp;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;

  // Entry paths align the frame base to 64 bytes for XSAVE.
  uint64_t unused;

  FpuState fpu;
  union {
    uint64_t errorCode;
    uint64_t previousIrql;
  };
  uint64_t rip;
  uint64_t cs;
  uint64_t rflags;
  uint64_t rsp;
  uint64_t ss;
} Packed(8);

static_assert(offsetof(TrapFrame, fpu) % 64 == 0);
static_assert(sizeof(TrapFrame) % 16 == 0);

// Converts between an XSAVE image and what the state calls transfer, for a thread's frame and for a
// guest processor. Writing returns false, changing nothing, for a state XRSTOR would fault on.
void readVectorState(const FpuState &fpu, ThreadVectorState &state);
bool writeVectorState(FpuState &fpu, const ThreadVectorState &state);
} // namespace desktop::kernel
