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
  uint64_t unused;
  uint128_t xmm0;
  uint128_t xmm1;
  uint128_t xmm2;
  uint128_t xmm3;
  uint128_t xmm4;
  uint128_t xmm5;
  uint128_t xmm6;
  uint128_t xmm7;
  uint128_t xmm8;
  uint128_t xmm9;
  uint128_t xmm10;
  uint128_t xmm11;
  uint128_t xmm12;
  uint128_t xmm13;
  uint128_t xmm14;
  uint128_t xmm15;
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

typedef bool (*IsrFunction)(void *context);

Export uint64_t getMonotonicTicks();
Export void installInterruptHandler(int irq, IsrFunction isr, void *context);
Export void panic(const char *message, TrapFrame *frame = nullptr) NoReturn;
Export uint_fast32_t processorCount();
Export void sleep(uint64_t minTime, uint64_t maxTime = 0);
Export void stall(uint64_t microseconds);
} // namespace desktop::kernel
