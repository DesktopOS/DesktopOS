/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call dispatch
 *   Desktop Kernel Core Component
 **********************************************************/
#include <desktop/syscall.h>
#include <private/kernel.h>
#include <private/process.h>

// This is the kernel side of common-include/desktop/syscall.h. It is not runtime/syscall.cpp, which
// is an unrelated shim satisfying the single SYS_gettid reference libc++abi makes.
namespace desktop::kernel {

// Anything larger is written in several passes. The buffer is a kernel stack local, and the kernel
// stack is four pages, most of which the exception unwinder needs.
constexpr size_t kMaxWriteLength = 256;

// A range is in user space only if it fits entirely below the limit. The subtraction is arranged so
// that it cannot wrap: address + length would overflow to a small number for a large enough length
// and let the range through.
static bool isUserRange(const void *address, size_t length) {
  auto start = reinterpret_cast<uintptr_t>(address);
  return (length <= kUserAddressLimit) && (start <= kUserAddressLimit - length);
}

static int64_t systemCallWrite(int64_t descriptor, const void *buffer, size_t length) {
  // There is no descriptor table yet. Standard output and standard error both reach the console,
  // which is the only thing a program can write to; anything else is refused rather than silently
  // going there too.
  if ((descriptor != 1) && (descriptor != 2)) {
    return -kSystemCallErrorBadFile;
  }

  if (!isUserRange(buffer, length)) {
    return -kSystemCallErrorAccess;
  }

  if (!Console) {
    return -kSystemCallErrorAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();
  size_t written = 0;

  while (written < length) {
    char local[kMaxWriteLength];
    auto chunk = std::min(length - written, sizeof(local));

    if (!copyFromUserAddressSpace(root, local, addPtr(buffer, written), chunk)) {
      // Report a short write if some of the buffer made it out before the unmapped page, which is
      // what a caller passing a partly valid buffer should see.
      return written ? static_cast<int64_t>(written) : -kSystemCallErrorAccess;
    }

    Console->write(local, chunk);
    written += chunk;
  }

  return static_cast<int64_t>(written);
}

static int64_t systemCallAllocate(uintptr_t hint, size_t length) {
  // The hint is accepted and ignored. Honouring it would mean a virtual address allocator that can
  // place a mapping rather than only append one, which is the same work as making free reusable.
  (void)hint;

  if (!length) {
    return -kSystemCallErrorInvalid;
  }

  auto address = currentPcb()->currentProcess->mapAnonymous(length);
  if (!address) {
    return -kSystemCallErrorNoMemory;
  }

  return static_cast<int64_t>(reinterpret_cast<uintptr_t>(address));
}

static int64_t systemCallFree(void *address, size_t length) {
  if (!isUserRange(address, length)) {
    return -kSystemCallErrorAccess;
  }

  currentPcb()->currentProcess->unmapAnonymous(address, length);
  return 0;
}

static int64_t systemCallSetThreadPointer(void *address) {
  // A zero length range is still checked, so that a thread pointer at the very top of user space is
  // refused rather than accepted and then faulting on the first access through it.
  if (!isUserRange(address, 1)) {
    return -kSystemCallErrorAccess;
  }

  Thread::current()->setThreadPointer(address);
  return 0;
}

static int64_t systemCallClockGet(int64_t clock, uint64_t *seconds, uint64_t *nanoseconds) {
  uint64_t microseconds;

  switch (clock) {
  case kSystemCallClockRealtime:
    microseconds = getRealtimeClock();
    break;

  case kSystemCallClockMonotonic:
    microseconds = getMonotonicTicks();
    break;

  default:
    return -kSystemCallErrorInvalid;
  }

  if (!isUserRange(seconds, sizeof(*seconds)) || !isUserRange(nanoseconds, sizeof(*nanoseconds))) {
    return -kSystemCallErrorAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();
  uint64_t whole = microseconds / 1000000;
  uint64_t rest = (microseconds % 1000000) * 1000;

  // The two halves are written separately because they are separate pointers; a caller passing one
  // good and one bad gets the error and a partly written result, which is what a bad pointer earns.
  if (!userPhysicalAddress(root, seconds) || !userPhysicalAddress(root, nanoseconds)) {
    return -kSystemCallErrorAccess;
  }

  copyToUserAddressSpace(root, seconds, &whole, sizeof(whole));
  copyToUserAddressSpace(root, nanoseconds, &rest, sizeof(rest));
  return 0;
}

void systemCallHandler(TrapFrame *frame) {
  switch (frame->rax) {
  case kSystemCallWrite:
    frame->rax =
        systemCallWrite(frame->rdi, reinterpret_cast<const void *>(frame->rsi), frame->rdx);
    break;

  case kSystemCallExit:
    DbgPrintf("Process %u (%s) exited with code %ld", currentPcb()->currentProcess->getId(),
              currentPcb()->currentProcess->getImageName().c_str(), frame->rdi);
    terminateCurrentThread();

    // terminateCurrentThread only asks the scheduler to run, and returns. Falling through to the
    // iretq would put the process back in ring three to keep executing until the scheduler
    // interrupt arrived, so wait here instead. This thread is terminated and is never selected
    // again, so the halt is not resumed.
    for (;;) {
      asm volatile("hlt");
    }

  case kSystemCallAllocate:
    frame->rax = systemCallAllocate(frame->rdi, frame->rsi);
    break;

  case kSystemCallFree:
    frame->rax = systemCallFree(reinterpret_cast<void *>(frame->rdi), frame->rsi);
    break;

  case kSystemCallSetThreadPointer:
    frame->rax = systemCallSetThreadPointer(reinterpret_cast<void *>(frame->rdi));
    break;

  case kSystemCallClockGet:
    frame->rax = systemCallClockGet(frame->rdi, reinterpret_cast<uint64_t *>(frame->rsi),
                                    reinterpret_cast<uint64_t *>(frame->rdx));
    break;

  default:
    DbgPrintf("Process %u (%s) made unknown system call %lu", currentPcb()->currentProcess->getId(),
              currentPcb()->currentProcess->getImageName().c_str(), frame->rax);

    frame->rax = -kSystemCallErrorNoCall;
    break;
  }
}
} // namespace desktop::kernel
