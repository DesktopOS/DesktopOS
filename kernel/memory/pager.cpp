/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Userspace pager objects
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/pager.h>
#include <kernel/port.h>
#include <utility>

namespace desktop::kernel {

void intrusive_ptr_add_ref(PagerRequest *request) { request->reference(); }

void intrusive_ptr_release(PagerRequest *request) { request->close(); }

PagerRequest::PagerRequest(PortRef port, uintptr_t key, PagerCommand command, size_t offset,
                           size_t length, size_t fault)
    : Object(Wait::kSignalled, kSignalReady), port_(std::move(port)), key_(key), command_(command),
      offset_(offset), length_(length), fault_(fault) {}

PagerRequestRef PagerRequest::create(PortRef port, uintptr_t key, PagerCommand command,
                                     size_t offset, size_t length, size_t fault) {
  if (!port) {
    throw InvalidOperationException();
  }

  return (new PagerRequest(std::move(port), key, command, offset, length, fault))
      ->makeShared<PagerRequest>();
}

void PagerRequest::shorten(size_t length) {
  assert(length && (length <= length_) && !queued_);
  length_ = length;
}

void PagerRequest::startAt(size_t offset) {
  assert((offset >= offset_) && (offset < offset_ + length_) && !queued_);
  length_ -= offset - offset_;
  offset_ = offset;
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
  packet.pager.fault = fault_;
  return packet;
}

PagerState::PagerState(PortRef port) : port_(std::move(port)) {}

PagerState::~PagerState() { assert(pagesets_.empty()); }

void PagerState::attach(Pageset &pageset) {
  Spinlock::Region lock(lock_);
  if (!active_) {
    throw InvalidOperationException();
  }

  pagesets_.push_back(pageset);
}

void PagerState::remove(Pageset &pageset) {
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
} // namespace desktop::kernel
