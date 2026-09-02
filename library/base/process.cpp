/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   What the process was started with
 *   Desktop Base Library
 **********************************************************/
#include <base/process.h>

// The handles the loader put on the initial stack, and where the rest of the system reads them.
//
// Here rather than in the start-up archive that finds them, for two reasons. The first is that the
// two start-up paths -- library/base/mlibc/entry.cpp for a static image and mlibc/dynamic.cpp for a
// bound one -- would otherwise each carry a copy of the same six accessors, which they did. The
// second is that libbase.so has to export them: the descriptor table and the log client in
// libbase-cpp reach the bootstrap channel, and a definition that only ever existed inside the
// program image is not one a shared object can resolve.
//
// Written once, before anything else in the process runs, and only ever read afterwards.
namespace desktop::base {
namespace {

uint64_t BootstrapValue;
uint64_t ProviderValue;
uint64_t SystemValue;
uint64_t StandardInValue;
uint64_t StandardOutValue;
uint64_t StandardErrorValue;
} // namespace

// The layout is the System V one the loader wrote and crt1.S passed on untouched: the count, that
// many argument pointers, a null, the environment pointers, a null, then tag and value pairs ending
// in a tag of zero.
//
// mlibc parses this stack too, but only as far as the three vectors: exec_stack_data holds the
// argument count, the arguments and the environment and nothing after them. So the walk to the
// auxiliary vector is ours.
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

// Called before __dlapi_enter rather than after, because what it finds is a handle -- and a C
// library that has begun starting up has already made calls that a handle table this process was
// given could be the subject of.
void recordProcessHandles(uintptr_t *entryStack) {
  BootstrapValue = auxiliaryValue(entryStack, kAuxBootstrap);
  ProviderValue = auxiliaryValue(entryStack, kAuxProvider);
  SystemValue = auxiliaryValue(entryStack, kAuxSystem);
  StandardInValue = auxiliaryValue(entryStack, kAuxStandardIn);
  StandardOutValue = auxiliaryValue(entryStack, kAuxStandardOut);
  StandardErrorValue = auxiliaryValue(entryStack, kAuxStandardError);
}

ChannelHandle bootstrapChannel() { return ChannelHandle(BootstrapValue); }

ChannelHandle providerChannel() { return ChannelHandle(ProviderValue); }

SystemHandle systemHandle() { return SystemHandle(SystemValue); }

ChannelHandle standardInChannel() { return ChannelHandle(StandardInValue); }

ChannelHandle standardOutChannel() { return ChannelHandle(StandardOutValue); }

ChannelHandle standardErrorChannel() { return ChannelHandle(StandardErrorValue); }
} // namespace desktop::base
