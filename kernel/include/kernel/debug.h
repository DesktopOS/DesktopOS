/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/intrusive_ptr.hpp>
#include <desktop/types.h>

namespace desktop::kernel {
class Pageset;
} // namespace desktop::kernel

// Both variants reference their arguments; the compiled-out one uses `if (false)`, which the
// optimizer removes but the compiler still type-checks.
//
// So both builds compile the same code: a macro expanding to nothing would leave variables only a
// DbgPrintf reads unused in non-DBG builds (an error with warnings as errors), and would leave the
// arguments unparsed, so a mistake in them would only be caught by one build.
#ifdef DBG
#define DbgPrintf(...)                                                                             \
  do {                                                                                             \
    debugPrintf(__FILE__, __LINE__, __VA_ARGS__);                                                  \
  } while (false)
#else
#define DbgPrintf(...)                                                                             \
  do {                                                                                             \
    if (false) {                                                                                   \
      debugPrintf(__FILE__, __LINE__, __VA_ARGS__);                                                \
    }                                                                                              \
  } while (false)
#endif

namespace desktop {
void breakpoint();
void debugPrintf(const char *filename, int line, const char *message, ...)
    __attribute__((format(printf, 3, 4)));

// A line in every build, unlike DbgPrintf, for what someone running a production system needs to
// see in its log, such as a program ended by a fault or the out-of-memory killer, or a processor
// feature a fault may depend on. No file and line prefix; the message says what happened. See
// services/output.md.
void reportPrintf(const char *message, ...) __attribute__((format(printf, 1, 2)));

// Writes text to the debug port as is, without filename, line number or trailing newline.
//
// The whole buffer is written under one lock, so processors do not interleave mid-character.
// Everything the system logs passes through here: kernel printf, ACPICA traces, DbgPrintf, and
// user-space log lines via the debugWrite system call. Program output goes to a terminal instead;
// see services/output.md.
//
// Present without DBG, unlike DbgPrintf: panics and logs both need it.
void debugWrite(const char *buffer, size_t length);

// Whether debugWrite's text goes to the debug port, as it does until this is called, or only to the
// ring and the console. A panic's always goes to the port. For the `serial` boot option.
void debugUsePort(bool use);

// Copies up to `capacity` of the most recent bytes debugWrite kept, from `position` of everything
// written since boot. `start` receives the position of the first byte copied, later than `position`
// if those bytes were overwritten. Returns how many were copied. Takes debugWrite's lock, so the
// copy is consistent; see debugLogRead in common-include/base/system/debug.h.
size_t debugLogCopy(uint64_t position, char *buffer, size_t capacity, uint64_t &start);

// Moves the text debugWrite keeps into `region`, `size` bytes of memory that a warm reset leaves as
// it is and the next boot finds again, which the machine's startup calls once the heap is up.
// Whatever an earlier boot left there is first copied out for debugPreviousLog. From then on every
// write, a panic's included, is written back to memory as it is made. See
// kernel/boot.md#the-kept-log.
//
// Too small a region, or none, is ignored. A machine that never calls this keeps its text where a
// reset loses it.
//
// `fallback` is the end of the last boot's log from somewhere else, `fallbackLength` bytes, oldest
// first: on the PC, what its panic wrote to firmware variables. It becomes the last boot's log only
// where `region` holds none, as after a reset that did not keep memory. Returns whether it did.
bool debugKeepLog(void *region, size_t size, const char *fallback = nullptr,
                  size_t fallbackLength = 0);

// Copies up to `capacity` bytes of the ring into `buffer`, oldest first, ending `skip` bytes before
// the newest; returns how many. Takes no lock, for a panic, which calls it once the other
// processors have stopped.
size_t debugRingTail(char *buffer, size_t capacity, size_t skip);

// What the last boot wrote, oldest byte first, as debugKeepLog found it: a pageset of `length`
// bytes, or null if there was none.
boost::intrusive_ptr<kernel::Pageset> debugPreviousLog(size_t &length);

// Output for panics. Takes no locks, allocates nothing, and reads no state the fault might have
// been modifying, since the machine may be in any condition.
//
// Uses the same port as everything else, and also the framebuffer console, even after a display
// driver has taken the display; see kernel/console.h.
void panicWrite(const char *message);
} // namespace desktop

namespace desktop::kernel {
// Writes one character to the board's debug port, the only debug output function a machine
// provides. Newline translation, the DbgPrintf prefix and the lock are common, in
// kernel/kernel/debug.cpp.
//
// Takes no locks and never waits, since panic calls it directly.
void machineDebugPut(char c);
} // namespace desktop::kernel
