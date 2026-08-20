/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The reservation is process wide, so the one thing here that cannot be inline is the function that
// makes it: a copy of that state per caller would be a second terabyte of addresses and a heap that
// disagreed with the C library's about where memory comes from. It is exported with C linkage for
// the reason the system calls are.
extern "C" Export long __desktop_processVmar(void *vmar);

namespace desktop::base {

// The reservation this process allocates out of.
//
// It is made on the first call rather than at startup. The C library asks for memory before a
// program's own code runs, so there is no earlier point to make it from, and a program that never
// allocates never reserves anything.
//
// One reservation is shared by everything in the process, so the handle belongs to the base library
// and must not be closed. A program wanting a reservation of its own -- to place something at a
// known address, or to release the whole of it at once -- reserves one with vmarReserve.
inline SystemCallError processVmar(VmarHandle *vmar) {
  return static_cast<SystemCallError>(__desktop_processVmar(vmar));
}

// The same reservation as a VmarRef, for a program working in the convention of <base/object.h>.
//
// A reference and never a Vmar, for the reason kCurrentProcess is never a Process: the handle is
// the base library's and closing it would take the C library's heap with it. It carries no extent,
// the call reporting none.
inline VmarRef processVmar() {
  VmarHandle vmar;
  check(processVmar(&vmar));

  return VmarRef(vmar);
}

// Anonymous, zeroed memory out of that reservation, which is where the C library's heap and every
// thread control block come from. Protection is both how the new memory may be reached and the
// immutable ceiling for later calls to protect.
//
// requestedStart is a page aligned address to place it at, or zero to let the system choose. Pages
// are produced as they are touched, so a region larger than the memory behind it costs only the
// addresses until it is used.
inline SystemCallError allocate(uintptr_t requestedStart, size_t size, MemoryPermissions protection,
                                uintptr_t *start) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess
             ? result
             : vmarAlloc(vmar, requestedStart, size, static_cast<long>(protection), start);
}

// Gives a range from allocate back. Part of it that is already free is not an error.
inline SystemCallError release(uintptr_t start, size_t size) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess ? result : vmarFree(vmar, start, size);
}

// Changes the protection of memory returned by allocate without exceeding the protection it was
// allocated with.
inline SystemCallError protect(uintptr_t start, size_t size, MemoryPermissions protection) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return result != SystemCallError::kSuccess
             ? result
             : vmarProtect(vmar, start, size, static_cast<long>(protection));
}
} // namespace desktop::base
