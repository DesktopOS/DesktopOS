/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <internal/boot_archive.h>
#include <internal/loader.h>
#include <internal/pageset.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/pageset.h.
namespace desktop::kernel::syscall {

SystemCallError pagesetCreate(size_t size, PagesetHandle *pageset) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentPcb()->currentProcess;
  auto &space = caller.addressSpace();

  // The out parameter before anything is created, for the reason vmarReserve gives: the handle is
  // the only name for what this makes, so one that could not be reported is one nothing could ever
  // close.
  if (!isWritable(space, pageset)) {
    return SystemCallError::kAccess;
  }

  // A size that overflows the rounding, and one past what a pageset may be, both throw and reach
  // user mode as an errno through the dispatcher.
  auto created = AnonymousPageset::create(size);

  // No unwinding if this throws. The reference here is the only one, so letting go of it destroys
  // the pageset on the way out.
  auto value = PagesetHandle(caller.handles().add(created));

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreatePhysical(uintptr_t address, size_t size, PagesetHandle *pageset) {
  auto &caller = *currentPcb()->currentProcess;

  // The whole of what stands between a program and every byte of physical memory, which is why it
  // is asked before anything else: naming an address the kernel is using would hand out the
  // kernel. An identity is a poor thing to check -- see initialProcessId -- and this call is one of
  // the reasons a real answer is needed.
  if (caller.getId() != initialProcessId()) {
    return SystemCallError::kAccess;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset)) {
    return SystemCallError::kAccess;
  }

  auto created = PhysicalPageset::create(address, size);
  auto value = PagesetHandle(caller.handles().add(created));

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetBootArchive(PagesetHandle *pageset, size_t *size) {
  auto &caller = *currentPcb()->currentProcess;
  auto &space = caller.addressSpace();

  if (!isWritable(space, pageset) || !isWritable(space, size)) {
    return SystemCallError::kAccess;
  }

  // A machine whose startup does not keep the archive has none to hand out, which is a thing that
  // is missing rather than a request that was wrong.
  if (!BootArchivePageset) {
    return SystemCallError::kNotFound;
  }

  auto extent = static_cast<size_t>(BootArchivePageset->getSize());
  auto value = PagesetHandle(caller.handles().add(BootArchivePageset));

  space.copyIn(pageset, &value, sizeof(value));
  space.copyIn(size, &extent, sizeof(extent));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetAlloc(PagesetHandle pageset, size_t offset, size_t size) {
  auto slot = slotOf(pageset);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto target = currentPcb()->currentProcess->handles().lookup<Pageset>(slot);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // An unaligned offset and a range running past the end of the pageset both throw, and reach user
  // mode as an errno through the dispatcher. Nothing here touches user memory: what the caller
  // names is an offset into the pageset rather than an address, which is the whole difference
  // between this and vmarAlloc.
  target->allocate(offset, size);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
