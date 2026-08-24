/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Userspace pager objects
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/pager.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive_ptr.hpp>
#include <kernel/pageset.h>
#include <kernel/spinlock.h>
#include <memory>
#include <vector>

namespace desktop::kernel {

class Pager;
class PagerPageset;
class PagerState;
class Port;

typedef boost::intrusive_ptr<Pager> PagerRef;
typedef boost::intrusive_ptr<Port> PortRef;

struct PagerPagesetTag;
using PagerPagesetHook = boost::intrusive::list_base_hook<boost::intrusive::tag<PagerPagesetTag>>;

// One port packet and one broadcast wait shared by every thread faulting on the same page.
class PagerRequest : public Object, public QueueHook {
public:
  ObjectType type() const override { return ObjectType::kNone; }

  static PagerRequestRef create(PortRef port, uintptr_t key, PagerCommand command, size_t offset,
                                size_t length);

  // Queues the packet once unless the page was resolved before the fault path reached this point.
  void announce();

  // Prevents a not-yet-queued packet and wakes every faulter. Safe to call more than once.
  void finish();

  PortPacket packet() const;

private:
  PagerRequest(PortRef port, uintptr_t key, PagerCommand command, size_t offset, size_t length);

  PortRef port_;
  const uintptr_t key_;
  const PagerCommand command_;
  const size_t offset_;
  const size_t length_;
  Spinlock queueLock_;
  bool queued_ = false;
  std::atomic<bool> finished_ = false;
};

class PagerPageset : public Pageset, public PagerPagesetHook {
public:
  ~PagerPageset();
  static PagesetRef create(const std::shared_ptr<PagerState> &pager, uintptr_t key, size_t size);

  bool directMapped() const override { return true; }
  const std::shared_ptr<PagerState> &pager() const { return pager_; }
  void publish() { published_ = true; }

  void supply(size_t targetOffset, AnonymousPageset &source, size_t sourceOffset, size_t size);
  void fail(size_t offset, size_t size, SystemCallError error);
  bool detach(bool complete);

private:
  enum class PageState { kMissing, kPending, kPresent, kFailed };
  struct Page {
    PageState state = PageState::kMissing;
    physaddr_t physical = 0;
    PagerRequestRef request;
    SystemCallError error = SystemCallError::kSuccess;
  };

  PagerPageset(std::shared_ptr<PagerState> pager, uintptr_t key, size_t size,
               std::vector<Page> pages, PagerRequestRef completion);

  void claim(size_t index, size_t count) override;
  PagesetFault producePage(size_t index, bool allowPager) override;
  static std::pair<size_t, size_t> pageRange(size_t extent, size_t offset, size_t size);

  const std::shared_ptr<PagerState> pager_;
  const uintptr_t key_;
  std::vector<Page> pages_;
  PagerRequestRef completion_;
  Spinlock pagesLock_;
  bool detached_ = false;
  bool published_ = false;
};

// State shared by the handle-owned Pager object and every pageset it made. Pagesets hold this
// rather than the Pager Object, so closing the last pager handle destroys Pager and shuts this
// state down even while mappings continue to hold the pagesets.
class PagerState : private boost::noncopyable {
public:
  explicit PagerState(PortRef port);
  ~PagerState();

  void attach(PagerPageset &pageset);
  void remove(PagerPageset &pageset);
  PortRef port();
  bool active();
  void shutdown();

private:
  PortRef port_;
  boost::intrusive::list<PagerPageset, boost::intrusive::base_hook<PagerPagesetHook>> pagesets_;
  Spinlock lock_;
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
