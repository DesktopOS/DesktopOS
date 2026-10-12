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
#include <utility>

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

void Executor::stop() {
  running_ = false;
  std::lock_guard lock(postLock_);
  wakeLocked();
}

void Executor::post(std::function<void()> work) {
  std::lock_guard lock(postLock_);
  posted_.push_back(std::move(work));
  hasPosted_ = true;
  wakeLocked();
}

void Executor::wakeLocked() {
  if (woken_ || !port_.valid()) {
    return;
  }
  PortPacket packet{};
  packet.key = reinterpret_cast<uintptr_t>(this);
  packet.type = PortPacket::Type::kUser;
  // A full port refuses it, but a full port wakes the wait anyway, and run checks for posted work
  // after every wait.
  woken_ = portSend(port_, &packet) == SystemCallError::kSuccess;
}

void Executor::runPosted() {
  std::vector<std::function<void()>> work;
  {
    std::lock_guard lock(postLock_);
    work.swap(posted_);
    hasPosted_ = false;
    woken_ = false;
  }
  for (auto &item : work) {
    item();
  }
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
    if (portWait(port_, packets, &count, kDeadlineNever) != SystemCallError::kSuccess) {
      break;
    }

    for (size_t i = 0; i < count; ++i) {
      const auto &packet = packets[i];

      // A wake from post or stop, which runPosted below answers.
      if (packet.type == PortPacket::Type::kUser &&
          packet.key == reinterpret_cast<uintptr_t>(this)) {
        continue;
      }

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
      operation->trigger = packet.signal.trigger;
      operation->observed = packet.signal.observed;
      operation->count = packet.signal.count;

      // Cleared as it is resumed, so a later packet for a binding that persists (a Watch, or a
      // level source reporting again before an Awaitable is cancelled) is kept for the next await
      // rather than resuming a coroutine that has moved on.
      if (operation->handle) {
        ready(std::exchange(operation->handle, {}));
      } else {
        operation->pending = true;
      }
    }

    if (hasPosted_) {
      runPosted();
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

  auto error = objectWaitAsync(object_, executor_.port(), reinterpret_cast<uintptr_t>(operation_),
                               signals_, kWaitOnce);
  if (error != SystemCallError::kSuccess) {
    delete operation_;
    operation_ = nullptr;
    status_ = error;
    return false;
  }

  return true;
}

// Releases a binding's operation once nothing will refer to it: at once if the binding has ended or
// can be cancelled before reporting again, and otherwise when the packet already on its way
// arrives, which the executor discards.
static void release(Handle object, PortHandle port, Operation *operation) {
  // The binding reported that it ended, so nothing else refers to this.
  if (operation->status == SystemCallError::kCanceled) {
    delete operation;
    return;
  }

  if (objectWaitCancel(object, port, reinterpret_cast<uintptr_t>(operation)) ==
      SystemCallError::kSuccess) {
    delete operation;
    return;
  }

  // A packet is already in flight and cannot be recalled, or the handle was closed and the
  // binding's last packet is. The executor discards it on arrival.
  operation->handle = {};
  operation->abandoned = true;
}

Awaitable::~Awaitable() {
  // A one-shot binding that reported is already off its source, but still on its handle until
  // cancelled, and one that never reported (a coroutine destroyed while suspended) is still live.
  if (operation_) {
    release(object_, executor_.port(), operation_);
  }
}

Watch::Watch(Executor &executor, Handle object, uint32_t signals, uint32_t options)
    : executor_(executor), object_(object) {
  operation_ = new (std::nothrow) Operation();
  if (!operation_) {
    status_ = SystemCallError::kNoMemory;
    return;
  }

  auto error = objectWaitAsync(object_, executor_.port(), reinterpret_cast<uintptr_t>(operation_),
                               signals, options);
  if (error != SystemCallError::kSuccess) {
    delete operation_;
    operation_ = nullptr;
    status_ = error;
  }
}

Watch::~Watch() {
  if (operation_) {
    release(object_, executor_.port(), operation_);
  }
}

bool Watch::Awaiter::await_ready() const noexcept {
  auto *operation = watch_.operation_;
  if (!operation || (operation->status == SystemCallError::kCanceled)) {
    return true;
  }

  return std::exchange(operation->pending, false);
}

void Watch::Awaiter::await_suspend(std::coroutine_handle<> handle) const noexcept {
  watch_.operation_->handle = handle;
}

SystemCallError Watch::Awaiter::await_resume() const noexcept {
  auto *operation = watch_.operation_;
  if (!operation) {
    return watch_.status_;
  }

  // Taken by this resumption, whether it suspended or found the packet waiting.
  operation->pending = false;
  return operation->status;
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
