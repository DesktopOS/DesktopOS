/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/addressspace.h.
namespace desktop::kernel::syscall {

SystemCallError addressSpaceCurrent(AddressSpaceHandle *addressSpace) {
  auto &caller = *currentPcb()->currentProcess;
  auto &space = caller.addressSpace();

  // Before the handle is installed, for the reason processCreate gives: a handle that could not be
  // reported is one nothing could ever close.
  if (!isWritable(space, addressSpace)) {
    return SystemCallError::kAccess;
  }

  // Taking the address of the reference is what builds the table's reference to it. An address
  // space is refcounted like everything else a handle can name, so a pointer is a whole one.
  auto value = AddressSpaceHandle(caller.handles().add(&space, kAddressSpaceDefaultRights));
  space.copyIn(addressSpace, &value, sizeof(value));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
