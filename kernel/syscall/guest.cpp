/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <base/system/guest.h>
#include <kernel/guest.h>
#include <kernel/system.h>
#include <kernel/vmar.h>

// The kernel side of common-include/base/system/guest.h.
namespace desktop::kernel::syscall {
namespace {

// guestCreate's options, and the changes a monitor may make besides those any may, to a guest whose
// interrupt controllers it keeps.
#if defined(__x86_64__)
constexpr uint32_t kOptions = kGuestMonitorInterrupts;
#else
constexpr uint32_t kOptions = 0;
#endif
constexpr uint32_t kChanges = kVcpuRegisters | kVcpuException | kVcpuExceptionCode;
constexpr uint32_t kInterruptChanges = kVcpuInterrupt | kVcpuNonMaskable | kVcpuInterruptWindow |
                                       kVcpuNonMaskableWindow | kVcpuTaskPriority;

// The processor a handle names, if it carries `needed`.
VcpuRef resolveVcpu(VcpuHandle value, VcpuRights needed, SystemCallError &error) {
  VcpuRights rights;
  auto slot = slotOf(value);
  auto vcpu = slot ? currentProcess()->handles().lookup<Vcpu>(slot, rights) : nullptr;
  if (!vcpu) {
    error = SystemCallError::kBadFile;
    return nullptr;
  }

  if (!hasRights(rights, needed)) {
    error = SystemCallError::kAccessDenied;
    return nullptr;
  }
  return vcpu;
}

// The size of the structure a state kind transfers, or zero for no such kind.
size_t stateSize(VcpuStateKind kind) {
  switch (kind) {
  case VcpuStateKind::kGeneral:
    return sizeof(VcpuGeneralState);
  case VcpuStateKind::kSystem:
    return sizeof(VcpuSystemState);
  case VcpuStateKind::kVector:
    return sizeof(VcpuVectorState);
  case VcpuStateKind::kParavirtual:
    return sizeof(VcpuParavirtualState);
  case VcpuStateKind::kInterrupts:
    return sizeof(VcpuInterruptState);
  }
  return 0;
}

// Any of them.
union StateBuffer {
  VcpuGeneralState general;
  VcpuSystemState system;
  VcpuVectorState vector;
  VcpuParavirtualState paravirtual;
  VcpuInterruptState interrupts;
};
} // namespace

SystemCallError guestCreate(SystemHandle system, ProcessHandle payer, uint32_t options,
                            GuestHandle *guest, VmarHandle *memory) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, guest) || !isWritable(space, memory)) {
    return SystemCallError::kFault;
  }

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, SystemRights::kVms)) {
    return SystemCallError::kAccessDenied;
  }

  ProcessRights payerRights;
  auto paying = resolve(caller, payer, payerRights);
  if (!paying) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(payerRights, ProcessRights::kCharge)) {
    return SystemCallError::kAccessDenied;
  }
  auto account = paying->account();
  if (!account) {
    return SystemCallError::kPeerClosed;
  }

  if (options & ~kOptions) {
    return SystemCallError::kInvalid;
  }
  if (!guestsSupported()) {
    return SystemCallError::kNoCall;
  }

  VmarRef whole;
  auto created = Guest::create(account, (options & kGuestMonitorInterrupts) != 0, whole);
  if (!created->kernelCharge().take(account.get(), sizeof(Guest) + sizeof(AddressSpace)) ||
      !whole->kernelCharge().take(account.get(), sizeof(Vmar))) {
    return SystemCallError::kNoMemory;
  }

  // Room for both first, so that the second handle cannot fail after the first is installed.
  caller.handles().reserve(2);
  auto guestValue = GuestHandle(caller.handles().add(created, GuestRights::kAll));
  auto memoryValue = VmarHandle(caller.handles().add(whole, VmarRights::kAll));

  space.copyIn(guest, &guestValue, sizeof(guestValue));
  space.copyIn(memory, &memoryValue, sizeof(memoryValue));
  return SystemCallError::kSuccess;
}

SystemCallError vcpuCreate(GuestHandle guest, uint32_t number, VcpuHandle *vcpu) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, vcpu)) {
    return SystemCallError::kFault;
  }

  GuestRights rights;
  auto slot = slotOf(guest);
  auto target = slot ? caller.handles().lookup<Guest>(slot, rights) : nullptr;
  if (!target) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, GuestRights::kCreateVcpu)) {
    return SystemCallError::kAccessDenied;
  }
  if (number >= kGuestMostVcpus) {
    return SystemCallError::kInvalid;
  }

  auto created = Vcpu::create(target, number);
  if (!created) {
    return SystemCallError::kExists;
  }
  if (!chargeCreated(caller, *created, Vcpu::kernelBytes())) {
    return SystemCallError::kNoMemory;
  }

  auto value = VcpuHandle(caller.handles().add(created, VcpuRights::kAll));
  space.copyIn(vcpu, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError vcpuRun(VcpuHandle vcpu, VcpuExit *exit) {
  auto &space = currentProcess()->addressSpace();

  // Copied, since another thread of the caller can change it.
  VcpuExit local;
  if (!isWritable(space, exit) || !space.copyOut(&local, exit, sizeof(local))) {
    return SystemCallError::kFault;
  }

  SystemCallError error;
  auto target = resolveVcpu(vcpu, VcpuRights::kRun, error);
  if (!target) {
    return error;
  }
  auto changes = kChanges | (target->monitorInterrupts() ? kInterruptChanges : 0);
  if (!target->ownedByCaller() || (local.changes & ~changes)) {
    return SystemCallError::kInvalid;
  }

  Vcpu::Claim claim(*target);
  if (!claim) {
    return SystemCallError::kBusy;
  }

  error = target->runGuest(local);
  if (error != SystemCallError::kSuccess) {
    return error;
  }

  // The guest has run by now, so a buffer another thread unmapped meanwhile loses what it was told,
  // and the call fails with kFault.
  space.copyIn(exit, &local, sizeof(local));
  return SystemCallError::kSuccess;
}

SystemCallError vcpuInterrupt(VcpuHandle vcpu, uint32_t vector, uint32_t priority) {
  SystemCallError error;
  auto target = resolveVcpu(vcpu, VcpuRights::kInterrupt, error);
  if (!target) {
    return error;
  }

#if defined(__x86_64__)
  // The vectors below belong to exceptions.
  if ((vector < 16) || (vector > 255) || target->monitorInterrupts()) {
    return SystemCallError::kInvalid;
  }
#else
  // Shared peripheral interrupts. The others are each processor's, which the kernel raises.
  if ((vector < 32) || (vector > 1019) || (priority > 255)) {
    return SystemCallError::kInvalid;
  }
#endif

  target->interrupt(vector, static_cast<uint8_t>(priority));
  return SystemCallError::kSuccess;
}

SystemCallError vcpuKick(VcpuHandle vcpu) {
  SystemCallError error;
  auto target = resolveVcpu(vcpu, VcpuRights::kInterrupt, error);
  if (!target) {
    return error;
  }

  target->kick();
  return SystemCallError::kSuccess;
}

SystemCallError vcpuReadState(VcpuHandle vcpu, VcpuStateKind kind, void *buffer, size_t size) {
  auto expected = stateSize(kind);
  if (!expected || (size != expected)) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, buffer, size)) {
    return SystemCallError::kFault;
  }

  SystemCallError error;
  auto target = resolveVcpu(vcpu, VcpuRights::kReadState, error);
  if (!target) {
    return error;
  }

  StateBuffer local = {};
  {
    Vcpu::Claim claim(*target);
    if (!claim) {
      return SystemCallError::kBusy;
    }
    error = target->readState(kind, &local);
  }

  if (error == SystemCallError::kSuccess) {
    space.copyIn(buffer, &local, size);
  }
  return error;
}

SystemCallError vcpuWriteState(VcpuHandle vcpu, VcpuStateKind kind, const void *buffer,
                               size_t size) {
  auto expected = stateSize(kind);
  if (!expected || (size != expected)) {
    return SystemCallError::kInvalid;
  }

  StateBuffer local = {};
  if (!currentProcess()->addressSpace().copyOut(&local, buffer, size)) {
    return SystemCallError::kFault;
  }

  SystemCallError error;
  auto target = resolveVcpu(vcpu, VcpuRights::kWriteState, error);
  if (!target) {
    return error;
  }

  Vcpu::Claim claim(*target);
  if (!claim) {
    return SystemCallError::kBusy;
  }
  return target->writeState(kind, &local);
}
} // namespace desktop::kernel::syscall
