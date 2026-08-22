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
// This is how console output is mirrored: a screen's worth of text reaches the port the way it was
// written rather than as one DbgPrintf line per character.
//
// The whole buffer goes out under one lock, which is what keeps four processors from interleaving
// mid-character. Every byte the system emits passes through here.
void debugWrite(const char *buffer, size_t length);
} // namespace desktop

namespace desktop::kernel {
// The one character a board's debug port takes, and the only part of debug output a machine
// supplies. Everything above it -- newline translation, the DbgPrintf prefix, the lock -- is the
// same everywhere and lives in kernel/kernel/debug.cpp.
//
// It takes no locks and waits for nothing, because a panic calls it directly.
void machineDebugPut(char c);
} // namespace desktop::kernel
