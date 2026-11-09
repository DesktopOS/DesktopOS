/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Userspace pager objects
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/pager.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive_ptr.hpp>
#include <kernel/pageset.h>
#include <kernel/spinlock.h>
#include <memory>

namespace desktop::kernel {

class Pager;
typedef boost::intrusive_ptr<Pager> PagerRef;

// State shared by the handle-owned Pager object and every pageset it made. Pagesets hold this
// rather than the Pager Object, so closing the last pager handle destroys Pager and shuts this
// state down even while mappings continue to hold the pagesets.
class PagerState : private boost::noncopyable {
public:
  explicit PagerState(PortRef port);
  ~PagerState();

  void attach(Pageset &pageset);
  void remove(Pageset &pageset);
  PortRef port();
  bool active();
  void shutdown();

private:
  PortRef port_;
  boost::intrusive::list<Pageset, boost::intrusive::base_hook<PagerPagesetHook>> pagesets_;
  Spinlock lock_{"pager pagesets"};
  bool active_ = true;
};

class Pager : public Object {
public:
  using Rights = PagerRights;

  ~Pager();
  ObjectType type() const override { return ObjectType::kPager; }
  static PagerRef create(PortRef port);

  const std::shared_ptr<PagerState> &state() const { return state_; }

private:
  explicit Pager(std::shared_ptr<PagerState> state);
  std::shared_ptr<PagerState> state_;
};
} // namespace desktop::kernel
