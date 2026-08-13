/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stdlib.h>

// The program's entry point, as crt1.S refers to it. It is declared here, rather than left to each
// program to write as it likes, because -ffreestanding tells the compiler that main is an ordinary
// function: it gets none of the special treatment a hosted implementation gives it, including being
// left unmangled. So the library and the program have to be given the same signature to agree on.
//
// The parameters are the ones the C library passes: the argument count, the argument vector and the
// environment. They are spelled out rather than left off because a definition whose parameters do
// not match this declaration is a different function to C++ -- it is mangled, the extern "C" does
// not reach it, and the link fails on an undefined main. A program that wants none of the three
// still writes them, leaving the names off.
extern "C" int main(int argc, char *argv[], char *envp[]);

namespace desktop::base {

// Destroys the calling process with the given exit code and does not return. A program that returns
// from main is exited with its return value, so calling this is only needed to leave from somewhere
// else. Runs atexit handlers and flushes the C library's buffers on the way out.
//
// Over the C library's exit rather than over the system call: exiting through the trap directly
// would discard both the atexit handlers and whatever printf still has buffered.
[[noreturn]] inline void exit(long code) { ::exit(static_cast<int>(code)); }
} // namespace desktop::base
