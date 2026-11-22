/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Coroutine executor
 *   Desktop Base Library
 **********************************************************/
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/system/channel.h>
#include <base/trace.h>
#include <cstdlib>
#include <new>
#include <utility>

namespace desktop::base {
namespace {

// The message this thread's next wait writes, if any. One per thread rather than per executor, so
// a nested executor's wait writes it too.
thread_local Executor::WriteAtWait Waiting;
} // namespace

void Executor::writeAtWait(const WriteAtWait &write) { Waiting = write; }

void Executor::flushWrites() {
  if (!Waiting.finished) {
    return;
  }

  auto write = std::exchange(Waiting, {});
  auto status =
      channelWrite(write.channel, write.bytes, write.size, write.handles, write.handleCount);
  write.finished(write.context, status);
}

// Uses the system call directly rather than Port::create, so a failure is reported through valid()
// and the caller decides. Past construction, this class throws.
Executor::Executor() {
  queue_.next_ = queue_.previous_ = &queue_;
  idle_.next_ = idle_.previous_ = &idle_;

  PortHandle port;
  if (portCreate(&port) == SystemCallError::kSuccess) {
    port_ = Port(port);
  }
}

Executor::~Executor() {
  for (auto *head : {&queue_, &idle_}) {
    while (head->next_ != head) {
      head->next_->unlink();
    }

    head->next_ = head->previous_ = nullptr;
  }
}

void Executor::ready(std::coroutine_handle<> handle) { queue(queue_, handle); }

void Executor::queue(ReadyLink &head, std::coroutine_handle<> handle) {
  if (!handle) {
    return;
  }

  // Undefined for a promise that is not a ReadyLink or a frame that is gone, which the mark is
  // there to catch; see <base/readylink.h>.
  auto &link = std::coroutine_handle<ReadyLink>::from_address(handle.address()).promise();
  if (link.mark_ == ReadyLink::kDestroyed) {
    logFatal("A coroutine was readied after its frame was destroyed.");
    abort();
  }
  if (link.mark_ != ReadyLink::kMark) {
    logFatal("A coroutine was readied whose promise is not a ReadyLink, or whose frame was freed "
             "and reused.");
    abort();
  }

  // Finished but kept, as an Async is until its owner destroys it. Resuming it would call through
  // the resume pointer the compiler clears as a coroutine finishes.
  if (handle.done()) {
    logFatal("A coroutine was readied after it finished.");
    abort();
  }

  // Queued twice, it would be resumed a second time wherever it next waits, as though that wait had
  // finished.
  if (link.queued()) {
    logFatal("A coroutine was readied while already queued.");
    abort();
  }

  link.previous_ = head.previous_;
  link.next_ = &head;
  head.previous_->next_ = &link;
  head.previous_ = &link;
}

std::coroutine_handle<> Executor::next() {
  auto *link = queue_.next_;
  if (link == &queue_) {
    return {};
  }

  // Before another coroutine runs, so a message left for the wait waits on nothing but the code
  // that left it.
  flushWrites();

  link->unlink();

  // Made the thread's before the coroutine runs, so what it calls carries its flow; see
  // <base/readylink.h>. Read here, while the frame certainly exists.
  traceSetFlow(link->flow_);
  return std::coroutine_handle<ReadyLink>::from_promise(*link);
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

  // The flow posted work and the stray handler run under, which each coroutine's own replaces while
  // it runs.
  auto outside = traceFlow();

  while (running_) {
    // Run everything that does not need the kernel first. Resuming one continuation from another is
    // a call and return; only waiting traps.
    while (running_) {
      auto handle = next();
      if (!handle) {
        break;
      }

      handle.resume();
    }

    traceSetFlow(outside);

    if (!running_) {
      break;
    }

    // One trap collects as many completions as are available, spreading its cost across them.
    //
    // A thread that recorded traced messages writes them out once it has been quiet for a while,
    // rather than between the steps of the work being traced; see library/trace.md#messages.
    PortPacket packets[16];
    size_t count = 16;
    SystemCallError waited;
    if (idle_.next_ != &idle_) {
      // Idle work goes on only if the port has nothing for what is waiting; otherwise that runs
      // first and the port is looked at again after it.
      flushWrites();
      waited = portWait(port_, packets, &count, 0);
      if (waited == SystemCallError::kTimedOut) {
        auto *link = idle_.next_;
        link->unlink();
        queue(queue_, std::coroutine_handle<ReadyLink>::from_promise(*link));
        continue;
      }
    } else if (Waiting.finished) {
      auto write = std::exchange(Waiting, {});

      ChannelWriteWaitArguments arguments{};
      arguments.bytes = write.bytes;
      arguments.size = write.size;
      arguments.handles = write.handles;
      arguments.handleCount = write.handleCount;
      arguments.port = port_.handle();
      arguments.packets = packets;
      arguments.count = count;
      arguments.deadline = traceQuietDeadline();

      waited = channelWriteWait(write.channel, &arguments);
      count = arguments.count;

      write.finished(write.context, arguments.written ? SystemCallError::kSuccess : waited);

      // Nothing waited, and whatever the failure made ready runs first.
      if (!arguments.written) {
        continue;
      }
    } else {
      waited = portWait(port_, packets, &count, traceQuietDeadline());
    }

    if (waited == SystemCallError::kTimedOut) {
      traceFlush();
      continue;
    }
    if (waited != SystemCallError::kSuccess) {
      break;
    }

    dispatch(packets, count, stray);

    if (hasPosted_) {
      runPosted();
    }
  }

  flushWrites();
  running_ = false;
}

void Executor::dispatch(const PortPacket *packets, size_t count,
                        void (*stray)(const PortPacket &)) {
  for (size_t i = 0; i < count; ++i) {
    const auto &packet = packets[i];

    // A wake from post or stop, which runPosted below answers. Taking it lets the next post send
    // another: a stop's wake taken by a later run would otherwise leave the flag set with no
    // packet on its way, and a post from another thread would never wake this.
    if (packet.type == PortPacket::Type::kUser && packet.key == reinterpret_cast<uintptr_t>(this)) {
      std::lock_guard lock(postLock_);
      woken_ = false;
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
}

void Executor::drain() {
  auto outside = traceFlow();
  while (auto handle = next()) {
    handle.resume();
  }
  flushWrites();
  traceSetFlow(outside);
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
