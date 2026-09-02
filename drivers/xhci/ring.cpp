/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   xHCI DMA rings
 *   Desktop Drivers
 **********************************************************/
#include "ring.h"

#include <atomic>
#include <cstring>

namespace desktop::xhci {
namespace {
size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

void DmaPool::attach(uint8_t *memory, uint64_t physical, size_t size) {
  memory_ = memory;
  physical_ = physical;
  size_ = size;
}

DmaPool::Allocation DmaPool::allocate(size_t size, size_t alignment, size_t boundary) {
  auto offset = alignUp(used_, alignment);
  if (boundary && ((physical_ + offset) / boundary != (physical_ + offset + size - 1) / boundary)) {
    offset = alignUp(offset, boundary);
  }
  if (!size || (size > size_) || (offset > size_ - size)) {
    return {};
  }

  Allocation answer{memory_ + offset, physical_ + offset, size};
  memset(answer.memory, 0, size);
  used_ = offset + size;
  return answer;
}

bool ProducerRing::create(DmaPool &pool) {
  allocation_ = pool.allocate(kPageSize, kPageSize, kBoundary);
  if (!allocation_.memory) {
    return false;
  }
  trbs_ = reinterpret_cast<volatile Trb *>(allocation_.memory);
  reset();
  return true;
}

void ProducerRing::reset() {
  memset(allocation_.memory, 0, allocation_.size);
  index_ = 0;
  cycle_ = true;
  writeLink();
}

uint64_t ProducerRing::enqueue(Trb trb) {
  auto physical = allocation_.physical + index_ * sizeof(Trb);
  trb.control = (trb.control & ~kCycle) | (cycle_ ? kCycle : 0);
  trbs_[index_].parameter = trb.parameter;
  trbs_[index_].status = trb.status;
  trbs_[index_].control = trb.control;
  std::atomic_thread_fence(std::memory_order_seq_cst);

  ++index_;
  if (index_ == kUsable) {
    writeLink();
    index_ = 0;
    cycle_ = !cycle_;
  }
  return physical;
}

void ProducerRing::writeLink() {
  trbs_[kUsable].parameter = allocation_.physical;
  trbs_[kUsable].status = 0;
  trbs_[kUsable].control = trbType(kTrbLink) | kToggleCycle | (cycle_ ? kCycle : 0);
}

bool EventRing::create(DmaPool &pool) {
  allocation_ = pool.allocate(kPageSize, kPageSize, kBoundary);
  trbs_ = reinterpret_cast<volatile Trb *>(allocation_.memory);
  return allocation_.memory != nullptr;
}

bool EventRing::take(Trb &event) {
  auto &source = trbs_[index_];
  if (((source.control & kCycle) != 0) != cycle_) {
    return false;
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  event.parameter = source.parameter;
  event.status = source.status;
  event.control = source.control;
  if (++index_ == kCount) {
    index_ = 0;
    cycle_ = !cycle_;
  }
  return true;
}

AsyncMutex::Guard::~Guard() {
  if (mutex_) {
    mutex_->unlock();
  }
}

bool AsyncMutex::Awaiter::await_ready() {
  if (mutex_.locked_) {
    return false;
  }
  mutex_.locked_ = true;
  return true;
}

void AsyncMutex::Awaiter::await_suspend(std::coroutine_handle<> waiter) {
  mutex_.waiters_.push_back(waiter);
}

void AsyncMutex::unlock() {
  if (waiters_.empty()) {
    locked_ = false;
    return;
  }
  auto next = waiters_.front();
  waiters_.pop_front();
  executor_.ready(next);
}
} // namespace desktop::xhci
