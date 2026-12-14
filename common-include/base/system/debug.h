/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Debug port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop {
// How debugHang stops a processor.
enum class Hang : uint32_t {
  // Spins at dispatch level, where timer interrupts still arrive but nothing is scheduled.
  kDispatch = 0,

  // Spins with every interrupt masked.
  kInterrupts = 1,

  // Recurses in the kernel, on the calling thread, until its kernel stack overflows. Never returns.
  kStack = 2,

  // Stops nothing now: the kernel reports every thread and panics unless a call with this or
  // kUnwatch comes within 30 seconds, or the calling process ends first. For a machine whose user
  // space stops while the kernel runs.
  kWatch = 3,

  // Ends what kWatch started.
  kUnwatch = 4,
};
} // namespace desktop

namespace desktop::base {

// Writes diagnostics to the kernel debug port without requiring special rights.
// `written` may be short if only part of the buffer is mapped. Libraries use this
// when Logger is unavailable; ordinary program output uses streams instead.
// See services/output.md. A write of up to 2 KB reaches the port whole, never cut
// by another processor's, which trace lines depend on (library/trace.md).
SystemCall SystemCallError debugWrite(const void *buffer, size_t length, size_t *written);

// Stops the kernel drawing diagnostics into the firmware framebuffer, for a caller about to draw
// there itself (two writers on one scanout produce garbage). One-way and unprivileged: the worst a
// caller can do is silence a debugging aid it could also have flooded. Panics still draw, since no
// user space remains then.
//
// Does nothing where diagnostics do not go to a framebuffer.
SystemCall SystemCallError debugConsoleRelease();

// Copies text the kernel kept of what was written to the debug port, starting at byte `position`
// of everything written since boot. The kernel keeps the most recent 1 MB.
//
// `length` is in and out (see systemcall.h): on return, how many bytes were copied, fewer than the
// capacity only when the copy reached the newest byte. A capacity of zero copies nothing but still
// reports `start`. `start` receives the position of the first byte copied, which is later than
// `position` when the bytes between were overwritten. A caller continues from `start + length`.
// Carriage returns the port adds before newlines are not kept.
//
// Requires kReadLog on system, since the text holds every program's log lines.
SystemCall SystemCallError debugLogRead(SystemHandle system, uint64_t position, void *buffer,
                                        size_t *length, uint64_t *start);

// Gives a read-only pageset holding the text the last boot kept, oldest byte first, and its length
// in bytes through `length`. On a PC the kernel keeps its text in memory the loader finds again on
// the next boot, so after a warm reset this holds the end of the boot before, up to 1 MB, including
// a panic's report. See kernel/boot.md#the-kept-log.
//
// Returns kNotFound if there is none: after a cold start, on firmware that clears memory, or on a
// machine whose loader keeps no log. Requires kReadLog on system, as debugLogRead does.
SystemCall SystemCallError debugPreviousLog(SystemHandle system, PagesetHandle *pageset,
                                            size_t *length);

// Stops a processor for good, as a kernel fault could, so the watchdogs can be tested: the lockup
// watchdog must notice and panic, and the hardware watchdog then reset the machine. The processor
// is the highest-numbered one that is not the caller's, where there is one. kStack instead
// overflows the caller's own kernel stack, which panics at once. See kernel/watchdog.md.
//
// Refused with kAccessDenied unless the boot command line has debughang=1, since any program could
// otherwise stop the machine. Returns kInvalid for an unknown kind, and kSuccess once the processor
// has been asked to stop.
SystemCall SystemCallError debugHang(desktop::Hang kind);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/debug.calls.h>
