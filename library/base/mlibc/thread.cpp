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
// runs the function. ThreadExit follows mlibc's cleanup and hands the stack back for release.
// pthread synchronization and thread-local destructor handling remain in upstream mlibc.
namespace {

using desktop::SystemCallError;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

int errorOf(SystemCallError error) { return static_cast<int>(error); }

// Default stack size when none is requested: upstream's default, and the same 2 MB glibc and musl
// use.
constexpr size_t kDefaultStackSize = 0x200000;
constexpr size_t kPageSize = 0x1000;

// A stack this library allocated, recorded at its own top, above the words the trampoline reads.
// Supplied stacks have none: they are the program's to free.
//
// A thread cannot release the stack it runs on, so an ending thread queues its record on Ended and
// whoever next drains the queue releases the stack once the kernel says the thread has stopped:
// its thread object raises kSignalReady inside threadExit, after the thread's last instruction in
// ring three, so nothing touches the stack afterwards. The queue is drained by pthread_create and
// by every ending thread, so at most the threads that ended since the last drain and had not yet
// stopped by then hold a stack. Joining needs nothing: pthread_join reads the result from the
// control block, never the stack.
struct alignas(16) OwnedStack {
  OwnedStack *next;
  // Kept from Clone to ask whether the thread has stopped; closed when the stack is released.
  desktop::ThreadHandle thread;
  // The whole allocation, guard included.
  uintptr_t base;
  size_t size;
};
static_assert(!(sizeof(OwnedStack) % 16), "the trampoline's words below must stay aligned");

// Set in the trampoline's control block word when the stack has an OwnedStack. The block is
// aligned, so its low bit is free.
constexpr uintptr_t kOwnedStack = 1;

// Pushed by ending threads, and again by drains for threads not yet stopped. Drains take it whole,
// so no node is ever popped singly and a compare-and-swap cannot mistake a recycled one.
OwnedStack *Ended;

// This thread's record, or null for the first thread and for supplied stacks. Read by ThreadExit,
// which mlibc reaches from wherever the thread ends.
constinit thread_local OwnedStack *Own = nullptr;

OwnedStack *ownedStackOf(Tcb *tcb) {
  return reinterpret_cast<OwnedStack *>(reinterpret_cast<uintptr_t>(tcb->stackAddr) +
                                        tcb->stackSize) -
         1;
}

void queue(OwnedStack *stack) {
  auto head = __atomic_load_n(&Ended, __ATOMIC_RELAXED);
  do {
    stack->next = head;
  } while (
      !__atomic_compare_exchange_n(&Ended, &head, stack, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

// Releases a stack's addresses and pages. Its fields are read first, since the record goes with it.
void release(desktop::VmarHandle stacks, OwnedStack *stack) {
  auto thread = stack->thread;
  auto base = stack->base;
  auto size = stack->size;
  if (thread.isValid()) {
    desktop::base::handleClose(thread);
  }
  desktop::base::vmarFree(stacks, base, size);
}

// Releases every queued stack whose thread has stopped and queues the rest again. Uses no heap and
// no thread-local state, since ThreadExit calls it after both are torn down for the caller.
void releaseEnded() {
  auto stack = __atomic_exchange_n(&Ended, nullptr, __ATOMIC_ACQUIRE);
  if (!stack) {
    return;
  }

  desktop::VmarHandle stacks;
  if (failed(desktop::base::stackVmar(&stacks))) {
    // Not reached: a queued stack came from this reservation.
    for (OwnedStack *next; stack; stack = next) {
      next = stack->next;
      queue(stack);
    }
    return;
  }

  for (OwnedStack *next; stack; stack = next) {
    next = stack->next;
    uint32_t signals = 0;
    if (!failed(desktop::base::objectSignals(stack->thread, &signals)) &&
        (signals & desktop::kSignalReady)) {
      release(stacks, stack);
    } else {
      queue(stack);
    }
  }
}
} // namespace

// thread_entry.S. Declared as taking nothing because no signature describes it: the kernel enters
// it with arguments already on the stack, and only its address is used.
extern "C" void __mlibc_start_thread();

// The first C code a new thread runs. Not in namespace mlibc, since thread_entry.S calls it by this
// name.
//
// Nothing before the control block is installed may touch thread-local state: a new thread starts
// with fs at zero (the kernel restores a thread pointer on every switch, and this one has none
// yet), so a thread-local read would be a null dereference. That includes errno, and would include
// the stack protector canary if user mode used one; it does not, so this can be an ordinary
// function.
//
// `block` is the control block, with kOwnedStack set if the stack has a record.
extern "C" void __mlibc_enter_thread(void *entry, void *user_arg, uintptr_t block) {
  auto tcb = reinterpret_cast<Tcb *>(block & ~kOwnedStack);
  if (mlibc::sysdep<TcbSet>(tcb)) {
    __ensure(!"sys_tcb_set() failed");
  }
  if (block & kOwnedStack) {
    Own = ownedStackOf(tcb);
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
  OwnedStack *owned = nullptr;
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

    // At the top of the usable stack, so pthread_getattr_np's range includes it; a collector
    // scanning it finds only addresses this library owns.
    owned = reinterpret_cast<OwnedStack *>(allocated + allocationSize) - 1;
    owned->next = nullptr;
    owned->thread = {};
    owned->base = allocated;
    owned->size = allocationSize;
    block |= kOwnedStack;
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
  // Below the record, if there is one: it is 16-byte aligned, as the top is.
  auto sp =
      owned ? reinterpret_cast<uintptr_t *>(owned)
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
  // The control block is only read for the stack's record; the new thread takes what it needs from
  // its stack. It is a parameter for ports whose kernel installs the block during clone. mlibc has
  // already recorded the stack in it.
  //
  // The third word PrepareStack wrote is the block, tagged if the stack has a record.
  auto owned = (static_cast<uintptr_t *>(stack)[2] & kOwnedStack)
                   ? ownedStackOf(static_cast<Tcb *>(tcb))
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

  // A stack this library allocated keeps the handle, so whoever releases it can ask whether the
  // thread has stopped. Stored before the thread starts, which orders it before the thread queues
  // the record.
  if (!failed(result) && owned) {
    owned->thread = thread;
  }

  if (!failed(result)) {
    result = desktop::base::threadStart(thread);
  }

  if (failed(result) && owned) {
    // The thread never ran, so its stack can go now.
    desktop::VmarHandle stacks;
    if (!failed(desktop::base::stackVmar(&stacks))) {
      owned->thread = thread;
      release(stacks, owned);
    }
  } else if (!owned && thread.isValid()) {
    // Otherwise nothing needs this handle: a running thread holds its own reference.
    desktop::base::handleClose(thread);
  }

  if (failed(result)) {
    // Logged as well as returned: mlibc's thread_create ignores the result and reports success, so
    // a caller would otherwise see pthread_create succeed and wait forever in pthread_join for a
    // thread that does not exist.
    infoLogger() << "mlibc: could not create a thread, error " << errorOf(result) << frg::endlog;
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
  // The stack is queued for whichever thread drains the queue next, after this one's own drain,
  // which would find it still running.
  allocatorThreadDone();
  auto owned = Own;
  releaseEnded();
  if (owned) {
    queue(owned);
  }
  __desktop_releaseTls();
  desktop::base::threadExit();
}

// The calling thread's ID, from the kernel rather than the control block. mlibc only asks before a
// control block exists and caches the answer there.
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

pid_t Sysdeps<GetTid>::operator()() { return currentThreadId(); }
} // namespace mlibc
