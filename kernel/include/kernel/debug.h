/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/types.h>

#ifdef DBG
#define DbgPrintf(...) debugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
#define DbgPrintf(...)
#endif

namespace desktop {
void breakpoint();
void debugPrintf(const char *filename, int line, const char *message, ...);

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
// at the highest level there is. It had a second destination on the PC, a white on red banner
// painted into VGA text mode, and that went when the display became user space's to own.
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
