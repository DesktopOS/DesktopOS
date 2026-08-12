/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
// The interrupt protection level. The kernel's own abstraction, not the architecture's, even
// though the values are the x86 task priority classes the local APIC compares against: every
// portable subsystem names these, and a port supplies its own encoding rather than its own enum.
enum class Irql : uint64_t {
  kNormal = 0,
  kDispatch = 2,
  kSync = 0xc,
  kTimer = 0xd,
  kIpi = 0xe,
  kHigh = 0xf
};

typedef bool (*IsrFunction)(void *context);

uint64_t getMonotonicTicks();
uint64_t getRealtimeClock();
void installInterruptHandler(int irq, IsrFunction isr, void *context);
void panic(const char *message, TrapFrame *frame = nullptr) NoReturn;
uint_fast32_t processorCount();
void sleep(uint64_t minTime, uint64_t maxTime = 0);
void stall(uint64_t microseconds);

// Set by the first processor into panic(), and tested by the fault handlers so that a fault raised
// while the panic is printing does not start a second one.
extern volatile bool PanicInProgress;
} // namespace desktop::kernel
