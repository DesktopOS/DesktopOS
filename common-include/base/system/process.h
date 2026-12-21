/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// An exit code that says a signal ended the process, which waitpid() reports with WIFSIGNALED and
// WTERMSIG: the signal's number with this bit, which exit() cannot set, since it takes an int and
// a negative one sign-extends through every bit above. Every way a signal ends a process ends it
// with one: the kernel's default for an attention signal (attention.h), an exception nobody resumed
// (exceptionExitCode in exception.h), the kernel ending a process for memory (SIGKILL), and the C
// library's kill() of a child, raise() and abort(). Signal numbers are Linux's, which the C library
// uses on every architecture.
inline constexpr long kSignalledExit = 1l << 32;

constexpr long signalledExitCode(int signal) { return kSignalledExit | (signal & 0x7f); }

// The signal that ended a process with `code`, or zero for a process that exited.
constexpr int exitSignal(long code) {
  return ((code & ~0x7fl) == kSignalledExit) ? static_cast<int>(code & 0x7f) : 0;
}

// The signals the kernel itself ends processes with.
inline constexpr int kSignalNumberKill = 9;
inline constexpr int kSignalNumberIllegal = 4;
inline constexpr int kSignalNumberTrap = 5;
inline constexpr int kSignalNumberBus = 7;
inline constexpr int kSignalNumberArithmetic = 8;
inline constexpr int kSignalNumberSegmentation = 11;

// Memory usage of one process's address space.
//
// Resident pages are what its tables map, counted in each address space that maps them, so shared
// pages count in every process sharing them. This measures what the process uses, not what ending
// it would free.
struct ProcessMemoryInfo {
  uint64_t residentPages;

  // Resident pages the process owns: memory it produced and copies it took, excluding pageset pages
  // it only maps. This is what ending the process would free.
  uint64_t privatePages;

  // Page table pages. An unmapped range leaves its tables for the next mapping nearby, except
  // those lying entirely inside it, which are freed with it.
  uint64_t tablePages;

  // Pages this process produced that are now compressed. Not resident (their frames were freed) and
  // not private, but ending the process would still free them, which is why the out-of-memory
  // killer ranks by both together. See kernel/memory/compression.md.
  uint64_t compressedPages;

  // Pages the process lazily freed (vmarLazyFree) that the system has not yet taken. Still held
  // with their contents, but counted in none of the figures above or in ownedPages: they are the
  // system's to take before anything else, and the process's again only if it writes one. See
  // "Lazily freed memory" in kernel/memory/memory.md.
  uint64_t lazyPages;

  // Resident and compressed pages of the pagesets charged to this process: the ones it created,
  // unless their charge moved. Counted whoever maps them, and not in residentPages unless this
  // process maps them too. See "Pageset charges" in kernel/memory/memory.md.
  uint64_t pagesetPages;
  uint64_t pagesetCompressedPages;

  // What a ProcessLimit::kPages limit counts: private, compressed and table pages plus the two
  // above.
  uint64_t ownedPages;

  // Kernel memory held on the process's behalf, in bytes: messages it wrote that are still queued,
  // its bindings, and the objects it created (with what they allocate, such as a thread's kernel
  // stack or a pageset's slot table). An estimate rather than an exact heap count. See
  // "Kernel memory charges" in kernel/memory/memory.md.
  uint64_t kernelBytes;

  // The two limits processSetLimit sets, zero for none.
  uint64_t pageLimit;
  uint64_t kernelLimit;
};

// What processSetLimit bounds.
enum class ProcessLimit : uint32_t {
  // ProcessMemoryInfo::ownedPages, in pages. No limit by default. A process reaching it is ended at
  // its next page fault rather than having an allocation refused, so enforcement does not depend on
  // the program handling allocation failure. Nothing is reclaimed to bring a process under it, and
  // a limit below current usage frees nothing; the process is ended at its next fault.
  kPages,

  // ProcessMemoryInfo::kernelBytes, in bytes. Every process starts with one: a sixteenth of the
  // machine's memory, and no less than 16 MB. A call that would pass it fails with kNoMemory
  // instead of creating, queuing or binding anything, since a system call can report failure
  // where a page fault cannot. Memory already held is kept.
  kKernelBytes,
};

// A process's scheduling priority: the level its threads run at, each strict above the ones below
// it. The values are levels, as ProcessListEntry::priority reports them; the kernel's own threads
// also use levels above kHigh, which no process can be given. See "Priority" in
// kernel/scheduling.md.
enum class ProcessPriority : uint32_t {
  kIdle = 0,
  kLow = 2,
  // What every process starts at.
  kNormal = 4,
  // The compositor and display drivers.
  kAboveNormal = 5,
  // Audio and input.
  kHigh = 6,
};

// How much the person at the computer is using a process, which decides the order memory is taken
// from processes when it runs short: compressed from the lowest band first, and when memory runs
// out, ended from the lowest band first. See kernel/memory/memory.md#process-bands.
enum class ProcessBand : uint8_t {
  // No band. A process no source ranks comes after kBackground and before kVisible.
  kNone = 0,
  // Its windows have not been shown for some minutes.
  kLongHidden = 1,
  // It has windows, none of them shown.
  kBackground = 2,
  // It shows a window, plays sound or holds the machine awake.
  kVisible = 3,
  // It has the keyboard focus.
  kFocused = 4,
};

// Who gives a process a band. Each source's band is kept apart, and the process ranks by the
// highest of them, so the services that know each one need not agree.
enum class ProcessBandSource : uint8_t {
  // The compositor, from the process's windows.
  kWindows = 0,
  // Audio, while the process plays sound.
  kSound = 1,
  // Power, while the process holds the machine awake.
  kHolds = 2,
};

inline constexpr unsigned kProcessBandSourceCount = 3;

// Lifecycle stage, as recorded by Process::State.
enum class ProcessListState : uint32_t { kRunning, kExiting, kExited };

// Maximum name length. The same limit processCreate enforces, so accepted names are never
// truncated.
inline constexpr size_t kMaxProcessNameLength = 64;

// The bytes a thread's name and its terminating zero take at most: a name is up to 63 bytes. See
// threadSetName in thread.h.
inline constexpr size_t kThreadNameSize = 64;

// Maximum entries per processList call. Entries are staged on the kernel stack while holding the
// live list, just as processCreate limits the handles it takes. Callers wanting more continue where
// they stopped.
inline constexpr size_t kMaxProcessListBatch = 32;

// A thread's state, simplified from the scheduler's.
//
// The scheduler has ten states, and most distinctions (whether a wait was committed, aborted or is
// being processed) are internal. These five are what a caller can act on; exposing a new scheduler
// state here must be a deliberate addition.
enum class ThreadListState : uint32_t {
  kStarting,
  kReady,
  kRunning,
  kWaiting,
  kEnding,
};

// One thread of one process.
struct ThreadListEntry {
  // Thread IDs come from the same counter as process IDs, so the two never coincide.
  uint64_t id;

  // Microseconds this thread has run, excluding its current quantum, which is charged when it gives
  // up the processor; see ProcessListEntry::processorMicroseconds.
  uint64_t processorMicroseconds;

  ThreadListState state;

  // As Thread::Priority numbers them (signed: idle is -8, critical 8).
  int32_t priority;

  // The priority the scheduler runs it at: the above adjusted by its process's priority.
  uint8_t absolutePriority;

  // Whether it is handling a pager request, which a thread must never wait on.
  bool servicingPager;

  // System calls it has made, counted at dispatch, including ones that failed.
  uint64_t systemCalls;

  // What threadSetName last set, terminated; empty if nothing has.
  char name[kThreadNameSize];
};

// What objectInfo reports about a process beyond what every object has. The process's own ID is
// the object ID; see objectInfo in object.h.
struct ProcessInfo {
  // The ID of the process that created it. Recorded at creation and not changed when that process
  // ends, so it may name a process that no longer exists. Zero for one the kernel started.
  uint64_t parentId;

  // Microseconds its threads have run, including exited threads, as ProcessListEntry reports, and
  // still readable once the process has ended. Asked of the caller's own process, it includes the
  // caller's current quantum, so a thread measuring its own work sees it advance without yielding;
  // the current quanta of its other running threads are not included.
  uint64_t processorMicroseconds;

  // When it was created, on the monotonic clock (clockGet's Clock::kMonotonic, in time.h), in
  // nanoseconds, and still readable once it has ended.
  uint64_t createdNanoseconds;

  // Its level, a ProcessPriority value.
  uint8_t priority;
};

// One process, as seen from outside.
//
// A struct rather than out parameters, like SystemMemoryInfo, so fields can be added without
// changing the call.
struct ProcessListEntry {
  // The process's ID and its creator's.
  //
  // An ID is a name, not a capability. No call turns one into a handle, and none should: listing
  // what runs does not grant the right to act on it. See processList.
  uint64_t id;
  uint64_t parentId;

  // What processMemoryInfo reports for this process, or zero once it has released its address
  // space. Included here because the walk already has the address space, and asking per process
  // would need a handle for each, which a listing cannot provide.
  //
  // For the kernel, resident, private and owned pages are SystemMemoryInfo.kernelPages, and table
  // pages its kernelTablePages.
  uint64_t residentPages;
  uint64_t privatePages;
  uint64_t tablePages;
  uint64_t compressedPages;
  uint64_t lazyPages;
  uint64_t pagesetPages;
  uint64_t pagesetCompressedPages;
  uint64_t ownedPages;
  uint64_t kernelBytes;

  // Microseconds this process's threads have run, including exited threads. Includes interrupt and
  // DPC work that ran while one of them held the processor, since that is charged where it runs.
  //
  // Time is charged when a thread gives up the processor, so the current quantum is not included.
  // Callers can correct for it with systemProcessorInfo; otherwise a process running alone and
  // never preempted reports nothing.
  uint64_t processorMicroseconds;

  // When it was created, on the monotonic clock in nanoseconds, as ProcessInfo reports it.
  uint64_t createdNanoseconds;

  uint32_t threadCount;
  ProcessListState state;

  // A ProcessPriority value. The kernel's is kNormal; its threads set their own levels (see
  // kernel/scheduling.md).
  uint8_t priority;

  // Whether this is the kernel: ID zero, not a process anything can act on.
  bool system;

  // Whether it is essential: the out-of-memory sweep never ends it. See processSetEssential.
  bool essential;

  // A ProcessBand value, the highest any source gave it.
  uint8_t band;

  // The image name, not NUL-terminated; see nameLength.
  uint8_t nameLength;
  char name[kMaxProcessNameLength];
};

// A labelled reservation, as processRegions lists them: what the kernel's fault reports name an
// address by. The Loader labels each loaded object with its name and load bias, and the base
// library its stacks and heap; see library/loader.md.
struct RegionEntry {
  uint64_t start;
  uint64_t size;
  // The address the label's own offsets are relative to: an object's load bias.
  uint64_t base;
  char label[64];
};

// Most entries per processRegions call. Staged on the kernel stack under the address space's lock,
// as processList is.
inline constexpr size_t kMaxRegionBatch = 16;
} // namespace desktop

namespace desktop::base {

// The auxiliary vector entry carrying the System handle a process was created with. Here because
// both the kernel's loader and the user-mode Loader write it, and the base library reads it before
// main.
inline constexpr uintptr_t kAuxSystem = 0x1003;

// The first thread's stack: its lowest address and its size in bytes. The stack does not grow, so
// these are its bounds for the life of the process. Written by both loaders for the same reason;
// the C library reports them through pthread_getattr_np, which is how a garbage collector or a
// JavaScript engine finds the main thread's stack. See library/loader.md#the-initial-stack.
inline constexpr uintptr_t kAuxStack = 0x100f;
inline constexpr uintptr_t kAuxStackSize = 0x1010;

// Creates an empty address space and process with an initial handle table. The caller maps
// an image and stack through the returned address-space handle, then creates threads.
// `name` is a diagnostic label of nameLength bytes, not a path or a NUL-terminated string.
//
// Each of the count handles must be transferable and nonreserved. Success moves them into
// the child's table and replaces the array entries with child-local handle values, which the
// loader normally passes in the auxiliary vector. With count zero, handles may be null.
// Failure creates nothing and transfers no handles. The address-space arena covers the
// lower half and is ready for reservations.
//
// The address-space handle has every right, except kExecute when the caller's own address space
// lacks it. The new process holds its own address space without kExecute until
// processSetAddressSpaceRights grants it.
SystemCall SystemCallError processCreate(const char *name, size_t nameLength, Handle *handles,
                                         size_t count, ProcessHandle *process,
                                         AddressSpaceHandle *addressSpace);

// Ends the calling process with the given exit code; does not return. Every thread of the process
// is terminated, and everything it held is released: handles, reservations and pages.
//
// The exit code remains, readable with processGetExitCode while a handle refers to the process. A
// process nobody holds a handle to is gone entirely.
[[noreturn]] SystemCall void processExit(long code);

// Ends another process. Returns without waiting for it to exit, since its threads must run again to
// unwind; to know when it has, wait on it with a port binding.
//
// Requires kTerminate. Terminating an already-ended process succeeds without changing its exit
// code.
SystemCall SystemCallError processTerminate(ProcessHandle process, long code);

// A process's exit code. kNotReady while it is running.
//
// Does not wait: objectWaitAsync reports when a process ends, as its kSignalReady, and this reads
// the code afterwards. A packet carries signals, not the code, so the two are separate calls.
//
// Available for as long as a handle refers to the process.
//
// Needs no right beyond the handle: how a process ended reveals nothing its holder could not learn
// by waiting.
SystemCall SystemCallError processGetExitCode(ProcessHandle process, long *exitCode);

// Reports a process's memory usage. Requires kObserve; a process's reserved self-handle has every
// right, so reading one's own usage always works. kPeerClosed once the process has ended and
// released its memory.
SystemCall SystemCallError processMemoryInfo(ProcessHandle process,
                                             desktop::ProcessMemoryInfo *info);

// Sets one of a process's memory limits (see ProcessLimit for what each counts and how it is
// enforced), returning the previous one through `previous`. Zero means no limit.
//
// Requires kTerminate, since a limit can end the process or fail its calls. A process may lower its
// own limits but not raise them, so a limit is more than advice to the program it bounds: raising
// one, including removing it, is kAccessDenied unless the caller is another process. kInvalid for
// an unknown limit, and kPeerClosed once the process has ended and released its memory.
SystemCall SystemCallError processSetLimit(ProcessHandle process, ProcessLimit limit,
                                           uint64_t value, uint64_t *previous);

// Sets a process's priority, moving its threads to their new levels at once. See "Priority" in
// kernel/scheduling.md.
//
// Requires kTerminate: lowering a process is less than ending it. Raising one above kNormal also
// needs SystemRights::kRaisePriority on `system`, as does any raise a process makes to itself, so a
// process that was lowered cannot undo it. `system` may be invalid when neither applies; when one
// does, an invalid `system` or one without the right is kAccessDenied, and a handle that is not a
// System handle kBadFile. A value that names no ProcessPriority is kInvalid.
//
// Programs are not given the right: the Loader applies a service's manifest `priority` with its
// own.
SystemCall SystemCallError processSetPriority(ProcessHandle process, ProcessPriority priority,
                                              SystemHandle system);

// Marks a process essential, or clears the mark. The out-of-memory sweep never ends an essential
// process; it ends the largest of the rest, and if there is none, the allocation fails. The mark
// changes nothing else here: ending an essential process restarts the machine because its
// supervisor, the Loader, does so (see library/loader.md#when-a-service-ends). The one exception is
// the Loader itself, which the kernel starts essential and which has no supervisor: the kernel
// restarts the machine when it ends.
//
// Requires kTerminate. Marking also needs SystemRights::kMarkEssential on `system`, since a process
// the sweep passes over can hold memory nothing takes back; clearing does not, being less than
// ending it. An invalid `system` or one without the right is kAccessDenied when marking, and a
// handle that is not a System handle kBadFile.
//
// Programs are not given the right: the Loader applies a service's manifest `essential` key with
// its own.
SystemCall SystemCallError processSetEssential(ProcessHandle process, bool essential,
                                               SystemHandle system);

// Sets `source`'s band for a process: kNone takes back what that source said. The process ranks
// by the highest band any source gave it (ProcessBandSource), which orders what the memory sweep
// compresses first and which process the out-of-memory sweep ends. See
// kernel/memory/memory.md#process-bands.
//
// Needs SystemRights::kRankProcesses on `system`, which the Loader gives the services that know
// what a person is using. The process handle needs no right of its own: the system right is what
// allows ranking, and a service's connection to a program carries a handle with only kCharge.
// An invalid `system` or one without the right is kAccessDenied, a handle that is not a System
// handle kBadFile, and a band or source the enumerations do not name kInvalid. kPeerClosed once the
// process has ended and released its memory.
SystemCall SystemCallError processSetBand(ProcessHandle process, ProcessBandSource source,
                                          ProcessBand band, SystemHandle system);

// Sets the rights a process's kCurrentAddressSpace resolves with, which are every right but
// kExecute when it is created. Granting kExecute is what lets a program make memory executable,
// through mmap or mprotect, or write to memory that already is (processWriteMemory); see
// AddressSpaceRights. Only what the caller holds over its own address space can be given, so a
// process cannot raise its own rights, and only a process that may make executable memory itself
// can let another. The Loader grants it to a program whose manifest asks for `jit`.
//
// Only the reserved handle changes: an address space handle, reservation or mapping already made
// through it keeps the rights it was made with.
//
// Requires kControl, since a holder can already run code as the process. kAccessDenied if `rights`
// has one the caller's own address space lacks, and kInvalid for a bit that is no right.
SystemCall SystemCallError processSetAddressSpaceRights(ProcessHandle process,
                                                        AddressSpaceRights rights);

// Lists processes in ascending identity order, including kernel identity zero. Unprivileged;
// returned identities do not grant handles or control over processes.
//
// `count` is in and out (see systemcall.h), at most kMaxProcessListBatch, which bounds kernel-stack
// staging under the live-list lock; zero is kInvalid. `after` is inclusive: start at zero, then
// continue at one past the last returned identity. Fewer entries than the capacity marks the end.
//
// This is not an atomic snapshot. A process alive throughout the walk appears exactly once;
// processes that start or exit during it may be absent.
SystemCall SystemCallError processList(uint64_t after, desktop::ProcessListEntry *entries,
                                       size_t *count);

// Lists one process's threads, oldest first, starting at ID `after`.
//
// Batched and resumed like processList. Returns kNotFound for an ID with no live process, including
// one that exited since it was listed, so callers walking a process list must expect it.
//
// Unprivileged, like processList: thread IDs cannot be turned into handles either.
SystemCall SystemCallError threadList(uint64_t process, uint64_t after,
                                      desktop::ThreadListEntry *entries, size_t *count);

// Suspends every thread of a process, including threads it creates while the suspension is open;
// see threadSuspend. Needs kSuspend, or kInspect, which includes it.
SystemCall SystemCallError processSuspend(ProcessHandle process, SuspendHandle *suspension);

// A handle to the process's thread with ID `threadId` (from threadList), with `rights`. Needs
// kInspect; rights beyond kObserve, kSuspend and kReadState need kControl as well, and kDuplicate
// and kTransfer are given as asked. kNotFound for an ID that is no live thread of the process.
SystemCall SystemCallError processThread(ProcessHandle process, uint64_t threadId,
                                         ThreadRights rights, ThreadHandle *thread);

// Copies up to `size` bytes from `address` in another process (or this one) and sets `size` to how
// many were copied, stopping at the first page that cannot be read: one no mapping allows to be
// read, or one its pager has not supplied. That page is asked for and waited for, as the process's
// own read would, only through a handle with kControl, so a debugger can read code the program has
// not run, and a crash reporter cannot wait on a pager that is stopped or gone. A thread serving a
// pager never waits. kFault if nothing could be read. Needs kInspect.
SystemCall SystemCallError processReadMemory(ProcessHandle process, uintptr_t address, void *buffer,
                                             size_t *size);

// Writes into another process's memory, as processReadMemory reads, for a debugger's breakpoints:
// pages the process may write, and pages of copy-on-write mappings it may not, which it is given a
// private copy of, as its own first write would. A shared pageset mapping it may not write is
// refused. A page mapped executable is written only if the caller may make executable memory itself
// (kExecute on its own kCurrentAddressSpace; see processSetAddressSpaceRights), and is
// kAccessDenied if it is the first. Code written this way is made visible to instruction fetch.
// Needs kControl.
SystemCall SystemCallError processWriteMemory(ProcessHandle process, uintptr_t address,
                                              const void *buffer, size_t *size);

// Lists a process's labelled reservations in address order, starting with the first that ends
// above `after`: a crash reporter's module list. `count` is in and out, at most kMaxRegionBatch;
// fewer entries than the capacity marks the end. Needs kInspect.
SystemCall SystemCallError processRegions(ProcessHandle process, uintptr_t after,
                                          desktop::RegionEntry *entries, size_t *count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/process.calls.h>
