/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt lines messages are raised on
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <kernel/spinlock.h>

namespace desktop::kernel {
// A run of the interrupt controller's own lines that devices raise by messages, and which of them
// have been given out. For a message controller that is no more than a place to write a number to.
class MessageLines {
public:
  // Called once, as the controller is set up.
  void reset(unsigned first, unsigned count) {
    taken_ = new bool[count]();
    first_ = first;
    count_ = count;
  }

  unsigned first() const { return first_; }

  bool take(unsigned &line) {
    Spinlock::Region lock(lock_);
    for (unsigned i = 0; i < count_; ++i) {
      if (!taken_[i]) {
        taken_[i] = true;
        line = first_ + i;
        return true;
      }
    }
    return false;
  }

  void release(unsigned line) {
    if (has(line)) {
      Spinlock::Region lock(lock_);
      taken_[line - first_] = false;
    }
  }

  bool taken(unsigned line) {
    if (!has(line)) {
      return false;
    }
    Spinlock::Region lock(lock_);
    return taken_[line - first_];
  }

private:
  bool has(unsigned line) const { return (line >= first_) && (line < first_ + count_); }

  unsigned first_ = 0;
  unsigned count_ = 0;
  bool *taken_ = nullptr;
  Spinlock lock_{"interrupt messages"};
};
} // namespace desktop::kernel
