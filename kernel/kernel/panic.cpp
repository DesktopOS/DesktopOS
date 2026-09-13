/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel panic
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#define UNW_LOCAL_ONLY
#include <kernel/console.h>
#include <libunwind.h>

namespace desktop::kernel {

volatile bool PanicInProgress;

void panic(const char *message, TrapFrame *frame) {
  InterruptProtection::raise(Irql::kHigh);

  // Before the trap frame and the stack trace below, so that what a screen holds afterwards begins
  // at the panic rather than wherever the console had wrapped to. It draws whether or not a display
  // driver has taken the display: at this point there is no user space left whose display it is.
  consolePanicBegin();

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
      DbgPrintf("%p", reinterpret_cast<void *>(ip));
    }
    DbgPrintf("<end of stack>");
  } else {
    DbgPrintf("Recursive panic!");
  }

  panicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n "
             "all programs have been stopped.\n\n   ");
  panicWrite(message);
  panicWrite("\n\n Desktop Operating System\n");
  panicWrite(" Copyright (C) Andrew Harper");

  haltForever();
}
} // namespace desktop::kernel
