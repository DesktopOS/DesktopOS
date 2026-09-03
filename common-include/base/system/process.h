/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop {

// What one process's address space has in it.
//
// Resident pages are what its tables map, counted once per page per address space -- a page shared
// with another process counts in both, which is what a resident set means and is the answer to what
// this process is using rather than to what killing it would give back.
struct ProcessMemoryInfo {
  uint64_t residentPages;

  // Of those, the ones this process owns outright: memory it produced and the copies it took,
  // rather than a pageset's pages it is only looking at. What ending it would actually give the
  // machine back, which is the question the resident count cannot answer.
  uint64_t privatePages;

  // The tables that reach them, which are the address space's own and are never given back until it
  // is: a mapping that goes leaves the tables that carried it for the next one near it.
  uint64_t tablePages;
};
} // namespace desktop

namespace desktop::base {

// The auxiliary-vector entry carrying the System handle a process was created holding. Kept with
// the shared process interface because both the kernel's one-process loader and the user-mode
// Loader write it, while the base library reads it before main.
inline constexpr uintptr_t kAuxSystem = 0x1003;

// Creates a process with nothing in it but the handles given: an address space with no image, no
// stack and no threads, and a handle table of its own. Everything else a process needs in order to
// run goes in afterwards, through the address space handle and through threadCreate, so that
// loading a program is a program rather than part of the kernel.
//
// `name` is what the process is called in diagnostics. It is not a path, it does not have to be
// unique, and it is not null terminated: `nameLength` says how long it is.
//
// On entry, `handles` names `count` handles in the caller's table, each of which must carry
// CommonRights::kTransfer and none of which may be a reserved handle. They are moved into the new
// process's table -- the caller does not hold them afterwards -- and on return each entry is the
// value that handle has there, which is a number only the new process can use. `count` may be zero,
// and `handles` may be null when it is.
//
// This is how a process comes to hold anything at all. A handle table is reachable only by the
// process it belongs to, and handles otherwise travel only over channels, which a process holding
// no handle has no way to be given one of. So what goes in here is one end of one channel, and
// everything the process is given afterwards arrives over that.
//
// The values are of no use to the caller except to tell the new process what they are, which is
// what the auxiliary vector on the initial stack it is built with is for.
//
// All or nothing, as a channel message is: a call that fails moves nothing and creates nothing.
//
// The address space arrives with its arena covering the lower half, so a loader can reserve in it
// straight away. Both handles come back from the one call because a process cannot be built without
// its address space, so there is no useful moment between having one and having the other.
SystemCall SystemCallError processCreate(const char *name, size_t nameLength, Handle *handles,
                                         size_t count, ProcessHandle *process,
                                         AddressSpaceHandle *addressSpace);

// Ends the calling process with the given exit code and does not return. Every thread of it is
// terminated, not only the caller, and everything the process was holding is given back: every
// handle, every reservation, and every page of its address space.
//
// What is left is the exit code, which processGetExitCode reports for as long as a handle names the
// process. A process that nobody holds a handle to is gone entirely.
[[noreturn]] SystemCall void processExit(long code);

// The same, for a process other than the caller's, which is why it returns: the caller carries on.
// It does not wait for the process to be gone -- the threads being terminated have to run again to
// unwind whatever they are in the middle of -- so a caller that needs to know it is over follows
// this with a binding on a port.
//
// Needs kTerminate on the handle. Terminating a process that has already ended is a success and
// does not change the code it ended with.
SystemCall SystemCallError processTerminate(ProcessHandle process, long code);

// The code a process ended with. kNotReady while it is still running.
//
// It does not wait, because waiting is not this call's to do: whether a process has ended is what
// objectWaitAsync reports, like anything else that becomes signalled, and this is how the code that
// goes with it is read afterwards. A packet carries the key its waiter chose and nothing about what
// it names, so the two are separate calls.
//
// The answer stays available for as long as a handle names the process, however long ago it ended.
//
// Reading it needs no right beyond holding a handle. Being told how something ended reveals nothing
// a caller who already names it could not learn by watching.
SystemCall SystemCallError processGetExitCode(ProcessHandle process, long *exitCode);

// The stable numeric identity of a process and the identity of the process that created it. The
// reserved current-process handle makes this the primitive behind getpid() and getppid(); a real
// process handle permits the same inspection of a child.
SystemCall SystemCallError processGetIds(ProcessHandle process, uint64_t *id, uint64_t *parentId);

// Reads how much memory a process has. Requires kObserve on the handle, which watching a process is
// what that right is for; the reserved handle a process names itself with carries every right, so
// asking about oneself never needs one to be granted.
SystemCall SystemCallError processMemoryInfo(ProcessHandle process,
                                             desktop::ProcessMemoryInfo *info);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
