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
#define UNW_LOCAL_ONLY
#include <libunwind.h>

namespace desktop::kernel {

volatile bool PanicInProgress;

void panic(const char *message, TrapFrame *frame) {
  InterruptProtection::raise(Irql::kHigh);
  DbgPrintf("Kernel panic: '%s'", message);

  if (frame) {
    dumpTrapFrame(frame);
  }

  if (!PanicInProgress) {
    PanicInProgress = true;
    stopOtherProcessors();

    unw_cursor_t cursor;
    unw_context_t uc;
    unw_word_t ip;

    unw_getcontext(&uc);
    unw_init_local(&cursor, &uc);
    DbgPrintf("Stack trace:");
    while (unw_step(&cursor) > 0) {
      unw_get_reg(&cursor, UNW_REG_IP, &ip);
      DbgPrintf("%p", ip);
    }
    DbgPrintf("<end of stack>");
  } else {
    DbgPrintf("Recursive panic!");
  }

  console::panicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n "
                      "all programs have been stopped.\n\n   ");
  console::panicWrite(message);
  console::panicWrite("\n\n Desktop Operating System\n");
  console::panicWrite(" Copyright (C) Andrew Harper");

  haltForever();
}
} // namespace desktop::kernel
