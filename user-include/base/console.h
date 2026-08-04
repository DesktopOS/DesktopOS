/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console output
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Writes to the console. The number of bytes written is stored through `written` when one is given,
// and can be short. Output is interleaved correctly with printf: both go through the same C library
// stream.
//
// Over the C library rather than over the system call, so the error is the C library's errno rather
// than one the kernel chose; SystemCallError is what it is spelled as either way, which is the
// point of a program seeing one convention.
SystemCallError write(const void *buffer, size_t length, size_t *written = nullptr);

// Writes a null terminated string, not including the terminator.
SystemCallError write(const char *text, size_t *written = nullptr);
} // namespace desktop::base
