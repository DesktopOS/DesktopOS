/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Loaded modules
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// The loader's description of what it placed, for the process it placed it in.
//
// A dynamically linked program is fully relocated before it runs: the loader binds every relocation
// from outside, so there is no in-process interpreter. What remains must happen inside: running
// constructors, giving threads their thread-local storage, and answering dl_iterate_phdr. This
// table provides what those need.
//
// Written by the loader into a read-only mapping and named by kAuxModules on the initial stack.
// Addresses are integers in the target process's address space, distinct from the loader's
// mappings.
struct Module {
  // The object's load address. Zero for the executable, which is loaded at its link address.
  uint64_t base;

  // Program headers and name, in this process. Needed for dl_iterate_phdr: an unwinder crossing
  // object boundaries finds frame descriptions through it, so exceptions thrown in one object and
  // caught in another depend on these.
  uint64_t phdrs;
  uint64_t phdrCount;
  uint64_t name;

  // Constructors to run before main. Arrays are in dependency order across the table, the only
  // ordering guarantee.
  uint64_t initArray;
  uint64_t initCount;

  // The thread-local template: bytes to copy, total block size, and alignment. All zero for an
  // object with no thread-local storage.
  uint64_t tlsImage;
  uint64_t tlsImageSize;
  uint64_t tlsSize;
  uint64_t tlsAlign;
  // The template's first-byte offset modulo alignment. Symbols are offsets from this byte.
  uint64_t tlsBias;

  // The block's offset from the thread pointer, as thread-local relocations use it (signed:
  // negative for blocks below the thread pointer, positive above), and its slot in each thread's
  // vector. Runtime-loaded modules have an index but no fixed TP offset.
  //
  // The slot is what a module relocation was bound to. mlibc treats that value as opaque (a pointer
  // to a type it never defines), so the loader uses an index, making lookup a subscript.
  int64_t tlsOffset;
  uint64_t tlsIndex;
};

// The module table, in dependency order: each module before anything needing it, with the
// executable last.
struct Modules {
  uint64_t count;

  // How far a thread's initial storage extends from the thread pointer, and the strictest alignment
  // any module requested, for allocating it. Which side of the thread pointer the blocks go is
  // architecture-specific, so this is a distance.
  uint64_t tlsInitialSize;
  uint64_t tlsAlign;

  // Entries a thread's vector needs: one past the highest assigned slot. Slot zero is unused; it is
  // what a thread-local relocation against nothing resolves to.
  uint64_t tlsSlots;

  Module modules[];
};

// The auxiliary vector tag for the table. Absent for statically linked programs, which have no
// modules.
inline constexpr uintptr_t kAuxModules = 0x1002;
} // namespace desktop::base
