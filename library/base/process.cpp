/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the process was started with
 *   Desktop Base Library
 **********************************************************/
#include <base/module.h>
#include <base/process.h>

// The handles the loader placed on the initial stack, and their accessors.
//
// Defined here rather than in the startup archive so the two startup paths
// (library/base/mlibc/entry.cpp for static images and mlibc/dynamic.cpp for dynamic ones) share one
// copy, and so libbase.so can export them: the descriptor table and log client in libbase-cpp need
// the bootstrap channel, and a shared object cannot resolve a definition that exists only in the
// program image.
//
// Written once before anything else in the process runs, and read-only afterward, except that
// taking a startup handle clears its entry.
namespace desktop::base {
namespace {

uint64_t BootstrapValue;
uint64_t ProviderValue;
uint64_t ImageValue;
uint64_t SystemValue;
uint64_t StandardInValue;
uint64_t StandardOutValue;
uint64_t StandardErrorValue;
uint64_t StandardRingValues[3];
uint64_t StandardRingEventValues[3];
uint64_t HardwareCapabilities;
uint64_t HardwareCapabilities2;
uint64_t ProgramPathValue;
uint64_t StackValue;
uint64_t StackSizeValue;

// The startup handle table, which lives on the initial stack above everything the first thread's
// frames use, so it lasts as long as the process. Entries are cleared as they are taken.
StartupHandleEntry *StartupHandles;
size_t StartupHandleCount;

// AT_HWCAP, AT_HWCAP2 and AT_EXECFN, fixed by the ABI.
constexpr uintptr_t kAuxHardwareCapabilities = 16;
constexpr uintptr_t kAuxHardwareCapabilities2 = 26;
constexpr uintptr_t kAuxExecFn = 31;
} // namespace

// The System V layout the loader wrote and crt1.S passes on: the count, that many argument
// pointers, a null, the environment pointers, a null, then tag/value pairs ending with a zero tag.
//
// mlibc parses only the argument and environment vectors (exec_stack_data), so the walk to the
// auxiliary vector is done here.
uint64_t auxiliaryValue(uintptr_t *entryStack, uintptr_t tag) {
  auto cursor = entryStack;

  // The count, one pointer per argument, and the terminating null.
  cursor += 1 + static_cast<size_t>(*cursor) + 1;

  while (*cursor) {
    ++cursor;
  }

  // The null that ends the environment; the pairs follow.
  ++cursor;

  for (; *cursor; cursor += 2) {
    if (*cursor == tag) {
      return cursor[1];
    }
  }

  return 0;
}

// Called before __dlapi_enter, since C library initialization already makes calls that may involve
// the handles this records.
void recordProcessHandles(uintptr_t *entryStack) {
  BootstrapValue = auxiliaryValue(entryStack, kAuxBootstrap);
  ProviderValue = auxiliaryValue(entryStack, kAuxProvider);
  ImageValue = auxiliaryValue(entryStack, kAuxImage);
  SystemValue = auxiliaryValue(entryStack, kAuxSystem);
  StandardInValue = auxiliaryValue(entryStack, kAuxStandardIn);
  StandardOutValue = auxiliaryValue(entryStack, kAuxStandardOut);
  StandardErrorValue = auxiliaryValue(entryStack, kAuxStandardError);
  StandardRingValues[0] = auxiliaryValue(entryStack, kAuxStandardInRing);
  StandardRingValues[1] = auxiliaryValue(entryStack, kAuxStandardOutRing);
  StandardRingValues[2] = auxiliaryValue(entryStack, kAuxStandardErrorRing);
  StandardRingEventValues[0] = auxiliaryValue(entryStack, kAuxStandardInRingEvent);
  StandardRingEventValues[1] = auxiliaryValue(entryStack, kAuxStandardOutRingEvent);
  StandardRingEventValues[2] = auxiliaryValue(entryStack, kAuxStandardErrorRingEvent);
  HardwareCapabilities = auxiliaryValue(entryStack, kAuxHardwareCapabilities);
  HardwareCapabilities2 = auxiliaryValue(entryStack, kAuxHardwareCapabilities2);
  ProgramPathValue = auxiliaryValue(entryStack, kAuxExecFn);
  StackValue = auxiliaryValue(entryStack, kAuxStack);
  StackSizeValue = auxiliaryValue(entryStack, kAuxStackSize);
  StartupHandles = reinterpret_cast<StartupHandleEntry *>(
      static_cast<uintptr_t>(auxiliaryValue(entryStack, kAuxStartupHandles)));
  StartupHandleCount = StartupHandles ? auxiliaryValue(entryStack, kAuxStartupHandleCount) : 0;
}

ChannelHandle bootstrapChannel() { return ChannelHandle(BootstrapValue); }

ChannelHandle providerChannel() { return ChannelHandle(ProviderValue); }

ChannelHandle imageChannel() { return ChannelHandle(ImageValue); }

SystemHandle systemHandle() { return SystemHandle(SystemValue); }

ChannelHandle standardInChannel() { return ChannelHandle(StandardInValue); }

ChannelHandle standardOutChannel() { return ChannelHandle(StandardOutValue); }

ChannelHandle standardErrorChannel() { return ChannelHandle(StandardErrorValue); }

StandardRing standardRing(int stream) {
  if ((stream < 0) || (stream > 2)) {
    return {};
  }
  return {PagesetHandle(StandardRingValues[stream]), EventHandle(StandardRingEventValues[stream])};
}

Handle takeStartupHandle(uint32_t id) {
  for (size_t index = 0; index < StartupHandleCount; ++index) {
    auto &entry = StartupHandles[index];
    if (entry.id == id) {
      return Handle(__atomic_exchange_n(&entry.handle, uint64_t{0}, __ATOMIC_ACQ_REL));
    }
  }
  return Handle();
}

size_t startupHandleIds(uint32_t *ids, size_t capacity) {
  size_t found = 0;
  for (size_t index = 0; index < StartupHandleCount; ++index) {
    const auto &entry = StartupHandles[index];
    if (__atomic_load_n(&entry.handle, __ATOMIC_ACQUIRE)) {
      if (found < capacity) {
        ids[found] = static_cast<uint32_t>(entry.id);
      }
      ++found;
    }
  }
  return found;
}

uint64_t hardwareCapabilities() { return HardwareCapabilities; }

uint64_t hardwareCapabilities2() { return HardwareCapabilities2; }

InitialStack initialStack() { return {static_cast<uintptr_t>(StackValue), StackSizeValue}; }

// The string is on the initial stack, above everything the first thread's frames use, so it lasts
// as long as the process.
const char *programPath() {
  const auto *path = reinterpret_cast<const char *>(ProgramPathValue);
  return path ? path : "";
}
} // namespace desktop::base
