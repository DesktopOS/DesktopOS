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

// Stops the kernel drawing its diagnostics into the firmware's framebuffer, for whoever is about to
// draw there instead: two writers to one scanout produce neither picture. One way, and needing no
// special authority -- the worst a caller achieves is silencing a debugging aid it could equally
// have flooded. A panic draws whatever this said, there being no user space left by then.
//
// Does nothing on a machine whose diagnostics go somewhere other than a framebuffer.
SystemCall SystemCallError debugConsoleRelease();
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
