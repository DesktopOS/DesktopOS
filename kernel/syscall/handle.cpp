/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <private/kernel.h>
#include <private/object.h>

// The kernel side of common-include/base/system/handle.h.
namespace desktop::kernel::syscall {

long handleClose(Handle value) {
  auto raw = static_cast<uint64_t>(value);

  // A handle is thirty-two bits of the register it arrived in. Refusing anything wider here is what
  // stops the cast below from discarding the bits that made the value invalid.
  if (!value.isValid() || (raw > UINT32_MAX)) {
    return -kSystemCallErrorBadFile;
  }

  auto process = currentPcb()->currentProcess;

  // A barrier rather than error handling, and the first one on this path: releasing the last
  // reference to an object destroys it, so this is the first system call that runs code it does
  // not control. An exception leaving here unwinds through systemCallEntry into the trap frame's
  // ring three rip, finds no unwind information, and reaches std::terminate -- which this kernel
  // routes to panic. The same barrier belongs in the dispatcher once more than one call needs
  // it.
  try {
    if (!process->handles().remove(static_cast<handle>(raw))) {
      return -kSystemCallErrorBadFile;
    }
  } catch (const std::exception &e) {
    DbgPrintf("Process %u (%s) closing handle %lu raised: %s", process->getId(),
              process->getImageName().c_str(), raw, e.what());

    return -kSystemCallErrorInvalid;
  }

  return 0;
}
} // namespace desktop::kernel::syscall
