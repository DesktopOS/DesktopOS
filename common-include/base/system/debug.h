/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Debug port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Writes diagnostics to the kernel debug port without requiring special rights.
// `written` may be short if only part of the buffer is mapped. Libraries use this
// when Logger is unavailable; ordinary program output uses streams instead.
// See services/output.md.
SystemCall SystemCallError debugWrite(const void *buffer, size_t length, size_t *written);

// Stops the kernel drawing diagnostics into the firmware framebuffer, for a caller about to draw
// there itself (two writers on one scanout produce garbage). One-way and unprivileged: the worst a
// caller can do is silence a debugging aid it could also have flooded. Panics still draw, since no
// user space remains then.
//
// Does nothing where diagnostics do not go to a framebuffer.
SystemCall SystemCallError debugConsoleRelease();
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
