/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pagesets
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/pageset.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

class PagesetRef;

// An owned pageset. Closing it frees pages no mapping still uses; mappings keep pages alive on
// their own, so a pageset can outlive the handle it was created with.
using Pageset = Owned<PagesetRef>;

// A container of pages: what mappings map, and what processes share to share memory. It has no
// address until mapped with <base/vmar.h>.
class PagesetRef : public ObjectRef<PagesetTag, PagesetRef> {
public:
  using ObjectRef::ObjectRef;

  PagesetRef(PagesetHandle handle, size_t size) : ObjectRef(handle), size_(size) {}

  // The size it was created with, rounded up to whole pages. Zero if adopted from a bare handle,
  // since a received handle does not say how large its pageset is and no call reports it.
  size_t size() const { return size_; }

  // Allocates pages. The offset must be page aligned and the range within the pageset; pages
  // already allocated are left alone, so reallocating is free.
  //
  // Pages are produced when a mapping first touches them, so an oversized range costs nothing until
  // used.
  void alloc(size_t offset, size_t size) const { check(pagesetAlloc(handle_, offset, size)); }

  // Grows the pageset, as for a file that grew. Never shrinks, since mappings keep their windows.
  // Existing mappings do not grow, so new pages must be mapped again.
  void resize(size_t size) {
    check(pagesetResize(handle_, size));
    size_ = size;
  }

  // Frees the pages in a page-aligned range of an anonymous pageset; they read as zeroes next time.
  // The range stays allocated.
  void discard(size_t offset, size_t size) const { check(pagesetDiscard(handle_, offset, size)); }

  // An empty pageset of `size` bytes, with every right.
  static Pageset create(size_t size);

  // A pageset over memory at an existing physical address, every page present from the start.
  // `system` needs kCreatePhysicalPageset.
  static Pageset createPhysical(SystemHandle system, uintptr_t address, size_t size);

  // A physical view restricted to one cache mode. revoke() must be called before the underlying
  // device range is reassigned.
  static Pageset createPhysicalView(SystemHandle system, uintptr_t address, size_t size,
                                    MemoryCache cache);

  // Permanently invalidates this pageset and every duplicate or mapping of it.
  void revoke() const { check(pagesetRevoke(handle_)); }

  // A pageset over one contiguous block, with `address` receiving its location. `addressLimit`
  // bounds the physical addresses used, or zero for none. `system` needs kCreateContiguousPageset.
  static Pageset createContiguous(SystemHandle system, size_t size, uintptr_t addressLimit,
                                  uintptr_t &address);

  // A fully resident pageset of individually allocated pages. `addresses` has one entry for every
  // rounded page, in pageset-offset order. `system` must carry kCreateScatterPageset.
  static Pageset createScatter(SystemHandle system, size_t size, uintptr_t addressLimit,
                               uintptr_t *addresses);

  // The boot archive. Every caller gets the same pageset, so the handle lacks kWrite and kAlloc.
  static Pageset bootArchive();

  // The kernel's device table, as <desktop/device_table.h> reads it. Throws NotFoundException if
  // the machine's startup builds none.
  static Pageset deviceTable();

protected:
  size_t size_ = 0;
};

inline Pageset PagesetRef::create(size_t size) {
  PagesetHandle pageset;
  check(pagesetCreate(size, &pageset));

  return Pageset(PagesetRef(pageset, size));
}

inline Pageset PagesetRef::createPhysical(SystemHandle system, uintptr_t address, size_t size) {
  PagesetHandle pageset;
  check(pagesetCreatePhysical(system, address, size, &pageset));

  return Pageset(PagesetRef(pageset, size));
}

inline Pageset PagesetRef::createPhysicalView(SystemHandle system, uintptr_t address, size_t size,
                                              MemoryCache cache) {
  PagesetHandle pageset;
  check(pagesetCreatePhysicalView(system, address, size, static_cast<long>(cache), &pageset));

  return Pageset(PagesetRef(pageset, size));
}

inline Pageset PagesetRef::createContiguous(SystemHandle system, size_t size,
                                            uintptr_t addressLimit, uintptr_t &address) {
  PagesetHandle pageset;
  check(pagesetCreateContiguous(system, size, addressLimit, &pageset, &address));

  return Pageset(PagesetRef(pageset, size));
}

inline Pageset PagesetRef::createScatter(SystemHandle system, size_t size, uintptr_t addressLimit,
                                         uintptr_t *addresses) {
  PagesetHandle pageset;
  check(pagesetCreateScatter(system, size, addressLimit, &pageset, addresses));

  return Pageset(PagesetRef(pageset, size));
}

inline Pageset PagesetRef::bootArchive() {
  PagesetHandle pageset;
  size_t size = 0;
  check(pagesetBootArchive(&pageset, &size));

  return Pageset(PagesetRef(pageset, size));
}

inline Pageset PagesetRef::deviceTable() {
  PagesetHandle pageset;
  size_t size = 0;
  check(pagesetDeviceTable(&pageset, &size));

  return Pageset(PagesetRef(pageset, size));
}
} // namespace desktop::base
