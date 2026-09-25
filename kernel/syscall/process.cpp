/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

// The kernel side of common-include/base/system/process.h.
namespace desktop::kernel::syscall {

// Maximum process name length. The name is only diagnostic, and this is the size of the kernel
// stack buffer it is copied into; an arbitrary length would need a heap allocation sized by user
// mode.
constexpr size_t kMaxNameLength = 64;

// Maximum handles a process can be created with. The buffers below are on the kernel stack, and a
// channel message has the same bound for the same reason. It does not limit the process: further
// handles can arrive over the channel passed as the first.
constexpr size_t kMaxHandles = 64;

// The errno for a refused take. Computed before the cleanup that follows it rather than returned
// from inside a switch, because handles this call already installed must be removed before
// replying.
static SystemCallError errorOfTake(HandleTable::TakeResult result) {
  switch (result) {
  case HandleTable::TakeResult::kTaken:
    return SystemCallError::kSuccess;

  case HandleTable::TakeResult::kNoHandle:
    return SystemCallError::kBadFile;

  case HandleTable::TakeResult::kNoTransferRight:
    return SystemCallError::kAccess;

  case HandleTable::TakeResult::kRefused:
    return SystemCallError::kInvalid;
  }

  return SystemCallError::kInvalid;
}

SystemCallError processCreate(const char *name, size_t nameLength, Handle *handles, size_t count,
                              ProcessHandle *process, AddressSpaceHandle *addressSpace) {
  if (!nameLength || (nameLength > kMaxNameLength) || (count > kMaxHandles)) {
    return SystemCallError::kInvalid;
  }

  auto &creator = *currentProcess();
  auto &space = creator.addressSpace();

  // Validate both out parameters before creating anything. The handles are the only references to
  // what this call creates, so failing to report them would leak the process.
  //
  // The handle array too, which is both read and written: what the caller gets back in it is how it
  // tells the new process what its handles are.
  if (!isWritable(space, process) || !isWritable(space, addressSpace) ||
      (count && !isWritable(space, handles, count * sizeof(Handle)))) {
    return SystemCallError::kAccess;
  }

  char local[kMaxNameLength];
  if (!isReadable(space, name, nameLength) || !space.copyOut(local, name, nameLength)) {
    return SystemCallError::kAccess;
  }

  // Copied out of user memory rather than read through the pointer, as in channelWrite: another
  // thread of the caller could change it after it was checked.
  Handle named[kMaxHandles];
  if (count && !space.copyOut(named, handles, count * sizeof(Handle))) {
    return SystemCallError::kAccess;
  }

  handle slots[kMaxHandles];
  for (size_t i = 0; i < count; ++i) {
    // A reserved handle refers to something the caller is inside, not a slot it holds, so there is
    // nothing to move. A caller that wants to pass its own process duplicates the reserved handle
    // and passes the result.
    if (isReserved(named[i])) {
      return SystemCallError::kInvalid;
    }

    slots[i] = slotOf(named[i]);
    if (!slots[i]) {
      return SystemCallError::kBadFile;
    }
  }

  // Length-delimited rather than NUL-terminated, so an embedded zero stays part of the name.
  auto created = Process::create(std::string(local, nameLength), creator.getId());

  // The whole lower half above the guard. The kernel's own loader narrows this for the one process
  // it starts, since it places that image outside the arena; a user-mode loader places everything
  // as reservations, so the arena needs no adjustment.
  created->addressSpace().setArena(kUserArenaStart, kUserAddressLimit);

  // Reserve room for the handles before taking any. take() below empties the caller's slots with no
  // way back, so a failed growth after that would leave handles belonging to neither process. This
  // makes the pair of calls all or nothing.
  created->handles().reserve(count);

  auto processValue = creator.handles().add(created, ProcessRights::kAll);

  // Both handles or neither: a caller given one handle and an error could not release the other.
  handle spaceValue;
  try {
    // Taking the pointer builds the table's reference; address spaces are reference counted like
    // every other handle target.
    spaceValue = creator.handles().add(&created->addressSpace(), AddressSpaceRights::kAll);
  } catch (...) {
    creator.handles().remove(processValue);
    throw;
  }

  // Last, because it cannot be undone. Everything above either built nothing or can be removed;
  // after this the handles have left the caller, and the reservation above guarantees the install
  // finds room.
  TransferredHandle taken[kMaxHandles];
  handle installed[kMaxHandles];

  if (count) {
    auto result = creator.handles().take(slots, count, taken);
    if (result != HandleTable::TakeResult::kTaken) {
      // Nothing was taken, so the caller still holds all its handles. Removing the two new handles
      // drops the last references to the process, destroying it.
      creator.handles().remove(spaceValue);
      creator.handles().remove(processValue);
      return errorOfTake(result);
    }

    // Cannot fail, since room was reserved before the take.
    created->handles().addAll(taken, count, installed);
  }

  auto processHandle = ProcessHandle(processValue);
  auto spaceHandle = AddressSpaceHandle(spaceValue);
  space.copyIn(process, &processHandle, sizeof(processHandle));
  space.copyIn(addressSpace, &spaceHandle, sizeof(spaceHandle));

  for (size_t i = 0; i < count; ++i) {
    named[i] = Handle(installed[i]);
  }

  if (count) {
    space.copyIn(handles, named, count * sizeof(Handle));
  }

  return SystemCallError::kSuccess;
}

void processExit(long code) {
  currentProcess()->exit(code);

  // exit only asks every thread to terminate, including this one, which would stop at its return to
  // ring three a few instructions later. Terminating now is the same thing sooner, and makes the
  // call noreturn without briefly returning a dead process's thread to user mode.
  terminateCurrentThread();
}

SystemCallError processTerminate(ProcessHandle process, long code) {
  ProcessRights rights;
  auto target = resolve(*currentProcess(), process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ProcessRights::kTerminate)) {
    return SystemCallError::kAccess;
  }

  // The system process refuses with InvalidOperationException, which the dispatcher reports as
  // kInvalid. Nothing hands out a handle to it, so this is only a backstop.
  target->exit(code);

  // A caller terminating its own process does not return, as in processExit: it is one of the
  // threads just asked to end.
  if (target.get() == currentProcess()) {
    terminateCurrentThread();
  }

  return SystemCallError::kSuccess;
}

SystemCallError processGetExitCode(ProcessHandle process, long *exitCode) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, exitCode)) {
    return SystemCallError::kAccess;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Reading a process's exit status needs no right beyond a handle, just as waiting for the exit
  // does: it reveals nothing the holder could not learn by watching.
  //
  // Nothing blocks here, so the pointer is not rechecked: only another thread of this process could
  // release its reservation between the check and the copy, which is a race of the caller's own
  // making.
  if (!target->wait(0)) {
    return SystemCallError::kNotReady;
  }

  auto code = target->getExitCode();
  space.copyIn(exitCode, &code, sizeof(code));
  return SystemCallError::kSuccess;
}

SystemCallError processMemoryInfo(ProcessHandle process, desktop::ProcessMemoryInfo *info) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, info)) {
    return SystemCallError::kAccess;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Memory usage is observation, so it requires kObserve. A process's reserved self-handle carries
  // every right, so a process can always read its own numbers.
  if (!hasRights(rights, ProcessRights::kObserve)) {
    return SystemCallError::kAccess;
  }

  // Read together so both numbers describe the same moment.
  auto &targetSpace = target->addressSpace();
  desktop::ProcessMemoryInfo answer = {
      .residentPages = targetSpace.residentPages(),
      .privatePages = targetSpace.privatePages(),
      .tablePages = targetSpace.tablePages(),
      .compressedPages = targetSpace.compressedPages(),
  };

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError processSetPageLimit(ProcessHandle process, uint64_t pages, uint64_t *previous) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, previous)) {
    return SystemCallError::kAccess;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // This can cause the process to be ended, so it requires the right to terminate rather than the
  // right to observe.
  if (!hasRights(rights, ProcessRights::kTerminate)) {
    return SystemCallError::kAccess;
  }

  auto &targetSpace = target->addressSpace();
  auto was = targetSpace.pageLimit();
  targetSpace.setPageLimit(pages);

  space.copyIn(previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
}

SystemCallError processList(uint64_t after, desktop::ProcessListEntry *entries, size_t count,
                            size_t *reported) {
  if (!count || (count > desktop::kMaxProcessListBatch)) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();

  // Validate both before the walk, and so before any lock: isWritable takes a lock and may fault in
  // a page, neither of which is allowed while holding the live list. A caller whose buffer is too
  // short is refused here with nothing written.
  if (!isWritable(space, reported) || !isWritable(space, entries, count * sizeof(*entries))) {
    return SystemCallError::kAccess;
  }

  // Staged on the kernel stack and copied out afterwards, so the copy does not happen under the
  // live list lock. kMaxProcessListBatch keeps this within the thread's four-page kernel stack.
  desktop::ProcessListEntry staged[desktop::kMaxProcessListBatch];
  auto written = Process::list(after, staged, count);

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(reported, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError threadList(uint64_t process, uint64_t after, desktop::ThreadListEntry *entries,
                           size_t count, size_t *reported) {
  if (!count || (count > desktop::kMaxProcessListBatch)) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, reported) || !isWritable(space, entries, count * sizeof(*entries))) {
    return SystemCallError::kAccess;
  }

  desktop::ThreadListEntry staged[desktop::kMaxProcessListBatch];
  size_t written = 0;
  if (!Process::listThreads(process, after, staged, count, written)) {
    return SystemCallError::kNotFound;
  }

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(reported, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError processGetIds(ProcessHandle process, uint64_t *id, uint64_t *parentId) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, id) || !isWritable(space, parentId)) {
    return SystemCallError::kAccess;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  uint64_t processId = target->getId();
  uint64_t processParentId = target->getParentId();
  space.copyIn(id, &processId, sizeof(processId));
  space.copyIn(parentId, &processParentId, sizeof(processParentId));
  return SystemCallError::kSuccess;
}

} // namespace desktop::kernel::syscall
