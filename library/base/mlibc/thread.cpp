/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library thread system dependencies
 *   Desktop Base Library
 **********************************************************/
#include <abi-bits/errno.h>
#include <abi-bits/vm-flags.h>
#include <base/memory.h>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <mlibc/debug.hpp>
#include <mlibc/tcb.hpp>
#include <mlibc/thread.hpp>
#include <mlibc/threads.hpp>

// The sysdeps thread creation is written on, kept apart from sysdeps.cpp for the reason upstream
// keeps them apart: this is the one group that is more than a cast around a system call, and the
// only one with an assembly half beside it.
//
// mlibc's pthread implementation is complete and does not need porting. What it wants underneath is
// somewhere to put a stack, a way to start a thread on it, and a way for that thread to end -- the
// three sysdeps below. Everything above them, from pthread_join to condition variables to
// thread-local destructors, is upstream's and already builds.
//
// What thread creation looks like from here:
//
//   PrepareStack   places the stack and writes three words at the top of it
//   Clone          starts a thread at __mlibc_start_thread with that stack pointer
//   the trampoline pops those three words into argument registers (thread_entry.S)
//   enter_thread   installs the control block, waits for its identifier, runs the thread function
//   ThreadExit     ends the thread when mlibc's thread_exit has finished with it
//
// This is the shape every mlibc port uses. The Linux one differs only in that its kernel installs
// the control block during the clone; here the new thread installs its own, which is why the
// control block is one of the three words rather than something the trampoline already has.
namespace {

using desktop::SystemCallError;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

int errorOf(SystemCallError error) { return static_cast<int>(error); }

// What a thread gets when the caller did not ask for a size. Upstream's default, and the same two
// megabytes glibc and musl use.
constexpr size_t kDefaultStackSize = 0x200000;
constexpr size_t kPageSize = 0x1000;
} // namespace

// thread_entry.S. Declared as a function taking nothing because there is no signature that
// describes it: it is entered by the kernel rather than called, with its arguments already on the
// stack, and the only thing done with the name here is taking its address.
extern "C" void __mlibc_start_thread();

// The first thing a new thread runs that is written in C rather than assembly. Not in namespace
// mlibc: thread_entry.S calls it by this name.
//
// Nothing above the control block installation may touch anything thread-local. A new thread starts
// with fs at zero -- the kernel restores a thread pointer on every switch, and this one has not
// been given one yet -- so a thread-local read here would be a null dereference. That includes
// errno, and it would include the stack protector canary if user mode were compiled with one; it is
// not, which is what lets this be an ordinary function rather than more assembly.
extern "C" void __mlibc_enter_thread(void *entry, void *user_arg, Tcb *tcb) {
  if (mlibc::sysdep<TcbSet>(tcb)) {
    __ensure(!"sys_tcb_set() failed");
  }

  // The identifier is the parent's to write, and it does so after the call that started this thread
  // returned -- which may be after this thread is already running. Zero is the value it has until
  // then, and it is never a real one, so waiting for it to change is the handshake. mlibc's locks
  // compare identifiers to decide who holds them, so running before this would be running with an
  // identifier shared with every other thread that had not been told its own yet.
  while (!__atomic_load_n(&tcb->tid, __ATOMIC_RELAXED)) {
    mlibc::sysdep<FutexWait>(&tcb->tid, 0, nullptr);
  }

  mlibc::allocatorThreadInit();

  // Cancellation is enabled only now, for the same reason: a cancel arriving earlier would be one
  // acted on by a thread that is not yet fully itself.
  __atomic_fetch_or(&tcb->cancelBits, tcbCancelEnableBit, __ATOMIC_RELAXED);

  tcb->invokeThreadFunc(entry, user_arg);

  // Runs the thread's cleanup handlers, its thread-local destructors and its key destructors, then
  // reaches the ThreadExit sysdep below. It does not return.
  mlibc::thread_exit(tcb->returnValue);
}

namespace mlibc {

int Sysdeps<PrepareStack>::operator()(void **stack, void *entry, void *user_arg, void *tcb,
                                      size_t *stack_size, size_t *guard_size, void **stack_base) {
  if (!*stack_size) {
    *stack_size = kDefaultStackSize;
  }

  if (*stack) {
    // A stack the caller placed with pthread_attr_setstack. It owns the memory and is entitled to
    // get it back, so nothing here allocates, protects or frees. POSIX makes its guard the caller's
    // responsibility, and pthread_attr_getguardsize has to report that this implementation added
    // none.
    *guard_size = 0;
    *stack_base = *stack;
  } else {
    // The guard is a whole number of pages even when pthread_attr_setguardsize asked for less than
    // one. It sits below the usable stack on both supported architectures, whose stacks grow down.
    // Overflow is an allocation failure from pthread_create's point of view, and is caught before
    // either the address space or the caller's result is changed.
    if (*guard_size > SIZE_MAX - (kPageSize - 1)) {
      return EAGAIN;
    }
    *guard_size = (*guard_size + kPageSize - 1) & ~(kPageSize - 1);
    if (*stack_size > SIZE_MAX - *guard_size) {
      return EAGAIN;
    }
    auto allocationSize = *guard_size + *stack_size;

    uintptr_t allocated = 0;
    if (failed(desktop::base::allocate(0, allocationSize, desktop::MemoryPermissions::kReadWrite,
                                       &allocated))) {
      return EAGAIN;
    }

    // The allocation begins read/write because that is its immutable protection ceiling. Taking
    // access away from the low pages can then be undone by the same mapping machinery, while an
    // allocation made inaccessible initially could never be raised for the usable stack.
    if (*guard_size &&
        sysdep<VmProtect>(reinterpret_cast<void *>(allocated), *guard_size, PROT_NONE)) {
      desktop::base::release(allocated, allocationSize);
      return EAGAIN;
    }

    *stack_base = reinterpret_cast<void *>(allocated);
  }

  // The three words the trampoline reads, written in the reverse of the order it takes them. Three
  // rather than two because this port's threads install their own control block: the kernel is told
  // an entry point and a stack and nothing else, and only one argument register survives the trap
  // return, so everything else travels here.
  //
  // How many words the stack pointer is then moved by is the architecture's business, and the two
  // differ. x86-64 pops three, which is what puts the stack pointer back on a sixteen byte boundary
  // -- the top is aligned and three pushes leave it eight past one. AArch64 cannot do that:
  // SCTLR_EL1.SA faults on a misaligned stack pointer the moment it is used, so the trampoline
  // never sees one, and a fourth word is reserved here to keep the alignment through the call.
  auto sp = reinterpret_cast<uintptr_t *>(reinterpret_cast<uintptr_t>(*stack_base) + *guard_size +
                                          *stack_size);

#if defined(__aarch64__)
  --sp;
#endif

  *--sp = reinterpret_cast<uintptr_t>(tcb);
  *--sp = reinterpret_cast<uintptr_t>(user_arg);
  *--sp = reinterpret_cast<uintptr_t>(entry);
  *stack = reinterpret_cast<void *>(sp);
  return 0;
}

int Sysdeps<Clone>::operator()(void *tcb, pid_t *pid_out, void *stack) {
  // Nothing in the control block is read here: what the new thread needs from it, it takes off its
  // own stack. It is a parameter because ports whose kernel installs the block during the clone
  // pass it through to that call.
  (void)tcb;

  // Suspended, which is the whole reason the interface separates creation from starting: the
  // identifier below has to be readable before anything runs, and a thread that had already started
  // could reach its own control block first.
  //
  // The argument register goes unused. threadCreate offers one and three values have to arrive, so
  // they travel on the stack instead and this is null rather than one of the three.
  desktop::ThreadHandle thread;
  auto result = desktop::base::threadCreate(desktop::kCurrentProcess,
                                            reinterpret_cast<void *>(__mlibc_start_thread), stack,
                                            nullptr, &thread);

  uint64_t identifier = 0;
  if (!failed(result)) {
    result = desktop::base::threadGetId(thread, &identifier);
  }

  if (!failed(result)) {
    result = desktop::base::threadStart(thread);
  }

  // Whichever way this went. A running thread holds a reference of its own, so the handle that
  // named it here has done everything it was for.
  if (thread.isValid()) {
    desktop::base::handleClose(thread);
  }

  if (failed(result)) {
    // Logged rather than only returned. mlibc's thread_create discards what this hands back and
    // reports success regardless, so a caller would otherwise see pthread_create succeed and then
    // wait forever in pthread_join for a thread that was never made.
    infoLogger() << "mlibc: could not create a thread, error " << errorOf(result) << frg::endlog;
    return errorOf(result);
  }

  *pid_out = static_cast<pid_t>(identifier);
  return 0;
}

void Sysdeps<ThreadExit>::operator()() {
  // This thread and not the process. Exit is the other one: it is where the C library's exit ends
  // up, and exit ends a program.
  //
  // The code is zero because a thread's is not readable anywhere -- what a thread returned is in
  // its control block, which is where pthread_join reads it from, and the kernel has nowhere to
  // keep a second answer.
  allocatorThreadDone();
  desktop::base::exitThread(0);
}

// The identifier of the calling thread, read from the kernel rather than from the control block.
// mlibc asks this only before a control block exists, and caches it there; everything afterwards
// compares the cached value.
//
// Without it every thread would answer with the constant mlibc falls back to, and mlibc's locks
// decide who holds them by comparing identifiers -- so every thread would look like the holder of
// every lock any of them had taken.
namespace {

pid_t currentThreadId() {
  uint64_t identifier = 0;
  auto result = desktop::base::threadGetId(desktop::kCurrentThread, &identifier);
  return failed(result) ? 0 : static_cast<pid_t>(identifier);
}
} // namespace

pid_t Sysdeps<FutexTid>::operator()() { return currentThreadId(); }

pid_t Sysdeps<GetTid>::operator()() { return currentThreadId(); }
} // namespace mlibc
