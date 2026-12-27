/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   C library thread system dependencies
 *   Desktop Base Library
 **********************************************************/
#include <abi-bits/errno.h>
#include <base/memory.h>
#include <base/process.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/tls.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <mlibc/debug.hpp>
#include <mlibc/tcb.hpp>
#include <mlibc/thread.hpp>
#include <mlibc/threads.hpp>
#include <string.h>

// mlibc thread sysdeps. PrepareStack reserves a stack and writes trampoline arguments;
// Clone enters thread_entry.S; enter_thread installs the TCB, waits for its identity and
// runs the function. ThreadExit follows mlibc's cleanup and hands the stack and control block back
// for release. pthread synchronization and thread-local destructor handling remain in upstream
// mlibc, with join and detach overlaid to release the control block (tools/mlibc-overlay.py).
namespace {

using desktop::SystemCallError;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

int errorOf(SystemCallError error) { return static_cast<int>(error); }

// Default stack size when none is requested: upstream's default, and the same 2 MB glibc and musl
// use.
constexpr size_t kDefaultStackSize = 0x200000;
constexpr size_t kPageSize = 0x1000;

// What a created thread leaves to release once it has stopped: the stack this library allocated
// for it, if any, and its control block. A thread cannot release the stack it runs on or the block
// holding its thread-local storage, so an ending thread queues its record on Ended and whoever next
// drains the queue releases them once the kernel says the thread has stopped: its thread object
// raises kSignalReady inside threadExit, after the thread's last instruction in ring three, so
// nothing touches either afterwards. The queue is drained by pthread_create and by every ending
// thread, so at most the threads that ended since the last drain and had not yet stopped by then
// hold a stack.
//
// The record is in the control block's allocation (__desktop_tcbRecord). The static Loader's blocks
// are mlibc's and have no room, so there the record of a stack this library allocated is at the
// stack's top, above the words the trampoline reads, and the block is never freed. A thread with
// neither has no record: a supplied stack is the program's to free.
//
// The control block also holds the result pthread_join reads, so it waits for the thread to be
// released as well: joined, or detached (at creation or later). isJoinable keeps mlibc's meaning in
// bit 0, cleared on release, and gains kStopped, set by the drain that finds the thread stopped.
// Each sets its bit with one atomic step and frees the block if the other's was already there, so
// exactly one frees it whichever order a detach and the thread's end come in, and no block is
// freed while the thread can still run or its ID is still valid to pass to pthread_join,
// pthread_detach or pthread_cancel. (mlibc's pthread_cancel reads the block after signalling the
// thread, which its comment warns would be a use after free; that holds only for a detached thread
// ending concurrently, whose ID the caller cannot know to be valid. Tgkill is not implemented here,
// so the read is never reached.)
struct alignas(16) ThreadRecord {
  ThreadRecord *next;
  // Kept from Clone to ask whether the thread has stopped; closed when the record is drained.
  desktop::ThreadHandle thread;
  // The whole stack allocation, guard included; a size of zero if the stack was supplied.
  uintptr_t stackBase;
  size_t stackSize;
  // The control block to free, or null if it is mlibc's.
  Tcb *tcb;
};
static_assert(!(sizeof(ThreadRecord) % 16), "the trampoline's words below must stay aligned");
static_assert(sizeof(ThreadRecord) <= desktop::base::kTcbRecordSize,
              "the control block reserves too little");

constexpr int kJoinable = 1;
constexpr int kStopped = 2;

// Set in the trampoline's control block word when the thread has a ThreadRecord. The block is
// aligned, so its low bit is free.
constexpr uintptr_t kRecorded = 1;

// Pushed by ending threads, and again by drains for threads not yet stopped. Drains take it whole,
// so no node is ever popped singly and a compare-and-swap cannot mistake a recycled one.
ThreadRecord *Ended;

// This thread's record, or null for the first thread and for threads with none. Read by ThreadExit,
// which mlibc reaches from wherever the thread ends.
constinit thread_local ThreadRecord *Own = nullptr;

// The record of a thread whose trampoline word has kRecorded. tcb->stackAddr and stackSize are
// mlibc's, written after PrepareStack, so only Clone and the thread itself can call this.
ThreadRecord *recordOf(Tcb *tcb) {
  if (auto record = __desktop_tcbRecord(tcb)) {
    return static_cast<ThreadRecord *>(record);
  }
  return reinterpret_cast<ThreadRecord *>(reinterpret_cast<uintptr_t>(tcb->stackAddr) +
                                          tcb->stackSize) -
         1;
}

void queue(ThreadRecord *record) {
  auto head = __atomic_load_n(&Ended, __ATOMIC_RELAXED);
  do {
    record->next = head;
  } while (!__atomic_compare_exchange_n(&Ended, &head, record, true, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED));
}

// Closes the thread handle and releases the stack's addresses and pages, if this library allocated
// it. The fields are read first, since the record may be on the stack.
void releaseStack(ThreadRecord *record) {
  auto thread = record->thread;
  auto base = record->stackBase;
  auto size = record->stackSize;
  if (thread.isValid()) {
    desktop::base::handleClose(thread);
  }
  // The reservation exists: the stack came from it.
  desktop::VmarHandle stacks;
  if (size && !failed(desktop::base::stackVmar(&stacks))) {
    desktop::base::vmarFree(stacks, base, size);
  }
}

// Marks a stopped thread's control block, freeing it if the thread has been released.
void stopped(Tcb *tcb) {
  if (!(__atomic_fetch_or(&tcb->isJoinable, kStopped, __ATOMIC_ACQ_REL) & kJoinable)) {
    __desktop_releaseTcb(tcb);
  }
}

// Releases what every queued thread that has stopped left, and queues the rest again. Uses no heap
// and no thread-local state, since ThreadExit calls it after both are torn down for the caller.
void releaseEnded() {
  auto record = __atomic_exchange_n(&Ended, nullptr, __ATOMIC_ACQUIRE);
  if (!record) {
    return;
  }

  for (ThreadRecord *next; record; record = next) {
    next = record->next;
    uint32_t signals = 0;
    if (!failed(desktop::base::objectSignals(record->thread, &signals)) &&
        (signals & desktop::kSignalReady)) {
      auto tcb = record->tcb;
      releaseStack(record);
      if (tcb) {
        stopped(tcb);
      }
    } else {
      queue(record);
    }
  }
}
} // namespace

// pthread_join, once it has read the result, and pthread_detach: releases the thread, freeing its
// control block if it has already stopped. EINVAL if it was already released. Called from mlibc's
// threads.cpp through tools/mlibc-overlay.py.
extern "C" int __desktop_releaseThread(Tcb *tcb) {
  auto state = __atomic_load_n(&tcb->isJoinable, __ATOMIC_RELAXED);
  do {
    if (!(state & kJoinable)) {
      return EINVAL;
    }
  } while (!__atomic_compare_exchange_n(&tcb->isJoinable, &state, state & ~kJoinable, true,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
  if (state & kStopped) {
    __desktop_releaseTcb(tcb);
  }
  return 0;
}

// thread_entry.S. Declared as taking nothing because no signature describes it: the kernel enters
// it with arguments already on the stack, and only its address is used.
extern "C" void __mlibc_start_thread();

// The first C code a new thread runs. Not in namespace mlibc, since thread_entry.S calls it by this
// name.
//
// Nothing before the control block is installed may touch thread-local state: a new thread starts
// with fs at zero (the kernel restores a thread pointer on every switch, and this one has none
// yet), so a thread-local read would be a null dereference. That includes errno. The stack
// protector's canary is a global rather than a word of the control block (hardening.md), so this
// can be an ordinary function.
//
// `block` is the control block, with kRecorded set if the thread has a record.
extern "C" void __mlibc_enter_thread(void *entry, void *user_arg, uintptr_t block) {
  auto tcb = reinterpret_cast<Tcb *>(block & ~kRecorded);
  if (mlibc::sysdep<TcbSet>(tcb)) {
    __ensure(!"sys_tcb_set() failed");
  }
  if (block & kRecorded) {
    Own = recordOf(tcb);
  }

  // The parent writes the thread ID after the creating call returns, which may be after this thread
  // is running. It is zero until then, never a real ID, so waiting for it to change is the
  // handshake. mlibc's locks compare IDs to identify holders, so running earlier would share an ID
  // with every other thread not yet told its own.
  while (!__atomic_load_n(&tcb->tid, __ATOMIC_RELAXED)) {
    mlibc::sysdep<FutexWait>(&tcb->tid, 0, nullptr);
  }

  mlibc::allocatorThreadInit();

  // Cancellation is only enabled now, for the same reason: an earlier cancel would be acted on by a
  // thread not yet fully set up.
  __atomic_fetch_or(&tcb->cancelBits, tcbCancelEnableBit, __ATOMIC_RELAXED);

  tcb->invokeThreadFunc(entry, user_arg);

  // Runs cleanup handlers, thread-local destructors and key destructors, then reaches the
  // ThreadExit sysdep below. Does not return.
  mlibc::thread_exit(tcb->returnValue);
}

namespace mlibc {

int Sysdeps<PrepareStack>::operator()(void **stack, void *entry, void *user_arg, void *tcb,
                                      size_t *stack_size, size_t *guard_size, void **stack_base) {
  if (!*stack_size) {
    *stack_size = kDefaultStackSize;
  }

  // Before allocating, so the addresses of threads that have ended can be used again.
  releaseEnded();

  auto block = reinterpret_cast<uintptr_t>(tcb);
  auto record = static_cast<ThreadRecord *>(__desktop_tcbRecord(tcb));
  auto recordOnStack = false;
  uintptr_t stackBase = 0;
  size_t stackSize = 0;
  if (*stack) {
    // A stack the caller provided with pthread_attr_setstack. The caller owns the memory, so
    // nothing here allocates, protects or frees it. POSIX makes the guard the caller's
    // responsibility, and pthread_attr_getguardsize must report that none was added.
    *guard_size = 0;
    *stack_base = *stack;
  } else {
    // The guard and the stack are rounded up to whole pages even if less was requested, so the
    // allocation is exactly what is released. The guard is below the usable stack on both
    // architectures, whose stacks grow down. Overflow is reported as an allocation failure to
    // pthread_create, before the address space or the caller's result change.
    if (*guard_size > SIZE_MAX - (kPageSize - 1) || *stack_size > SIZE_MAX - (kPageSize - 1)) {
      return EAGAIN;
    }
    *guard_size = (*guard_size + kPageSize - 1) & ~(kPageSize - 1);
    *stack_size = (*stack_size + kPageSize - 1) & ~(kPageSize - 1);
    if (*stack_size > SIZE_MAX - *guard_size) {
      return EAGAIN;
    }
    auto allocationSize = *guard_size + *stack_size;

    // From the stack reservation rather than the heap, so a fault report names it; see
    // desktop::base::stackVmar.
    desktop::VmarHandle stacks;
    uintptr_t allocated = 0;
    if (failed(desktop::base::stackVmar(&stacks)) ||
        failed(desktop::base::vmarAlloc(stacks, 0, allocationSize,
                                        desktop::MemoryPermissions::kReadWrite, &allocated))) {
      return EAGAIN;
    }

    // One read/write allocation with the guard protected afterwards, so the guard and the stack are
    // one span to release. The guard's ceiling stays read/write, so it is a guard against overflow
    // rather than against the program reopening it.
    if (*guard_size && failed(desktop::base::vmarProtect(stacks, allocated, *guard_size,
                                                         desktop::MemoryPermissions::kNoAccess))) {
      desktop::base::vmarFree(stacks, allocated, allocationSize);
      return EAGAIN;
    }

    // The lowest usable byte, above the guard, which is what pthread_getattr_np reports with the
    // stack size: the two together must end at the top, where a garbage collector scanning the
    // stack stops.
    *stack_base = reinterpret_cast<void *>(allocated + *guard_size);

    stackBase = allocated;
    stackSize = allocationSize;
    if (!record) {
      // At the top of the usable stack, so pthread_getattr_np's range includes it; a collector
      // scanning it finds only addresses this library owns.
      record = reinterpret_cast<ThreadRecord *>(allocated + allocationSize) - 1;
      recordOnStack = true;
    }
  }

  if (record) {
    record->next = nullptr;
    record->thread = {};
    record->stackBase = stackBase;
    record->stackSize = stackSize;
    record->tcb = recordOnStack ? nullptr : static_cast<Tcb *>(tcb);
    block |= kRecorded;
  }

  // The words the trampoline reads, pushed in reverse order. Three rather than two because threads
  // here install their own control block: the kernel is only given an entry point and stack, and
  // only one argument register survives the trap return, so everything else is passed here.
  //
  // How far the trampoline then moves the stack pointer differs by architecture. x86-64 pops three,
  // which restores 16-byte alignment (the top is aligned and three pushes leave it eight off).
  // AArch64 cannot: SCTLR_EL1.SA faults on a misaligned stack pointer when used, so a fourth word
  // is reserved here to keep alignment through the call.
  //
  // Below the record, if it is on the stack: it is 16-byte aligned, as the top is.
  auto sp =
      recordOnStack
          ? reinterpret_cast<uintptr_t *>(record)
          : reinterpret_cast<uintptr_t *>(reinterpret_cast<uintptr_t>(*stack_base) + *stack_size);

#if defined(__aarch64__)
  --sp;
#endif

  *--sp = block;
  *--sp = reinterpret_cast<uintptr_t>(user_arg);
  *--sp = reinterpret_cast<uintptr_t>(entry);
  *stack = reinterpret_cast<void *>(sp);
  return 0;
}

int Sysdeps<Clone>::operator()(void *tcb, pid_t *pid_out, void *stack) {
  // The control block is only read for the thread's record; the new thread takes what it needs from
  // its stack. It is a parameter for ports whose kernel installs the block during clone. mlibc has
  // already recorded the stack and the detach state in it.
  //
  // The third word PrepareStack wrote is the block, tagged if the thread has a record.
  auto record = (static_cast<uintptr_t *>(stack)[2] & kRecorded) ? recordOf(static_cast<Tcb *>(tcb))
                                                                 : nullptr;

  // Created suspended, which is why the interface separates creation from starting: the ID below
  // must be readable before the thread runs, and a started thread could reach its control block
  // first.
  //
  // The argument register is unused: threadCreate offers one but three values are needed, so they
  // go on the stack and this passes null.
  desktop::ThreadHandle thread;
  auto result = desktop::base::threadCreate(desktop::kCurrentProcess,
                                            reinterpret_cast<void *>(__mlibc_start_thread), stack,
                                            nullptr, &thread);

  desktop::ObjectInfo described{};
  if (!failed(result)) {
    result = desktop::base::objectInfo(thread, &described);
  }
  auto identifier = described.id;

  // The record keeps the handle, so whoever drains it can ask whether the thread has stopped.
  // Stored before the thread starts, which orders it before the thread queues the record.
  if (!failed(result) && record) {
    record->thread = thread;
  }

  if (!failed(result)) {
    result = desktop::base::threadStart(thread);
  }

  if (failed(result) && record) {
    // The thread never ran, so its stack can go now. thread_create frees the control block.
    record->thread = thread;
    releaseStack(record);
  } else if (!record && thread.isValid()) {
    // Otherwise nothing needs this handle: a running thread holds its own reference.
    desktop::base::handleClose(thread);
  }

  if (failed(result)) {
    return errorOf(result);
  }

  *pid_out = static_cast<pid_t>(identifier);
  return 0;
}

// The first thread's stack, which pthread_getattr_np asks for because mlibc records no stack in
// that thread's control block. The loader says where it put it; see kAuxStack.
//
// mlibc asks only for a control block with no stack recorded, which is the first thread's whichever
// thread is asking, so this does not depend on the caller.
int Sysdeps<GetCurrentStackInfo>::operator()(void **stack_base, size_t *stack_size) {
  auto stack = desktop::base::initialStack();
  if (!stack.size) {
    return ESRCH;
  }

  *stack_base = reinterpret_cast<void *>(stack.base);
  *stack_size = stack.size;
  return 0;
}

// Thread names, which the kernel keeps so that ps, the Stats service and crash reports show them.
// See threadSetName. Another thread is reached through a handle processThread gives for its ID.
namespace {

int threadNamed(void *tcb, desktop::ThreadRights rights, desktop::ThreadHandle *thread) {
  if (tcb == mlibc::get_current_tcb()) {
    *thread = desktop::kCurrentThread;
    return 0;
  }

  auto id = __atomic_load_n(&static_cast<Tcb *>(tcb)->tid, __ATOMIC_RELAXED);
  auto result = desktop::base::processThread(desktop::kCurrentProcess, static_cast<uint64_t>(id),
                                             rights, thread);
  if (result == desktop::SystemCallError::kNotFound) {
    return ESRCH;
  }
  return failed(result) ? errorOf(result) : 0;
}

void releaseNamed(desktop::ThreadHandle thread) {
  if (thread != desktop::kCurrentThread) {
    desktop::base::handleClose(thread);
  }
}
} // namespace

int Sysdeps<ThreadSetname>::operator()(void *tcb, const char *name) {
  // ERANGE for a name that does not fit, as other C libraries report a name over their own limit.
  auto length = strlen(name);
  if (length >= desktop::kThreadNameSize) {
    return ERANGE;
  }

  desktop::ThreadHandle thread;
  if (auto error = threadNamed(tcb, desktop::ThreadRights::kSetName, &thread)) {
    return error;
  }
  auto result = desktop::base::threadSetName(thread, name, length);
  releaseNamed(thread);
  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<ThreadGetname>::operator()(void *tcb, char *name, size_t size) {
  desktop::ThreadHandle thread;
  if (auto error = threadNamed(tcb, desktop::ThreadRights::kObserve, &thread)) {
    return error;
  }
  desktop::ObjectInfo described{};
  auto result = desktop::base::objectInfo(thread, &described);
  releaseNamed(thread);
  if (failed(result)) {
    return errorOf(result);
  }

  auto length = strnlen(described.thread.name, sizeof(described.thread.name));
  if (length >= size) {
    return ERANGE;
  }
  memcpy(name, described.thread.name, length);
  name[length] = '\0';
  return 0;
}

void Sysdeps<ThreadExit>::operator()() {
  // Ends this thread only; the Exit sysdep ends the program.
  //
  // The code is zero because the kernel has nowhere to keep a thread's result: pthread_join reads
  // it from the control block.
  //
  // The record is queued for whichever thread drains the queue next, after this one's own drain,
  // which would find it still running. Own is read first, since it is thread-local.
  allocatorThreadDone();
  auto record = Own;
  releaseEnded();
  __desktop_releaseTls();
  if (record) {
    queue(record);
  }
  desktop::base::threadExit();
}

// The calling thread's ID, from the kernel rather than the control block. mlibc only asks before a
// control block exists, and keeps the answer there, which is where gettid() then finds it: programs
// such as Chromium call that as often as if it cost nothing.
//
// Without it every thread would report mlibc's fallback constant, and since mlibc's locks identify
// holders by ID, every thread would appear to hold every lock.
namespace {

pid_t currentThreadId() {
  desktop::ObjectInfo self;
  auto result = desktop::base::objectInfo(desktop::kCurrentThread, &self);
  return failed(result) ? 0 : static_cast<pid_t>(self.id);
}
} // namespace

pid_t Sysdeps<FutexTid>::operator()() { return currentThreadId(); }

pid_t Sysdeps<GetTid>::operator()() { return static_cast<pid_t>(this_tid()); }
} // namespace mlibc
