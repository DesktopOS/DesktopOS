/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Dynamic program entry point
 *   Desktop Base Library
 **********************************************************/
// First, and for the reason mlibc's own sources put it first: it is what says this is a static
// build of the C library, and tcb.hpp reads that to decide whether the flag below is a constant or
// something a loader defines. Without it this file and libbase.so disagree about which.
#include <internal-config.h>

#include <base/log.h>
#include <base/memory.h>
#include <base/module.h>
#include <base/process.h>
#include <base/system/debug.h>
#include <base/system/thread.h>
#include <elf.h>
#include <link.h>
#include <mlibc/dlapi.hpp>
#include <mlibc/rtld-abi.hpp>
#include <mlibc/rtld-config.hpp>
#include <mlibc/stack_protector.hpp>
#include <mlibc/tcb.hpp>
#include <mlibc/thread.hpp>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <tcb.h>

// What a dynamically linked program begins in, in place of the C library's own start-up path.
//
// A statically linked program enters mlibc's rtld, which relocates the image and then starts the C
// library. Nothing here relocates anything: the loader binds every relocation from outside the
// process before its first instruction runs, so by the time this is reached every symbol is already
// resolved and every GOT slot already filled.
//
// What is left is the part that cannot happen out there. Thread-local storage has to be laid out
// per thread and the thread pointer is a register; constructors have to run in this address space;
// and an unwinder looking for frame descriptions has to ask something in here where the objects
// are. Those, plus the calls the C library expects a dynamic linker to answer, are the whole of
// this file.
//
// The twelve names below are exactly what libbase.so leaves undefined. There is nothing else it
// wants from a loader.

// The canary a compiled-in stack check compares against, which the C library owns and every control
// block carries a copy of.
extern "C" uintptr_t __stack_chk_guard;

namespace {

// Read off the initial stack before anything else runs, and never written again.
uintptr_t *EntryStack;
uint64_t BootstrapValue;
uint64_t ProviderValue;
uint64_t SystemValue;
uint64_t StandardInValue;
uint64_t StandardOutValue;
uint64_t StandardErrorValue;
const desktop::base::Modules *Modules;

// What mlibc asks about the environment it was started in. Nothing here reads LD_ variables or
// debugs the loader, so every answer is the quiet one.
constexpr mlibc::RtldConfig kConfig{false, false, false};

// The auxiliary vector's value for a tag, or zero if it does not carry one. The layout is the
// System V one the loader wrote and crt1.S passed on untouched.
uint64_t auxiliaryValue(uintptr_t *entryStack, uintptr_t tag) {
  auto cursor = entryStack;
  cursor += 1 + static_cast<size_t>(*cursor) + 1;

  while (*cursor) {
    ++cursor;
  }

  ++cursor;

  for (; *cursor; cursor += 2) {
    if (*cursor == tag) {
      return cursor[1];
    }
  }

  return 0;
}

uintptr_t alignUp(uintptr_t value, uintptr_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

// Says something and stops, for the failures that happen before there is a C library to say it
// with. The debug port is the one thing that works with nothing set up at all -- a console is a
// program reached over a channel, and nothing here can reach one yet.
[[noreturn]] void fail(const char *message) {
  size_t length = 0;
  while (message[length]) {
    ++length;
  }

  size_t written = 0;
  desktop::base::debugWrite(message, length, &written);
  desktop::base::processExit(-1);
}
} // namespace

namespace mlibc {

// Set once the first thread has one. Everything in the C library that touches thread-local state
// asks this first, because there is a window at the very start where there is no block to touch.
bool tcb_available_flag = false;
} // namespace mlibc

extern "C" {

// A thread control block, and the thread-local storage that goes with it.
//
// What is placed is the thread pointer, not the block: every offset the loader assigned is measured
// from the pointer and is only as aligned as the object asked if the pointer is. The block is then
// derived from it, and which side of it the storage is on is the architecture's -- see
// arch/<cpu_family>/tcb.h.
//
// Called for every thread and not only the first: mlibc's thread creation calls it for each one. So
// nothing here may read state it also writes, and no two callers may be given the same block.
Tcb *__rtld_allocateTcb() {
  auto initial = Modules ? Modules->tlsInitialSize : 0;
  auto slots = Modules ? Modules->tlsSlots : 1;
  auto strictest = Modules && (Modules->tlsAlign > alignof(Tcb)) ? Modules->tlsAlign : alignof(Tcb);

  using Keys = frg::array<Tcb::LocalKey, PTHREAD_KEYS_MAX>;

  // Pages from the kernel rather than the heap, and everything the block needs carved out of one of
  // them.
  //
  // malloc is not available here. The C library's allocator reports failure through errno, errno is
  // thread-local, and a thread-local read is a call to __dlapi_get_tls -- which reads the very
  // block this is trying to make. The first thread would fault on a null one before it had ever run
  // a line of the program. mlibc's own rtld has a separate allocator for exactly this reason; this
  // has the kernel, which is simpler and is already what the heap is built on.
  // The last term is slack for the rounding below, and is free: the kernel hands out whole pages,
  // so a request short of one by a few bytes and a request that reaches it cost the same.
  auto extent = initial + strictest + sizeof(Tcb) + slots * sizeof(void *) + sizeof(Keys) +
                alignof(uintptr_t);

  uintptr_t allocation = 0;
  if (desktop::base::allocate(0, extent, desktop::MemoryPermissions::kReadWrite, &allocation) !=
      desktop::SystemCallError::kSuccess) {
    return nullptr;
  }

  // Far enough into the allocation for whatever sits on the near side of the thread pointer: the
  // control block where the storage is above it, and the storage where it is below.
  auto pointer = alignUp(
      allocation + (desktop::base::kTlsAboveThreadPointer ? sizeof(Tcb) : initial), strictest);

  auto tcb = new (desktop::base::blockAtThreadPointer(reinterpret_cast<void *>(pointer))) Tcb;

  // Nothing is zeroed here. The pages arrived that way, which is what an anonymous allocation
  // means, and every field left alone below wants zero.
  tcb->selfPointer = tcb;
  tcb->stackCanary = __stack_chk_guard;
  tcb->cancelBits = 1;
  tcb->isJoinable = 1;

  // The vector and the keys go past everything else, which is not the same place on both layouts:
  // where the storage is above the thread pointer, the far side of the control block is the first
  // block rather than the end of the allocation.
  auto after = desktop::base::kTlsAboveThreadPointer
                   ? alignUp(pointer + initial, alignof(uintptr_t))
                   : reinterpret_cast<uintptr_t>(tcb) + sizeof(Tcb);

  tcb->dtvSize = slots;
  tcb->dtvPointers = reinterpret_cast<void **>(after);
  tcb->localKeys = reinterpret_cast<Keys *>(after + slots * sizeof(void *));

  // One entry per object that has thread-local storage, pointing at that object's block within the
  // storage below. Slot zero belongs to nothing and stays null, being what a thread-local
  // relocation against nothing was bound to.
  for (uint64_t i = 0; Modules && (i < Modules->count); ++i) {
    const auto &module = Modules->modules[i];
    if (!module.tlsSize) {
      continue;
    }

    auto block = reinterpret_cast<char *>(pointer) + module.tlsOffset;
    tcb->dtvPointers[module.tlsIndex] = block;

    // The template, then zeroes. calloc left the rest zero, which is what the part of a segment
    // past its file content has to be.
    if (module.tlsImageSize) {
      memcpy(block, reinterpret_cast<const void *>(module.tlsImage), module.tlsImageSize);
    }
  }

  return tcb;
}

// Where a thread-local symbol is, for this thread.
//
// The compiler emits a pair -- which object, and how far into its block -- and a call here to turn
// them into an address. The loader made the first an index rather than a pointer, mlibc treating it
// as opaque, so this is a subscript and an addition.
void *__dlapi_get_tls(struct __abi_tls_entry *entry) {
  auto tcb = mlibc::get_current_tcb();
  auto index = reinterpret_cast<uintptr_t>(entry->object);
  return static_cast<char *>(tcb->dtvPointers[index]) + entry->offset + TLS_DTV_OFFSET;
}

// The stack the process began on, which is where the C library reads its arguments and environment
// from. Its own constructor asks for this, which is why it is answered before any of them run.
uintptr_t *__dlapi_entrystack() { return EntryStack; }

const mlibc::RtldConfig &__dlapi_get_config() { return kConfig; }

// Every object, for whoever is walking them. This is what dl_iterate_phdr becomes, and the reason
// it matters is unwinding: libunwind finds an object's frame descriptions through it, so an
// exception thrown in one object and caught in another needs this to be right. It fails at the
// first throw that crosses a boundary and nowhere earlier.
int __dlapi_iterate_phdr(int (*callback)(struct dl_phdr_info *, size_t, void *), void *data) {
  if (!Modules) {
    return 0;
  }

  for (uint64_t i = 0; i < Modules->count; ++i) {
    const auto &module = Modules->modules[i];

    dl_phdr_info info{};
    info.dlpi_addr = module.base;
    info.dlpi_name = reinterpret_cast<const char *>(module.name);
    info.dlpi_phdr = reinterpret_cast<const Elf64_Phdr *>(module.phdrs);
    info.dlpi_phnum = static_cast<Elf64_Half>(module.phdrCount);
    info.dlpi_adds = Modules->count;
    info.dlpi_subs = 0;
    info.dlpi_tls_modid = module.tlsIndex;
    info.dlpi_tls_data = nullptr;

    if (auto result = callback(&info, sizeof(info), data)) {
      return result;
    }
  }

  return 0;
}

// Loading something after the fact, which nothing does yet.
//
// The loader is a process rather than a library here, so this is not work that belongs in this file
// at all: opening an object means asking the loader over the channel every process is created
// holding, and it can map and relocate one exactly as it does at start-up. Until something wants
// it, saying so honestly is better than a partial answer.
const char *__dlapi_error() { return "this system does not load objects after start-up yet"; }

void *__dlapi_open(const char *, int, void *) { return nullptr; }

void *__dlapi_resolve(void *, const char *, void *, const char *) { return nullptr; }

int __dlapi_reverse(const void *, __dlapi_symbol *) { return -1; }

int __dlapi_close(void *) { return -1; }

// What runs when the process is on its way out. Destructors registered against an object are run by
// the C library's own exit path; there is nothing here that unloading would additionally have to
// undo, because nothing was loaded after start-up.
void __dlapi_exit() {}

// The step between _start and main, in place of the one a static program has.
//
// The order is the whole of it. The control block first, because a constructor may touch
// thread-local state and every one of them is entitled to; then the objects' constructors in the
// order the loader put them in, which is dependencies first and is the only ordering guarantee
// there is; then main.
void __mlibc_entry(uintptr_t *entryStack, int (*mainFunction)(int, char **, char **)) {
  EntryStack = entryStack;
  BootstrapValue = auxiliaryValue(entryStack, desktop::base::kAuxBootstrap);
  ProviderValue = auxiliaryValue(entryStack, desktop::base::kAuxProvider);
  SystemValue = auxiliaryValue(entryStack, desktop::base::kAuxSystem);
  StandardInValue = auxiliaryValue(entryStack, desktop::base::kAuxStandardIn);
  StandardOutValue = auxiliaryValue(entryStack, desktop::base::kAuxStandardOut);
  StandardErrorValue = auxiliaryValue(entryStack, desktop::base::kAuxStandardError);
  Modules = reinterpret_cast<const desktop::base::Modules *>(
      auxiliaryValue(entryStack, desktop::base::kAuxModules));

  // A dynamically linked program is made of objects it was told about. Without that table there is
  // no thread-local storage to lay out and no constructors to run, and the first thing to touch
  // either faults somewhere that says nothing about why.
  if (!Modules) {
    fail("This program is dynamically linked and was started without a module table.\n");
  }

  auto tcb = __rtld_allocateTcb();
  if (!tcb) {
    fail("There is no memory for a thread control block.\n");
  }

  if (desktop::base::setThreadPointer(desktop::base::threadPointerFor(tcb)) !=
      desktop::SystemCallError::kSuccess) {
    fail("The thread pointer was refused.\n");
  }

  // This thread's own, which nothing else will fill in. A thread the C library makes has its
  // identifier written by whoever made it, once the thread exists to have one; the first thread was
  // made by the loader and has to find its own.
  //
  // It has to be right rather than merely present: a mutex records the identifier of whoever holds
  // it and checks it again on release, so a wrong one is an unlock that refuses long after the lock
  // that took it.
  uint64_t id = 0;
  if (desktop::base::threadGetId(desktop::kCurrentThread, &id) !=
      desktop::SystemCallError::kSuccess) {
    fail("This thread has no identifier.\n");
  }

  tcb->tid = static_cast<int>(id);
  mlibc::tcb_available_flag = true;

  // The arguments, read from the same stack. mlibc reads them again for itself in a constructor
  // below, through __dlapi_entrystack, which is why nothing here has to tell it.
  auto argc = static_cast<int>(*entryStack);
  auto argv = reinterpret_cast<char **>(entryStack + 1);

  // The program's name is what its log lines are tagged with. Before the constructors below rather
  // than after, so that a static constructor that says something says it under the right name.
  if (argc > 0) {
    desktop::base::setLogTag(argv[0]);
  }

  for (uint64_t i = 0; Modules && (i < Modules->count); ++i) {
    const auto &module = Modules->modules[i];
    auto entries = reinterpret_cast<void (**)()>(module.initArray);

    for (uint64_t j = 0; j < module.initCount; ++j) {
      entries[j]();
    }
  }

  // environ is the C library's, and by now its own constructor has filled it.
  extern char **environ;
  exit(mainFunction(argc, argv, environ));
}
}

namespace desktop::base {

ChannelHandle bootstrapChannel() { return ChannelHandle(BootstrapValue); }

ChannelHandle providerChannel() { return ChannelHandle(ProviderValue); }

SystemHandle systemHandle() { return SystemHandle(SystemValue); }

ChannelHandle standardInChannel() { return ChannelHandle(StandardInValue); }

ChannelHandle standardOutChannel() { return ChannelHandle(StandardOutValue); }

ChannelHandle standardErrorChannel() { return ChannelHandle(StandardErrorValue); }
} // namespace desktop::base
