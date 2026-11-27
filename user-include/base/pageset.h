/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

  // The size in bytes, a whole number of pages, as the kernel reports it now: a system call each
  // time, so a caller asking often keeps its own count. A resizable pageset may have grown since
  // it was created or received.
  size_t size() const { return static_cast<size_t>(info().pageset.size); }

  // Allocates pages. The offset must be page aligned and the range within the pageset; pages
  // already allocated are left alone, so reallocating is free.
  //
  // Pages are produced when a mapping first touches them, so an oversized range costs nothing until
  // used.
  void alloc(size_t offset, size_t size) const { check(pagesetAlloc(handle_, offset, size)); }

  // Grows the pageset, as for a file that grew. Never shrinks, since mappings keep their windows.
  // Existing mappings do not grow, so new pages must be mapped again.
  void resize(size_t size) const { check(pagesetResize(handle_, size)); }

  // Frees the pages in a page-aligned range of an anonymous pageset; they read as zeroes next time.
  // The range stays allocated.
  void discard(size_t offset, size_t size) const { check(pagesetDiscard(handle_, offset, size)); }

  // Makes `payer`, whose handle needs kCharge, pay for these pages in place of this process, which
  // must be paying for them now. For memory a service holds on a client's behalf.
  void charge(ProcessHandle payer) const { check(pagesetCharge(handle_, payer)); }

  // As charge, for a connection's payer (Provider.connect), which is absent for the Loader's own
  // connections and may have ended by now: this process goes on paying for an invalid handle or an
  // ended process. Returns whether the charge moved.
  bool chargeIfRunning(ProcessHandle payer) const {
    if (!payer.isValid()) {
      return false;
    }

    auto status = pagesetCharge(handle_, payer);
    if (status == SystemCallError::kPeerClosed) {
      return false;
    }

    check(status);
    return true;
  }

  // An empty pageset of `size` bytes, with every right but kRevoke, which only `options`
  // kPagesetRevocable adds. Each factory below takes the same options.
  static Pageset create(size_t size, uint32_t options = 0);

  // A pageset over memory at an existing physical address, every page present from the start.
  // `system` needs kCreatePhysicalPageset.
  static Pageset createPhysical(SystemHandle system, uintptr_t address, size_t size,
                                uint32_t options = 0);

  // A view of part of this physical pageset restricted to one cache mode, with this handle's access
  // rights; see pagesetCreateView. One lent to another process is usually created with
  // kPagesetRevocable, so revoke() can end that process's access.
  Pageset createView(size_t offset, size_t size, MemoryCache cache, uint32_t options = 0) const;

  // Permanently invalidates this pageset and every duplicate or mapping of it. Needs kRevoke, which
  // only a pageset created with kPagesetRevocable has.
  void revoke() const { check(pagesetRevoke(handle_)); }

  // The boot archive. Every caller gets the same pageset, so the handle lacks kWrite and kAlloc.
  static Pageset bootArchive();

  // The kernel's device table, as <desktop/device_table.h> reads it. Throws NotFoundException if
  // the machine's startup builds none.
  static Pageset deviceTable();
};

inline Pageset PagesetRef::create(size_t size, uint32_t options) {
  PagesetHandle pageset;
  check(pagesetCreate(size, options, &pageset));

  return Pageset(pageset);
}

inline Pageset PagesetRef::createPhysical(SystemHandle system, uintptr_t address, size_t size,
                                          uint32_t options) {
  PagesetHandle pageset;
  check(pagesetCreatePhysical(system, address, size, options, &pageset));

  return Pageset(pageset);
}

inline Pageset PagesetRef::createView(size_t offset, size_t size, MemoryCache cache,
                                      uint32_t options) const {
  PagesetHandle view;
  check(pagesetCreateView(handle_, offset, size, cache, options, &view));

  return Pageset(view);
}

inline Pageset PagesetRef::bootArchive() {
  PagesetHandle pageset;
  check(pagesetBootArchive(&pageset));

  return Pageset(pageset);
}

inline Pageset PagesetRef::deviceTable() {
  PagesetHandle pageset;
  check(pagesetDeviceTable(&pageset));

  return Pageset(pageset);
}
} // namespace desktop::base
