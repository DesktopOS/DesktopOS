/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   String routines
 *   Desktop Base Library
 **********************************************************/
#pragma once

// Lengths are unsigned long rather than size_t throughout this library: user space links no C
// library, so there is no header to get the type from and nothing to agree with about it.

namespace desktop::base {

// The length of a null terminated string, not counting the terminator.
unsigned long stringLength(const char *text);
} // namespace desktop::base
