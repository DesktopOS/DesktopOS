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

SystemCallError handleClose(Handle value) {
  auto raw = static_cast<uint64_t>(value);

  // A handle is thirty-two bits of the register it arrived in. Refusing anything wider here is what
  // stops the cast below from discarding the bits that made the value invalid.
  if (!value.isValid() || (raw > UINT32_MAX)) {
    return SystemCallError::kBadFile;
  }

  // Releasing the last reference to an object destroys it, so this is the first call that runs code
  // it does not control and the first that can be handed an exception from arbitrary depth. It is
  // written as though it cannot be: the dispatcher's barrier catches whatever a destructor raises.
  if (!currentPcb()->currentProcess->handles().remove(static_cast<handle>(raw))) {
    return SystemCallError::kBadFile;
  }

  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
