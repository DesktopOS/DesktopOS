/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Userspace pagers
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/pageset.h>
#include <base/port.h>
#include <base/system/pager.h>

namespace desktop::base {

class PagerRef;
using Pager = Owned<PagerRef>;

class PagerRef : public ObjectRef<PagerTag, PagerRef> {
public:
  using ObjectRef::ObjectRef;

  static Pager create(PortRef port) {
    PagerHandle pager;
    check(pagerCreate(port.handle(), &pager));
    return Pager(PagerRef(pager));
  }

  Pageset createPageset(uintptr_t key, size_t size) const {
    PagesetHandle pageset;
    check(pagerCreatePageset(handle_, key, size, &pageset));
    return Pageset(pageset);
  }

  void supply(PagesetRef target, size_t targetOffset, PagesetRef source, size_t sourceOffset,
              size_t size) const {
    check(pagerSupplyPages(handle_, target.handle(), targetOffset, source.handle(), sourceOffset,
                           size));
  }

  void allowWrites(PagesetRef target, size_t offset, size_t size) const {
    check(pagerAllowWrites(handle_, target.handle(), offset, size));
  }

  void refuseWrites(PagesetRef target, size_t offset, size_t size, SystemCallError error) const {
    check(pagerRefuseWrites(handle_, target.handle(), offset, size, error));
  }

  void revokeWrites(PagesetRef target, size_t offset, size_t size) const {
    check(pagerRevokeWrites(handle_, target.handle(), offset, size));
  }

  uint64_t collect(PagesetRef source, size_t sourceOffset, PagesetRef into, size_t size) const {
    uint64_t dirty = 0;
    check(pagerCollectPages(handle_, source.handle(), sourceOffset, into.handle(), size, &dirty));
    return dirty;
  }

  void discard(PagesetRef target, size_t offset, size_t size) const {
    check(pagerDiscardPages(handle_, target.handle(), offset, size));
  }

  void fail(PagesetRef target, size_t offset, size_t size, SystemCallError error) const {
    check(pagerFailPages(handle_, target.handle(), offset, size, error));
  }

  void release(PagesetRef target, size_t offset, size_t size) const {
    check(pagerReleasePages(handle_, target.handle(), offset, size));
  }

  void detach(PagesetRef target) const { check(pagerDetachPageset(handle_, target.handle())); }
};
} // namespace desktop::base
