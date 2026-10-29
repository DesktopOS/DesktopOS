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
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#ifdef DBG
#define UNW_LOCAL_ONLY
#include <libunwind.h>
#endif

namespace desktop::kernel {

std::atomic<bool> PanicInProgress{false};

void panic(const char *message, TrapFrame *frame) {
  InterruptProtection::raise(Irql::kHigh);

  if (PanicInProgress.exchange(true, std::memory_order_acq_rel)) {
    haltForever();
  }

  // The reason must be visible even if stopping another CPU or unwinding never returns.
  consolePanicBegin();
  panicWrite("KERNEL PANIC: ");
  panicWrite(message);
  panicWrite("\n\n");

  // In every build: the faulting instruction is what places the panic in the kernel's code, and a
  // production kernel has no unwinder to say more.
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
#endif

  stopOtherProcessors();

  haltForever();
}
} // namespace desktop::kernel
