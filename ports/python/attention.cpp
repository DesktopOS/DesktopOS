/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Signals between bytecodes
 *   Python port
 **********************************************************/
#include <base/signal.h>

// The attention thread, for main.c, which is C. CPython's handler for SIGINT and the rest only
// marks the signal and wakes the interpreter, which is safe on any thread, and the interpreter
// runs the Python handler, or raises KeyboardInterrupt, at its next check.
extern "C" void desktop_python_attend() { (void)desktop::base::startAttentionThread(); }
