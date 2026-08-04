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
#include <stddef.h>
#include <stdint.h>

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
SystemCallError processVmar(VmarHandle *vmar);

// Anonymous, zeroed memory out of that reservation, which is where the C library's heap and every
// thread control block come from.
//
// requestedStart is a page aligned address to place it at, or zero to let the system choose. Pages
// are produced as they are touched, so a region larger than the memory behind it costs only the
// addresses until it is used.
SystemCallError allocate(uintptr_t requestedStart, size_t size, uintptr_t *start);

// Gives a range from allocate back. Part of it that is already free is not an error.
SystemCallError release(uintptr_t start, size_t size);
} // namespace desktop::base
