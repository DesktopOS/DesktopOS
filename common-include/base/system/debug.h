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
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/debug.calls.h>
