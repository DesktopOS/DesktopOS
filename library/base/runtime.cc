/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process startup
 *   Desktop Base Library
 **********************************************************/
#include <base/process.h>

// The step between the entry point and the program. It is separate from _start because that is
// assembly with no return address on its stack, so the exit has to happen somewhere the result of
// main is in hand.
//
// main takes no arguments: the kernel starts a thread with a bare stack and zeroed registers, so
// there is no argument vector, environment or auxiliary vector to pass on. Building those, and
// running .init_array, belongs here when they exist.
extern "C" [[noreturn]] void startProcess() { desktop::base::exit(main()); }
