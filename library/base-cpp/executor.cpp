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

// Through the system call rather than through Port::create, because an executor that has no port
// says so through valid() and leaves the caller to decide. Everything past construction is where
// this class raises.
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

  // Nowhere to put it, so it runs here. Deeper on the stack than it would have been, which is the
  // price of never dropping one.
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
    // Everything that can run without the kernel, first and until there is none. A continuation
    // resuming another is a call and a return, and only a wait is a trap.
    while (count_ && running_) {
      auto handle = queued_[head_];
      head_ = (head_ + 1) % kQueued;
      --count_;
      handle.resume();
    }

    if (!running_) {
      break;
    }

    // One trap for as many completions as are there, so the cost of asking is divided by however
    // many came back rather than paid per continuation.
    PortPacket packets[16];
    size_t count = 16;
    if (portWait(port_, packets, &count, -1) != SystemCallError::kSuccess) {
      break;
    }

    for (size_t i = 0; i < count; ++i) {
      const auto &packet = packets[i];

      // Anything the kernel did not produce is not a key this may follow. The type is what says so,
      // and portSend refuses to let a program forge one that claims otherwise.
      if (packet.type != PortPacket::Type::kSignal) {
        if (stray) {
          stray(packet);
        }

        continue;
      }

      auto *operation = reinterpret_cast<Operation *>(packet.key);

      // The coroutine that was waiting on this is gone, and this packet is the one its await could
      // not take back. Nothing to resume, and this is the last thing that will ever name it.
      if (operation->abandoned) {
        delete operation;
        continue;
      }

      operation->status = static_cast<SystemCallError>(packet.status);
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

  // False resumes straight away, which is what anything that could not be waited for should do: the
  // status is already the reason, and a coroutine suspended on a packet nobody will send would
  // never run again.
  if (!operation_) {
    status_ = SystemCallError::kNoMemory;
    return false;
  }

  operation_->handle = handle;

  auto error =
      objectWaitAsync(object_, executor_.port(), reinterpret_cast<uintptr_t>(operation_), 0);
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

  // The binding said it was over, so nothing else can name this.
  if (operation_->status == SystemCallError::kCanceled) {
    delete operation_;
    return;
  }

  // Taken back, because a counting source is a level: it can report again between the packet that
  // woke this coroutine and the coroutine reaching here, and that report names an operation the
  // frame is about to stop holding.
  auto error = objectWaitCancel(object_, executor_.port(), reinterpret_cast<uintptr_t>(operation_));
  if (error == SystemCallError::kSuccess) {
    delete operation_;
    return;
  }

  // A packet is already on its way and nothing can recall it. The executor throws this away when it
  // arrives.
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

// Stays locked while a waiter is queued: ownership passes to it directly, so a coroutine that asks
// for the lock between the queueing and the resumption cannot take it first.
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
