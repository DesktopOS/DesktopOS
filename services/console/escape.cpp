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
// Large enough for any screen, small enough that nothing overflows on the way to one.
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

// Control characters with no cell. Newline, carriage return, tab and backspace are drawn, and
// escape starts a sequence; everything else below space, and delete, is consumed. The bell matters
// most: line editors send it when completion has nothing to offer, and drawing it would put the
// font's missing-glyph box on the line.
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
    // An unimplemented sequence is consumed and dropped, rather than having its bytes sprayed
    // across the line.
    return;
  }
}

void Escape::dispatchString() {
  if (osc_ && (string_.starts_with("0;") || string_.starts_with("2;"))) {
    surface_.setTitle(std::string_view(string_).substr(2));
  }
  string_.clear();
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

    // OSC, DCS, APC, PM and SOS all carry a string through a terminator rather than ending at a
    // final byte.
    if ((byte == ']') || (byte == 'P') || (byte == '_') || (byte == '^') || (byte == 'X')) {
      state_ = State::kString;
      length_ = 0;
      osc_ = byte == ']';
      string_.clear();
      return;
    }

    // Any other two-character sequence is unimplemented, including a second escape: the following
    // byte completes the sequence.
    state_ = State::kText;
    return;

  case State::kString:
    // ST (`ESC \`) ends any control string, and BEL ends one as xterm accepts it for OSC. CAN and
    // SUB cancel it.
    if (byte == '\7') {
      dispatchString();
      state_ = State::kText;
      return;
    }
    if ((byte == '\30') || (byte == '\32')) {
      string_.clear();
      state_ = State::kText;
      return;
    }
    if (byte == '\33') {
      state_ = State::kStringEscape;
      return;
    }
    if (++length_ > kMaximumString) {
      string_.clear();
      state_ = State::kText;
      write(byte);
    } else if (osc_) {
      // Reject titles containing control bytes, including embedded NUL. Keep consuming the string
      // so an invalid or unsupported OSC cannot spill into terminal cells.
      auto value = static_cast<unsigned char>(byte);
      if (value < 0x20 || value == 0x7f) {
        osc_ = false;
        string_.clear();
      } else {
        string_.push_back(byte);
      }
    }
    return;

  case State::kStringEscape:
    // Anything but the backslash of ST abandons the string and starts the escape sequence it began.
    if (byte == '\\') {
      dispatchString();
      state_ = State::kText;
      return;
    }
    state_ = State::kEscape;
    string_.clear();
    write(byte);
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

    // A private marker or intermediate byte. No supported sequence has one, so the sequence is
    // consumed and ignored.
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
