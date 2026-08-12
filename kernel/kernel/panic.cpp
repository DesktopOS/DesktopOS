/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel panic
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#define UNW_LOCAL_ONLY
#include <libunwind.h>

namespace desktop::kernel {

volatile bool PanicInProgress;
static void panicWriteCharacter(char c);
static uint16_t *const kFramebuffer = reinterpret_cast<uint16_t *>(0xffffffff800b8000);

static void panicWrite(const char *message) {
  for (int i = 0; message[i]; i++) {
    panicWriteCharacter(message[i]);
  }
}

void panicWriteCharacter(char c) {
  static int x;
  static int y;

  auto pChar = kFramebuffer + y * 80 + x;
  switch (c) {
  case '\n':
    x = 0;
    y++;
    break;
  case 8:
    if (x) {
      x--;
      *(pChar - 1) = ' ' | 0x4f00;
    } else if (y) {
      y--;
      x = 79;
      *(pChar - 1) = ' ' | 0x4f00;
    }
    break;
  default:
    x++;
    *pChar = c | 0x4f00;
  }

  if (x > 79) {
    x = 0;
    y++;
  }
}

void panic(const char *message, TrapFrame *frame) {
  InterruptProtection::raise(Irql::kHigh);
  DbgPrintf("Kernel panic: '%s'", message);

  if (frame) {
    DbgPrintf("Instruction pointer: %p", frame->rip);
    DbgPrintf("Error code: %llx", frame->errorCode);
    DbgPrintf("Code segment: %llx", frame->cs);
    DbgPrintf("Flags: %llx", frame->rflags);
    DbgPrintf("Stack pointer: %p", frame->rsp);
  }

  if (!PanicInProgress) {
    PanicInProgress = true;
    sendNmi();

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

  // Clear screen and initialize to a red background.
  for (int i = 0; i < 2000; i++) {
    kFramebuffer[i] = ' ' | 0x4000;
  }

  panicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n all "
             "programs have been "
             "stopped.\n\n   ");
  panicWrite(message);
  panicWrite("\n\n Desktop Operating System\n");
  panicWrite(" Copyright (C) Andrew Harper");

  for (;;) {
    asm("hlt");
  }
}
} // namespace desktop::kernel
