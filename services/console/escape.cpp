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

// The control characters a screen has no cell for. Newline, carriage return, tab and backspace are
// the four it draws with, and escape starts a sequence rather than a character; everything else
// below a space, and delete, is consumed. A bell is the one that matters: it is what a line editor
// sends when a completion has nothing to offer, and drawing it puts the font's missing-glyph box on
// the line where a terminal has always shown nothing.
bool isDiscarded(char byte) {
  auto value = static_cast<unsigned char>(byte);
  if (value == 0x7f) {
    return true;
  }
  if (value >= ' ') {
    return false;
  }
  return (byte != '\n') && (byte != '\r') && (byte != '\t') && (byte != '\b');
}

Color indexedColor(unsigned index) {
  constexpr Color kAnsi[] = {
      {0x00, 0x00, 0x00}, {0x80, 0x00, 0x00}, {0x00, 0x80, 0x00}, {0x80, 0x80, 0x00},
      {0x00, 0x00, 0x80}, {0x80, 0x00, 0x80}, {0x00, 0x80, 0x80}, {0xc0, 0xc0, 0xc0},
      {0x80, 0x80, 0x80}, {0xff, 0x00, 0x00}, {0x00, 0xff, 0x00}, {0xff, 0xff, 0x00},
      {0x00, 0x00, 0xff}, {0xff, 0x00, 0xff}, {0x00, 0xff, 0xff}, {0xff, 0xff, 0xff},
  };

  if (index < 16) {
    return kAnsi[index];
  }

  if (index < 232) {
    constexpr uint8_t kLevels[] = {0, 95, 135, 175, 215, 255};
    auto cube = index - 16;
    return {kLevels[cube / 36], kLevels[(cube / 6) % 6], kLevels[cube % 6]};
  }

  auto level = static_cast<uint8_t>(8 + (index - 232) * 10);
  return {level, level, level};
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
  case 'm': {
    // An empty SGR is reset. Unsupported text attributes are ignored independently, so a familiar
    // sequence such as `1;31` still gets its color even though this screen has no bold face.
    auto total = count_ ? count_ : 1;
    for (size_t index = 0; index < total; ++index) {
      auto value = (index < count_) ? parameters_[index] : 0;
      if (value == 0) {
        surface_.resetForeground();
        surface_.resetBackground();
      } else if ((value >= 30) && (value <= 37)) {
        surface_.setForeground(indexedColor(value - 30));
      } else if ((value >= 40) && (value <= 47)) {
        surface_.setBackground(indexedColor(value - 40));
      } else if ((value >= 90) && (value <= 97)) {
        surface_.setForeground(indexedColor(value - 90 + 8));
      } else if ((value >= 100) && (value <= 107)) {
        surface_.setBackground(indexedColor(value - 100 + 8));
      } else if (value == 39) {
        surface_.resetForeground();
      } else if (value == 49) {
        surface_.resetBackground();
      } else if ((value == 38) || (value == 48)) {
        auto foreground = value == 38;
        if ((index + 2 < count_) && (parameters_[index + 1] == 5)) {
          auto selected = parameters_[index + 2];
          if (selected <= 255) {
            if (foreground) {
              surface_.setForeground(indexedColor(selected));
            } else {
              surface_.setBackground(indexedColor(selected));
            }
          }
          index += 2;
        } else if ((index + 4 < count_) && (parameters_[index + 1] == 2)) {
          auto red = parameters_[index + 2];
          auto green = parameters_[index + 3];
          auto blue = parameters_[index + 4];
          if ((red <= 255) && (green <= 255) && (blue <= 255)) {
            Color color{static_cast<uint8_t>(red), static_cast<uint8_t>(green),
                        static_cast<uint8_t>(blue)};
            if (foreground) {
              surface_.setForeground(color);
            } else {
              surface_.setBackground(color);
            }
          }
          index += 4;
        }
      }
    }
    return;
  }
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
    if (isDiscarded(byte)) {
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
