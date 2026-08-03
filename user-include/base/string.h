/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   String routines
 *   Desktop Base Library
 **********************************************************/
#pragma once

// Lengths are unsigned long rather than size_t throughout this library, so that a program can
// include this header without also including <stddef.h>. On this target the two are the same type.

namespace desktop::base {

// The length of a null terminated string, not counting the terminator.
unsigned long stringLength(const char *text);
} // namespace desktop::base
