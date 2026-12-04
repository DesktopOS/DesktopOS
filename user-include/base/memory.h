/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <base/vmar.h>
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

// The reservations are process-wide, so the functions creating them cannot be inline: a copy per
// caller would reserve a second terabyte and give a heap that disagrees with the C library's. C
// linkage, like the system calls.
extern "C" Export long __desktop_processVmar(void *vmar);
extern "C" Export long __desktop_stackVmar(void *vmar);
extern "C" Export long __desktop_imageProtect(uintptr_t start, size_t size, uint64_t protection);
extern "C" Export long __desktop_reservationLend(uint64_t vmar, uintptr_t start, size_t size);
extern "C" Export long __desktop_reservationReturn(uintptr_t start);
extern "C" Export long __desktop_reservationFind(uintptr_t start, size_t size, void *vmar);

namespace desktop::base {

// The reservation this process allocates from.
//
// Created on first use rather than at startup: the C library requests memory before a program's
// code runs, so there is no earlier point, and a program that never allocates reserves nothing.
//
// Shared by the whole process, so the handle belongs to the base library and must not be closed.
// Programs wanting their own reservation (at a known address, or to release at once) use
// vmarReserve.
inline SystemCallError processVmar(VmarHandle *vmar) {
  return static_cast<SystemCallError>(__desktop_processVmar(vmar));
}

// The same reservation as a VmarRef, for the <base/object.h> conventions.
//
// Always a reference, never an owning Vmar (as kCurrentProcess is never a Process): closing it
// would take the C library's heap with it. It has no extent, since the call reports none.
inline VmarRef processVmar() {
  VmarHandle vmar;
  check(processVmar(&vmar));

  return VmarRef(vmar);
}

// The reservation thread stacks come from, created on first use like the one above and likewise
// never to be closed. Separate from it so a fault report says a fault was in a stack; see
// library/loader.md.
inline SystemCallError stackVmar(VmarHandle *vmar) {
  return static_cast<SystemCallError>(__desktop_stackVmar(vmar));
}

// Allocates zeroed anonymous memory from the process reservation, where the C library heap and
// thread control blocks come from. `protection` is both the initial protection and the permanent
// ceiling for later protect calls.
//
// `requestedStart` is a page-aligned address, or zero to let the system choose. Pages are produced
// as touched, so an oversized region only costs addresses until used.
inline SystemCallError allocate(uintptr_t requestedStart, size_t size, MemoryPermissions protection,
                                uintptr_t *start) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess
             ? result
             : vmarAlloc(vmar, requestedStart, size, protection, start);
}

// Releases a range from allocate. Already free parts are not an error.
inline SystemCallError release(uintptr_t start, size_t size) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess ? result : vmarFree(vmar, start, size);
}

// Frees the pages behind memory from allocate, keeping it allocated and reading as zero.
inline SystemCallError decommit(uintptr_t start, size_t size) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess ? result : vmarDecommit(vmar, start, size);
}

// Lazily frees the pages behind memory from allocate: they keep their contents until the system
// needs memory, and a write takes a page back. See vmarLazyFree.
inline SystemCallError lazyFree(uintptr_t start, size_t size) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess ? result : vmarLazyFree(vmar, start, size);
}

// Changes the protection of memory from allocate, within the protection it was allocated with.
inline SystemCallError protect(uintptr_t start, size_t size, MemoryPermissions protection) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess ? result : vmarProtect(vmar, start, size, protection);
}

// Changes the protection of part of this process's image: a range within one of the reservations
// the Loader placed the program, its libraries and what dlopen opened in. Within each segment's
// ceiling and only for reading and writing, so writable data can be made read-only and writable
// again, and nothing becomes executable, which is kAccessDenied; see
// library/loader.md#protecting-the-image. kOutOfBounds if no one reservation holds the whole range.
inline SystemCallError protectImage(uintptr_t start, size_t size, MemoryPermissions protection) {
  return static_cast<SystemCallError>(
      __desktop_imageProtect(start, size, static_cast<uint64_t>(protection)));
}

// Lends the C library a range of a reservation the program made, so mprotect, madvise, mmap with
// MAP_FIXED and munmap act on memory the program placed there, as they act on the heap: a library
// written to those calls can then manage memory inside it, as PartitionAlloc does in the V8
// sandbox. The library takes `vmar` and acts only through it, so a handle with fewer rights lends
// less: one without kExecute can never make the range executable.
//
// The range must not overlap one already lent (kExists), and must be returned before the
// reservation is released, since the library's handle keeps it alive and a call through it after
// the range is reused would reach the wrong memory. munmap there frees the pages but never the
// reservation. See library/README.md#the-c-library.
inline SystemCallError lendReservation(VmarHandle vmar, uintptr_t start, size_t size) {
  return static_cast<SystemCallError>(
      __desktop_reservationLend(static_cast<uint64_t>(vmar), start, size));
}

// Takes back the range lent at `start`, closing the library's handle to it. kNotFound if none was.
inline SystemCallError returnReservation(uintptr_t start) {
  return static_cast<SystemCallError>(__desktop_reservationReturn(start));
}

// The handle to the lent range holding all of [start, start + size), which the library keeps;
// kOutOfBounds if no one range holds it.
inline SystemCallError lentReservation(uintptr_t start, size_t size, VmarHandle *vmar) {
  return static_cast<SystemCallError>(__desktop_reservationFind(start, size, vmar));
}
} // namespace desktop::base
