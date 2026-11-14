/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Rings in shared pages
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/event.h>
#include <base/pipe.h>
#include <base/system/event.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <stddef.h>

// The copying, locking and readiness rules for one direction of bytes through a ring in pages that
// several processes share (<base/pipe.h>), as one holder performs them. A pipe end is one of these
// (pipes.h); a pseudoterminal end reads one ring and writes another (terminals.h). See
// services/files.md#pipes for the behavior.
namespace desktop::files {

// Holds one of a ring's futex locks. Every holder takes the same word, in this process and others.
//
// A process ended while holding it leaves it held: another holder then waits for it forever. Only
// a copy into or out of a ring is done holding one, never a wait.
class SharedLock {
public:
  explicit SharedLock(std::atomic<int> &word);
  ~SharedLock();

  SharedLock(const SharedLock &) = delete;
  SharedLock &operator=(const SharedLock &) = delete;

private:
  std::atomic<int> &word_;
};

// Counted in a PipeSetting's word for the length of one set. Constructed before the index is
// stored or the ring looked at, and destroyed once the signal has returned.
class Setting {
public:
  explicit Setting(base::PipeSetting &setting);
  ~Setting();

  Setting(const Setting &) = delete;
  Setting &operator=(const Setting &) = delete;

  static constexpr uint32_t kBegun = 1;
  static constexpr uint32_t kFinished = 1u << 16;
  static constexpr uint32_t kInProgress = kFinished - 1;

private:
  base::PipeSetting &setting_;
};

// One holder's view of one ring: where it is mapped, its size, which is this holder's and never
// read from the pages, and the end of the event pair this holder signals through. The other side
// holds the other end.
struct RingAccess {
  base::RingHeader *header = nullptr;
  uint8_t *bytes = nullptr;
  uint32_t size = 0;
  base::EventRef event;

  // Bounded by `size`, whatever the indices in the pages say (base::ringUsed).
  uint32_t buffered() const;
  uint32_t room() const;
};

// Whether a write end has room for a PIPE_BUF write, which is when it reads as writable.
bool writableRoom(uint32_t room);

// Whether every holder of the other end of `event` has closed it.
bool peerClosed(base::EventRef event);

// Waits on a port of its own, as poll() does, until one of `signals` is set on `event`, or until a
// caught attention event wants the thread (see base::awaitSignals), which is EINTR. Returns an
// errno.
int waitForSignal(base::EventRef event, uint32_t signals);

// Waits for the sets counted in `setting`'s word, which was `seen`, to finish. False if the other
// side of `event` has gone, in which case they need not.
bool waitForSetters(base::EventRef event, base::PipeSetting &setting, uint32_t seen);

// Clears `bit` on this holder's end, which an operation found false, and sets it again if `ready`
// became true meanwhile. Returns once the bit says what the ring does, or the other side has gone.
// `setting` is the bit's (see PipeSetting).
template <typename Ready>
void refresh(base::EventRef event, base::PipeSetting &setting, uint32_t bit, Ready ready) {
  // Orders the index store that made the bit false before the reads of the word, as a set orders
  // its count before its store. A set that is not yet counted below so sees the ring as this
  // thread left it.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  for (;;) {
    auto seen = setting.word.load(std::memory_order_seq_cst);
    if (seen & Setting::kInProgress) {
      if (!waitForSetters(event, setting, seen)) {
        return;
      }
      continue;
    }

    (void)base::eventSignal(event.handle(), bit, 0);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (ready()) {
      // Set again as any set is, so a holder emptying or filling the ring meanwhile waits for it.
      Setting counted(setting);
      if (ready()) {
        (void)base::eventSignal(event.handle(), 0, bit);
      }
      return;
    }

    // Nobody began a set since before the clear, so none lands after it.
    if (setting.word.load(std::memory_order_seq_cst) == seen) {
      return;
    }
  }
}

// Sets `bit` on this holder's end again if another holder of it is waiting, after an operation that
// left something for it: that holder's clear may have taken the other side's signal.
void pass(base::EventRef event, uint32_t bit, const std::atomic<uint32_t> &waiting);

// Waits until the other side sets `bit` or is gone, counted in `waiting` meanwhile. `ready` looks
// once more after the bit is cleared, so a change before the clear is never lost. A nonzero `hint`
// is set on the other side's end just before waiting, to tell it a holder here is waiting. Returns
// an errno.
template <typename Ready>
int waitFor(base::EventRef event, uint32_t bit, std::atomic<uint32_t> &waiting, Ready ready,
            uint32_t hint = 0) {
  struct Counted {
    explicit Counted(std::atomic<uint32_t> &count) : count(count) {
      count.fetch_add(1, std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    ~Counted() { count.fetch_sub(1, std::memory_order_relaxed); }
    std::atomic<uint32_t> &count;
  } counted(waiting);

  (void)base::eventSignal(event.handle(), bit, 0);
  if (ready()) {
    return 0;
  }
  if (hint) {
    (void)base::eventSignalPeer(event.handle(), 0, hint);
  }
  return waitForSignal(event, bit | kSignalPeerClosed);
}

// read() and write() on a ring, as a pipe has them: a read returns what is buffered, waiting only
// while nothing is, and the end of file once nothing is buffered and no writer remains; a write
// returns once all of it is in the ring, or fails with `goneError` once no reader remains. Unless
// `nonblocking`, which fails with EAGAIN rather than waiting. Each returns an errno.
int readRing(const RingAccess &ring, void *into, size_t count, long *transferred, bool nonblocking);
int writeRing(const RingAccess &ring, const void *from, size_t count, long *transferred,
              bool nonblocking, int goneError);
} // namespace desktop::files
