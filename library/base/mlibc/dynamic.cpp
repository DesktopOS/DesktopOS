/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Dynamic program entry point
 *   Desktop Base Library
 **********************************************************/
// First, as in mlibc's own sources: it marks this as a static build of the C library, which tcb.hpp
// uses to decide whether the flag below is a constant or defined by a loader. Without it this file
// and libbase.so would disagree.
#include <internal-config.h>

#include <base/log.h>
#include <base/memory.h>
#include <base/module.h>
#include <base/objects.h>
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

#include "program_name.h"

// Runtime startup for dynamically linked programs. The Loader has already applied
// relocations. This file initializes TLS, runs constructors, exposes program headers
// to the unwinder, and supplies the dynamic-linker hooks expected by mlibc.

// The stack protector canary, owned by the C library and copied into every control block.
extern "C" uintptr_t __stack_chk_guard;

namespace {

// Read from the initial stack before anything else runs, and never written again. The handles the
// loader placed there are read by library/base/process.cpp.
uintptr_t *EntryStack;
const desktop::base::Modules *Modules;

// Answers to mlibc's questions about its environment. Nothing reads LD_ variables or debugs the
// loader, so every answer is off.
constexpr mlibc::RtldConfig kConfig{false, false, false};

uintptr_t alignUp(uintptr_t value, uintptr_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

// Reports a failure and stops, for failures before the C library works. The debug port needs no
// setup; the console is a program reached over a channel, which is not yet possible here.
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

// Set once the first thread has a control block. Everything touching thread-local state checks this
// first, since at the very start there is no block.
bool tcb_available_flag = false;
} // namespace mlibc

extern "C" {

// Allocates a thread control block and its thread-local storage.
//
// The thread pointer is what gets placed: every offset the loader assigned is relative to it, and
// is only as aligned as requested if the pointer is. The block is derived from it, and which side
// the storage is on depends on the architecture (see arch/<cpu_family>/tcb.h).
//
// Called for every thread, since mlibc's thread creation calls it for each, so nothing here may
// read state it also writes, and no two calls may return the same block.
Tcb *__rtld_allocateTcb() {
  auto initial = Modules ? Modules->tlsInitialSize : 0;
  auto slots = Modules ? Modules->tlsSlots : 1;
  auto strictest = Modules && (Modules->tlsAlign > alignof(Tcb)) ? Modules->tlsAlign : alignof(Tcb);

  using Keys = frg::array<Tcb::LocalKey, PTHREAD_KEYS_MAX>;

  // Pages from the kernel rather than the heap, with everything the block needs carved out of them.
  //
  // malloc is not usable here: the allocator reports failure through errno, errno is thread-local,
  // and a thread-local access calls __dlapi_get_tls, which reads the block being created. The first
  // thread would fault on a null block before running any program code. mlibc's own rtld has a
  // separate allocator for this reason; this uses the kernel, which the heap is built on anyway.
  //
  // The last term is slack for the rounding below, which costs nothing since the kernel allocates
  // whole pages.
  auto extent = initial + strictest + sizeof(Tcb) + slots * sizeof(void *) + sizeof(Keys) +
                alignof(uintptr_t);

  uintptr_t allocation = 0;
  if (desktop::base::allocate(0, extent, desktop::MemoryPermissions::kReadWrite, &allocation) !=
      desktop::SystemCallError::kSuccess) {
    return nullptr;
  }

  // Far enough in for whatever sits below the thread pointer: the control block when storage is
  // above it, or the storage when it is below.
  auto pointer = alignUp(
      allocation + (desktop::base::kTlsAboveThreadPointer ? sizeof(Tcb) : initial), strictest);

  auto tcb = new (desktop::base::blockAtThreadPointer(reinterpret_cast<void *>(pointer))) Tcb;

  // Nothing is zeroed: anonymous pages arrive zeroed, and every field not set below should be zero.
  tcb->selfPointer = tcb;
  tcb->stackCanary = __stack_chk_guard;
  tcb->cancelBits = 1;
  tcb->isJoinable = 1;

  // The vector and keys go after everything else, which differs by layout: with storage above the
  // thread pointer, the far side of the control block is the first block, not the end of the
  // allocation.
  auto after = desktop::base::kTlsAboveThreadPointer
                   ? alignUp(pointer + initial, alignof(uintptr_t))
                   : reinterpret_cast<uintptr_t>(tcb) + sizeof(Tcb);

  tcb->dtvSize = slots;
  tcb->dtvPointers = reinterpret_cast<void **>(after);
  tcb->localKeys = reinterpret_cast<Keys *>(after + slots * sizeof(void *));

  // One entry per object with thread-local storage, pointing at its block. Slot zero stays null; it
  // is what a thread-local relocation against nothing was bound to.
  for (uint64_t i = 0; Modules && (i < Modules->count); ++i) {
    const auto &module = Modules->modules[i];
    if (!module.tlsSize) {
      continue;
    }

    auto block = reinterpret_cast<char *>(pointer) + module.tlsOffset;
    tcb->dtvPointers[module.tlsIndex] = block;

    // The template, then zeroes. The pages are already zero, as the part of a segment past its file
    // content must be.
    if (module.tlsImageSize) {
      memcpy(block, reinterpret_cast<const void *>(module.tlsImage), module.tlsImageSize);
    }
  }

  return tcb;
}

// The address of a thread-local symbol for this thread.
//
// The compiler emits a pair (object and offset in its block) and a call here to convert it. The
// loader made the object an index rather than a pointer (mlibc treats it as opaque), so this is a
// subscript and an addition.
void *__dlapi_get_tls(struct __abi_tls_entry *entry) {
  auto tcb = mlibc::get_current_tcb();
  auto index = reinterpret_cast<uintptr_t>(entry->object);
  return static_cast<char *>(tcb->dtvPointers[index]) + entry->offset + TLS_DTV_OFFSET;
}

// The stack the process started on, where the C library reads its arguments and environment. Its
// own constructor asks for this, so it is available before any constructor runs.
uintptr_t *__dlapi_entrystack() { return EntryStack; }

const mlibc::RtldConfig &__dlapi_get_config() { return kConfig; }

// These hooks are the C library's entire view of a dynamic linker, and none does the work itself:
// that is in library/base-cpp/objects.cpp, which has the executor and the channel to the loader.
// This file is in every program rather than a library, so doing the work here would copy it into
// every program.

// Walks every object: dl_iterate_phdr. It matters for unwinding, since libunwind finds frame
// descriptions through it, so exceptions crossing object boundaries depend on it; a bug shows up at
// the first such throw.
int __dlapi_iterate_phdr(int (*callback)(struct dl_phdr_info *, size_t, void *), void *data) {
  // The callback and what it is given, so the object walk can be a plain loop in a library that
  // knows nothing of <link.h>.
  struct Walk {
    int (*callback)(struct dl_phdr_info *, size_t, void *);
    void *data;
    uint64_t loaded;
  } walk{callback, data, desktop::base::objectsLoaded()};

  return desktop::base::iterateObjects(
      [](const desktop::base::LoadedObject &object, void *state) {
        auto &walking = *static_cast<Walk *>(state);

        dl_phdr_info info{};
        info.dlpi_addr = object.base;
        info.dlpi_name = object.name;
        info.dlpi_phdr = static_cast<const Elf64_Phdr *>(object.phdrs);
        info.dlpi_phnum = static_cast<Elf64_Half>(object.phdrCount);

        // Total objects ever loaded, which unwinders cache against; it grows when something is
        // opened, invalidating older caches.
        info.dlpi_adds = walking.loaded;
        info.dlpi_subs = 0;
        info.dlpi_tls_modid = object.tlsIndex;
        info.dlpi_tls_data = nullptr;

        return walking.callback(&info, sizeof(info), walking.data);
      },
      &walk);
}

const char *__dlapi_error() { return desktop::base::objectError(); }

// The third argument is the caller's return address, which dlopen passes so relative names could be
// resolved against the calling object. Nothing does that here (DT_NEEDED and dlopen search the same
// library directory), so it is unused.
void *__dlapi_open(const char *name, int flags, void *) {
  return desktop::base::openObject(name, flags);
}

void *__dlapi_resolve(void *handle, const char *name, void *caller, const char *version) {
  return desktop::base::resolveSymbol(handle, name, caller, version);
}

int __dlapi_reverse(const void *address, __dlapi_symbol *into) {
  desktop::base::ObjectSymbol found{};
  if (desktop::base::describeAddress(address, found)) {
    return -1;
  }

  into->file = found.file;
  into->base = found.base;
  into->symbol = found.symbol;
  into->address = found.address;

  // Neither is available. dladdr1 asks for them and is part of mlibc's glibc option, which is not
  // enabled.
  into->elf_symbol = nullptr;
  into->link_map = nullptr;
  return 0;
}

int __dlapi_close(void *handle) { return desktop::base::closeObject(handle); }

// Runs at process exit. Object destructors are run by the C library's exit path, and nothing is
// unloaded before then, so there is nothing to undo here.
void __dlapi_exit() {}

// What runs between _start and main for a dynamic program.
//
// Order matters: the control block first, since any constructor may use thread-local state; then
// object constructors in the loader's order (dependencies first, the only ordering guarantee); then
// main.
void __mlibc_entry(uintptr_t *entryStack, int (*mainFunction)(int, char **, char **)) {
  EntryStack = entryStack;
  desktop::base::recordProcessHandles(entryStack);
  desktop::base::recordProgramName(entryStack);
  Modules = reinterpret_cast<const desktop::base::Modules *>(
      desktop::base::auxiliaryValue(entryStack, desktop::base::kAuxModules));

  // A dynamic program consists of the objects the table lists. Without it there is no thread-local
  // layout and no constructors to run, and the first use of either would fault with no indication
  // why.
  if (!Modules) {
    fail("This program is dynamically linked and was started without a module table.\n");
  }

  // Before the control block: this only stores a pointer, and its readers (dl_iterate_phdr, dlopen)
  // need thread-local state, so cannot run before the next line.
  desktop::base::recordObjects(Modules);

  auto tcb = __rtld_allocateTcb();
  if (!tcb) {
    fail("There is no memory for a thread control block.\n");
  }

  if (desktop::base::setThreadPointer(desktop::base::threadPointerFor(tcb)) !=
      desktop::SystemCallError::kSuccess) {
    fail("The thread pointer was refused.\n");
  }

  // The first thread's ID. Threads the C library creates have theirs written by their creator; the
  // first thread was created by the loader and must look up its own.
  //
  // It must be correct: a mutex records its holder's ID and checks it on release, so a wrong ID
  // makes an unlock fail long after the lock.
  uint64_t id = 0;
  if (desktop::base::threadGetId(desktop::kCurrentThread, &id) !=
      desktop::SystemCallError::kSuccess) {
    fail("This thread has no identifier.\n");
  }

  tcb->tid = static_cast<int>(id);
  mlibc::tcb_available_flag = true;

  // The arguments, from the same stack. mlibc reads them again itself in a constructor through
  // __dlapi_entrystack.
  auto argc = static_cast<int>(*entryStack);
  auto argv = reinterpret_cast<char **>(entryStack + 1);

  // The program name tags its log lines. Set before constructors run so a static constructor that
  // logs uses the right name.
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

  // environ belongs to the C library, and its constructor has filled it by now.
  extern char **environ;
  exit(mainFunction(argc, argv, environ));
}
}
