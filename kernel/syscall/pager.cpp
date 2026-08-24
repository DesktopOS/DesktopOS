/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
    return SystemCallError::kAccess;
  }

  PortRights portRights;
  auto target = caller.handles().lookup<Port>(portSlot, portRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(portRights, PortRights::kSend)) {
    return SystemCallError::kAccess;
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
    return SystemCallError::kAccess;
  }

  PagerRights rights;
  auto owner = caller.handles().lookup<Pager>(pagerSlot, rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, PagerRights::kCreatePageset)) {
    return SystemCallError::kAccess;
  }

  auto created = Pageset::createPaged(owner->state(), key, size);
  constexpr auto kPagesetRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                  PagesetRights::kRead | PagesetRights::kExecute;
  auto value = PagesetHandle(caller.handles().add(created, kPagesetRights));
  created->publish();
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

// The pageset a handle names, if it is one this pager made. A pager may only act on its own, which
// is the whole of what the handle checks below are for.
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
    return SystemCallError::kAccess;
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
  if (!hasRights(sourceRights, PagesetRights::kRead)) {
    return SystemCallError::kAccess;
  }

  destination->supply(targetOffset, *sourcePageset, sourceOffset, size);
  return SystemCallError::kSuccess;
}

static bool isFailure(long value) {
  switch (static_cast<SystemCallError>(value)) {
  case SystemCallError::kNotFound:
  case SystemCallError::kUnexpected:
  case SystemCallError::kBadFormat:
  case SystemCallError::kBadFile:
  case SystemCallError::kNotReady:
  case SystemCallError::kNoMemory:
  case SystemCallError::kAccess:
  case SystemCallError::kExists:
  case SystemCallError::kInvalid:
  case SystemCallError::kOutOfBounds:
  case SystemCallError::kDeadlock:
  case SystemCallError::kNoCall:
  case SystemCallError::kTimedOut:
  case SystemCallError::kCanceled:
    return true;
  case SystemCallError::kSuccess:
    return false;
  }
  return false;
}

SystemCallError pagerFailPages(PagerHandle pager, PagesetHandle target, size_t offset, size_t size,
                               long error) {
  auto pagerSlot = slotOf(pager);
  if (!pagerSlot || !slotOf(target)) {
    return SystemCallError::kBadFile;
  }
  if (!size || !isFailure(error)) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  PagerRights rights;
  auto owner = caller.handles().lookup<Pager>(pagerSlot, rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, PagerRights::kManagePageset)) {
    return SystemCallError::kAccess;
  }

  auto destination = managedPageset(caller, *owner, target);
  if (!destination) {
    return SystemCallError::kBadFile;
  }
  destination->fail(offset, size, static_cast<SystemCallError>(error));
  return SystemCallError::kSuccess;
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
    return SystemCallError::kAccess;
  }

  auto destination = managedPageset(caller, *owner, target);
  if (!destination) {
    return SystemCallError::kBadFile;
  }
  return destination->detach(true) ? SystemCallError::kSuccess : SystemCallError::kNotReady;
}
} // namespace desktop::kernel::syscall
