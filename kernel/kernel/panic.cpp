/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel panic
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <cstdio>
#include <iterator>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/power.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <kernel/sampling.h>
#ifdef DBG
#define UNW_LOCAL_ONLY
#include <libunwind.h>
#endif

namespace desktop::kernel {

std::atomic<bool> PanicInProgress{false};

#ifndef DBG
namespace {
// Prints the return addresses on the current thread's kernel stack: from the interrupted code when
// the panic came from a trap in the kernel, and from panic's caller otherwise. Every kernel
// function keeps a frame record (frame_pointer_flags in meson.build), so this needs no unwinder.
// Nothing outside the thread's own kernel stack is read, so a panic on another stack, or before
// there are threads, prints none.
void printReturnAddresses(const TrapFrame *frame) {
  auto *thread = currentThread();
  if (!thread) {
    return;
  }

  auto framePointer = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  auto low = framePointer;
  if (frame) {
    auto where = locateFrame(*frame);
    if (!where.user) {
      framePointer = where.framePointer;
      low = where.stackPointer;
    }
  }

  auto top = reinterpret_cast<uintptr_t>(thread->kernelStackTop());
  if ((low < top - Thread::kernelStackBytes()) || (low >= top)) {
    return;
  }

  uint64_t returns[16];
  auto count = walkKernelFrames(framePointer, low, top, returns, std::size(returns));

  char trace[640];
  size_t used = static_cast<size_t>(snprintf(trace, sizeof(trace), "Return addresses:\n"));
  for (size_t index = 0; index < count; ++index) {
    auto written = snprintf(trace + used, sizeof(trace) - used, "  %p\n",
                            reinterpret_cast<void *>(returns[index]));
    if ((written < 0) || (static_cast<size_t>(written) >= sizeof(trace) - used)) {
      break;
    }
    used += static_cast<size_t>(written);
  }
  panicWrite(trace);
}
} // namespace
#endif

void panic(const char *message, TrapFrame *frame, PanicKind kind, int processor) {
  InterruptProtection::raise(Irql::kHigh);

  if (PanicInProgress.exchange(true, std::memory_order_acq_rel)) {
    haltForever();
  }

  // The reason must be visible even if stopping another CPU or unwinding never returns.
  consolePanicBegin();
  panicWrite("KERNEL PANIC: ");
  panicWrite(message);
  panicWrite("\n\n");

  // In every build: the faulting instruction is what places the panic in the kernel's code.
  if (frame) {
    dumpTrapFrame(frame);
  }

#ifdef DBG
  unw_cursor_t cursor;
  unw_context_t uc;
  unw_word_t ip;

  unw_getcontext(&uc);
  unw_init_local(&cursor, &uc);
  char trace[640];
  size_t used = static_cast<size_t>(snprintf(trace, sizeof(trace), "Stack trace:\n"));
  for (unsigned depth = 0; depth < 16 && unw_step(&cursor) > 0; ++depth) {
    unw_get_reg(&cursor, UNW_REG_IP, &ip);
    auto count =
        snprintf(trace + used, sizeof(trace) - used, "  %p\n", reinterpret_cast<void *>(ip));
    if (count < 0 || static_cast<size_t>(count) >= sizeof(trace) - used) {
      break;
    }
    used += static_cast<size_t>(count);
  }
  snprintf(trace + used, sizeof(trace) - used, "<end of stack, at most 16 frames>\n");
  panicWrite(trace);
#else
  printReturnAddresses(frame);
#endif

  stopOtherProcessors();

  // Only once the others are stopped: what it writes may share registers with what they use.
  machineRecordPanic(kind,
                     (processor < 0) ? currentPcb()->number : static_cast<unsigned>(processor));

  haltForever();
}
} // namespace desktop::kernel
