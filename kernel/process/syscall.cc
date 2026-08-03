/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call dispatch
 *   Desktop Kernel Core Component
 **********************************************************/
#include <desktop/syscall.h>
#include <private/process.h>

//
// This is the kernel side of common-include/desktop/syscall.h. It is not runtime/syscall.cc, which
// is an unrelated shim satisfying the single SYS_gettid reference libc++abi makes.
//
namespace desktop::kernel {

//
// Anything larger is written in several passes. The buffer is a kernel stack local, and the kernel
// stack is four pages, most of which the exception unwinder needs.
//
constexpr size_t kMaxWriteLength = 256;

//
// A range is in user space only if it fits entirely below the limit. The subtraction is arranged so
// that it cannot wrap: address + length would overflow to a small number for a large enough length
// and let the range through.
//
static bool isUserRange(const void *address, size_t length) {
  auto start = reinterpret_cast<uintptr_t>(address);
  return (length <= kUserAddressLimit) && (start <= kUserAddressLimit - length);
}

static int64_t systemCallWrite(const void *buffer, size_t length) {
  if (!isUserRange(buffer, length)) {
    return kSystemCallErrorAccess;
  }

  if (!Console) {
    return kSystemCallErrorAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();
  size_t written = 0;

  while (written < length) {
    char local[kMaxWriteLength];
    auto chunk = std::min(length - written, sizeof(local));

    if (!copyFromUserAddressSpace(root, local, addPtr(buffer, written), chunk)) {
      //
      // Report a short write if some of the buffer made it out before the unmapped page, which is
      // what a caller passing a partly valid buffer should see.
      //
      return written ? static_cast<int64_t>(written) : kSystemCallErrorAccess;
    }

    Console->write(local, chunk);
    written += chunk;
  }

  return static_cast<int64_t>(written);
}

void systemCallHandler(TrapFrame *frame) {
  switch (frame->rax) {
  case kSystemCallWrite:
    frame->rax = systemCallWrite(reinterpret_cast<const void *>(frame->rdi), frame->rsi);
    break;

  case kSystemCallExit:
    DbgPrintf("Process %u (%s) exited with code %ld", currentPcb()->currentProcess->getId(),
              currentPcb()->currentProcess->getImageName().c_str(), frame->rdi);
    terminateCurrentThread();

    //
    // terminateCurrentThread only asks the scheduler to run, and returns. Falling through to the
    // iretq would put the process back in ring three to keep executing until the scheduler
    // interrupt arrived, so wait here instead. This thread is terminated and is never selected
    // again, so the halt is not resumed.
    //
    for (;;) {
      asm volatile("hlt");
    }

  default:
    DbgPrintf("Process %u (%s) made unknown system call %lu", currentPcb()->currentProcess->getId(),
              currentPcb()->currentProcess->getImageName().c_str(), frame->rax);

    frame->rax = kSystemCallErrorNoCall;
    break;
  }
}
} // namespace desktop::kernel
