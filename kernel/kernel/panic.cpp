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
#include <kernel/commandline.h>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/layout.h>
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

namespace {
// Prints the return addresses on the current thread's kernel stack: from the interrupted code when
// the panic came from a trap in the kernel, and from panic's caller otherwise. Every kernel
// function keeps a frame record (frame_pointer_flags in meson.build), so this needs no unwinder.
// Nothing outside the thread's own kernel stack is read, so a panic on another stack, or before
// there are threads, prints none. A stack pointer in the guard page below the stack, which is
// where a stack overflow leaves it, still has its frame records above it, on the stack.
//
// A run of the same address, as recursion leaves, is printed once with its count, so a deep one
// does not hide the callers that started it. Addresses are printed as Kernel.dbg names them
// (kernelLinkAddress).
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
  auto bottom = top - Thread::kernelStackBytes();
  if ((low < bottom) && (low >= bottom - kPageSize)) {
    low = bottom;
  }
  if ((low < bottom) || (low >= top)) {
    return;
  }

  // Static, since a panic can come from a stack with little left, and only the first panic gets
  // here.
  static uint64_t returns[32];
  static uint32_t repeats[32];
  auto count = walkKernelFrames(framePointer, low, top, returns, std::size(returns), repeats);

  char trace[640];
  size_t used = static_cast<size_t>(snprintf(trace, sizeof(trace), "Return addresses:\n"));
  for (size_t index = 0; index < count; ++index) {
    auto address = reinterpret_cast<void *>(kernelLinkAddress(returns[index]));
    auto written = (repeats[index] > 1)
                       ? snprintf(trace + used, sizeof(trace) - used, "  %p (%u times)\n", address,
                                  repeats[index])
                       : snprintf(trace + used, sizeof(trace) - used, "  %p\n", address);
    if ((written < 0) || (static_cast<size_t>(written) >= sizeof(trace) - used)) {
      break;
    }
    used += static_cast<size_t>(written);
  }
  panicWrite(trace);
}
} // namespace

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

  // Code addresses in this report are where the image was linked, which Kernel.dbg names. The slide
  // is what turns those, or any other pointer into the image a register held, into where it ran
  // (kernel/layout.md).
  char slide[48];
  snprintf(slide, sizeof(slide), "Kernel slide: %lx\n", Layout.slide);
  panicWrite(slide);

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
    auto count = snprintf(trace + used, sizeof(trace) - used, "  %p\n",
                          reinterpret_cast<void *>(kernelLinkAddress(ip)));
    if (count < 0 || static_cast<size_t>(count) >= sizeof(trace) - used) {
      break;
    }
    used += static_cast<size_t>(count);
  }
  snprintf(trace + used, sizeof(trace) - used, "<end of stack, at most 16 frames>\n");
  panicWrite(trace);

  // The unwinder starts here, on whatever stack the panic runs on, which for a trap taken on a
  // stack of its own, such as a double fault's, is not the stack the trapped code was using.
  if (frame) {
    printReturnAddresses(frame);
  }
#else
  printReturnAddresses(frame);
#endif

  auto stopped = stopOtherProcessors();

  // Only once the others are stopped: what it writes may share registers with what they use.
  machineRecordPanic(
      kind, (processor < 0) ? currentPcb()->number : static_cast<unsigned>(processor), stopped);

  finishPanic();
}

void finishPanic() {
  if (commandLineNumber("panicrestart", 1)) {
    machinePanicReset();
  }
  haltForever();
}
} // namespace desktop::kernel
