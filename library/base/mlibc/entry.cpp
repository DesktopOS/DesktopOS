/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   C library entry point
 *   Desktop Base Library
 **********************************************************/
#include <base/log.h>
#include <base/process.h>
#include <mlibc/elf/startup.h>
#include <stdint.h>
#include <stdlib.h>

#include "program_name.h"

// The step between _start and main. __dlapi_enter is the C library's initialization; in a
// statically linked image it is the dynamic linker's startup path, which allocates the thread
// control block, lays out thread-local storage from PT_TLS and runs .init_array. It finds the
// program headers through __ehdr_start, so the kernel does not need to supply AT_PHDR.
extern "C" void __dlapi_enter(uintptr_t *entryStack);

extern char **environ;

// The handle global destructors are registered against, so __cxa_finalize can run one shared
// object's destructors without running everyone's. In a static build mlibc expects crtbegin.o (part
// of libgcc) to define it; nothing here links libgcc, so it is defined with the rest of the startup
// code.
//
// Null, as crtbegin.o uses for an executable. It must be hidden, since the compiler always
// references this symbol as hidden and a default-visibility definition does not satisfy that.
extern "C" {
[[gnu::visibility("hidden")]] void *__dso_handle = nullptr;
}

// Not instrumented by the stack protector: __dlapi_enter replaces the canary, seeding it from
// AT_RANDOM, while this frame is on the stack. mlibc's rtld group, which the call runs in, is
// compiled without it for the same reason (external/meson.build).
extern "C" [[gnu::no_stack_protector]] void
__mlibc_entry(uintptr_t *entryStack, int (*mainFunction)(int argc, char *argv[], char *env[])) {
  desktop::base::recordProcessHandles(entryStack);
  desktop::base::recordProgramName(entryStack);

  __dlapi_enter(entryStack);

  // A constructor run by __dlapi_enter fills mlibc::entry_stack from the same stack, so the
  // arguments are read from there.
  //
  // The program's name tags its log lines. It is set before main so the program's first line
  // carries it.
  if (mlibc::entry_stack.argc > 0) {
    desktop::base::setLogTag(mlibc::entry_stack.argv[0]);
  }

  auto result = mainFunction(mlibc::entry_stack.argc, mlibc::entry_stack.argv, environ);
  exit(result);
}
