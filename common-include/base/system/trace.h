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

// Sets what the kernel traces, answering through `previous` with what it traced before. The bits
// are desktop::TraceCategory, one per category, as kTraceAllCategories describes.
//
// The kernel's own records are the ones no program can produce: which thread each processor is
// running, and what a page fault cost. A program's own records need none of this -- they go in a
// buffer of its own and are turned on by DESKTOP_TRACE. See library/trace.md.
//
// Answering with the previous value is what lets a caller scope tracing to a region it is
// measuring and put back whatever it found.
//
// Ungated by any right, on the same argument as debugWrite: what runs on this machine is not a
// secret from the machine, and a measurement grants nothing. The first call to turn anything on
// allocates a buffer per processor.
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

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
