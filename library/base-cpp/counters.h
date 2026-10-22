/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event counters in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/event.h>
#include <memory>
#include <mutex>
#include <stddef.h>
#include <stdint.h>

// What an eventfd() descriptor holds, for files.cpp's descriptor table: a 64-bit count in this
// process, and an event end whose readiness bits say whether a read or a write would wait. See
// services/files.md#event-counters for the behavior.
namespace desktop::files {

class Counter {
public:
  Counter(const Counter &) = delete;
  Counter &operator=(const Counter &) = delete;

  // A counter starting at `initial`. With `semaphore`, a read takes one rather than the whole
  // count. Returns an errno.
  static int create(uint64_t initial, bool semaphore, std::shared_ptr<Counter> &made);

  // read() and write() of the 8-byte count. The results are errno values: EINVAL for a buffer
  // shorter than 8 bytes, or a write of UINT64_MAX; EAGAIN where a nonblocking call would wait.
  int read(void *into, size_t count, long *transferred);
  int write(const void *from, size_t count, long *transferred);

  // The end poll() watches, which carries the bits in <base/readiness.h>.
  base::EventRef event() const { return event_; }

  // O_NONBLOCK, shared by duplicates as the open file description's flags are.
  std::atomic<bool> nonblocking{false};

private:
  Counter(base::Event event, base::Event peer, uint64_t initial, bool semaphore);

  // Sets the readiness bits from the count. Called holding lock_, so the bits never disagree with
  // the count for longer than a change takes.
  void publish();

  // Guards count_. Held for no wait.
  std::mutex lock_;
  uint64_t count_;
  const bool semaphore_;

  // Counted up by every read that takes something, and woken, for a write waiting for the count to
  // fall far enough for it: the readiness bits say only whether the count is below its maximum,
  // not whether a given value fits.
  std::atomic<int> reads_{0};

  base::Event event_;

  // The other end of event_'s pair, kept so the end never reports its peer closed, which would
  // read as hung up.
  base::Event peer_;
};
} // namespace desktop::files
