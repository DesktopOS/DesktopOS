/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Userspace pager system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/pager.h>
#include <kernel/port.h>

namespace desktop::kernel::syscall {

SystemCallError pagerCreate(PortHandle port, PagerHandle *pager) {
  auto portSlot = slotOf(port);
  if (!portSlot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();
  if (!isWritable(space, pager)) {
    return SystemCallError::kFault;
  }

  PortRights portRights;
  auto target = caller.handles().lookup<Port>(portSlot, portRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(portRights, PortRights::kSend)) {
    return SystemCallError::kAccessDenied;
  }

  auto created = Pager::create(std::move(target));
  auto value = PagerHandle(caller.handles().add(created, PagerRights::kAll));
  space.copyIn(pager, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagerCreatePageset(PagerHandle pager, uintptr_t key, size_t size,
                                   PagesetHandle *pageset) {
  auto pagerSlot = slotOf(pager);
  if (!pagerSlot) {
    return SystemCallError::kBadFile;
  }
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset)) {
    return SystemCallError::kFault;
  }

  PagerRights rights;
  auto owner = caller.handles().lookup<Pager>(pagerSlot, rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, PagerRights::kCreatePageset)) {
    return SystemCallError::kAccessDenied;
  }

  auto created = Pageset::createPaged(owner->state(), key, size);

  // The object is the pager's kernel memory. The pages are the file cache and charged to nobody, as
  // is the slot table describing them, which grows and shrinks with them.
  if (!chargeCreated(caller, *created, sizeof(Pageset))) {
    return SystemCallError::kNoMemory;
  }

  // Every right but kRevoke, since the pager owns what it created. Readers get a duplicate the
  // pager narrows; a file system serving a read-only volume leaves out kWrite (see
  // services/files.md). Never revocable: a pager already decides what every access sees, and can
  // fail pages instead. Also kPager, so this handle does not hold the pageset in use.
  auto value = PagesetHandle(caller.handles().add(created, created->creatorRights()));
  created->publish();
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

// The pageset a handle refers to, if this pager created it. A pager may only act on its own
// pagesets, which is what the checks below enforce.
static PagesetRef managedPageset(Process &caller, Pager &pager, PagesetHandle value) {
  auto slot = slotOf(value);
  if (!slot) {
    return nullptr;
  }

  PagesetRights rights;
  auto pageset = caller.handles().lookup<Pageset>(slot, rights);
  if (!pageset || (pageset->pager().get() != pager.state().get())) {
    return nullptr;
  }

  return pageset;
}

SystemCallError pagerSupplyPages(PagerHandle pager, PagesetHandle target, size_t targetOffset,
                                 PagesetHandle source, size_t sourceOffset, size_t size) {
  auto pagerSlot = slotOf(pager);
  auto sourceSlot = slotOf(source);
  if (!pagerSlot || !slotOf(target) || !sourceSlot) {
    return SystemCallError::kBadFile;
  }
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  PagerRights pagerRights;
  auto owner = caller.handles().lookup<Pager>(pagerSlot, pagerRights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(pagerRights, PagerRights::kManagePageset)) {
    return SystemCallError::kAccessDenied;
  }

  auto destination = managedPageset(caller, *owner, target);
  if (!destination) {
    return SystemCallError::kBadFile;
  }

  PagesetRights sourceRights;
  auto sourcePageset = caller.handles().lookup<Pageset>(sourceSlot, sourceRights);
  if (!sourcePageset || (sourcePageset == destination)) {
    return SystemCallError::kInvalid;
  }
  // Supplying moves the frames out of the source, which changes what it holds for every holder.
  if (!hasRights(sourceRights, PagesetRights::kRead | PagesetRights::kWrite)) {
    return SystemCallError::kAccessDenied;
  }

  destination->supply(targetOffset, *sourcePageset, sourceOffset, size);
  return SystemCallError::kSuccess;
}

static bool isFailure(SystemCallError value) {
  switch (value) {
  case SystemCallError::kNotFound:
  case SystemCallError::kUnexpected:
  case SystemCallError::kInterrupted:
  case SystemCallError::kBadFormat:
  case SystemCallError::kBadFile:
  case SystemCallError::kNotReady:
  case SystemCallError::kNoMemory:
  case SystemCallError::kAccessDenied:
  case SystemCallError::kFault:
  case SystemCallError::kBusy:
  case SystemCallError::kPeerClosed:
  case SystemCallError::kBufferTooSmall:
  case SystemCallError::kRemote:
  case SystemCallError::kAlready:
  case SystemCallError::kExists:
  case SystemCallError::kInvalid:
  case SystemCallError::kOutOfBounds:
  case SystemCallError::kDeadlock:
  case SystemCallError::kTooManyLinks:
  case SystemCallError::kIllegalSequence:
  case SystemCallError::kNoCall:
  case SystemCallError::kTimedOut:
  case SystemCallError::kCanceled:
    return true;
  case SystemCallError::kSuccess:
    return false;
  }
  return false;
}

// Resolves and checks the pager and pageset handles, as every call below needs.
static SystemCallError managing(PagerHandle pager, PagesetHandle target, PagesetRef &into) {
  auto pagerSlot = slotOf(pager);
  if (!pagerSlot || !slotOf(target)) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  PagerRights rights;
  auto owner = caller.handles().lookup<Pager>(pagerSlot, rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, PagerRights::kManagePageset)) {
    return SystemCallError::kAccessDenied;
  }

  into = managedPageset(caller, *owner, target);
  if (!into) {
    return SystemCallError::kBadFile;
  }

  return SystemCallError::kSuccess;
}

SystemCallError pagerFailPages(PagerHandle pager, PagesetHandle target, size_t offset, size_t size,
                               SystemCallError error) {
  if (!size || !isFailure(error)) {
    return SystemCallError::kInvalid;
  }

  PagesetRef destination;
  if (auto failure = managing(pager, target, destination); failure != SystemCallError::kSuccess) {
    return failure;
  }

  destination->fail(offset, size, error);
  return SystemCallError::kSuccess;
}

SystemCallError pagerReleasePages(PagerHandle pager, PagesetHandle target, size_t offset,
                                  size_t size) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  PagesetRef destination;
  if (auto error = managing(pager, target, destination); error != SystemCallError::kSuccess) {
    return error;
  }

  destination->releaseRequested(offset, size);
  return SystemCallError::kSuccess;
}

SystemCallError pagerAllowWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                 size_t size) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  PagesetRef destination;
  if (auto error = managing(pager, target, destination); error != SystemCallError::kSuccess) {
    return error;
  }

  destination->allowWrites(offset, size);
  return SystemCallError::kSuccess;
}

SystemCallError pagerRefuseWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                  size_t size, SystemCallError error) {
  if (!size || !isFailure(error)) {
    return SystemCallError::kInvalid;
  }

  PagesetRef destination;
  if (auto failure = managing(pager, target, destination); failure != SystemCallError::kSuccess) {
    return failure;
  }

  destination->refuseWrites(offset, size, error);
  return SystemCallError::kSuccess;
}

SystemCallError pagerRevokeWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                  size_t size) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  PagesetRef destination;
  if (auto error = managing(pager, target, destination); error != SystemCallError::kSuccess) {
    return error;
  }

  destination->revokeWrites(offset, size);
  return SystemCallError::kSuccess;
}

SystemCallError pagerDiscardPages(PagerHandle pager, PagesetHandle target, size_t offset,
                                  size_t size) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  PagesetRef destination;
  if (auto error = managing(pager, target, destination); error != SystemCallError::kSuccess) {
    return error;
  }

  destination->discard(offset, size);
  return SystemCallError::kSuccess;
}

SystemCallError pagerCollectPages(PagerHandle pager, PagesetHandle source, size_t sourceOffset,
                                  PagesetHandle into, size_t size, uint64_t *dirty) {
  auto intoSlot = slotOf(into);
  if (!intoSlot) {
    return SystemCallError::kBadFile;
  }
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();
  if (!isWritable(space, dirty)) {
    return SystemCallError::kFault;
  }

  PagesetRef collected;
  if (auto error = managing(pager, source, collected); error != SystemCallError::kSuccess) {
    return error;
  }

  PagesetRights intoRights;
  auto buffer = caller.handles().lookup<Pageset>(intoSlot, intoRights);
  if (!buffer || (buffer == collected)) {
    return SystemCallError::kInvalid;
  }

  // Requires kWrite and kAlloc, since an untouched buffer has no pages and the copy creates them.
  if (!hasRights(intoRights, PagesetRights::kWrite | PagesetRights::kAlloc)) {
    return SystemCallError::kAccessDenied;
  }

  uint64_t answer = 0;
  auto error = SystemCallError::kSuccess;
  try {
    collected->collect(sourceOffset, *buffer, 0, size, answer);
  } catch (const std::exception &e) {
    // The pages copied already are clean now, so the pager has to hear of them all the same.
    error = errorOf(e);
  }
  space.copyIn(dirty, &answer, sizeof(answer));
  return error;
}

SystemCallError pagerDetachPageset(PagerHandle pager, PagesetHandle target) {
  auto pagerSlot = slotOf(pager);
  if (!pagerSlot || !slotOf(target)) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  PagerRights rights;
  auto owner = caller.handles().lookup<Pager>(pagerSlot, rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, PagerRights::kManagePageset)) {
    return SystemCallError::kAccessDenied;
  }

  auto destination = managedPageset(caller, *owner, target);
  if (!destination) {
    return SystemCallError::kBadFile;
  }
  return destination->detach(true) ? SystemCallError::kSuccess : SystemCallError::kAlready;
}
} // namespace desktop::kernel::syscall
