/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support (base layer)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
enum class Irql : uint64_t {
  kNormal = 0,
  kDispatch = 2,
  kSync = 0xc,
  kTimer = 0xd,
  kIpi = 0xe,
  kHigh = 0xf
};

struct NvContext {
  uint64_t rbx;
  uint64_t rbp;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
};

// The floating point state, in the layout fxsave64 writes and fxrstor64 reads. Only the fields the
// kernel has to set for itself are named; the rest exist to place them.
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
};

static_assert(sizeof(FpuState) == 512);

// The x87 control word and MXCSR values the processor powers up with: round to nearest, and every
// x87 and SIMD exception masked. A thread's saved state has to start at these rather than at the
// zeroes the frame is otherwise cleared to, because fxrstor64 loads both registers wholesale and
// zero means round to zero with nothing masked.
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

  // Pads fpu up to the alignment fxsave64 requires of it.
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

// fxsave64 and fxrstor64 fault on a misaligned image. The trap entry macro aligns rsp to 16 before
// anything is stored through it, so this offset is the whole of what the frame layout has to
// guarantee.
static_assert(offsetof(TrapFrame, fpu) % 16 == 0);

typedef bool (*IsrFunction)(void *context);

uint64_t getMonotonicTicks();
void installInterruptHandler(int irq, IsrFunction isr, void *context);
void panic(const char *message, TrapFrame *frame = nullptr) NoReturn;
uint_fast32_t processorCount();
void sleep(uint64_t minTime, uint64_t maxTime = 0);
void stall(uint64_t microseconds);

// The x86 I/O address space, from arch/x86_64/port.S.
uint8_t readPort8(uint16_t port);
uint16_t readPort16(uint16_t port);
uint32_t readPort32(uint16_t port);
void writePort8(uint16_t port, uint8_t val);
void writePort16(uint16_t port, uint16_t val);
void writePort32(uint16_t port, uint32_t val);
} // namespace desktop::kernel
