/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/spinlock.h>
#include <vector>

namespace desktop::kernel {

class Pageset;
class PagerRequest;
typedef boost::intrusive_ptr<Pageset> PagesetRef;
typedef boost::intrusive_ptr<PagerRequest> PagerRequestRef;
void intrusive_ptr_add_ref(PagerRequest *request);
void intrusive_ptr_release(PagerRequest *request);

// What asking a pageset for one page found. A missing anonymous page and a pager page that has to
// wait are deliberately different: the first means the mapping has nothing to show, while the
// second is an answer userspace can still produce.
struct PagesetFault {
  enum class Kind { kReady, kAbsent, kWait, kFailed } kind;
  physaddr_t physical = 0;
  PagerRequestRef request;
  SystemCallError error = SystemCallError::kSuccess;
};

// A container of physical pages, which vmarMap places in a reservation.
//
// It is not memory that belongs to a process. It exists on its own, and any number of reservations
// in any number of address spaces can have a window onto the same pages. That is what makes it an
// object rather than another kind of Vmar mapping: the pages have to outlive every mapping of them,
// and a reference from each mapping is what says so.
//
// A handle is the only way to reach one, and it may belong to several processes at once.
//
// This is the whole of what a mapping knows: an extent, which pages of it are claimed, and what is
// behind an offset. Where those pages come from belongs to the derived class, and the two below
// answer the same questions in ways that have almost nothing in common -- one keeps a page at a
// time and hands them back at the end, the other is two numbers describing memory that was already
// there.
class Pageset : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a pageset can only check a pageset's rights. The subclasses inherit it: what a handle
  // permits is a property of the kind of thing it names rather than of how the pages are found.
  using Rights = PagesetRights;

  ObjectType type() const override { return ObjectType::kPageset; }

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
  PagesetFault fault(size_t offset, bool allowPager = true);

  // Rounded up to whole pages, which is the size the pageset really has.
  uint64_t getSize() const;

  // Whether the kernel's direct map also reaches these pages, which is what decides whether a
  // mapping of them may ask for a cache attribute other than write-back, and whether a copy of one
  // of them can be taken at all.
  //
  // The question is not what the caller wants the memory to behave like. It is whether anything
  // else is already looking at those pages another way: the direct map is write-back, the kernel
  // reads user memory through it rather than through the mapping, and two views of one page with
  // two cache types is architecturally undefined on both ports.
  virtual bool directMapped() const = 0;

protected:
  explicit Pageset(size_t size);

  // Rounds a size a caller asked for up to whole pages, throwing InvalidParameterException when it
  // is zero or when the rounding wraps. The second is the one worth having: a rounding that wrapped
  // would build a tiny pageset for an enormous request rather than refusing it.
  static size_t roundSize(size_t size);

  // Claims count pages starting at index. The range has been checked to lie within the pageset, and
  // claiming a page that is already claimed does nothing.
  virtual void claim(size_t index, size_t count) = 0;

  // The page at an index within the pageset, produced if this is the first time anything has asked
  // for it, or zero if that page is not claimed. The index is within the pageset.
  virtual PagesetFault producePage(size_t index, bool allowPager) = 0;

private:
  const size_t size_;
};

// A pageset whose pages the kernel produces one at a time, which is what pagesetCreate makes.
//
// A new one is empty. Nothing is allocated until pagesetAlloc says which pages, and nothing is
// produced until a mapping is touched, so a pageset larger than the memory that ends up in it costs
// only the table below. Every page it did produce goes back to the free list when the last
// reference to it is gone.
class AnonymousPageset : public Pageset {
public:
  ~AnonymousPageset();

  static PagesetRef create(size_t size);

  // The flat page table both anonymous and pager-backed pagesets build up front has this bound.
  static constexpr size_t kMaxSize = 0x40000000;

  // Every page comes from the allocator, so the direct map reaches all of them.
  bool directMapped() const override { return true; }

  // Copies one allocated page into kernel memory, producing its zero-filled physical page if this
  // is its first use. False for a page pagesetAlloc never claimed. The pager supply path uses this
  // rather than a user pointer, so filling a fault can never recursively fault on its own buffer.
  bool copyPage(size_t offset, void *destination);

private:
  // The largest pageset this will create. The bound is really on the table below, which is one
  // entry per page and is built up front: a gigabyte of pages is two megabytes of entries, taken
  // out of a pool that is itself made of committed pages. Refusing a larger request is what keeps
  // one call from spending the kernel's memory describing pages nothing has asked for yet, and the
  // number can rise when the table stops being flat.
  // A slot is one of three things and the value says which: a page that is not allocated, one that
  // is allocated but has nothing behind it yet, or the page behind it.
  //
  // Every page the allocator hands out is page aligned, so no address a slot can hold has a low bit
  // set, and both sentinels are built out of that rather than out of addresses the allocator
  // happens never to produce.
  static constexpr physaddr_t kUnallocated = 1;
  static constexpr physaddr_t kAllocated = 3;
  static_assert(kPageSize > kAllocated);

  static bool materialized(physaddr_t slot) { return !(slot & (kPageSize - 1)); }

  AnonymousPageset(size_t size, std::vector<physaddr_t> pages);

  void claim(size_t index, size_t count) override;
  PagesetFault producePage(size_t index, bool allowPager) override;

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
};

// A pageset over memory that already exists at a physical address: the boot archive, and one day a
// device's registers. Nothing is produced or freed for one of these, because nothing here made the
// memory -- every page is present from the moment it is created, and stays where it is when the
// last mapping of it goes away.
//
// So it is a base address and an extent and nothing besides. The page at an offset is arithmetic,
// which is why there is no table to build, no lock to take on the fault path, and no size this
// refuses that the address space itself would not: a pageset over a whole device aperture costs
// what a pageset over one page of it does.
//
// It says nothing about what is at that address. The caller is trusted to name memory that may be
// handed out, which is why nothing reaches this from user mode without being checked first.
class PhysicalPageset : public Pageset {
public:
  static PagesetRef create(physaddr_t address, size_t size);

  bool directMapped() const override { return directMapped_; }

private:
  PhysicalPageset(physaddr_t address, size_t size);

  void claim(size_t index, size_t count) override;
  PagesetFault producePage(size_t index, bool allowPager) override;

  const physaddr_t address_;

  // Answered once, at creation, rather than on every mapping: the page database is walked to answer
  // it and the answer cannot change. A range with RAM anywhere in it counts as reached, which is
  // the conservative way round -- it refuses a cache attribute that might have been safe rather
  // than allowing one that is not.
  const bool directMapped_;
};

// A pageset over pages the allocator handed out as one block, which is what pagesetCreateContiguous
// makes.
//
// It exists for devices. A device reads and writes memory by physical address, and there is no
// IOMMU on either architecture to translate one, so a buffer a device is pointed at has to be
// contiguous in physical memory and has to have an address the driver can be told. An anonymous
// pageset can offer neither: its pages arrive one at a time, from wherever the allocator had one.
//
// Every page exists from the start, as with a physical pageset. Unlike one, the memory is the
// kernel's and goes back to the allocator when the last reference is gone.
class ContiguousPageset : public Pageset {
public:
  ~ContiguousPageset();

  // `limit` is the highest physical address the pages may occupy, for a device that cannot address
  // all of memory, or kNoAddressLimit for one that can. The size is rounded up to whole pages and
  // then to the allocator's next block, so the pages are aligned to their own extent.
  static PagesetRef create(size_t size, physaddr_t limit);

  // Where the block is, which is the whole reason for this existing.
  physaddr_t address() const { return address_; }

  bool directMapped() const override { return true; }

private:
  ContiguousPageset(physaddr_t address, size_t size);

  void claim(size_t index, size_t count) override;
  PagesetFault producePage(size_t index, bool allowPager) override;

  const physaddr_t address_;
};
} // namespace desktop::kernel
