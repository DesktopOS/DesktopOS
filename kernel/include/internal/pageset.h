/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set object (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/memory.h>
#include <desktop/object.h>
#include <desktop/syncbase.h>
#include <internal/memory.h>
#include <vector>

namespace desktop::kernel {

class Pageset;
typedef boost::intrusive_ptr<Pageset> PagesetRef;

// A container of physical pages, which vmarMap places in a reservation.
//
// It is not memory that belongs to a process. It exists on its own, and any number of reservations
// in any number of address spaces can have a window onto the same pages. That is what makes it an
// object rather than another kind of Vmar mapping: the pages have to outlive every mapping of them,
// and a reference from each mapping is what says so.
//
// It has no name in the object namespace. A handle is the only way to reach one, and there is no
// process it could sensibly hang under, since it may belong to several at once.
//
// A new pageset is empty. Nothing is allocated until pagesetAlloc says which pages, and nothing is
// produced until a mapping is touched, so a pageset larger than the memory that ends up in it costs
// only the table below.
class Pageset : public Object {
public:
  // Where the pages came from, which is what the destructor needs to know: a pageset over a
  // physical range the caller named borrows its pages and must not put them on the free list.
  enum class Kind { kAnonymous };

  ~Pageset();

  // Claims a range of pages, which is what makes them part of the pageset. It does not produce
  // them: a page arrives when a mapping is touched, and until then an allocated page and one that
  // has been touched are the same page of zeroes.
  //
  // Pages that are already claimed are left as they are, so this is idempotent and the caller does
  // not have to know what it did last time.
  void allocate(size_t offset, size_t size);

  // The page at an offset, produced if this is the first time anything has asked for it. Zero when
  // the offset names no page of this pageset or one that is not allocated, which a mapping reports
  // as a fault it could not resolve: a pageset says which of its pages exist, and a mapping only
  // says where they appear.
  //
  // The page is kept, so every mapping of that offset -- in this address space or any other, now or
  // later -- is handed the same page. That is the whole of what sharing means here.
  physaddr_t fault(size_t offset);

  // Rounded up to whole pages, which is the size the pageset really has.
  uint64_t getSize() const override;

  static PagesetRef create(size_t size);

private:
  // The largest pageset this will create. The bound is really on the table below, which is one
  // entry per page and is built up front: a gigabyte of pages is two megabytes of entries, taken
  // out of a pool that is itself made of committed pages. Refusing a larger request is what keeps
  // one call from spending the kernel's memory describing pages nothing has asked for yet, and the
  // number can rise when the table stops being flat.
  static constexpr size_t kMaxSize = 0x40000000;

  // A slot is one of three things and the value says which: a page that is not allocated, one that
  // is allocated but has nothing behind it yet, or the page behind it.
  //
  // Every physical page address is page aligned, so no address a slot can hold has a low bit set,
  // and both sentinels are built out of that. Out of that rather than out of which pages the
  // allocator happens never to hand out, because a pageset over a physical range the caller named
  // is filled from somewhere other than the free list and would not inherit that guarantee.
  static constexpr physaddr_t kUnallocated = 1;
  static constexpr physaddr_t kAllocated = 3;
  static_assert(kPageSize > kAllocated);

  static bool materialized(physaddr_t slot) { return !(slot & (kPageSize - 1)); }

  Pageset(Kind kind, size_t size, std::vector<physaddr_t> pages);

  // One slot per page, sized once and never resized. Flat and eager because the page fault handler
  // writes into it and may not allocate: a slot it can index is a slot it can fill without asking
  // anyone for memory. A structure that grew as pages arrived would allocate on exactly that path,
  // and the range allocator the reservations use would allocate on every page besides -- it earns
  // its keep by merging neighbouring spans that carry equal payloads, and a per-page physical
  // address is a payload no two spans can ever share.
  //
  // The price is eight bytes per page of the pageset, spent at creation whether or not the pages
  // ever are. When that stops being affordable the answer is a second level whose leaves
  // pagesetAlloc allocates, which keeps the fault path allocation free for the same reason.
  std::vector<physaddr_t> pages_;

  // Its own lock rather than Object::lock_, for the reason AddressSpace::regionLock_ is its own:
  // that one is taken by Object::waitMultiple on arbitrary objects, and ordering a page fault
  // against it would order this against every object in the system.
  //
  // It is the innermost lock a fault takes. The fault finds the reservation covering the address
  // under AddressSpace::regionLock_ and only then asks the pageset, and a pageset holds no
  // reference back to any address space, so there is no other direction for the pair to be taken
  // in.
  Spinlock pagesLock_;

  size_t size_;
  Kind kind_;
};
} // namespace desktop::kernel
