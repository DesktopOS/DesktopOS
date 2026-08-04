/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support functions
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

// Writes text to the serial port as it stands, with no filename, line number or trailing newline.
// This is how console output is mirrored: a screen's worth of text reaches the port the way it was
// written rather than as one DbgPrintf line per character.
void debugWrite(const char *buffer, size_t length);
} // namespace desktop
