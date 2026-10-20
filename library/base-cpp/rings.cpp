/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Rings in shared pages
 *   Desktop C++ Base Library
 **********************************************************/
#include "rings.h"

#include <abi-bits/errno.h>
#include <algorithm>
#include <base/readiness.h>
#include <base/ring.h>
#include <base/system/futex.h>
#include <base/system/handle.h>
#include <limits.h>
#include <optional>
#include <time.h>

namespace desktop::files {
namespace {
// How long a holder waits for a set before checking that the other side is still there.
constexpr uint64_t kSetterCheckNanoseconds = 10'000'000;
} // namespace

SharedLock::SharedLock(std::atomic<int> &word) : word_(word) {
  int expected = 0;
  if (word_.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
    return;
  }

  // Marked contended before waiting, so whoever holds it wakes a waiter on release.
  if (expected != 2) {
    expected = word_.exchange(2, std::memory_order_acquire);
  }
  while (expected) {
    (void)base::futexWait(reinterpret_cast<int *>(&word_), 2, kDeadlineNever);
    expected = word_.exchange(2, std::memory_order_acquire);
  }
}

SharedLock::~SharedLock() {
  if (word_.exchange(0, std::memory_order_release) == 2) {
    (void)base::futexWake(reinterpret_cast<int *>(&word_), 1);
  }
}

Setting::Setting(base::PipeSetting &setting) : setting_(setting) {
  // Sequentially consistent, as is the waiting holder's read of the word after its own store: a
  // holder that has seen what this set describes sees it counted.
  setting_.word.fetch_add(kBegun, std::memory_order_seq_cst);
}

Setting::~Setting() {
  setting_.word.fetch_add(kFinished - kBegun, std::memory_order_seq_cst);
  if (setting_.waiters.load(std::memory_order_seq_cst)) {
    (void)base::futexWake(reinterpret_cast<int *>(&setting_.word), INT_MAX);
  }
}

uint32_t RingAccess::buffered() const {
  return header->head.load(std::memory_order_acquire) -
         header->tail.load(std::memory_order_acquire);
}

uint32_t RingAccess::room() const { return header->size - buffered(); }

bool writableRoom(uint32_t room) { return room >= base::kPipeAtomicWrite; }

bool peerClosed(base::EventRef event) {
  uint32_t bits = 0;
  return (base::objectSignals(event.handle(), &bits) != SystemCallError::kSuccess) ||
         (bits & kSignalPeerClosed);
}

bool waitForSetters(base::EventRef event, base::PipeSetting &setting, uint32_t seen) {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  auto deadline = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 +
                  static_cast<uint64_t>(now.tv_nsec) + kSetterCheckNanoseconds;

  setting.waiters.fetch_add(1, std::memory_order_seq_cst);
  auto waited =
      base::futexWait(reinterpret_cast<int *>(&setting.word), static_cast<int>(seen), deadline);
  setting.waiters.fetch_sub(1, std::memory_order_relaxed);

  // A set takes one system call, so one this long is a holder that has stopped or ended. Only
  // once the other side has gone may the bit be left as it is: a read then finds the end of file
  // and a write fails, so the bit is no longer stale.
  return (waited != SystemCallError::kTimedOut) || !peerClosed(event);
}

void pass(base::EventRef event, uint32_t bit, const std::atomic<uint32_t> &waiting) {
  // Ordered after the index stored, against the waiter's count and clear before it looks.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (waiting.load(std::memory_order_relaxed)) {
    (void)base::eventSignal(event.handle(), 0, bit);
  }
}

int waitForSignal(base::EventRef event, uint32_t signals) {
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return ENOMEM;
  }
  if (base::objectWaitAsync(event.handle(), port, 0, signals, kWaitOnce) !=
      SystemCallError::kSuccess) {
    (void)base::handleClose(port);
    return ENOMEM;
  }

  PortPacket packets[4];
  size_t taken = 1;
  auto waited = base::portWait(port, packets, &taken, kDeadlineNever);

  (void)base::objectWaitCancel(event.handle(), port, 0);
  for (;;) {
    taken = 4;
    if ((base::portWait(port, packets, &taken, 0) != SystemCallError::kSuccess) || !taken) {
      break;
    }
  }
  (void)base::handleClose(port);
  return (waited == SystemCallError::kSuccess) ? 0 : EIO;
}

int readRing(const RingAccess &ring, void *into, size_t count, long *transferred,
             bool nonblocking) {
  if (!count) {
    *transferred = 0;
    return 0;
  }

  auto &header = *ring.header;
  for (;;) {
    uint32_t moved = 0;
    bool drained = false;
    std::optional<Setting> setting;
    {
      SharedLock held(header.readerLock);
      auto tail = header.tail.load(std::memory_order_relaxed);
      auto available = header.head.load(std::memory_order_acquire) - tail;
      if (available) {
        moved = static_cast<uint32_t>(std::min<size_t>(count, available));
        base::ringRead(ring.bytes, header.size, tail, into, moved);
        setting.emplace(header.writable);
        header.tail.store(tail + moved, std::memory_order_release);
        drained = (moved == available);
      }
    }

    if (moved) {
      // Room for the writers, who may be gone, which is no concern of a reader's.
      auto bits = base::kPipeRead | (writableRoom(ring.room()) ? base::kReadinessWritable : 0);
      (void)base::eventSignalPeer(ring.event.handle(), 0, bits);
      setting.reset();
      if (drained) {
        refresh(ring.event, header.readable, base::kReadinessReadable,
                [&ring] { return ring.buffered() != 0; });
      } else {
        pass(ring.event, base::kPipeWritten, header.readersWaiting);
      }
      *transferred = moved;
      return 0;
    }

    // Nothing buffered and no writer left, in this process or any other: end of file. A writer's
    // last bytes are in the ring before its end closes, so the ring is looked at once more.
    if (peerClosed(ring.event)) {
      if (ring.buffered()) {
        continue;
      }
      *transferred = 0;
      return 0;
    }

    if (nonblocking) {
      refresh(ring.event, header.readable, base::kReadinessReadable,
              [&ring] { return ring.buffered() != 0; });
      return EAGAIN;
    }
    if (auto error = waitFor(ring.event, base::kPipeWritten, header.readersWaiting,
                             [&ring] { return ring.buffered() != 0; })) {
      return error;
    }
  }
}

// Writes everything, or as much as a reader remains for.
//
// Not just what fits: POSIX requires a blocking write to return once it has written everything, and
// writing more than the ring holds is normal (512 KB through a 64 KB pipe waits for the reader many
// times). A short return would look to callers like silent truncation.
//
// A nonblocking write takes what fits now, and fails with EAGAIN if that is nothing, or if it is
// less than a write of up to kPipeAtomicWrite bytes, which must not be split.
int writeRing(const RingAccess &ring, const void *from, size_t count, long *transferred,
              bool nonblocking, int goneError) {
  if (!count) {
    *transferred = 0;
    return 0;
  }

  auto &header = *ring.header;
  const auto *bytes = static_cast<const uint8_t *>(from);
  const size_t need = (count <= base::kPipeAtomicWrite) ? count : 1;
  size_t done = 0;
  for (;;) {
    uint32_t moved = 0;
    uint32_t left = 0;
    std::optional<Setting> setting;
    {
      SharedLock held(header.writerLock);
      auto head = header.head.load(std::memory_order_relaxed);
      auto room = header.size - (head - header.tail.load(std::memory_order_acquire));
      if (room >= need) {
        moved = static_cast<uint32_t>(std::min<size_t>(room, count - done));
        base::ringWrite(ring.bytes, header.size, head, bytes + done, moved);
        setting.emplace(header.readable);
        header.head.store(head + moved, std::memory_order_release);
        left = room - moved;
      }
    }

    if (moved) {
      // No reader left: `goneError`, which for a pipe the descriptor table turns into SIGPIPE too.
      // Bytes already written are reported instead if there were any.
      auto signalled = base::eventSignalPeer(ring.event.handle(), 0,
                                             base::kReadinessReadable | base::kPipeWritten);
      setting.reset();
      if (signalled == SystemCallError::kPeerClosed) {
        *transferred = static_cast<long>(done);
        return done ? 0 : goneError;
      }

      done += moved;
      if (!writableRoom(left)) {
        refresh(ring.event, header.writable, base::kReadinessWritable,
                [&ring] { return writableRoom(ring.room()); });
      }
      if (left) {
        pass(ring.event, base::kPipeRead, header.writersWaiting);
      }
      if ((done == count) || nonblocking) {
        *transferred = static_cast<long>(done);
        return 0;
      }
      continue;
    }

    if (peerClosed(ring.event)) {
      *transferred = static_cast<long>(done);
      return done ? 0 : goneError;
    }

    if (nonblocking) {
      refresh(ring.event, header.writable, base::kReadinessWritable,
              [&ring] { return writableRoom(ring.room()); });
      return EAGAIN;
    }
    if (auto error = waitFor(ring.event, base::kPipeRead, header.writersWaiting,
                             [&ring, need] { return ring.room() >= need; })) {
      return error;
    }
  }
}
} // namespace desktop::files
