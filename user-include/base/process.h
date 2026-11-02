/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/exception.h>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/vmar.h>
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

// The program's entry point, as crt1.S calls it. Declared here because the tree compiles
// -ffreestanding, which treats main as an ordinary function, without the hosted special treatment,
// including not being left unmangled, so the library and program must agree on the signature.
//
// The parameters are what the C library passes: argument count, argument vector and environment.
// They must be spelled out: a definition with different parameters is a different, mangled function
// the extern "C" does not reach, and the link fails on an undefined main. Programs not using them
// omit the names.
//
// Programs built with the SDK are hosted (see library/sdk.md), where main is already the C
// library's entry point and declaring it extern "C" is an error.
#if !__STDC_HOSTED__
extern "C" int main(int argc, char *argv[], char *envp[]);
#endif

namespace desktop::base {

// Ends the calling process with the given exit code; does not return. Returning from main does the
// same with its return value, so this is only needed elsewhere. Runs atexit handlers and flushes C
// library buffers.
//
// Uses the C library's exit rather than the system call, which would skip atexit handlers and lose
// buffered printf output.
[[noreturn]] inline void exit(long code) { ::exit(static_cast<int>(code)); }

// Auxiliary vector tags carrying the handles a process was created with. They are this system's
// own, numbered well above the System V range; C libraries skip tags they do not recognize.
//
// The loader writes them, using the values processCreate reported for the new process. There is
// nowhere else to pass them: the values mean nothing in the loader's table, and the process they
// are for does not yet run.
inline constexpr uintptr_t kAuxBootstrap = 0x1000;
inline constexpr uintptr_t kAuxProvider = 0x1001;

// The three standard streams. 0x1002 is the module table and 0x1003 the System handle, hence where
// these start.
//
// Each is a channel speaking Stream (see services/terminal/terminal.capnp), or invalid if none was
// chosen, in which case the process writes to the debug port unless it was given a ring for the
// stream instead (below). Redirection is just passing a different channel. See
// services/output.md#standard-streams.
inline constexpr uintptr_t kAuxStandardIn = 0x1004;
inline constexpr uintptr_t kAuxStandardOut = 0x1005;
inline constexpr uintptr_t kAuxStandardError = 0x1006;

// A standard stream given as one end of a pipe or a pseudoterminal instead of a channel: the pages,
// then the end's event (see <base/pipe.h> and <base/pseudoterminal.h>). Both or neither.
inline constexpr uintptr_t kAuxStandardInRing = 0x1007;
inline constexpr uintptr_t kAuxStandardOutRing = 0x1008;
inline constexpr uintptr_t kAuxStandardErrorRing = 0x1009;
inline constexpr uintptr_t kAuxStandardInRingEvent = 0x100a;
inline constexpr uintptr_t kAuxStandardOutRingEvent = 0x100b;
inline constexpr uintptr_t kAuxStandardErrorRingEvent = 0x100c;

// The handles a launcher gave the process beyond its streams: the address of a table of
// StartupHandleEntry on the initial stack, and how many entries it has. See takeStartupHandle.
inline constexpr uintptr_t kAuxStartupHandles = 0x100d;
inline constexpr uintptr_t kAuxStartupHandleCount = 0x100e;

// 0x100f and 0x1010 are the first thread's stack, kAuxStack and kAuxStackSize in
// <base/system/process.h>, which the kernel writes too, and 0x1011 the image channel, kAuxImage in
// <base/module.h>.

// One entry of that table, as the Loader writes it. A taken entry's handle is zero.
struct StartupHandleEntry {
  uint64_t id;
  uint64_t handle;
};

// The most handles one launch gives a process, which the Loader enforces. Below what a launch
// message can carry beside its other handles (base::rpc::kMaxMessageHandles).
inline constexpr size_t kMaxStartupHandles = 32;

// Identifiers at and above this are the system libraries' own. A program's own identifiers are
// below it.
inline constexpr uint32_t kSystemStartupHandles = 0x80000000;

// The system's identifier for the descriptors posix_spawn placed above standard error: a channel
// holding them as messages framed the way a local socket passes descriptors, which the child's
// descriptor table reads when it is first used (see <base/spawn.h>).
inline constexpr uint32_t kDescriptorsStartupHandle = kSystemStartupHandles;

// The system's identifier for the intent an opened program is given: a channel holding one
// message, which desktop::open::takeIntent (<open/intent.h>) reads.
inline constexpr uint32_t kIntentStartupHandle = kSystemStartupHandles | 0x40000000;

// The system's identifier for a crash given to a debugger to look at: a channel holding one
// message, a CrashHandoff with the exception and the process, as a crash handler is given them
// (Loader.setCrashHandler), which can read the process but not resume or change it. The crash
// reporter gives lldb-server one for `--attach`; see services/crashreporter.md#debugging-a-crash.
inline constexpr uint32_t kCrashStartupHandle = kSystemStartupHandles | 0x20000000;

// The body of a kCrashStartupHandle message: the exception's report, and the program's entry point,
// zero if it is not known, which a debugger places the program by. The process's own memory need
// not hold its ELF header, since inspection reads no page the process has not been given.
struct CrashHandoff {
  ExceptionReport report;
  uint64_t entry;
};

// The channel the process was started with, or an invalid handle if none.
//
// This is everything a program starts with; everything else arrives over it, since only the process
// can reach its own handle table.
//
// The first process gets an invalid handle: the kernel starts it with system authority but no
// channel, so it builds its communication from the reserved handles instead.
//
// Never read: it only accepts ServiceRegistry.connect, which does not reply. Use
// <base/registry.h>, which connects a private channel for each caller.
Export ChannelHandle bootstrapChannel();

// The channel a service answers on, or an invalid handle for a program that is not a service.
//
// A service is a program declared by a manifest, started because something opened one of the names
// the manifest gave it. Callers arrive here: the loader speaks Provider on it and sends connect
// once per caller, each with that caller's channel.
//
// Separate from the bootstrap channel because they run in opposite directions: on that one this
// process is the client, on this one the server.
Export ChannelHandle providerChannel();

// The image channel the Loader gives reservation handles on (see kAuxImage in <base/module.h>), or
// an invalid handle for a process it did not start. Read by the base library's protect, which owns
// what it holds; nothing else should read it.
Export ChannelHandle imageChannel();

// A handle the launcher gave this process under `id` (Loader.launch's `handles`), or an invalid
// handle if it gave none or it has been taken already. Each is taken once, and the caller then owns
// it; one nobody takes stays open for the life of the process. See
// library/loader.md#handles-at-launch.
//
// Safe from any thread: two calls for one identifier never both receive the handle.
Export Handle takeStartupHandle(uint32_t id);

// The identifiers of the startup handles not yet taken, in the order the launcher gave them. Fills
// at most `capacity` of `ids` and returns how many there are in all.
Export size_t startupHandleIds(uint32_t *ids, size_t capacity);

// The streams this process was created with, or invalid handles if none.
//
// Programs rarely need these: the C library's descriptors 0, 1 and 2 are built on them. They are
// for code that needs to know where output actually goes, or that passes a stream to a process it
// is building.
Export ChannelHandle standardOutChannel();
Export ChannelHandle standardErrorChannel();
Export ChannelHandle standardInChannel();

// A standard stream (0, 1 or 2) this process was given as a pipe or pseudoterminal end, or invalid
// handles if it was given a channel or nothing.
//
// The C library's descriptor table takes both handles over when it starts, as descriptor 0, 1 or 2
// on the ring, and they are closed with that descriptor. Pass the end on with
// FileOperations.ringEnd on the descriptor, not with these.
struct StandardRing {
  PagesetHandle pages;
  EventHandle event;
};
Export StandardRing standardRing(int stream);

// Called only by the startup code. A program is entered through library/base/mlibc/entry.cpp or
// mlibc/dynamic.cpp, and each passes the initial stack here first; the accessors above read what
// this records, and dynamic.cpp reads the loader's module table from the same stack by tag.
//
// The accessors are in libbase rather than the startup files because a definition inside the
// program image cannot be resolved by libbase-cpp.so.
Export void recordProcessHandles(uintptr_t *entryStack);
Export uint64_t auxiliaryValue(uintptr_t *entryStack, uintptr_t tag);

// System-wide authority granted when this process was built, or an invalid handle if its manifest
// granted none. The kernel gives the initial Loader the all-rights handle; every other is a
// narrowed handle the Loader installed.
Export SystemHandle systemHandle();

// AT_HWCAP and AT_HWCAP2 from this process's auxiliary vector: the instruction set extensions it
// may use, in Linux's encoding for the architecture. See processorCapabilities in the kernel.
Export uint64_t hardwareCapabilities();
Export uint64_t hardwareCapabilities2();

// The first thread's stack, from kAuxStack and kAuxStackSize: its lowest address and its size, or
// zeros if the loader gave neither. Other threads' stacks are the C library's, and
// pthread_getattr_np reports both kinds.
struct InitialStack {
  uintptr_t base;
  size_t size;
};
Export InitialStack initialStack();

// Where the Loader found this program, from AT_EXECFN: /Desktop/Apps/Settings, or
// /User/Apps/Doom/Doom for a program in a bundle, which is how a bundle finds what was installed
// beside its program. The first process, which the kernel starts, gets the name it was started by.
// Empty if there is none.
Export const char *programPath();

class ProcessRef;

// An owned process handle. Closing it does not end the process; it only drops this reference, and
// an ended process nothing refers to is gone. The current process (kCurrentProcess) has no owner.
using Process = Owned<ProcessRef>;

// Declared here and defined after the class, since holding a Process by value needs a complete
// type.
struct NewProcess;

// A process: a handle table and an address space, initially empty. <base/vmar.h> and
// <base/thread.h> add an image and threads; loading a program is done by a program, not the kernel.
class ProcessRef : public ObjectRef<ProcessTag, ProcessRef> {
public:
  using ObjectRef::ObjectRef;

  // Ends the process with the given code, without waiting for it to exit (its threads must run to
  // unwind). To know when it has, follow this with waitAsync on a port.
  //
  // Terminating an already-ended process succeeds without changing its exit code.
  void terminate(long code) const { check(processTerminate(handle_, code)); }

  // The exit code, available while a handle refers to the process. Throws NotReadyException if it
  // is still running.
  long exitCode() const {
    long code = 0;
    check(processGetExitCode(handle_, &code));

    return code;
  }

  // Like exitCode, but returns false while running instead of throwing, for callers polling for
  // exit.
  bool tryExitCode(long *code) const {
    auto error = processGetExitCode(handle_, code);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

  // Creates a process holding only the given handles, each of which must carry kTransfer and is
  // moved into the new process's table. On return each entry is that handle's value in the new
  // process, which it learns through the auxiliary vector on its initial stack.
  //
  // `name` is for diagnostics; it is not a path and need not be unique.
  static NewProcess create(const char *name, size_t nameLength, Handle *handles = nullptr,
                           size_t count = 0);
};

// The result of processCreate: the process and its address space, before it runs. Returned together
// since a process always has its address space.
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
