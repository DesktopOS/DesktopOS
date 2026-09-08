/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Tracing system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Enables trace categories by bitmask and returns the previous mask for restoration.
// The first enable allocates per-CPU buffers. This call requires no special authority.
// See library/trace.md for record formats and capture tools.
SystemCall SystemCallError traceControl(uint64_t categories, uint64_t *previous);

// Writes every processor's buffer to the debug port and empties them. Named apart from
// base::traceFlush, which drains the calling program's own records and never enters the kernel.
//
// Nothing on a kernel trace path flushes: a flush takes the port's lock and writes kilobytes
// through an emulated device, and doing that from inside the scheduler would distort what is being
// measured. So the buffers are large and they drain when a caller asks -- at the end of whatever it
// was measuring. What did not fit is counted and reported rather than passed over.
SystemCall SystemCallError traceFlushKernel();
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
