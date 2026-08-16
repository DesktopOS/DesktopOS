/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <stdint.h>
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

// The auxiliary vector tags carrying the values of the handles a process was created holding. They
// are this system's own and not ones the System V ABI assigns, which is why they are far above the
// range that specification numbers: a C library reading an auxiliary vector it does not recognise a
// tag in skips it, so an entry nobody here reads costs nothing anywhere.
//
// A loader writes them, having been told what each handle is called in the process it is building
// by the processCreate that put it there. There is nowhere else they could be said: the values mean
// nothing in the loader's own table, and the process they mean something to does not exist yet when
// the loader is holding them.
inline constexpr uintptr_t kAuxBootstrap = 0x1000;
inline constexpr uintptr_t kAuxProvider = 0x1001;

// The channel a process was started with, or an invalid handle if it was started with none.
//
// It is the whole of what a program is given to begin with, and everything else it is ever given
// arrives over it: a handle table is reachable only by the process it belongs to, so the one handle
// that was put there before the process ran is the only thing that can bring in a second.
//
// Invalid is what the first process sees. The kernel starts that one, and the kernel hands out no
// handles -- a program that finds nothing here is the one at the bottom, which has to build what it
// needs out of the reserved handles instead.
ChannelHandle bootstrapChannel();

// The channel a service was started to answer on, or an invalid handle for a program that is not
// one.
//
// A service is a program some manifest declared, and it is started because somebody opened one of
// the names that manifest gave it. This is where those callers arrive: the loader speaks Provider
// on it and says connect once per caller, each carrying that caller's own channel.
//
// Separate from the bootstrap channel because the two run in opposite directions. On that one this
// process is the client and asks for things; on this one it is the service and is asked. One
// channel cannot be both without both ends being both, which is a protocol nobody would want to
// write down.
ChannelHandle providerChannel();
} // namespace desktop::base
