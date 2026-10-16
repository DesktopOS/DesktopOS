/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Loaded objects at run time
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

// The objects (executable and shared libraries) a process consists of, and loading more. dlopen,
// dlsym, dladdr, dlclose and dl_iterate_phdr are built on this.
//
// The split with the Loader follows authority. Placing an object and applying its relocations
// belongs to the Loader, which holds the address space handle and the file images and can write
// into a program before the program can reach it. Everything else (symbol lookup, address-to-name,
// program header walks) only reads memory this process already has mapped, so it happens here
// without any message.
//
// Included by library/base/mlibc/dynamic.cpp, which is compiled against the C library's
// freestanding headers, so nothing here may use standard library types.
namespace desktop::base {

struct Modules;

// One object in the process.
//
// A view: `name` and `phdrs` point into memory the process keeps for its lifetime, and nothing here
// owns it.
struct LoadedObject {
  const char *name;

  // The object's load address and its program headers as mapped in this process. Zero for the
  // executable, which is loaded at its link address.
  uintptr_t base;
  const void *phdrs;
  uint64_t phdrCount;

  // The index of this object's thread-local block in a thread's vector, or zero if it has none.
  // Reported for dl_iterate_phdr and used for TLS symbol lookup.
  uint64_t tlsIndex;
};

// The result of dladdr: Dl_info's fields, in its order.
struct ObjectSymbol {
  const char *file;
  void *base;
  const char *symbol;
  void *address;
};

// Records the module table the Loader placed, describing the process's initial objects.
//
// Called once, first, before there is a thread control block, so it only stores the table's
// address; everything else reads it on first use.
Export void recordObjects(const Modules *modules);

// Total objects ever loaded. Only increases, so unwinders can use it as a cache generation count.
Export uint64_t objectsLoaded();

// Calls `callback` for every object in load order, stopping at and returning the first nonzero
// result, as dl_iterate_phdr specifies.
Export int iterateObjects(int (*callback)(const LoadedObject &object, void *data), void *data);

// Loads `name` and its dependencies and returns an opaque handle, or null on failure with
// objectError() giving the reason.
//
// `flags` are dlopen's. RTLD_GLOBAL adds the objects to the scope later loads resolve against;
// RTLD_LOCAL does not; RTLD_NOLOAD only succeeds if the object is already loaded. RTLD_LAZY and
// RTLD_NOW are accepted but have no effect: binding is always eager, since the Loader binds before
// this process can reach the object. A null `name` returns the global scope handle, as
// dlopen(nullptr) specifies.
Export void *openObject(const char *name, int flags);

// Finds a symbol's address, or null. `handle` is from openObject, or dlsym's RTLD_DEFAULT or
// RTLD_NEXT; `caller` is the address RTLD_NEXT searches after, which dlsym takes from its return
// address.
//
// `version` is dlvsym's. Nothing here builds versioned objects, so a versioned lookup always fails.
// Null means an ordinary lookup.
Export void *resolveSymbol(void *handle, const char *name, const void *caller, const char *version);

// Finds the object and symbol containing an address. Returns zero on success and nonzero if no
// loaded object contains it (the opposite of dladdr's convention).
Export int describeAddress(const void *address, ObjectSymbol &into);

// Drops one reference taken by openObject. Returns zero on success.
//
// Nothing is unloaded: the object stays mapped and the handle valid for the life of the process.
// See library/loader.md for what unloading would require.
Export int closeObject(void *handle);

// The last error, or null if none since the last call. Reading clears it, as dlerror specifies.
Export const char *objectError();
} // namespace desktop::base
