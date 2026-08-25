/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library entry point
 *   Desktop Base Library
 **********************************************************/
#include <base/log.h>
#include <base/process.h>
#include <mlibc/elf/startup.h>
#include <stdint.h>
#include <stdlib.h>

// The step between _start and main. __dlapi_enter is the C library's own initialisation: in a
// statically linked image it is the dynamic linker's start-up path, which allocates the thread
// control block, lays out thread local storage from the PT_TLS segment, and runs .init_array. It
// finds the image's program headers through __ehdr_start rather than through the auxiliary vector,
// which is why the kernel does not have to supply AT_PHDR.
extern "C" void __dlapi_enter(uintptr_t *entryStack);

extern char **environ;

// What a global C++ object's destructor is registered against, so that __cxa_finalize can run the
// destructors belonging to one shared object without running everybody's. mlibc leaves this to
// crtbegin.o in a static build, which is a file GCC ships as part of libgcc; nothing here links
// libgcc, so the definition is supplied where the rest of the start-up code is.
//
// Null is what crtbegin.o uses for an executable -- only the shared object variant points it at
// itself -- and the visibility matters: the compiler always emits references to this symbol as
// hidden, so a default-visibility definition does not satisfy them.
extern "C" {
[[gnu::visibility("hidden")]] void *__dso_handle = nullptr;
}

namespace {

// Read off the initial stack before anything else runs, and never written again.
uint64_t BootstrapValue;
uint64_t ProviderValue;
uint64_t SystemValue;
uint64_t StandardInValue;
uint64_t StandardOutValue;
uint64_t StandardErrorValue;

// The auxiliary vector's value for a tag, or zero if it does not carry one.
//
// mlibc parses this stack too, but only as far as the three vectors: exec_stack_data holds the
// argument count, the arguments and the environment and nothing after them. So the walk to the
// auxiliary vector is ours, and it is done before __dlapi_enter rather than after because what it
// finds is a handle -- and a C library that has begun starting up has already made calls that a
// handle table this process was given could be the subject of.
//
// The layout is the System V one the loader wrote and crt1.S passed on untouched: the count, that
// many argument pointers, a null, the environment pointers, a null, then tag and value pairs ending
// in a tag of zero.
uint64_t auxiliaryValue(uintptr_t *entryStack, uintptr_t tag) {
  auto cursor = entryStack;

  // The count itself, then one pointer each and the null that ends them.
  cursor += 1 + static_cast<size_t>(*cursor) + 1;

  while (*cursor) {
    ++cursor;
  }

  // The null that ended the environment. The pairs begin after it.
  ++cursor;

  for (; *cursor; cursor += 2) {
    if (*cursor == tag) {
      return cursor[1];
    }
  }

  return 0;
}
} // namespace

namespace desktop::base {

ChannelHandle bootstrapChannel() { return ChannelHandle(BootstrapValue); }

ChannelHandle providerChannel() { return ChannelHandle(ProviderValue); }

SystemHandle systemHandle() { return SystemHandle(SystemValue); }

ChannelHandle standardInChannel() { return ChannelHandle(StandardInValue); }

ChannelHandle standardOutChannel() { return ChannelHandle(StandardOutValue); }

ChannelHandle standardErrorChannel() { return ChannelHandle(StandardErrorValue); }
} // namespace desktop::base

extern "C" void __mlibc_entry(uintptr_t *entryStack,
                              int (*mainFunction)(int argc, char *argv[], char *env[])) {
  BootstrapValue = auxiliaryValue(entryStack, desktop::base::kAuxBootstrap);
  ProviderValue = auxiliaryValue(entryStack, desktop::base::kAuxProvider);
  SystemValue = auxiliaryValue(entryStack, desktop::base::kAuxSystem);
  StandardInValue = auxiliaryValue(entryStack, desktop::base::kAuxStandardIn);
  StandardOutValue = auxiliaryValue(entryStack, desktop::base::kAuxStandardOut);
  StandardErrorValue = auxiliaryValue(entryStack, desktop::base::kAuxStandardError);

  __dlapi_enter(entryStack);

  // mlibc::entry_stack is filled in from the same stack by a constructor that __dlapi_enter ran, so
  // the arguments are read from there rather than parsed a second time here.
  //
  // The program's name is what its log lines are tagged with, which is what almost every call site
  // that says anything about itself already spells out by hand. Set here because this is where the
  // name is, and before main because a program's first line should carry it like every other.
  if (mlibc::entry_stack.argc > 0) {
    desktop::base::setLogTag(mlibc::entry_stack.argv[0]);
  }

  auto result = mainFunction(mlibc::entry_stack.argc, mlibc::entry_stack.argv, environ);
  exit(result);
}
