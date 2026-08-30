/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console escape sequences
 *   Desktop Core Program
 **********************************************************/
#include "escape.h"

namespace desktop::console {
namespace {
// Large enough for any screen and small enough that nothing overflows on the way to one.
constexpr unsigned kMaximumParameter = 9999;

Erase eraseFor(unsigned parameter) {
  switch (parameter) {
  case 1:
    return Erase::kToStart;
  case 2:
    return Erase::kAll;
  default:
    return Erase::kToEnd;
  }
}
} // namespace

unsigned Escape::parameter(size_t index, unsigned fallback) const {
  if ((index >= count_) || !parameters_[index]) {
    return fallback;
  }
  return parameters_[index];
}

void Escape::dispatch(char final) {
  if (!understood_) {
    return;
  }

  auto distance = static_cast<int>(parameter(0, 1));
  switch (final) {
  case 'A':
    surface_.moveBy(0, -distance);
    return;
  case 'B':
    surface_.moveBy(0, distance);
    return;
  case 'C':
    surface_.moveBy(distance, 0);
    return;
  case 'D':
    surface_.moveBy(-distance, 0);
    return;
  case 'G':
    surface_.moveToColumn(parameter(0, 1) - 1);
    return;
  case 'H':
  case 'f':
    surface_.moveTo(parameter(0, 1) - 1, parameter(1, 1) - 1);
    return;
  case 'K':
    surface_.eraseLine(eraseFor(parameter(0, 0)));
    return;
  case 'J':
    surface_.eraseDisplay(eraseFor(parameter(0, 0)));
    return;
  default:
    // A sequence the screen does not implement is consumed and dropped. There is nothing sensible
    // to draw for one, and drawing its bytes is what a terminal that did not understand it would
    // spray across the line.
    return;
  }
}

void Escape::write(char byte) {
  switch (state_) {
  case State::kText:
    if (byte == '\33') {
      state_ = State::kEscape;
      return;
    }
    surface_.put(byte);
    return;

  case State::kEscape:
    if (byte == '[') {
      state_ = State::kParameters;
      count_ = 0;
      digits_ = false;
      understood_ = true;
      for (auto &value : parameters_) {
        value = 0;
      }
      return;
    }

    // Everything else is a two-character sequence nothing here implements, including a second
    // escape: the byte after it is what the sequence was, and the sequence is over.
    state_ = State::kText;
    return;

  case State::kParameters:
    if ((byte >= '0') && (byte <= '9')) {
      if (!digits_) {
        digits_ = true;
        if (count_ < kMaximumParameters) {
          ++count_;
        } else {
          understood_ = false;
        }
      }

      if (count_ && (count_ <= kMaximumParameters)) {
        auto &value = parameters_[count_ - 1];
        value = value * 10 + static_cast<unsigned>(byte - '0');
        if (value > kMaximumParameter) {
          value = kMaximumParameter;
        }
      }
      return;
    }

    if (byte == ';') {
      if (!digits_ && (count_ < kMaximumParameters)) {
        ++count_;
      }
      digits_ = false;
      return;
    }

    // A private marker or an intermediate byte. Nothing here has one, so the sequence is consumed
    // for its shape and dropped for its meaning.
    if ((byte >= 0x20) && (byte < 0x40)) {
      understood_ = false;
      return;
    }

    state_ = State::kText;
    dispatch(byte);
    return;
  }
}

void Escape::write(const char *bytes, size_t count) {
  for (size_t index = 0; index < count; ++index) {
    write(bytes[index]);
  }
}
} // namespace desktop::console
