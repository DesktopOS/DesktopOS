/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System initialization process
 *   Desktop Core Program
 **********************************************************/
#include <desktop/syscall.h>

//
// The first user mode program. It is freestanding and statically linked: there is no C library, no
// dynamic loader, and no start files. The kernel enters _start directly in ring three with the
// stack already mapped, so there is nothing to set up first.
//

//
// int 0x80 rather than the syscall instruction, matching the trap gate the kernel installs. The
// number goes in rax and the result comes back in it; memory is clobbered because the kernel reads
// and writes through the pointers passed to it.
//
static long systemCall2(long number, long first, long second) {
  long result;
  __asm__ __volatile__("int $0x80"
                       : "=a"(result)
                       : "a"(number), "D"(first), "S"(second)
                       : "memory", "cc");
  return result;
}

static unsigned long stringLength(const char *text) {
  unsigned long length = 0;
  while (text[length]) {
    ++length;
  }

  return length;
}

static long write(const char *text) {
  return systemCall2(kSystemCallWrite, (long)text, (long)stringLength(text));
}

void _start(void) {
  write("Hello from user mode.\n");

  systemCall2(kSystemCallExit, 0, 0);

  //
  // Not reached: the kernel does not return from an exit. Looping rather than falling off the end
  // of the entry point, which has no return address to use.
  //
  for (;;) {
  }
}
