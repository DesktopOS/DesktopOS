/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console output
 *   Desktop Base Library
 **********************************************************/
#pragma once

namespace desktop::base {

// Writes to the console. The result is the number of bytes written, which can be short if only part
// of the buffer was mapped, or a negative SystemCallError from <desktop/syscall.h>.
long write(const void *buffer, unsigned long length);

// Writes a null terminated string, not including the terminator.
long write(const char *text);
} // namespace desktop::base
