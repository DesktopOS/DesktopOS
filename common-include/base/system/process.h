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

  // Pages this process produced that are held compressed rather than as memory. Not part of the
  // resident count -- their frames went back to the machine -- and not part of the private one
  // either, but still something ending the process would return, which is why the killer ranks by
  // the two together. See kernel/memory/compression.md.
  uint64_t compressedPages;
};

// How far through dying a process is, as Process::State records it.
enum class ProcessListState : uint32_t { kRunning, kExiting, kExited };

// How long a process's name may be here. The same bound processCreate accepts, so a name that was
// accepted is a name that comes back whole.
inline constexpr size_t kMaxProcessNameLength = 64;

// How many entries one processList call may be asked for. The bound exists because the entries are
// staged on the kernel stack while the live list is held, which is the same reason processCreate
// bounds the handles it takes. A caller wanting more asks again from where it left off.
inline constexpr size_t kMaxProcessListBatch = 32;

// What a thread is doing, collapsed from the scheduler's own states.
//
// Collapsed rather than reported verbatim, because the scheduler has ten and the differences
// between most of them are its own business: whether a wait has been committed, whether it was
// aborted, and whether it is being processed are three ways of being about to stop running. What a
// caller can act on is the five below, and a state added to the scheduler that meant something new
// here would be a deliberate addition rather than a leak.
enum class ThreadListState : uint32_t {
  kStarting,
  kReady,
  kRunning,
  kWaiting,
  kEnding,
};

// One thread of one process.
struct ThreadListEntry {
  // The identity, which comes off the same counter process identities do -- so a thread identity
  // and a process identity are never the same number.
  uint64_t id;

  // Microseconds this thread has had a processor. It excludes the quantum it is in the middle of,
  // which is charged when it gives the processor up; see ProcessListEntry::processorMicroseconds.
  uint64_t processorMicroseconds;

  ThreadListState state;

  // As Thread::Priority numbers them, which is signed: idle is -8 and critical is 8.
  int32_t priority;

  // What the scheduler actually runs it at, which is the priority above adjusted by its process's.
  uint8_t absolutePriority;

  // Whether it is answering a pager request, which is the one thing a thread must not wait for.
  bool servicingPager;
};

// What one process looks like from outside it.
//
// A block rather than out parameters, for the reason SystemMemoryInfo is one: the accounting has
// more to say as it grows, and a call whose arguments are its answer has to be renumbered to add a
// field.
struct ProcessListEntry {
  // The stable identity, and the identity of whatever created it.
  //
  // **An identity is a name and not a capability.** There is deliberately no call that turns one of
  // these into a handle, and there should not be one: this call reports what is running, which is
  // not the same thing as granting the right to act on it. See the note on processList.
  uint64_t id;
  uint64_t parentId;

  // What processMemoryInfo reports for this process, and zero for one far enough through exiting to
  // have given its address space back. Here as well as there because they are read off the address
  // space this walk already has in hand, and because a listing that made a caller ask again per
  // process would need a handle per process -- which an enumeration has no way to give and no
  // business giving.
  uint64_t residentPages;
  uint64_t privatePages;
  uint64_t tablePages;

  // Microseconds this process's threads have had a processor, including threads that have since
  // ended. It counts whatever interrupt and deferred work ran while one of them held the processor,
  // because that is charged where it runs.
  //
  // Time is charged when a thread gives a processor up, so this does not include the quantum a
  // thread is in the middle of. A caller that wants to be right about a thread running now corrects
  // for that with what systemProcessorInfo reports; one that does not will see a process alone on a
  // processor with nothing to preempt it report nothing at all.
  uint64_t processorMicroseconds;

  uint32_t threadCount;
  ProcessListState state;

  // As Process::Priority numbers them: idle is zero and critical is eight.
  uint8_t priority;

  // Whether this is the kernel, which is identity zero and is not a process anything can act on.
  bool system;

  // The image name, not null terminated: nameLength says how long it is.
  uint8_t nameLength;
  char name[kMaxProcessNameLength];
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

// Every process on the machine, oldest first, beginning at identity `after`.
//
// A batch at a time into a buffer the caller supplies, because the walk is under the live list's
// spinlock and nothing may allocate there. The buffer it is staged through on the way out is on the
// kernel stack, which is what bounds `count`; kMaxProcessListBatch is that bound and a larger one
// is kInvalid.
//
// `after` is the first identity to consider and is zero to begin, rather than the last one
// reported. Zero is a real identity here -- it is the kernel -- so a cursor meaning "after this"
// could not name the start. A caller continues with one past the last identity it was given, and
// `reported` receives how many entries were written; fewer than `count` is the end of the list.
//
// It is not a consistent snapshot and cannot be, because processes start and end while it is read.
// What it promises is that a process live throughout the walk appears exactly once, and that
// identities ascend -- which is what makes resuming well defined. A process that ended between two
// calls is simply absent from the second.
//
// The first entry is the kernel, which is identity zero and is not on the live list at all: it is
// where the reaper and every kernel thread spend their time, so a caller adding up what the machine
// is doing would otherwise be adding up the wrong total.
//
// **Unprivileged**, for the reason systemMemoryInfo is and for one more. What runs on this machine
// is not a secret from the machine -- isolation here is a process handed a different root, not a
// process kept from looking -- and nothing here is authority: an identity names a process in a
// diagnostic and there is deliberately no call that turns one into a handle. A right would cost
// every program that wants to print a process list a manifest, and buy nothing. If what a caller
// may be told ever has to be narrowed, that belongs in whatever assembles the answer for it; the
// kernel does not know what a container is.
SystemCall SystemCallError processList(uint64_t after, desktop::ProcessListEntry *entries,
                                       size_t count, size_t *reported);

// The threads of one process, oldest first, beginning at identity `after`.
//
// Batched and cursored exactly as processList is, and for the same reasons. kNotFound is an
// identity no live process has -- which includes one that ended between a listing and this call, so
// a caller walking a process list has to expect it rather than treat it as a failure.
//
// Unprivileged, for the reasons processList is. It reports and grants nothing: a thread identity
// cannot be turned into a handle any more than a process identity can.
SystemCall SystemCallError threadList(uint64_t process, uint64_t after,
                                      desktop::ThreadListEntry *entries, size_t count,
                                      size_t *reported);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
