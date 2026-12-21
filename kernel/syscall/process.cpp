/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include <kernel/system.h>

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
    return SystemCallError::kAccessDenied;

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
    return SystemCallError::kFault;
  }

  char local[kMaxNameLength];
  if (!space.copyOut(local, name, nameLength)) {
    return SystemCallError::kFault;
  }

  // Copied out of user memory rather than read through the pointer, as in channelWrite: another
  // thread of the caller could change it after it was checked.
  Handle named[kMaxHandles];
  if (count && !space.copyOut(named, handles, count * sizeof(Handle))) {
    return SystemCallError::kFault;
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

  // The process, its address space and top-level table, charged to the creator: an empty process
  // costs this whether or not it ever runs.
  if (!chargeCreated(creator, *created, sizeof(Process) + sizeof(AddressSpace) + kPageSize)) {
    return SystemCallError::kNoMemory;
  }

  // The whole lower half but the low 4 GB and 64 KB and the top page, which are never mapped. The
  // kernel's own loader narrows this for the one process it starts, since it places that image
  // outside the arena; a user-mode loader places everything as reservations, so the arena needs no
  // adjustment.
  created->addressSpace().setArena(kUserArenaStart, kUserMappingLimit);

  // Reserve room for the handles before taking any. take() below empties the caller's slots with no
  // way back, so a failed growth after that would leave handles belonging to neither process. This
  // makes the pair of calls all or nothing.
  created->handles().reserve(count);

  auto processValue = creator.handles().add(created, ProcessRights::kAll);

  // Executable only if the creator could make executable memory in its own: otherwise any program
  // could write code into a child and run it there.
  auto spaceRights = AddressSpaceRights::kAll;
  if (!hasRights(creator.addressSpaceRights(), AddressSpaceRights::kExecute)) {
    spaceRights = spaceRights & ~AddressSpaceRights::kExecute;
  }

  // Both handles or neither: a caller given one handle and an error could not release the other.
  handle spaceValue;
  try {
    // Taking the pointer builds the table's reference; address spaces are reference counted like
    // every other handle target.
    spaceValue = creator.handles().add(&created->addressSpace(), spaceRights);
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
    return SystemCallError::kAccessDenied;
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
    return SystemCallError::kFault;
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
    return SystemCallError::kFault;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Memory usage is observation, so it requires kObserve. A process's reserved self-handle carries
  // every right, so a process can always read its own numbers.
  if (!hasRights(rights, ProcessRights::kObserve)) {
    return SystemCallError::kAccessDenied;
  }

  // A reference rather than addressSpace(): the target may be ending on another processor, and
  // its teardown would free the address space under a plain one. Null once it has, and an ended
  // process holds no memory to report.
  auto targetSpace = target->addressSpaceRef();
  if (!targetSpace) {
    return SystemCallError::kPeerClosed;
  }

  // Read one after another without a lock, so a process using memory meanwhile can make them
  // disagree by what it did in between.
  desktop::ProcessMemoryInfo answer = {
      .residentPages = targetSpace->residentPages(),
      .privatePages = targetSpace->privatePages(),
      .tablePages = targetSpace->tablePages(),
      .compressedPages = targetSpace->compressedPages(),
      .lazyPages = targetSpace->lazyPages(),
      .ownedPages = targetSpace->ownedPages(),
      .pageLimit = targetSpace->pageLimit(),
  };

  if (auto *account = targetSpace->account()) {
    answer.pagesetPages = account->pagesetPages();
    answer.pagesetCompressedPages = account->pagesetCompressedPages();
    answer.kernelBytes = account->kernelBytes();
    answer.kernelLimit = account->kernelLimit();
  }

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError processSetLimit(ProcessHandle process, ProcessLimit limit, uint64_t value,
                                uint64_t *previous) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, previous)) {
    return SystemCallError::kFault;
  }

  if ((limit != ProcessLimit::kPages) && (limit != ProcessLimit::kKernelBytes)) {
    return SystemCallError::kInvalid;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // A limit can end the process or fail its calls, so this requires the right to terminate rather
  // than the right to observe.
  if (!hasRights(rights, ProcessRights::kTerminate)) {
    return SystemCallError::kAccessDenied;
  }

  // A reference, as in processMemoryInfo, so an exit on another processor cannot free the address
  // space, or the account it holds, while the limit is set.
  auto targetSpace = target->addressSpaceRef();
  auto *account = targetSpace ? targetSpace->account() : nullptr;
  if (!account) {
    return SystemCallError::kPeerClosed;
  }

  auto was = (limit == ProcessLimit::kPages) ? targetSpace->pageLimit() : account->kernelLimit();

  // Zero is no limit, so it is the highest of all. Every process holds a handle to itself with
  // every right, so without this rule a program could lift whatever limit it was given.
  auto raises = was && (!value || (value > was));
  if (raises && (target.get() == &caller)) {
    return SystemCallError::kAccessDenied;
  }

  if (limit == ProcessLimit::kPages) {
    targetSpace->setPageLimit(value);
  } else {
    account->setKernelLimit(value);
  }

  space.copyIn(previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
}

SystemCallError processSetPriority(ProcessHandle process, ProcessPriority priority,
                                   SystemHandle system) {
  Process::Priority level;
  switch (priority) {
  case ProcessPriority::kIdle:
    level = Process::Priority::kIdle;
    break;
  case ProcessPriority::kLow:
    level = Process::Priority::kLow;
    break;
  case ProcessPriority::kNormal:
    level = Process::Priority::kNormal;
    break;
  case ProcessPriority::kAboveNormal:
    level = Process::Priority::kAboveNormal;
    break;
  case ProcessPriority::kHigh:
    level = Process::Priority::kHigh;
    break;
  default:
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Lowering a process is less than ending it, so this takes the right to end it, as a limit does.
  if (!hasRights(rights, ProcessRights::kTerminate)) {
    return SystemCallError::kAccessDenied;
  }

  // Every launcher holds its child with every right, and any program can create a process, so a
  // process handle cannot be what allows outranking normal work. And every process holds itself
  // with every right, so without the second rule a lowered program could restore itself.
  auto raises = static_cast<int>(level) > static_cast<int>(target->getPriority());
  if ((level > Process::Priority::kNormal) || (raises && (target.get() == &caller))) {
    if (!system.isValid()) {
      return SystemCallError::kAccessDenied;
    }

    SystemRights systemRights;
    if (!caller.handles().lookup<System>(slotOf(system), systemRights)) {
      return SystemCallError::kBadFile;
    }

    if (!hasRights(systemRights, SystemRights::kRaisePriority)) {
      return SystemCallError::kAccessDenied;
    }
  }

  target->setPriority(level);
  return SystemCallError::kSuccess;
}

SystemCallError processSetEssential(ProcessHandle process, bool essential, SystemHandle system) {
  auto &caller = *currentProcess();

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Clearing the mark is less than ending the process, so it takes the right to end it, as lowering
  // a priority does.
  if (!hasRights(rights, ProcessRights::kTerminate)) {
    return SystemCallError::kAccessDenied;
  }

  // Every launcher holds its child with every right and every process holds itself so, so a process
  // handle cannot be what keeps a process from being ended for memory.
  if (essential) {
    if (!system.isValid()) {
      return SystemCallError::kAccessDenied;
    }

    SystemRights systemRights;
    if (!caller.handles().lookup<System>(slotOf(system), systemRights)) {
      return SystemCallError::kBadFile;
    }

    if (!hasRights(systemRights, SystemRights::kMarkEssential)) {
      return SystemCallError::kAccessDenied;
    }
  }

  target->setEssential(essential);
  return SystemCallError::kSuccess;
}

SystemCallError processSetBand(ProcessHandle process, ProcessBandSource source, ProcessBand band,
                               SystemHandle system) {
  if ((static_cast<unsigned>(source) >= kProcessBandSourceCount) ||
      (static_cast<unsigned>(band) > static_cast<unsigned>(ProcessBand::kFocused))) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  if (!system.isValid()) {
    return SystemCallError::kAccessDenied;
  }

  SystemRights systemRights;
  if (!caller.handles().lookup<System>(slotOf(system), systemRights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(systemRights, SystemRights::kRankProcesses)) {
    return SystemCallError::kAccessDenied;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  auto space = target->addressSpaceRef();
  if (!space) {
    return SystemCallError::kPeerClosed;
  }

  space->setBand(source, band);
  return SystemCallError::kSuccess;
}

SystemCallError processSetAddressSpaceRights(ProcessHandle process, AddressSpaceRights rights) {
  if ((rights & ~AddressSpaceRights::kAll) != AddressSpaceRights::kNone) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();

  ProcessRights processRights;
  auto target = resolve(caller, process, processRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(processRights, ProcessRights::kControl)) {
    return SystemCallError::kAccessDenied;
  }

  // Nothing beyond what the caller holds over its own memory, so a process cannot raise itself, and
  // one that may not make executable memory cannot get a child to make it.
  if (!hasRights(caller.addressSpaceRights(), rights)) {
    return SystemCallError::kAccessDenied;
  }

  target->setAddressSpaceRights(rights);
  return SystemCallError::kSuccess;
}

SystemCallError processList(uint64_t after, desktop::ProcessListEntry *entries, size_t *count) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxProcessListBatch, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  // Validated before the walk, and so before any lock: isWritable takes a lock and may fault in a
  // page, neither of which is allowed while holding the live list. A caller whose buffer is too
  // short is refused here with nothing written.
  if (!isWritable(space, entries, capacity * sizeof(*entries))) {
    return SystemCallError::kFault;
  }

  // Staged on the kernel stack and copied out afterwards, so the copy does not happen under the
  // live list lock. kMaxProcessListBatch keeps this within the thread's four-page kernel stack.
  desktop::ProcessListEntry staged[desktop::kMaxProcessListBatch];
  auto written = Process::list(after, staged, capacity);

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError threadList(uint64_t process, uint64_t after, desktop::ThreadListEntry *entries,
                           size_t *count) {
  auto &space = currentProcess()->addressSpace();
  size_t capacity = 0;
  if (auto error = readCapacity(space, count, desktop::kMaxProcessListBatch, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, entries, capacity * sizeof(*entries))) {
    return SystemCallError::kFault;
  }

  desktop::ThreadListEntry staged[desktop::kMaxProcessListBatch];
  size_t written = 0;
  if (!Process::listThreads(process, after, staged, capacity, written)) {
    return SystemCallError::kNotFound;
  }

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(count, &written, sizeof(written));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
