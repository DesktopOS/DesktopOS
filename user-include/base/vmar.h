/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtual memory address ranges
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/pageset.h>
#include <base/system/vmar.h>
#include <desktop/types.h>
#include <stddef.h>
#include <stdint.h>

// Programs that just want memory should use <base/memory.h>, which uses these the way the C library
// does. This is for placing something at a chosen address, such as a loader building an image, or
// for a range that can be released at once.
namespace desktop::base {

class AddressSpaceRef;
class VmarRef;

// An owned address space, such as a loader's handle to the process it is building. The current
// address space (kCurrentAddressSpace) is only ever a reference.
using AddressSpace = Owned<AddressSpaceRef>;

// An owned reservation. Closing it frees every page allocated in it and returns the addresses to
// the address space.
using Vmar = Owned<VmarRef>;

// A process's addresses, from which reservations are taken.
class AddressSpaceRef : public ObjectRef<AddressSpaceTag, AddressSpaceRef> {
public:
  using ObjectRef::ObjectRef;
};

// A reserved range of addresses, in which memory and mappings are placed.
class VmarRef : public ObjectRef<VmarTag, VmarRef> {
public:
  using ObjectRef::ObjectRef;

  VmarRef(VmarHandle handle, uintptr_t start, size_t size)
      : ObjectRef(handle), start_(start), size_(size) {}

  // The reservation's start and size. Carrying them is most of what this adds over the raw handle,
  // since every address in it is relative to them.
  //
  // Both are zero for a reservation adopted from a bare handle, and the size is what was requested,
  // not the rounded size, since no call reports that.
  uintptr_t start() const { return start_; }
  size_t size() const { return size_; }

  // Allocates zeroed anonymous memory in the reservation at `requestedStart`, or where the system
  // chooses if zero, and returns its address. `protection` is both the initial protection and the
  // permanent ceiling.
  //
  // Pages are produced as touched, so an oversized region only costs addresses until used.
  uintptr_t alloc(size_t size, MemoryPermissions protection, uintptr_t requestedStart = 0) const {
    return alloc(size, protection, protection, 0, requestedStart);
  }

  // The same with the ceiling given separately, so memory can start inaccessible and be opened
  // later, at a multiple of `alignment` (zero for a page). `options` is kVmarReplace or zero; see
  // vmarAlloc.
  uintptr_t alloc(size_t size, MemoryPermissions protection, MemoryPermissions maximumProtection,
                  size_t alignment, uintptr_t requestedStart = 0, uint32_t options = 0) const {
    VmarAllocRequest request{};
    request.vmar = handle_;
    request.requestedStart = requestedStart;
    request.size = size;
    request.protection = protection;
    request.maximumProtection = maximumProtection;
    request.alignment = alignment;
    request.options = options;

    uintptr_t start = 0;
    check(vmarAlloc(&request, &start));

    return start;
  }

  // Releases a range. Already free parts are not an error, and no rights are needed, so a caller
  // can always release what it took.
  void free(uintptr_t start, size_t size) const { check(vmarFree(handle_, start, size)); }

  // Frees the pages behind a range but keeps it allocated, so it reads as new memory. See
  // vmarDecommit.
  void decommit(uintptr_t start, size_t size) const { check(vmarDecommit(handle_, start, size)); }

  // Lazily frees the pages behind a range of anonymous memory. See vmarLazyFree.
  void lazyFree(uintptr_t start, size_t size) const { check(vmarLazyFree(handle_, start, size)); }

  // Maps a pageset into the reservation and returns the address. The protection is also the
  // ceiling. `options` is kVmarImage or zero; see vmarMap.
  //
  // Takes the protection and cache enumerations rather than the widened integers the call uses.
  // Rights are checked on both handles, so a mapping is never stronger than the weaker one.
  uintptr_t map(PagesetRef pageset, size_t size, MemoryPermissions protection,
                MemoryCache cache = MemoryCache::kWriteBack, size_t pagesetOffset = 0,
                uintptr_t requestedStart = 0, uint32_t options = 0) const {
    VmarMapRequest request{};
    request.vmar = handle_;
    request.requestedStart = requestedStart;
    request.size = size;
    request.protection = protection;
    request.maximumProtection = protection;
    request.cache = cache;
    request.pageset = pageset.handle();
    request.pagesetOffset = pagesetOffset;
    request.options = options;

    uintptr_t start = 0;
    check(vmarMap(&request, &start));

    return start;
  }

  // Changes the protection of a fully mapped range. The original mapping's protection is the
  // ceiling, so a downgrade can be undone but nothing new can be granted.
  void protect(uintptr_t start, size_t size, MemoryPermissions protection) const {
    check(vmarProtect(handle_, start, size, protection));
  }

  // Names the reservation in the kernel's fault reports: a fault here is reported as `name` plus
  // the offset from `base`. See vmarLabel.
  void label(const char *name, size_t length, uintptr_t base) const {
    check(vmarLabel(handle_, name, length, base));
  }

  // Reserves a range in `addressSpace` at `requestedStart`, or where the system chooses if zero,
  // at a multiple of `alignment` (zero for a page).
  //
  // A requested address in use throws AlreadyExistsException and one outside the arena
  // OutOfBoundsException; a different address is never substituted.
  static Vmar reserve(AddressSpaceRef addressSpace, size_t size, uintptr_t requestedStart = 0,
                      size_t alignment = 0);

protected:
  uintptr_t start_ = 0;
  size_t size_ = 0;
};

inline Vmar VmarRef::reserve(AddressSpaceRef addressSpace, size_t size, uintptr_t requestedStart,
                             size_t alignment) {
  // In and out: the call reads the requested address from the same place it writes the result.
  uintptr_t start = requestedStart;

  VmarHandle vmar;
  check(vmarReserve(addressSpace, size, alignment, &start, &vmar));

  return Vmar(VmarRef(vmar, start, size));
}
} // namespace desktop::base
