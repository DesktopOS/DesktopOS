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

  auto processValue = creator.handles().add(created, ProcessRights::kAll);

  // Both handles or neither. A caller left holding one of them and an error would have no way to
  // name the other, and so no way to release it.
  handle spaceValue;
  try {
    // Taking the address of the reference is what builds the table's reference to it. An address
    // space is refcounted like everything else a handle can name, so a pointer is a whole one.
    spaceValue = creator.handles().add(&created->addressSpace(), AddressSpaceRights::kAll);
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

void processExit(long code) {
  currentPcb()->currentProcess->exit(code);

  // exit only asks every thread to terminate, and this one is among them: the answer arrives at the
  // return to ring three, which is a few instructions past the end of this call. Terminating here
  // instead is the same thing sooner, and is what makes the call noreturn rather than one that
  // briefly puts a dead process's thread back in user mode.
  terminateCurrentThread();
}

SystemCallError processTerminate(ProcessHandle process, long code) {
  auto slot = slotOf(process);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  ProcessRights rights;
  auto target = currentPcb()->currentProcess->handles().lookup<Process>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ProcessRights::kTerminate)) {
    return SystemCallError::kAccess;
  }

  // The system process refuses, as InvalidOperationException, which the dispatcher reports as
  // kInvalid. Nothing hands out a handle to it, so this is a backstop rather than a case.
  target->exit(code);

  // A caller terminating the process it is running in does not come back from here, for the reason
  // processExit does not: it is one of the threads that was just asked to end.
  if (target.get() == currentPcb()->currentProcess) {
    terminateCurrentThread();
  }

  return SystemCallError::kSuccess;
}

SystemCallError processWait(ProcessHandle process, long timeout, long *exitCode) {
  auto slot = slotOf(process);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentPcb()->currentProcess;

  // Before the wait, so that a caller that named memory it cannot write is told so rather than
  // blocking and finding out afterwards.
  if (exitCode && !isWritable(caller.addressSpace(), exitCode)) {
    return SystemCallError::kAccess;
  }

  ProcessRights rights;
  auto target = caller.handles().lookup<Process>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Waiting for a process needs no right beyond holding a handle to it. Being told that something
  // has ended reveals nothing a caller who already names it could not learn by watching.
  if (!target->wait(timeout)) {
    return SystemCallError::kNotReady;
  }

  if (exitCode) {
    auto code = target->getExitCode();

    // Asked again, because the wait can last as long as the caller allowed and the memory the
    // pointer is in can be released while it does.
    if (!isWritable(caller.addressSpace(), exitCode)) {
      return SystemCallError::kAccess;
    }

    caller.addressSpace().copyIn(exitCode, &code, sizeof(code));
  }

  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
