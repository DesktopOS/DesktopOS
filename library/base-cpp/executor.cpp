/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Coroutine executor
 *   Desktop Base Library
 **********************************************************/
#include <base/executor.h>
#include <base/handle.h>
#include <new>

namespace desktop::base {

// Uses the system call directly rather than Port::create, so a failure is reported through valid()
// and the caller decides. Past construction, this class throws.
Executor::Executor() {
  PortHandle port;
  if (portCreate(&port) == SystemCallError::kSuccess) {
    port_ = Port(port);
  }
}

void Executor::ready(std::coroutine_handle<> handle) {
  if (!handle) {
    return;
  }

  // The queue is full, so it runs here, deeper on the stack, rather than being dropped.
  if (count_ == kQueued) {
    handle.resume();
    return;
  }

  queued_[(head_ + count_) % kQueued] = handle;
  ++count_;
}

void Executor::run(void (*stray)(const PortPacket &)) {
  if (!valid()) {
    return;
  }

  running_ = true;

  while (running_) {
    // Run everything that does not need the kernel first. Resuming one continuation from another is
    // a call and return; only waiting traps.
    while (count_ && running_) {
      auto handle = queued_[head_];
      head_ = (head_ + 1) % kQueued;
      --count_;
      handle.resume();
    }

    if (!running_) {
      break;
    }

    // One trap collects as many completions as are available, spreading its cost across them.
    PortPacket packets[16];
    size_t count = 16;
    if (portWait(port_, packets, &count, -1) != SystemCallError::kSuccess) {
      break;
    }

    for (size_t i = 0; i < count; ++i) {
      const auto &packet = packets[i];

      // Only kernel-generated packets carry a key this may follow. The type identifies them, and
      // portSend does not let a program forge that type.
      if (packet.type != PortPacket::Type::kSignal) {
        if (stray) {
          stray(packet);
        }

        continue;
      }

      auto *operation = reinterpret_cast<Operation *>(packet.key);

      // The waiting coroutine is gone, and this is the packet its await could not cancel. Nothing
      // to resume, and nothing else refers to the operation.
      if (operation->abandoned) {
        delete operation;
        continue;
      }

      operation->status = static_cast<SystemCallError>(packet.status);
      operation->count = packet.signal.count;
      ready(operation->handle);
    }
  }

  running_ = false;
}

void Executor::drain() {
  while (count_) {
    auto handle = queued_[head_];
    head_ = (head_ + 1) % kQueued;
    --count_;
    handle.resume();
  }
}

bool Awaitable::await_suspend(std::coroutine_handle<> handle) noexcept {
  operation_ = new (std::nothrow) Operation();

  // False resumes immediately, as anything that could not be waited for should: the status already
  // holds the reason, and a coroutine suspended on a packet that will never arrive would never run
  // again.
  if (!operation_) {
    status_ = SystemCallError::kNoMemory;
    return false;
  }

  operation_->handle = handle;

  auto error =
      objectWaitAsync(object_, executor_.port(), reinterpret_cast<uintptr_t>(operation_), options_);
  if (error != SystemCallError::kSuccess) {
    delete operation_;
    operation_ = nullptr;
    status_ = error;
    return false;
  }

  return true;
}

Awaitable::~Awaitable() {
  if (!operation_) {
    return;
  }

  // The binding reported that it ended, so nothing else refers to this.
  if (operation_->status == SystemCallError::kCanceled) {
    delete operation_;
    return;
  }

  // Cancelled explicitly, because a counting source is level-triggered: it can report again between
  // the packet that woke this coroutine and this point, naming an operation the frame is about to
  // release.
  auto error = objectWaitCancel(object_, executor_.port(), reinterpret_cast<uintptr_t>(operation_));
  if (error == SystemCallError::kSuccess) {
    delete operation_;
    return;
  }

  // A packet is already in flight and cannot be recalled. The executor discards it on arrival.
  operation_->abandoned = true;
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

// Stays locked while a waiter is queued: ownership passes directly to it, so a coroutine that asks
// for the lock between queueing and resumption cannot take it first.
void AsyncMutex::unlock() {
  if (waiters_.empty()) {
    locked_ = false;
    return;
  }

  auto next = waiters_.front();
  waiters_.pop_front();
  executor_.ready(next);
}
} // namespace desktop::base
