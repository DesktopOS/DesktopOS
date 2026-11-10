/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Enables trace categories by bitmask and returns the previous mask for restoration.
// The first enable allocates per-CPU buffers. This call requires no special authority.
// See library/trace.md for record formats and capture tools.
SystemCall SystemCallError traceControl(uint64_t categories, uint64_t *previous);

// Writes every processor's buffer to the debug port and empties them. Distinct from
// base::traceFlush, which drains the calling program's own records without entering the kernel.
//
// Kernel trace paths never flush: a flush takes the port lock and writes kilobytes through an
// emulated device, which inside the scheduler would distort the measurement. So the buffers are
// large and drain on request, at the end of a measurement, and overflow is counted and reported.
SystemCall SystemCallError traceFlushKernel();

// What traceFlushKernel would write, copied into `buffer` instead: as many whole lines as fit in
// *length bytes, which it sets to the bytes written, removing them from the kernel's buffers. Each
// call takes what the last left, then what was recorded until it was made, so a reader calls until
// it is given nothing, which it is once recording has stopped. `name` first records the name of
// every live process and the objects each has placed, as traceFlushKernel does, which samples are
// read by; a reader passes it on its first call.
//
// Requires kReadLog on system: the records say what every program runs, and the same lines reach
// the log through traceFlushKernel. See library/trace.md#sampling-a-running-system.
SystemCall SystemCallError traceReadKernel(SystemHandle system, bool name, void *buffer,
                                           size_t *length);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/trace.calls.h>
