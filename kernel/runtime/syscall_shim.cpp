/*
 * Desktop Kernel -- the sliver of syscall() that libc++abi needs.
 *
 * Nothing to do with kernel/syscall, which is the other side of this tree's own
 * system call interface. This is a C library entry point the kernel's copy of
 * libc++abi calls into, and it goes nowhere near ring three.
 *
 * musl declares `long syscall(long, ...)` and implements it in
 * stdc/internal/syscall.c, which this tree deliberately blanked: the kernel is
 * the thing on the other side of a syscall, so it has nobody to call.
 *
 * libc++abi 22 nevertheless names it. cxa_guard_impl.h picks its
 * PlatformThreadID implementation like this:
 *
 *     #elif defined(SYS_gettid) && _LIBCPP_HAS_THREAD_API_PTHREAD
 *       return static_cast<uint32_t>(syscall(SYS_gettid));
 *     #else
 *       constexpr uint32_t (*PlatformThreadID)() = nullptr;
 *
 * and common-include/musl/bits/syscall.h defines SYS_gettid, so the first
 * branch wins and the reference is unavoidable without patching libc++abi.
 * Supplying the one syscall it asks for is cheaper than carrying that patch,
 * and it is not a lie: SYS_gettid means "identify the calling thread", which
 * is a question this kernel can answer.
 *
 * What the thread id is for: __cxa_guard_acquire stores it in the guard
 * variable of a function-local static while the initialiser runs, so that a
 * second entry from the *same* thread is diagnosed as recursive initialisation
 * rather than deadlocking against itself. Returning a constant would be worse
 * than returning nothing -- every thread would look like the initialising one,
 * turning ordinary contention into a spurious recursive-init report.
 *
 * This is a cold path. libc++abi wraps the call in a LazyValue that is only
 * forced when a guard is found already pending, so an uncontended static
 * never reaches here.
 */

#include <desktop/process.h>
#include <internal/kernel.h>
#include <sys/syscall.h>

#include <cerrno>
#include <cstdarg>

extern "C" long syscall(long number, ...) {
  switch (number) {
  case SYS_gettid: {
    // Deliberately the raw pointer rather than Thread::Current(), which
    // returns a ThreadRef and would allocate a control block on a path that
    // can run before the heap is up. Zero is the right answer before the
    // scheduler exists: at that point there is only one thread of control, so
    // no guard can be contended and the value is never compared against.
    const desktop::kernel::ProcessorControlBlock *pcb = desktop::kernel::currentPcb();
    if (pcb == nullptr || pcb->currentThread == nullptr) {
      return 0;
    }
    return static_cast<long>(pcb->currentThread->getId());
  }

  default:
    // Anything else is a genuine porting bug rather than a runtime condition:
    // some newly linked upstream code has started expecting a Linux kernel
    // underneath it. Fail loudly enough to be found, but do not panic -- the
    // caller may well have a fallback.
    errno = ENOSYS;
    return -1;
  }
}
