#pragma once
#include <cstdint>

namespace desktop::window {

// CPU writes are permitted only during an acquired lease. An accepted buffer
// remains read-only to the client until a later commit releases it.
//
// Also records which commit last presented the buffer's contents, for Frame::age. A lease that
// ends without presenting may have changed pixels nobody saw, so it forgets that commit.
class BufferState {
public:
  bool available() const { return state_ == State::kAvailable; }
  bool writable() const { return state_ == State::kAcquired; }
  bool busy() const { return writable() || state_ == State::kSubmitted; }
  bool acquire() { return change(State::kAvailable, State::kAcquired); }
  bool discard() { return forget(change(State::kAcquired, State::kAvailable)); }
  bool submit() { return change(State::kAcquired, State::kSubmitted); }
  bool reject() { return forget(change(State::kSubmitted, State::kAvailable)); }
  bool release() { return change(State::kDisplayed, State::kAvailable); }

  // `commit` counts the window's presented commits from 1; `generation` is the configuration the
  // contents were drawn for.
  bool present(uint64_t commit, uint32_t generation) {
    if (!change(State::kSubmitted, State::kDisplayed)) {
      return false;
    }
    commit_ = commit;
    generation_ = generation;
    return true;
  }

  // How many commits ago these contents were presented, counting commit `latest` as 1, or 0 if
  // they were never presented, were changed since, or were drawn for another generation.
  uint32_t age(uint64_t latest, uint32_t generation) const {
    if (commit_ == 0 || generation_ != generation || latest < commit_ ||
        latest - commit_ >= UINT32_MAX) {
      return 0;
    }
    return static_cast<uint32_t>(latest - commit_ + 1);
  }

private:
  enum class State { kAvailable, kAcquired, kSubmitted, kDisplayed };
  bool change(State from, State to) {
    if (state_ != from) {
      return false;
    }
    state_ = to;
    return true;
  }
  bool forget(bool changed) {
    if (changed) {
      commit_ = 0;
    }
    return changed;
  }
  State state_ = State::kAvailable;
  uint64_t commit_ = 0;
  uint32_t generation_ = 0;
};
} // namespace desktop::window
