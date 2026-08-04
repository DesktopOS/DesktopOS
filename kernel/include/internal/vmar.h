/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address range object (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/object.h>
#include <internal/address_space.h>
#include <internal/range_allocator.h>

namespace desktop::kernel {

// A reservation of user addresses, and what backs them.
//
// It is an object so that a handle can name it, and it holds a reference to the address space it
// reserves from: a range of addresses means nothing without the tables it is a range in, and a
// handle that outlives the process should keep those alive. The address space refers back with a
// raw pointer, which is what keeps the two from being a cycle nothing collects.
//
// Every method below runs with AddressSpace::regionLock_ held, and only the address space calls
// them. That is why there is no lock here: the fault handler has to find the reservation covering
// an address before it can ask it anything, and taking a second lock afterwards would order the
// two for no reason.
class Vmar : public Object {
public:
  // What backs a span of the reservation.
  //
  // A pageset kind belongs here when there is one, carrying the pageset and an offset into it --
  // which is why a record rather than a page table entry says what an address is. An entry has
  // nowhere to put either, and the page fault handler needs both to produce a page.
  enum class Kind { kAnonymous };

  struct Mapping {
    Kind kind;
    MemoryPermissions permissions;

    // Compared rather than inspected: the range allocator joins neighbouring spans that back
    // their addresses the same way, and this is what "the same way" means.
    bool operator==(const Mapping &other) const = default;
  };

  ~Vmar();

  uintptr_t start() const;
  uintptr_t limit() const;

  // The address space this reserves from. A reference rather than a pointer because it is held,
  // and so can never have gone away.
  AddressSpace &space() const;

private:
  friend class AddressSpace;

  explicit Vmar(AddressSpaceRef space);

  // Unplaced. AddressSpace::reserve builds one before it knows where it goes, so that finding the
  // addresses and taking ownership of what will hold them are not two things that can half happen.
  static VmarRef create(AddressSpaceRef space);
  void attach(uintptr_t start, uintptr_t limit);

  uintptr_t allocate(uintptr_t requestedStart, size_t size);
  void release(uintptr_t start, size_t size);
  void releaseAll();

  // Backs the page, unless nothing here claims it or what does forbids the access.
  bool fault(uintptr_t page, bool write, bool fetch);

  RangeAllocator<Mapping> mappings_;
  AddressSpaceRef space_;
  uintptr_t start_;
  uintptr_t limit_;
};
} // namespace desktop::kernel
