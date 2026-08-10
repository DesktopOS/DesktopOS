/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/process.h.
namespace desktop::kernel::syscall {

// How long a process name may be. It is a diagnostic string, and this is the size of the buffer it
// is copied into on the kernel stack. Accepting an arbitrary length would mean a heap allocation
// whose size user mode chooses, which is not worth what the name is for.
constexpr size_t kMaxNameLength = 64;

SystemCallError processCreate(const char *name, size_t nameLength, ProcessHandle *process,
                              AddressSpaceHandle *addressSpace) {
  if (!nameLength || (nameLength > kMaxNameLength)) {
    return SystemCallError::kInvalid;
  }

  auto &creator = *currentPcb()->currentProcess;
  auto &space = creator.addressSpace();
  auto root = creator.getPageDirectory();

  // Both out parameters are proved writable before anything is created. The handles are the only
  // names for what this call makes, so a process that could not be reported is one nothing could
  // ever close.
  if (!isWritable(space, process) || !isWritable(space, addressSpace)) {
    return SystemCallError::kAccess;
  }

  char local[kMaxNameLength];
  if (!isReadable(space, name, nameLength) ||
      !copyFromUserAddressSpace(root, local, name, nameLength)) {
    return SystemCallError::kAccess;
  }

  // Length delimited rather than null terminated, so a name with an embedded zero is a name with an
  // embedded zero rather than a shorter one.
  auto created = Process::create(std::string(local, nameLength));

  auto processValue = creator.handles().add(created, kProcessDefaultRights);

  // Both handles or neither. A caller left holding one of them and an error would have no way to
  // name the other, and so no way to release it.
  handle spaceValue;
  try {
    // Taking the address of the reference is what builds the table's reference to it. An address
    // space is refcounted like everything else a handle can name, so a pointer is a whole one.
    spaceValue = creator.handles().add(&created->addressSpace(), kAddressSpaceDefaultRights);
  } catch (...) {
    creator.handles().remove(processValue);
    throw;
  }

  auto processHandle = ProcessHandle(processValue);
  auto spaceHandle = AddressSpaceHandle(spaceValue);
  copyToUserAddressSpace(root, process, &processHandle, sizeof(processHandle));
  copyToUserAddressSpace(root, addressSpace, &spaceHandle, sizeof(spaceHandle));

  DbgPrintf("Process %u (%s) created process %u (%s)", creator.getId(),
            creator.getImageName().c_str(), created->getId(), created->getImageName().c_str());

  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
