#pragma once

namespace desktop::window {

// CPU writes are permitted only during an acquired lease. An accepted buffer
// remains read-only to the client until a later commit releases it.
class BufferState {
public:
  bool available() const { return state_ == State::kAvailable; }
  bool writable() const { return state_ == State::kAcquired; }
  bool busy() const { return writable() || state_ == State::kSubmitted; }
  bool acquire() { return change(State::kAvailable, State::kAcquired); }
  bool discard() { return change(State::kAcquired, State::kAvailable); }
  bool submit() { return change(State::kAcquired, State::kSubmitted); }
  bool reject() { return change(State::kSubmitted, State::kAvailable); }
  bool present() { return change(State::kSubmitted, State::kDisplayed); }
  bool release() { return change(State::kDisplayed, State::kAvailable); }

private:
  enum class State { kAvailable, kAcquired, kSubmitted, kDisplayed };
  bool change(State from, State to) {
    if (state_ != from) {
      return false;
    }
    state_ = to;
    return true;
  }
  State state_ = State::kAvailable;
};
} // namespace desktop::window
