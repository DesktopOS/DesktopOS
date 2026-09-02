/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/vmar.h>
#include <desktop/export.h>
#include <stddef.h>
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

// The three streams a program starts with. 0x1002 is the module table and 0x1003 is the System
// handle, which is why these begin where they do.
//
// Each is a channel speaking Stream -- see services/console/console.capnp -- or an invalid handle
// for a process nobody chose one for, which then opens the console itself. That is what makes the
// common case cost whoever built the process nothing, and it is what makes redirection a matter of
// handing over a different channel rather than of a mode somewhere.
inline constexpr uintptr_t kAuxStandardIn = 0x1004;
inline constexpr uintptr_t kAuxStandardOut = 0x1005;
inline constexpr uintptr_t kAuxStandardError = 0x1006;

// The channel a process was started with, or an invalid handle if it was started with none.
//
// It is the whole of what a program is given to begin with, and everything else it is ever given
// arrives over it: a handle table is reachable only by the process it belongs to, so the one handle
// that was put there before the process ran is the only thing that can bring in a second.
//
// Invalid is what the first process sees. The kernel starts that one with system authority but no
// channel -- a program that finds nothing here is the one at the bottom, which has to build its
// communication graph out of the reserved handles instead.
Export ChannelHandle bootstrapChannel();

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
Export ChannelHandle providerChannel();

// The streams this process was created holding, or invalid handles for one that was given none.
//
// A program does not usually ask: the C library's descriptors 0, 1 and 2 are built on these, and
// writing to one is what printf does. What asks is whatever wants to know where its output is
// actually going -- and whatever is about to hand one on to a process it is building.
Export ChannelHandle standardOutChannel();
Export ChannelHandle standardErrorChannel();
Export ChannelHandle standardInChannel();

// The two the start-up archive calls and nothing else does. A program is entered through one of
// library/base/mlibc/entry.cpp and mlibc/dynamic.cpp, and each hands the initial stack here before
// anything can ask a question above: the six accessors read what this recorded, and the loader's
// module table is the one other thing on that stack, which dynamic.cpp asks for by tag.
//
// Six accessors in libbase rather than in whichever of the two start-up files ran, because a
// definition living only inside the program image is not one libbase-cpp.so can resolve -- and
// because the two files carried a copy each of the same six before this.
Export void recordProcessHandles(uintptr_t *entryStack);
Export uint64_t auxiliaryValue(uintptr_t *entryStack, uintptr_t tag);

// Authority over system-wide operations granted when this process was built, or an invalid handle
// when its service manifest granted none. The kernel gives the initial Loader the all-rights root;
// every other value is a narrowed handle the Loader installed at process creation.
Export SystemHandle systemHandle();

class ProcessRef;

// A process this holds the last word on. Closing it does not end the process: it gives up the
// ability to name one, and a process that nothing names any more is gone once it has ended. Nothing
// owns the process it is running in, which is kCurrentProcess.
using Process = Owned<ProcessRef>;

// Declared here and defined below the class, since holding a Process by value is what needs one to
// be a complete type.
struct NewProcess;

// A process, which is a handle table and an address space with nothing in it. Putting an image and
// a thread into one is what <base/vmar.h> and <base/thread.h> are for -- loading a program is a
// program rather than part of the kernel.
class ProcessRef : public ObjectRef<ProcessTag, ProcessRef> {
public:
  using ObjectRef::ObjectRef;

  // Ends it with the given code, without waiting for it to be gone: the threads being terminated
  // have to run again to unwind whatever they are in the middle of. A caller that needs to know it
  // is over follows this with waitAsync on a port.
  //
  // Terminating a process that has already ended is a success and does not change the code it ended
  // with.
  void terminate(long code) const { check(processTerminate(handle_, code)); }

  // The code it ended with, which stays available for as long as a handle names it. A process that
  // is still running is NotReadyException.
  long exitCode() const {
    long code = 0;
    check(processGetExitCode(handle_, &code));

    return code;
  }

  // The same, answering false while it is still running rather than raising -- which is what a
  // caller polling for the end of one wants, there being no call that waits for it.
  bool tryExitCode(long *code) const {
    auto error = processGetExitCode(handle_, code);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

  // A process with nothing in it but the handles given, each of which must carry kTransfer and is
  // moved into the new process's table -- the caller does not hold them afterwards. On return each
  // entry is the value that handle has there, which is a number only the new process can use, and
  // which the auxiliary vector on the stack it is built with is how it is told.
  //
  // `name` is what it is called in diagnostics. It is not a path and need not be unique.
  static NewProcess create(const char *name, size_t nameLength, Handle *handles = nullptr,
                           size_t count = 0);
};

// What processCreate made, which is both halves of a process that does not run yet. They come back
// together because a process cannot be built without its address space, so there is no useful
// moment between having one and having the other.
struct NewProcess {
  Process process;
  AddressSpace space;
};

inline NewProcess ProcessRef::create(const char *name, size_t nameLength, Handle *handles,
                                     size_t count) {
  ProcessHandle process;
  AddressSpaceHandle space;
  check(processCreate(name, nameLength, handles, count, &process, &space));

  return NewProcess{Process(process), AddressSpace(space)};
}
} // namespace desktop::base
