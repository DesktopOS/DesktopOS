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

// How long a process name may be. It is a diagnostic string, and this is the size of the buffer it
// is copied into on the kernel stack. Accepting an arbitrary length would mean a heap allocation
// whose size user mode chooses, which is not worth what the name is for.
constexpr size_t kMaxNameLength = 64;

// How many handles a process may be created holding. The buffers below are on the kernel stack, and
// this is the bound a channel message carries for the same reason. It is not a bound on what a
// process can end up with: everything past the first arrives over the channel that first one is.
constexpr size_t kMaxHandles = 64;

// The errno a refused take reports. Read before the cleanup that follows it rather than returned
// from inside a switch, because the handles this call had already installed have to come back out
// before it answers.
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

  // Both out parameters are proved writable before anything is created. The handles are the only
  // names for what this call makes, so a process that could not be reported is one nothing could
  // ever close.
  //
  // The handle array too, which is read as well as written: what a caller gets back in it is the
  // only way it can tell the new process what its handles are called.
  if (!isWritable(space, process) || !isWritable(space, addressSpace) ||
      (count && !isWritable(space, handles, count * sizeof(Handle)))) {
    return SystemCallError::kAccess;
  }

  char local[kMaxNameLength];
  if (!isReadable(space, name, nameLength) || !space.copyOut(local, name, nameLength)) {
    return SystemCallError::kAccess;
  }

  // Copied out of user memory rather than read through the pointer, for the reason channelWrite
  // gives: another thread of the caller can rewrite it at any point, and a handle that changed
  // after it was checked would be a different handle from the one that is taken.
  Handle named[kMaxHandles];
  if (count && !space.copyOut(named, handles, count * sizeof(Handle))) {
    return SystemCallError::kAccess;
  }

  handle slots[kMaxHandles];
  for (size_t i = 0; i < count; ++i) {
    // A reserved handle names what the caller is inside rather than a slot it holds, so there is
    // nothing here to move out. A caller meaning to hand over its own process duplicates the
    // reserved handle and passes what it gets back.
    if (isReserved(named[i])) {
      return SystemCallError::kInvalid;
    }

    slots[i] = slotOf(named[i]);
    if (!slots[i]) {
      return SystemCallError::kBadFile;
    }
  }

  // Length delimited rather than null terminated, so a name with an embedded zero is a name with an
  // embedded zero rather than a shorter one.
  auto created = Process::create(std::string(local, nameLength), creator.getId());

  // The whole of the lower half above the guard. The kernel's own loader narrows this for the one
  // process it starts, because it places that image with allocate() where the arena cannot see it;
  // a loader in user mode places everything as reservations, so there is nothing here for the arena
  // to have to avoid and nothing left for it to decide.
  created->addressSpace().setArena(kUserArenaStart, kUserAddressLimit);

  // Room for the handles before any of them is taken. take() below empties the caller's slots, and
  // there is no way back to them: a growth that failed after that point would be handles belonging
  // to neither process. This is what makes the pair of calls all or nothing.
  created->handles().reserve(count);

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

  // Last, because it is the step that cannot be undone. Everything above either failed having built
  // nothing or can be taken back by hand; from here on the handles have left the caller, and the
  // reservation above is what says the install below will find room for them.
  TransferredHandle taken[kMaxHandles];
  handle installed[kMaxHandles];

  if (count) {
    auto result = creator.handles().take(slots, count, taken);
    if (result != HandleTable::TakeResult::kTaken) {
      // Nothing was taken, so the caller still holds every handle it named, at the values it named
      // them by. What has to go is what this call built: removing the two handles drops the last
      // references to the process, which goes with them.
      creator.handles().remove(spaceValue);
      creator.handles().remove(processValue);
      return errorOfTake(result);
    }

    // Cannot fail. The reservation above is what found the room for these, which is the whole
    // reason it happened before the take rather than here.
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

  // exit only asks every thread to terminate, and this one is among them: the answer arrives at the
  // return to ring three, which is a few instructions past the end of this call. Terminating here
  // instead is the same thing sooner, and is what makes the call noreturn rather than one that
  // briefly puts a dead process's thread back in user mode.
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

  // The system process refuses, as InvalidOperationException, which the dispatcher reports as
  // kInvalid. Nothing hands out a handle to it, so this is a backstop rather than a case.
  target->exit(code);

  // A caller terminating the process it is running in does not come back from here, for the reason
  // processExit does not: it is one of the threads that was just asked to end.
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

  // Reading how a process ended needs no right beyond holding a handle to it, for the reason being
  // told that it ended needs none: it reveals nothing a caller who already names it could not learn
  // by watching.
  //
  // Nothing blocks here, so there is no second look at the pointer: the reservation it is in cannot
  // be released between the check above and the copy below by anything but another thread of this
  // process, which is a race the caller made and not one the kernel can lose anything to.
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

  // Watching a process is what kObserve is for, and how much memory it is using is a thing to
  // watch. The reserved handle a process names itself with carries every right, so this never
  // stands between a process and its own numbers.
  if (!hasRights(rights, ProcessRights::kObserve)) {
    return SystemCallError::kAccess;
  }

  // Read together and reported together, so that the two numbers describe one moment.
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

  // What this can cause is the process ending, so it is gated on the right that ends one rather
  // than on the one that watches it.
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

  // Both proved writable before the walk, and so before any lock is taken: isWritable takes a lock
  // of its own and produces a page a reservation has only promised, and neither may happen with the
  // live list held. A caller whose buffer is short is refused here, having had nothing written.
  if (!isWritable(space, reported) || !isWritable(space, entries, count * sizeof(*entries))) {
    return SystemCallError::kAccess;
  }

  // Staged on the kernel stack and copied out afterwards, so that the copy is not one more thing
  // done with the live list held. kMaxProcessListBatch is what keeps this inside the four pages a
  // thread's kernel stack has.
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
