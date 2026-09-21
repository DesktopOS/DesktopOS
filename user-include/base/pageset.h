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

// A pageset this holds the last word on. Closing it releases every page in it that no mapping still
// names -- a mapping keeps the pages alive on its own, which is what lets a pageset outlive the
// handle it was created with.
using Pageset = Owned<PagesetRef>;

// A container of pages, which is what a mapping maps and what two processes share when they share
// memory. It has no address of its own: <base/vmar.h> is where one is given.
class PagesetRef : public ObjectRef<PagesetTag, PagesetRef> {
public:
  using ObjectRef::ObjectRef;

  PagesetRef(PagesetHandle handle, size_t size) : ObjectRef(handle), size_(size) {}

  // The extent it was created with, rounded up to whole pages by the operating system. Zero for one
  // adopted from a handle alone -- a handle that arrived in a channel message says nothing about
  // how large what it names is, and there is no call to ask.
  size_t size() const { return size_; }

  // Says which pages exist. The offset must be page aligned, the whole range must lie within the
  // pageset, and a page that is already there is left as it is, so allocating over what is already
  // allocated costs nothing.
  //
  // A page is produced when a mapping first touches it rather than here, so a range larger than the
  // memory that ends up in it costs nothing until it is used.
  void alloc(size_t offset, size_t size) const { check(pagesetAlloc(handle_, offset, size)); }

  // Makes it larger, which is what a file that grew needs. Never smaller: a mapping keeps the
  // window it was given. Existing mappings do not grow with it, so reaching the new pages means
  // mapping again.
  void resize(size_t size) {
    check(pagesetResize(handle_, size));
    size_ = size;
  }

  // An empty pageset of `size` bytes, carrying every right a pageset handle can.
  static Pageset create(size_t size);

  // A pageset over memory that is already at a physical address, every page of which exists from
  // the start. `system` must carry kCreatePhysicalPageset.
  static Pageset createPhysical(SystemHandle system, uintptr_t address, size_t size);

  // A physical view restricted to one cache mode. revoke() must be called before the underlying
  // device range is reassigned.
  static Pageset createPhysicalView(SystemHandle system, uintptr_t address, size_t size,
                                    MemoryCache cache);

  // Permanently invalidates this pageset and every duplicate or mapping of it.
  void revoke() const { check(pagesetRevoke(handle_)); }

  // A pageset over one contiguous block of memory, with `address` set to where that block is.
  // `addressLimit` bounds where the pages may come from, or zero for no bound. `system` must carry
  // kCreateContiguousPageset.
  static Pageset createContiguous(SystemHandle system, size_t size, uintptr_t addressLimit,
                                  uintptr_t &address);

  // A fully resident pageset of individually allocated pages. `addresses` has one entry for every
  // rounded page, in pageset-offset order. `system` must carry kCreateScatterPageset.
  static Pageset createScatter(SystemHandle system, size_t size, uintptr_t addressLimit,
                               uintptr_t *addresses);

  // The archive the system booted from. Every caller gets a handle to the one pageset, so it
  // carries neither kWrite nor kAlloc.
  static Pageset bootArchive();

  // What the kernel found on this machine, as <desktop/device_table.h> reads it. NotFoundException
  // on a machine whose startup builds no table.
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
