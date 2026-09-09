/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Loaded objects at run time
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

// What a running process knows about the objects it is made of, and how it comes to be made of one
// more. This is what dlopen, dlsym, dladdr, dlclose and dl_iterate_phdr are built out of.
//
// The split between here and the Loader is the split between what needs another process's
// authority and what does not. Placing an object and binding its relocations is the Loader's: it
// holds the address space handle and the file images, and it is the only thing that can write into
// a program before the program can reach it. Everything else -- finding a name in a symbol table,
// putting a name to an address, walking the program headers -- is reading memory this process
// already has mapped, so it happens here and costs no message at all.
//
// The header is included by library/base/mlibc/dynamic.cpp, which is compiled against the C
// library's own freestanding headers, so nothing here may name a standard library type.
namespace desktop::base {

struct Modules;

// One object the process is made of.
//
// A view rather than the record itself: `name` and `phdrs` point into memory the process holds for
// as long as it runs, and nothing here owns any of it.
struct LoadedObject {
  const char *name;

  // Where the object was placed, and its program headers as this process sees them. Zero for the
  // executable, which is loaded where it says.
  uintptr_t base;
  const void *phdrs;
  uint64_t phdrCount;

  // Which slot of a thread's vector holds this object's thread-local block, or zero for one with
  // none. Reported for dl_iterate_phdr and used by nothing here.
  uint64_t tlsIndex;
};

// What dladdr answers with. The fields are Dl_info's, in its order.
struct ObjectSymbol {
  const char *file;
  void *base;
  const char *symbol;
  void *address;
};

// The table the Loader placed, which is what the process starts out made of.
//
// Called once, before anything else and before there is a thread control block, so it does no more
// than remember where the table is. Everything below reads it on first use.
Export void recordObjects(const Modules *modules);

// How many objects have been loaded, ever. It only grows, which is what makes it usable as the
// generation count an unwinder caches against.
Export uint64_t objectsLoaded();

// Every object, in the order they were loaded. Stops and returns the callback's value at the first
// non-zero one, which is what dl_iterate_phdr promises.
Export int iterateObjects(int (*callback)(const LoadedObject &object, void *data), void *data);

// Loads `name` and whatever it needs, and returns an opaque handle to it. Null on failure, with
// objectError() saying why.
//
// `flags` is dlopen's. RTLD_GLOBAL puts what is loaded into the scope later loads resolve against
// and RTLD_LOCAL keeps it to itself; RTLD_NOLOAD answers only if the object is already there.
// RTLD_LAZY and RTLD_NOW are both accepted and neither has an effect: binding is always eager,
// because the Loader binds an object before this process can reach it. A null `name` answers with
// the handle standing for the global scope, which is what dlopen(nullptr) means.
Export void *openObject(const char *name, int flags);

// Where a name is, or null. `handle` is one openObject returned, or dlsym's RTLD_DEFAULT or
// RTLD_NEXT; `caller` is the address RTLD_NEXT is measured from, which dlsym takes from its own
// return address.
//
// `version` is dlvsym's and is answered by refusing it: nothing in this system builds a versioned
// object, so a name asked for at a version is a name that cannot exist. Null asks the ordinary
// question.
Export void *resolveSymbol(void *handle, const char *name, const void *caller, const char *version);

// What is at an address: which object, and the symbol it falls within. Zero on success and non-zero
// for an address in no loaded object, which is the opposite of what dladdr reports to its own
// caller.
Export int describeAddress(const void *address, ObjectSymbol &into);

// Gives back one reference taken by openObject. Zero on success.
//
// Nothing is unloaded. The object stays mapped and the handle stays valid for as long as the
// process runs -- see library/loader.md for what unloading would additionally have to undo.
Export int closeObject(void *handle);

// Why the last of these failed, or null if none has since this was last asked. Reading it clears
// it, which is what dlerror promises.
Export const char *objectError();
} // namespace desktop::base
