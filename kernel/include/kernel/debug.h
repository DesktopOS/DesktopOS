/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/types.h>

// Both forms name the arguments, and the one that is compiled out never reaches them: `if (false)`
// is a branch the optimiser removes and the compiler still type-checks.
//
// That is what makes the two builds compile the same code. A macro that expanded to nothing left
// every argument unreferenced, so a variable only a DbgPrintf read was an unused variable in a
// build without DBG -- and with warnings as errors, a build without DBG did not compile at all.
// It also left the arguments unparsed there, so a mistake inside one was a mistake only one of the
// two builds could find.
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

// Writes text to the debug port as it stands, with no filename, line number or trailing newline.
//
// The whole buffer goes out under one lock, which is what keeps four processors from interleaving
// mid-character. Every byte the system says about itself passes through here: kernel printf, the
// ACPICA traces, DbgPrintf, and a log line from user space by way of the debugWrite system call.
// What a program prints does not -- that goes to a console. See services/output.md.
//
// Not compiled out without DBG, though DbgPrintf is. Emitting a byte is something a panic and a log
// both need to be able to do; tracing by file and line is the debugging aid.
void debugWrite(const char *buffer, size_t length);

// What a panic prints on. It takes no locks, allocates nothing, and consults no state that the
// fault might have been raised in the middle of changing -- the machine it is running on may be in
// any condition at all, and a panic that cannot report itself is worth less than the fault that
// caused it.
//
// The same port as everything else, because a panic is a log: it is the system talking about itself
// at the highest level there is. It reaches the framebuffer console too, and unlike ordinary output
// it does so even after a display driver has taken the display -- see kernel/console.h.
void panicWrite(const char *message);
} // namespace desktop

namespace desktop::kernel {
// The one character a board's debug port takes, and the only part of debug output a machine
// supplies. Everything above it -- newline translation, the DbgPrintf prefix, the lock -- is the
// same everywhere and lives in kernel/kernel/debug.cpp.
//
// It takes no locks and waits for nothing, because a panic calls it directly.
void machineDebugPut(char c);
} // namespace desktop::kernel
