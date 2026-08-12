/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory
 *   Desktop Base Library
 **********************************************************/
#include <base/memory.h>
#include <base/system/address_space.h>
#include <base/system/handle.h>
#include <base/system/vmar.h>

namespace desktop::base {
namespace {

// How much address space the process keeps for itself. Large enough that nothing a program does
// reaches the end of it, and small enough that the arena still has room for reservations a program
// makes on its own.
constexpr size_t kProcessVmarSize = 0x10000000000;

// The reservation, or zero before there is one. Written once, by whichever caller wins the exchange
// below; read without a lock, which is the whole reason it is the handle's value rather than a
// VmarHandle -- there is nothing to load atomically out of a class.
uint64_t ProcessVmarValue;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }
} // namespace

SystemCallError allocate(uintptr_t requestedStart, size_t size, uintptr_t *start) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return failed(result) ? result : vmarAlloc(vmar, requestedStart, size, start);
}

SystemCallError processVmar(VmarHandle *vmar) {
  if (auto existing = __atomic_load_n(&ProcessVmarValue, __ATOMIC_ACQUIRE)) {
    *vmar = VmarHandle(existing);
    return SystemCallError::kSuccess;
  }

  AddressSpaceHandle space;
  auto result = addressSpaceCurrent(&space);
  if (failed(result)) {
    return result;
  }

  uintptr_t start;
  VmarHandle reserved;
  result = vmarReserve(space, kProcessVmarSize, &start, &reserved);

  // The address space handle has done all it was for. What keeps the address space alive from here
  // is the reservation, on the kernel's side of the call, rather than a handle held in this
  // process.
  handleClose(space);

  if (failed(result)) {
    return result;
  }

  uint64_t expected = 0;
  if (__atomic_compare_exchange_n(&ProcessVmarValue, &expected, static_cast<uint64_t>(reserved),
                                  false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    *vmar = reserved;
    return SystemCallError::kSuccess;
  }

  // Another thread reached here first and its reservation is the one the process uses. Releasing
  // this one matters: it is otherwise a terabyte of addresses nothing can reach and nothing will
  // close.
  handleClose(reserved);
  *vmar = VmarHandle(expected);
  return SystemCallError::kSuccess;
}

SystemCallError release(uintptr_t start, size_t size) {
  VmarHandle vmar;
  auto result = processVmar(&vmar);

  return failed(result) ? result : vmarFree(vmar, start, size);
}
} // namespace desktop::base
