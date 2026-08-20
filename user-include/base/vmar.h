/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// A program that only wants memory wants <base/memory.h> instead, which is these used the way the C
// library uses them. This is for a program placing something at an address it chose -- a loader
// building an image, or anything that wants a range it can release in one go.
namespace desktop::base {

class AddressSpaceRef;
class VmarRef;

// An address space this holds the last word on, which for a loader is the one belonging to the
// process it is building. Nothing owns the address space it is running in: that is
// kCurrentAddressSpace, which is a reference and cannot be anything else.
using AddressSpace = Owned<AddressSpaceRef>;

// A reservation this holds the last word on. Closing it releases every page allocated within it and
// returns the addresses to the address space.
using Vmar = Owned<VmarRef>;

// The addresses a process can reach, and what reservations are taken out of.
class AddressSpaceRef : public ObjectRef<AddressSpaceTag, AddressSpaceRef> {
public:
  using ObjectRef::ObjectRef;
};

// A range of addresses held against everything else that might want them, and the thing memory and
// mappings are placed in.
class VmarRef : public ObjectRef<VmarTag, VmarRef> {
public:
  using ObjectRef::ObjectRef;

  VmarRef(VmarHandle handle, uintptr_t start, size_t size)
      : ObjectRef(handle), start_(start), size_(size) {}

  // Where the reservation begins and how far it runs. Carrying them is most of what this has over
  // the call: every address within it is expressed against the two, and a caller holding only the
  // handle has to carry them alongside it anyway.
  //
  // Both are zero for a reservation adopted from a handle alone, and the size is what was asked for
  // rather than what the operating system rounded it up to -- there being no call that reports the
  // second.
  uintptr_t start() const { return start_; }
  size_t size() const { return size_; }

  // Anonymous, zeroed memory within the reservation, at `requestedStart` or wherever the operating
  // system chooses when that is zero. Protection is both its initial state and immutable ceiling.
  // Returns where it went.
  //
  // Pages are produced as they are touched, so a region larger than the memory behind it costs only
  // the addresses until it is used.
  uintptr_t alloc(size_t size, MemoryPermissions protection, uintptr_t requestedStart = 0) const {
    uintptr_t start = 0;
    check(vmarAlloc(handle_, requestedStart, size, static_cast<long>(protection), &start));

    return start;
  }

  // Gives a range back. Part of it that is already free is not an error, and this asks for no
  // rights, so a caller can always release what it took.
  void free(uintptr_t start, size_t size) const { check(vmarFree(handle_, start, size)); }

  // Places a window on a pageset within the reservation. Returns where it went.
  //
  // The protection and cache attributes are the enumerations they are, rather than the widened
  // longs the call carries them as. Rights are asked of the pageset as well as of this, so a
  // mapping is never stronger than the weaker of the two.
  uintptr_t map(PagesetRef pageset, size_t size, MemoryPermissions protection,
                MemoryCache cache = MemoryCache::kWriteBack, size_t pagesetOffset = 0,
                uintptr_t requestedStart = 0) const {
    VmarMapRequest request{};
    request.vmar = handle_;
    request.requestedStart = requestedStart;
    request.size = size;
    request.protection = static_cast<long>(protection);
    request.cacheAttributes = static_cast<long>(cache);
    request.pageset = pageset.handle();
    request.pagesetOffset = pagesetOffset;

    uintptr_t start = 0;
    check(vmarMap(&request, &start));

    return start;
  }

  // Changes the current protection of a fully mapped range. The original mapping establishes the
  // ceiling, so a temporary downgrade can be restored but cannot grant anything new.
  void protect(uintptr_t start, size_t size, MemoryPermissions protection) const {
    check(vmarProtect(handle_, start, size, static_cast<long>(protection)));
  }

  // Takes a range of addresses out of `addressSpace`, at `requestedStart` or wherever the operating
  // system chooses when that is zero.
  //
  // An address that is not free is AlreadyExistsException and one outside the arena is
  // OutOfBoundsException; neither is answered with a different address, a caller that named one
  // having done so because nothing else will do.
  static Vmar reserve(AddressSpaceRef addressSpace, size_t size, uintptr_t requestedStart = 0);

protected:
  uintptr_t start_ = 0;
  size_t size_ = 0;
};

inline Vmar VmarRef::reserve(AddressSpaceRef addressSpace, size_t size, uintptr_t requestedStart) {
  // In as well as out: the call reads what it is asked for from the same place it writes what it
  // gave.
  uintptr_t start = requestedStart;

  VmarHandle vmar;
  check(vmarReserve(addressSpace, size, &start, &vmar));

  return Vmar(VmarRef(vmar, start, size));
}
} // namespace desktop::base
