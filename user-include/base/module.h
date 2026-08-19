/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Loaded modules
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// What the loader placed, as the process it placed it in needs to see it.
//
// A dynamically linked program is relocated before it runs: the loader binds every relocation from
// outside, so there is no interpreter here and nothing left to resolve. What is left is the part
// that can only happen inside -- running each object's constructors, giving every thread its
// thread-local storage, and answering dl_iterate_phdr -- and this is what that part is told.
//
// Written by the loader into a page of the process's own memory and named by kAuxModules on the
// initial stack. Plain offsets and counts rather than pointers into the loader, because the two
// share no address space and nothing here means anything in the one that wrote it.
struct Module {
  // Where the object was placed. Zero for an executable, which is loaded where it says.
  uint64_t base;

  // Its program headers and its name, in this process. dl_iterate_phdr is the whole reason both are
  // here: an unwinder crossing an object boundary finds the frame descriptions through it, so an
  // exception thrown in one object and caught in another needs these to be right.
  uint64_t phdrs;
  uint64_t phdrCount;
  uint64_t name;

  // What runs before main, in this object. The array is in dependency order across the table, which
  // is the only ordering guarantee there is.
  uint64_t initArray;
  uint64_t initCount;

  // The thread-local template: the bytes to copy, the size of the whole block, and what alignment
  // it asked for. Zero everywhere for an object with no thread-local storage.
  uint64_t tlsImage;
  uint64_t tlsImageSize;
  uint64_t tlsSize;
  uint64_t tlsAlign;

  // Where this object's block sits, as an offset from the thread pointer -- which is what a
  // thread-local relocation means by an offset, and so is signed: negative where the blocks are
  // below the thread pointer and positive where they are above it. And which slot of the thread's
  // vector points at it.
  //
  // The slot is what a module relocation was bound to. mlibc treats that value as opaque -- it is a
  // pointer to a type it never defines -- so the loader makes it an index and finding the block is
  // a subscript rather than a search.
  int64_t tlsOffset;
  uint64_t tlsIndex;
};

// The table itself, in dependency order: a module before anything that needed it, and the
// executable last.
struct Modules {
  uint64_t count;

  // How far from the thread pointer a thread's initial storage reaches, and the strictest alignment
  // any module in it asked for. Both are for allocating one: which side of the thread pointer the
  // blocks are on is the architecture's, so this is a distance rather than a direction.
  uint64_t tlsInitialSize;
  uint64_t tlsAlign;

  // How many entries a thread's vector needs, which is one past the highest index any module was
  // given. Slot zero belongs to nothing: it is what a thread-local relocation against nothing
  // resolves to.
  uint64_t tlsSlots;

  Module modules[];
};

// The auxiliary vector tag naming the table. Absent for a statically linked program, which has no
// modules because it is not made of any.
inline constexpr uintptr_t kAuxModules = 0x1002;
} // namespace desktop::base
