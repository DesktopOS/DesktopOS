/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Writes to the console. The number of bytes written is stored through `written`, and can be short
// if only part of the buffer was mapped. The descriptor must be 1 or 2 -- there is no descriptor
// table yet, and both go to the same console -- and anything else is kBadFile.
SystemCall SystemCallError write(long descriptor, const void *buffer, size_t length,
                                 size_t *written);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
