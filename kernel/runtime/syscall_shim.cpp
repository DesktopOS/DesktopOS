/*
 * Desktop Kernel -- the sliver of syscall() that libc++abi needs.
 *
 * Nothing to do with kernel/syscall, which is the other side of this tree's own
 * system call interface. This is a C library entry point the kernel's copy of
 * libc++abi calls into, and it goes nowhere near ring three.
 *
 * The kernel has no syscall(): it is what system calls call into. But libc++abi's cxa_guard_impl.h
 * chooses its PlatformThreadID implementation like this:
 *
 *     #elif defined(SYS_gettid) && _LIBCPP_HAS_THREAD_API_PTHREAD
 *       return static_cast<uint32_t>(syscall(SYS_gettid));
 *     #else
 *       constexpr uint32_t (*PlatformThreadID)() = nullptr;
 *
 * and common-include/libc/sys/syscall.h defines SYS_gettid, so the first branch is taken. Supplying
 * the one call it needs is simpler than patching libc++abi, and SYS_gettid ("identify the calling
 * thread") is something the kernel can answer.
 *
 * __cxa_guard_acquire stores the thread ID in a function-local static's guard while its initializer
 * runs, so re-entry from the same thread is reported as recursive initialization instead of
 * deadlocking. A constant would be worse than nothing: every thread would look like the
 * initializing one, turning ordinary contention into a false recursive-initialization error.
 *
 * This is a cold path: libc++abi only calls it when a guard is already pending, so an uncontended
 * static never gets here.
 */

#include <kernel/kernel.h>
#include <kernel/process.h>
#include <sys/syscall.h>

#include <cerrno>
#include <cstdarg>

extern "C" long syscall(long number, ...) {
  switch (number) {
  case SYS_gettid: {
    // Uses the raw pointer rather than Thread::current(), which returns a ThreadRef and could run
    // before the heap is up. Zero is correct before the scheduler exists: there is only one thread,
    // so no guard can be contended and the value is never compared.
    const desktop::kernel::ProcessorControlBlock *pcb = desktop::kernel::currentPcb();
    if (pcb == nullptr || pcb->currentThread == nullptr) {
      return 0;
    }
    return static_cast<long>(pcb->currentThread->getId());
  }

  default:
    // Anything else means newly linked upstream code expects a Linux kernel, which is a porting
    // bug. Report it without panicking, since the caller may have a fallback.
    errno = ENOSYS;
    return -1;
  }
}
