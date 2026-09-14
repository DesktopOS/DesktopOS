/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel panic
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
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
  panicWrite("Desktop has encountered a problem. The kernel cannot continue.\n\n");
  panicWrite(message);
  panicWrite("\n\n");

  stopOtherProcessors();

#ifdef DBG
  if (frame) {
    dumpTrapFrame(frame);
  }

  unw_cursor_t cursor;
  unw_context_t uc;
  unw_word_t ip;

  unw_getcontext(&uc);
  unw_init_local(&cursor, &uc);
  DbgPrintf("Stack trace:");
  for (unsigned depth = 0; depth < 16 && unw_step(&cursor) > 0; ++depth) {
    unw_get_reg(&cursor, UNW_REG_IP, &ip);
    DbgPrintf("%p", reinterpret_cast<void *>(ip));
  }
  DbgPrintf("<end of stack, at most 16 frames>");
#endif

  haltForever();
}
} // namespace desktop::kernel
