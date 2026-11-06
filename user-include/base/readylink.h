/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A coroutine's place in an executor's ready queue
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/trace.h>
#include <stdint.h>

namespace desktop::base {

// The ready queue's link, kept in the coroutine's own frame as the first base of every promise type
// an Executor resumes: Task, Async and rpc::Handled. Queueing therefore allocates nothing and has
// no bound.
//
// Executor::ready receives a type-erased handle and reaches this by treating the promise as a
// ReadyLink. That relies on Clang placing the promise straight after the frame's two function
// pointers, at the same offset for any promise aligned to 16 bytes or less, and on this being the
// promise's first base. A mark checked on every ready catches a promise that breaks either, or a
// coroutine type that does not derive from this, before the queue is corrupted.
//
// Destroying the frame overwrites the mark, so readying a coroutine whose frame is gone fails in
// Executor::ready, where the stray wake happens, rather than when the executor resumes through
// whatever the freed memory holds. That lasts until the memory is reused: a new frame there carries
// the mark again and cannot be told from the old one.
//
// It also holds the coroutine's flow (see base::traceFlow): the thread's when the frame was made,
// which the executor makes the thread's again each time it resumes this coroutine, so the calls it
// makes carry its own flow rather than that of whichever coroutine ran before it. A handler
// dispatched for an RPC call is made while the call's flow is current, and so serves it throughout.
class ReadyLink {
public:
  ReadyLink() : flow_(traceFlow()) {}
  ReadyLink(const ReadyLink &) = delete;
  ReadyLink &operator=(const ReadyLink &) = delete;

  // A frame destroyed while queued leaves the queue, so it is never resumed. The store is volatile
  // because nothing reads the frame again before it is freed, so the compiler would drop it.
  ~ReadyLink() {
    unlink();
    static_cast<volatile uint64_t &>(mark_) = kDestroyed;
  }

private:
  static constexpr uint64_t kMark = 0x6b6e696c79646165;

  // "deadlink" in a memory dump.
  static constexpr uint64_t kDestroyed = 0x6b6e696c64616564;

  bool queued() const { return next_ != nullptr; }

  void unlink() {
    if (next_) {
      previous_->next_ = next_;
      next_->previous_ = previous_;
      next_ = previous_ = nullptr;
    }
  }

  uint64_t mark_ = kMark;

  uint64_t flow_;

  // Neighbors in the executor's circular list, whose head is the executor's own link; both null
  // while not queued.
  ReadyLink *next_ = nullptr;
  ReadyLink *previous_ = nullptr;

  friend class Executor;
};
} // namespace desktop::base
