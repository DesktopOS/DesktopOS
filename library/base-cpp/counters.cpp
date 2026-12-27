/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event counters in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "counters.h"

#include "rings.h"

#include <abi-bits/errno.h>
#include <base/readiness.h>
#include <base/system/event.h>
#include <base/system/futex.h>
#include <base/system/time.h>
#include <new>
#include <string.h>

namespace desktop::files {
namespace {

// The largest count, which a write may reach and never pass, as on Linux: UINT64_MAX itself is
// refused, so a reader never takes it.
constexpr uint64_t kMaximum = UINT64_MAX - 1;
} // namespace

Counter::Counter(base::Event event, base::Event peer, uint64_t initial, bool semaphore)
    : count_(initial), semaphore_(semaphore), event_(std::move(event)), peer_(std::move(peer)) {}

int Counter::create(uint64_t initial, bool semaphore, std::shared_ptr<Counter> &made) {
  EventHandle first;
  EventHandle second;
  if (auto error = base::eventCreate(&first, &second); error != SystemCallError::kSuccess) {
    return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
  }
  base::Event event(first);
  base::Event peer(second);

  try {
    made = std::shared_ptr<Counter>(
        new Counter(std::move(event), std::move(peer), initial, semaphore));
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  }

  std::lock_guard held(made->lock_);
  made->publish();
  return 0;
}

void Counter::publish() {
  auto bits = (count_ ? base::kReadinessReadable : 0u) |
              ((count_ < kMaximum) ? base::kReadinessWritable : 0u);
  (void)base::eventSignal(event_.handle(), base::kReadinessReadable | base::kReadinessWritable,
                          bits);
}

int Counter::read(void *into, size_t count, long *transferred) {
  if (count < sizeof(uint64_t)) {
    return EINVAL;
  }

  for (;;) {
    {
      std::lock_guard held(lock_);
      if (count_) {
        uint64_t taken = semaphore_ ? 1 : count_;
        count_ -= taken;
        publish();
        memcpy(into, &taken, sizeof(taken));
        *transferred = sizeof(taken);
        reads_.fetch_add(1, std::memory_order_release);
        (void)base::futexWake(reinterpret_cast<int *>(&reads_), SIZE_MAX);
        return 0;
      }
    }

    if (nonblocking) {
      return EAGAIN;
    }

    // The readable bit is set under the lock by whatever raises the count, so a write between the
    // look above and this wait has set it already.
    if (auto error = waitForSignal(event_, base::kReadinessReadable)) {
      return error;
    }
  }
}

int Counter::write(const void *from, size_t count, long *transferred) {
  if (count < sizeof(uint64_t)) {
    return EINVAL;
  }
  uint64_t added = 0;
  memcpy(&added, from, sizeof(added));
  if (added == UINT64_MAX) {
    return EINVAL;
  }

  for (;;) {
    auto seen = reads_.load(std::memory_order_acquire);
    {
      std::lock_guard held(lock_);
      if (kMaximum - count_ >= added) {
        count_ += added;
        publish();
        *transferred = sizeof(added);
        return 0;
      }
    }

    if (nonblocking) {
      return EAGAIN;
    }

    // Too much to add yet: wait for a read to take some, which changes reads_ from what was seen.
    (void)base::futexWait(reinterpret_cast<int *>(&reads_), seen, kDeadlineNever, kNoFutexOwner);
  }
}
} // namespace desktop::files
