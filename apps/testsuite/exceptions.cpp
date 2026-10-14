/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exceptions
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <string.h>

// Children the suite starts to raise an exception and be ended for it. Every function a child
// faults in is named Child, so tools/faults.py passes over the report; see library/loader.md.
namespace desktop {
int exceptionChild(const char *mode);

namespace {

// A breakpoint instruction: int3 on x86_64, brk on aarch64.
[[gnu::noinline]] int breakpointChild() {
  __builtin_debugtrap();
  return 2;
}

#if defined(__x86_64__)
// Sets the trap flag, which ring three may: the next instruction raises a single-step trap.
[[gnu::noinline]] int trapFlagChild() {
  asm volatile("pushfq\n"
               "orq $0x100, (%%rsp)\n"
               "popfq\n"
               "nop\n" ::
                   : "memory", "cc");
  return 2;
}
#endif
} // namespace

// Runs the child `mode` names. Returning at all means the exception did not end it.
int exceptionChild(const char *mode) {
  if (!strcmp(mode, "breakpoint")) {
    return breakpointChild();
  }
#if defined(__x86_64__)
  if (!strcmp(mode, "trap-flag")) {
    return trapFlagChild();
  }
#endif

  base::logError("No exception child is called %s.", mode);
  return 1;
}
} // namespace desktop
