/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <base/system/object.h>
#include <base/system/thread.h>
#include <base/tls.h>
#include <elf.h>
#include <link.h>
#include <mlibc/dlapi.hpp>
#include <mlibc/rtld-abi.hpp>
#include <mlibc/rtld-config.hpp>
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

// The stack protector canary, owned by the C library. The compiler reads it from here rather than
// from the control block, which still carries a copy for the ABI's sake. See hardening.md.
extern "C" uintptr_t __stack_chk_guard;

namespace {

// Read from the initial stack before anything else runs, and never written again. The handles the
// loader placed there are read by library/base/process.cpp.
uintptr_t *EntryStack;
const desktop::base::Modules *Modules;

// Answers to mlibc's questions about its environment. Nothing reads LD_ variables or debugs the
// loader, so every answer is off.
constexpr mlibc::RtldConfig kConfig{false, false, false};

// Reports a failure and stops, for failures before the C library works. The debug port needs no
// setup; the terminal is a program reached over a channel, which is not yet possible here.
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

extern "C" void __desktop_guardedHeapStart(char **environment);

// mimalloc's start, which its own platforms run from a constructor or DllMain. Until it runs,
// mimalloc treats the process as still loading and gives no freed memory back to the system.
extern "C" void _mi_auto_process_init(void);

// Thread storage is owned by libbase so runtime opens and thread startup share one registry.
Tcb *__rtld_allocateTcb() { return static_cast<Tcb *>(__desktop_allocateTcb()); }

void *__dlapi_get_tls(struct __abi_tls_entry *entry) {
  return __desktop_tlsAddress(reinterpret_cast<uintptr_t>(entry->object),
                              entry->offset + TLS_DTV_OFFSET);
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
        info.dlpi_tls_data = object.tlsIndex ? __desktop_tlsData(object.tlsIndex) : nullptr;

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
// Order matters: the stack protector's canary before anything else, since a frame entered before
// it changes and returning after would fail its check; the control block next, since any
// constructor may use thread-local state; then object constructors in the loader's order
// (dependencies first, the only ordering guarantee); then main.
//
// Not instrumented itself, since it is on the stack across the change. It never returns, so it
// would never check, but that is not something to leave to the optimizer.
[[gnu::no_stack_protector]] void __mlibc_entry(uintptr_t *entryStack,
                                               int (*mainFunction)(int, char **, char **)) {
  // From the sixteen bytes the loader filled from the kernel's generator, which AT_RANDOM points
  // to, as mlibc's initStackGuard does for a static program. That function is internal to
  // libbase.so; the canary itself is exported. A program started without them keeps the
  // placeholder, zero.
  constexpr uintptr_t kAuxRandom = 25;
  // Read into a local first, so no protected function is running when the canary changes.
  if (auto random = desktop::base::auxiliaryValue(entryStack, kAuxRandom)) {
    uintptr_t guard;
    __builtin_memcpy(&guard, reinterpret_cast<const void *>(random), sizeof(guard));
    __stack_chk_guard = guard;
  }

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

  __desktop_initializeTls(Modules);
  auto tcb = __rtld_allocateTcb();
  if (!tcb) {
    fail("There is no memory for a thread control block.\n");
  }

  if (desktop::base::threadSetPointer(desktop::base::threadPointerFor(tcb)) !=
      desktop::SystemCallError::kSuccess) {
    fail("The thread pointer was refused.\n");
  }

  // The first thread's ID. Threads the C library creates have theirs written by their creator; the
  // first thread was created by the loader and must look up its own.
  //
  // It must be correct: a mutex records its holder's ID and checks it on release, so a wrong ID
  // makes an unlock fail long after the lock.
  desktop::ObjectInfo self;
  if (desktop::base::objectInfo(desktop::kCurrentThread, &self) !=
      desktop::SystemCallError::kSuccess) {
    fail("This thread has no identifier.\n");
  }

  tcb->tid = static_cast<int>(self.id);
  mlibc::tcb_available_flag = true;

  // Once the thread has its ID, which mimalloc's thread-local heap is keyed by, and before any
  // constructor allocates.
  _mi_auto_process_init();

  // Now that the control block exists, and before any constructor allocates. The environment is
  // read from the entry stack, past the arguments.
  __desktop_guardedHeapStart(reinterpret_cast<char **>(entryStack + 1 + *entryStack + 1));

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
