/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/device.h>
#include <kernel/system.h>
#include <limits>

// The kernel side of common-include/base/system/device.h.
namespace desktop::kernel::syscall {

SystemCallError deviceCreate(SystemHandle system, const DeviceDescription *description,
                             DeviceHandle *device) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kCreateDevice)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, device)) {
    return SystemCallError::kFault;
  }

  DeviceDescription local;
  if (!space.copyOut(&local, description, sizeof(local))) {
    return SystemCallError::kFault;
  }

  // Bad port runs throw and reach user mode as kInvalid through the dispatcher.
  auto created = Device::create(local);
  if (!chargeCreated(caller, *created, sizeof(Device))) {
    return SystemCallError::kNoMemory;
  }

  auto value = DeviceHandle(caller.handles().add(created, DeviceRights::kAll));
  space.copyIn(device, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError deviceAllocate(DeviceHandle device, size_t size, uint64_t addressLimit,
                               uint32_t flags, PagesetHandle *pageset, uint64_t *addresses) {
  auto &caller = *currentProcess();

  DeviceRights rights;
  auto owner = caller.handles().lookup<Device>(slotOf(device), rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, DeviceRights::kAllocate)) {
    return SystemCallError::kAccessDenied;
  }

  if (!size || (flags & ~(kPagesetRevocable | kDeviceContiguous))) {
    return SystemCallError::kInvalid;
  }

  auto contiguous = (flags & kDeviceContiguous) != 0;

  // Computed without adding kPageSize - 1, so a size near SIZE_MAX cannot wrap while validating the
  // output buffer. Pageset::roundSize validates the size itself.
  auto pages = size / kPageSize + ((size % kPageSize) ? 1 : 0);
  if (pages > std::numeric_limits<size_t>::max() / sizeof(*addresses)) {
    return SystemCallError::kInvalid;
  }

  auto entries = contiguous ? 1 : pages;
  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset) || !isWritable(space, addresses, entries * sizeof(*addresses))) {
    return SystemCallError::kFault;
  }

  // Zero means no limit, not a limit of zero.
  auto limit = addressLimit ? static_cast<physaddr_t>(addressLimit) : kNoAddressLimit;

  // Memory that cannot be found, or a contiguous size beyond the allocator's largest block, throws
  // and reaches user mode as an errno through the dispatcher.
  std::vector<uint64_t> allocated;
  auto created = owner->allocate(size, limit, contiguous, allocated);

  // The device holds the memory from here, so a failure to report it must take it back, or it
  // would stay allocated until the device was closed.
  PagesetHandle value;
  try {
    value = installPageset(caller, created, flags & kPagesetRevocable);
  } catch (...) {
    owner->unmap(*created);
    throw;
  }

  space.copyIn(addresses, allocated.data(), allocated.size() * sizeof(allocated.front()));
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError deviceMap(DeviceHandle device, PagesetHandle pageset, uint64_t addressLimit,
                          uint64_t *addresses) {
  auto &caller = *currentProcess();

  DeviceRights deviceRights;
  auto owner = caller.handles().lookup<Device>(slotOf(device), deviceRights);
  PagesetRights pagesetRights;
  auto memory = caller.handles().lookup<Pageset>(slotOf(pageset), pagesetRights);
  if (!owner || !memory) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(deviceRights, DeviceRights::kAllocate) ||
      !hasRights(pagesetRights, PagesetRights::kRead | PagesetRights::kWrite)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  auto size = memory->getSize() / kPageSize * sizeof(*addresses);
  if (!isWritable(space, addresses, size)) {
    return SystemCallError::kFault;
  }

  auto limit = addressLimit ? static_cast<physaddr_t>(addressLimit) : kNoAddressLimit;
  std::vector<uint64_t> mapped;
  owner->map(*memory, limit, mapped);

  // The device reaches the memory from here, so a failure to say where must take it back.
  try {
    space.copyIn(addresses, mapped.data(), size);
  } catch (...) {
    owner->unmap(*memory);
    throw;
  }
  return SystemCallError::kSuccess;
}

SystemCallError deviceUnmap(DeviceHandle device, PagesetHandle pageset) {
  auto &caller = *currentProcess();

  DeviceRights deviceRights;
  auto owner = caller.handles().lookup<Device>(slotOf(device), deviceRights);
  PagesetRights pagesetRights;
  auto memory = caller.handles().lookup<Pageset>(slotOf(pageset), pagesetRights);
  if (!owner || !memory) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(deviceRights, DeviceRights::kAllocate)) {
    return SystemCallError::kAccessDenied;
  }

  // No right on the pageset is needed: naming it is enough to say which memory, and only the
  // device's holder can stop the device holding it.
  if (!owner->unmap(*memory)) {
    return SystemCallError::kNotFound;
  }

  return SystemCallError::kSuccess;
}

SystemCallError deviceInvalidate(DeviceHandle device, uint32_t space, uint64_t address,
                                 uint64_t size) {
  auto &caller = *currentProcess();

  DeviceRights rights;
  auto owner = caller.handles().lookup<Device>(slotOf(device), rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, DeviceRights::kAllocate)) {
    return SystemCallError::kAccessDenied;
  }

  if (!owner->sharesTlb()) {
    return SystemCallError::kNoCall;
  }

  // The bound keeps one call from holding a processor for long, since each page is an instruction
  // every processor takes part in.
  constexpr uint64_t kMostInvalidated = uint64_t{4} << 30;
  if ((space >= kSharedTlbSpaces) || (size > kMostInvalidated) ||
      ((address | size) % kSharedTlbPage)) {
    return SystemCallError::kInvalid;
  }

#ifdef __aarch64__
  invalidateSharedTlb(space, address, size);
#endif
  return SystemCallError::kSuccess;
}

SystemCallError deviceGrantPorts(DeviceHandle device, uint32_t base, uint32_t count) {
  auto &caller = *currentProcess();

  DeviceRights rights;
  auto owner = caller.handles().lookup<Device>(slotOf(device), rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }

  // I/O addresses are 16 bits, so a range that does not fit is refused rather than clamped.
  if (!count || (uint64_t{base} + count > 0x10000)) {
    return SystemCallError::kInvalid;
  }

  if (!hasRights(rights, DeviceRights::kIoPorts) || !owner->decodes(base, count)) {
    return SystemCallError::kAccessDenied;
  }

  // Validate the request before checking what the machine supports, so a bad handle or range gets
  // the same error on every architecture. Only the grant itself needs an I/O space.
#ifndef __x86_64__
  return SystemCallError::kNoCall;
#else
  if (!caller.grantIoPorts(base, count)) {
    return SystemCallError::kOutOfBounds;
  }

  return SystemCallError::kSuccess;
#endif
}
} // namespace desktop::kernel::syscall
