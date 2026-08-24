/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Userspace pager objects
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <cstring>
#include <kernel/pager.h>
#include <kernel/port.h>
#include <utility>

namespace desktop::kernel {

void intrusive_ptr_add_ref(PagerRequest *request) { request->reference(); }

void intrusive_ptr_release(PagerRequest *request) { request->close(); }

PagerRequest::PagerRequest(PortRef port, uintptr_t key, PagerCommand command, size_t offset,
                           size_t length)
    : Object(Kind::kBroadcast), port_(std::move(port)), key_(key), command_(command),
      offset_(offset), length_(length) {}

PagerRequestRef PagerRequest::create(PortRef port, uintptr_t key, PagerCommand command,
                                     size_t offset, size_t length) {
  if (!port) {
    throw InvalidOperationException();
  }

  return (new PagerRequest(std::move(port), key, command, offset, length))
      ->makeShared<PagerRequest>();
}

void PagerRequest::announce() {
  Spinlock::Region lock(queueLock_);
  if (queued_ || finished_.load(std::memory_order_acquire)) {
    port_.reset();
    return;
  }

  // Keep finish behind this lock until the packet is actually in the queue. Otherwise finish can
  // observe queued_, wake the faulter and return before this call posts a request that is already
  // obsolete.
  queued_ = true;
  port_->post(*this);
  port_.reset();
}

void PagerRequest::finish() {
  bool expected = false;
  if (!finished_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
    return;
  }

  // Serialised against announce: either the request has already entered the port before the page
  // is resolved, or its last port reference is dropped here and no stale packet can appear later.
  {
    Spinlock::Region lock(queueLock_);
    port_.reset();
  }

  signal();
}

PortPacket PagerRequest::packet() const {
  PortPacket packet{};
  packet.key = key_;
  packet.type = PortPacket::Type::kPager;
  packet.status = static_cast<int32_t>(SystemCallError::kSuccess);
  packet.pager.command = command_;
  packet.pager.offset = offset_;
  packet.pager.length = length_;
  return packet;
}

PagerState::PagerState(PortRef port) : port_(std::move(port)) {}

PagerState::~PagerState() { assert(pagesets_.empty()); }

void PagerState::attach(PagerPageset &pageset) {
  Spinlock::Region lock(lock_);
  if (!active_) {
    throw InvalidOperationException();
  }

  pagesets_.push_back(pageset);
}

void PagerState::remove(PagerPageset &pageset) {
  Spinlock::Region lock(lock_);
  if (pageset.PagerPagesetHook::is_linked()) {
    pagesets_.erase(pagesets_.iterator_to(pageset));
  }
}

PortRef PagerState::port() {
  Spinlock::Region lock(lock_);
  return active_ ? port_ : PortRef();
}

bool PagerState::active() {
  Spinlock::Region lock(lock_);
  return active_;
}

void PagerState::shutdown() {
  PortRef retired;
  {
    Spinlock::Region lock(lock_);
    if (!active_) {
      return;
    }

    active_ = false;
    for (auto &pageset : pagesets_) {
      pageset.detach(false);
    }
    retired = std::move(port_);
  }
}

Pager::Pager(std::shared_ptr<PagerState> state) : state_(std::move(state)) {}

Pager::~Pager() { state_->shutdown(); }

PagerRef Pager::create(PortRef port) {
  auto state = std::make_shared<PagerState>(std::move(port));
  return (new Pager(std::move(state)))->makeShared<Pager>();
}

PagerPageset::PagerPageset(std::shared_ptr<PagerState> pager, uintptr_t key, size_t size,
                           std::vector<Page> pages, PagerRequestRef completion)
    : Pageset(size), pager_(std::move(pager)), key_(key), pages_(std::move(pages)),
      completion_(std::move(completion)) {}

PagerPageset::~PagerPageset() {
  if (PagerPagesetHook::is_linked()) {
    detach(published_);
    pager_->remove(*this);
  }

  for (const auto &page : pages_) {
    if (page.state == PageState::kPresent) {
      freePage(page.physical);
    }
  }
}

PagesetRef PagerPageset::create(const std::shared_ptr<PagerState> &pager, uintptr_t key,
                                size_t size) {
  auto rounded = roundSize(size);
  if (rounded > AnonymousPageset::kMaxSize) {
    throw InvalidParameterException();
  }

  auto port = pager->port();
  if (!port) {
    throw InvalidOperationException();
  }

  std::vector<Page> pages(rounded / kPageSize);
  auto completion = PagerRequest::create(std::move(port), key, PagerCommand::kComplete, 0, 0);
  auto created = (new PagerPageset(pager, key, rounded, std::move(pages), std::move(completion)))
                     ->makeShared<Pageset>();
  pager->attach(*static_cast<PagerPageset *>(created.get()));
  return created;
}

std::pair<size_t, size_t> PagerPageset::pageRange(size_t extent, size_t offset, size_t size) {
  if (!size || (offset % kPageSize) || (size % kPageSize)) {
    throw InvalidParameterException();
  }
  if ((offset >= extent) || (size > extent - offset)) {
    throw OutOfBoundsException();
  }
  return {offset / kPageSize, size / kPageSize};
}

void PagerPageset::claim(size_t, size_t) { throw InvalidOperationException(); }

PagesetFault PagerPageset::producePage(size_t index, bool allowPager) {
  auto answer = [](const Page &page) -> PagesetFault {
    switch (page.state) {
    case PageState::kPresent:
      return {PagesetFault::Kind::kReady, page.physical};
    case PageState::kPending:
      return {PagesetFault::Kind::kWait, 0, page.request};
    case PageState::kFailed:
      return {PagesetFault::Kind::kFailed, 0, nullptr, page.error};
    case PageState::kMissing:
      return {PagesetFault::Kind::kWait};
    }
    __builtin_unreachable();
  };

  {
    Spinlock::Region lock(pagesLock_);
    auto &page = pages_[index];
    if ((page.state != PageState::kMissing) || detached_ || !allowPager) {
      if (detached_ && (page.state == PageState::kMissing)) {
        return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
      }
      return answer(page);
    }
  }

  auto port = pager_->port();
  if (!port) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }
  auto candidate = PagerRequest::create(std::move(port), key_, PagerCommand::kRead,
                                        index * kPageSize, kPageSize);

  Spinlock::Region lock(pagesLock_);
  auto &page = pages_[index];
  if (detached_) {
    return {PagesetFault::Kind::kFailed, 0, nullptr, SystemCallError::kCanceled};
  }
  if (page.state == PageState::kMissing) {
    page.state = PageState::kPending;
    page.request = candidate;
  }
  return answer(page);
}

void PagerPageset::supply(size_t targetOffset, AnonymousPageset &source, size_t sourceOffset,
                          size_t size) {
  auto [first, count] = pageRange(getSize(), targetOffset, size);
  pageRange(source.getSize(), sourceOffset, size);

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }
    for (size_t i = 0; i < count; ++i) {
      auto state = pages_[first + i].state;
      if ((state == PageState::kPresent) || (state == PageState::kFailed)) {
        throw AlreadyExistsException();
      }
    }
  }

  std::vector<physaddr_t> copies(count, 0);
  std::vector<PagerRequestRef> wake(count);
  try {
    for (size_t i = 0; i < count; ++i) {
      copies[i] = allocatePage(false);
      if (!source.copyPage(sourceOffset + i * kPageSize, physicalAddressToVirtual(copies[i]))) {
        throw NotFoundException();
      }
    }

    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }
    for (size_t i = 0; i < count; ++i) {
      auto state = pages_[first + i].state;
      if ((state == PageState::kPresent) || (state == PageState::kFailed)) {
        throw AlreadyExistsException();
      }
    }

    for (size_t i = 0; i < count; ++i) {
      auto &page = pages_[first + i];
      wake[i] = std::move(page.request);
      page.state = PageState::kPresent;
      page.physical = copies[i];
      page.error = SystemCallError::kSuccess;
      copies[i] = 0;
    }
  } catch (...) {
    for (auto physical : copies) {
      if (physical) {
        freePage(physical);
      }
    }
    throw;
  }

  for (auto &request : wake) {
    if (request) {
      request->finish();
    }
  }
}

void PagerPageset::fail(size_t offset, size_t size, SystemCallError error) {
  auto [first, count] = pageRange(getSize(), offset, size);
  std::vector<PagerRequestRef> wake(count);

  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      throw InvalidOperationException();
    }
    for (size_t i = 0; i < count; ++i) {
      auto state = pages_[first + i].state;
      if ((state == PageState::kPresent) || (state == PageState::kFailed)) {
        throw AlreadyExistsException();
      }
    }
    for (size_t i = 0; i < count; ++i) {
      auto &page = pages_[first + i];
      wake[i] = std::move(page.request);
      page.state = PageState::kFailed;
      page.error = error;
    }
  }

  for (auto &request : wake) {
    if (request) {
      request->finish();
    }
  }
}

bool PagerPageset::detach(bool complete) {
  {
    Spinlock::Region lock(pagesLock_);
    if (detached_) {
      return false;
    }
    detached_ = true;
  }

  // One request at a time avoids allocating in Pager::~Pager, where shutdown must not be able to
  // stop halfway because the kernel was already out of memory.
  for (auto &page : pages_) {
    PagerRequestRef request;
    {
      Spinlock::Region lock(pagesLock_);
      if ((page.state == PageState::kMissing) || (page.state == PageState::kPending)) {
        request = std::move(page.request);
        page.state = PageState::kFailed;
        page.error = SystemCallError::kCanceled;
      }
    }
    if (request) {
      request->finish();
    }
  }

  if (complete && pager_->active()) {
    completion_->announce();
  } else {
    completion_->finish();
  }
  return true;
}
} // namespace desktop::kernel
