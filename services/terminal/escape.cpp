/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal escape sequences
 *   Desktop Core Program
 **********************************************************/
#include "escape.h"
#include "reports.h"
#include <iterator>
#include <text/utf8.h>

namespace desktop::terminal {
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

// DEC's special graphics, which `ESC ( 0` puts in place of `_` to `~`: how xterm's description in
// terminfo has programs draw borders.
constexpr char32_t kLineDrawing[] = U" ◆▒␉␌␍␊°±␤␋┘┐┌└┼⎺⎻─⎼⎽├┤┴┬│≤≥π≠£·";
static_assert(std::size(kLineDrawing) == '~' - '_' + 2);

// The first sixteen are the scheme's; the rest are the same everywhere.
Color indexedColor(unsigned index) {
  if (index < 16) {
    return Color::palette(index);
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

std::optional<std::string> pathOfFileUrl(std::string_view url, std::string *host) {
  if (!url.starts_with("file://")) {
    return std::nullopt;
  }
  url.remove_prefix(7);
  auto slash = url.find('/');
  if (slash == std::string_view::npos) {
    return std::nullopt;
  }
  if (host) {
    *host = url.substr(0, slash);
  }
  auto hex = [](char digit) {
    return ((digit >= '0') && (digit <= '9'))   ? digit - '0'
           : ((digit >= 'a') && (digit <= 'f')) ? digit - 'a' + 10
           : ((digit >= 'A') && (digit <= 'F')) ? digit - 'A' + 10
                                                : -1;
  };
  std::string path;
  for (auto index = slash; index < url.size(); ++index) {
    if (url[index] != '%') {
      path.push_back(url[index]);
      continue;
    }
    auto high = (index + 2 < url.size()) ? hex(url[index + 1]) : -1;
    auto low = (index + 2 < url.size()) ? hex(url[index + 2]) : -1;
    if (high < 0 || low < 0 || ((high | low) == 0)) {
      return std::nullopt;
    }
    path.push_back(static_cast<char>((high << 4) | low));
    index += 2;
  }
  return path;
}

unsigned Escape::parameter(size_t index, unsigned fallback) const {
  if ((index >= count_) || !parameters_[index]) {
    return fallback;
  }
  return parameters_[index];
}

void Escape::saveCursor() {
  surface_.saveCursor();
  savedLineDrawing_ = lineDrawing_;
}

void Escape::restoreCursor() {
  surface_.restoreCursor();
  lineDrawing_ = savedLineDrawing_;
}

// A sequence without parameters: ESC, perhaps an intermediate byte, and `final`.
void Escape::dispatchEscape(char final) {
  if (intermediate_) {
    // The character set of G0, the only one drawn from. ASCII and every set but DEC's are the same
    // here, since text is UTF-8.
    if (intermediate_ == '(') {
      lineDrawing_ = final == '0';
    }
    return;
  }

  switch (final) {
  case '7':
    saveCursor();
    return;
  case '8':
    restoreCursor();
    return;
  case 'D':
    surface_.index();
    return;
  case 'E':
    surface_.moveToColumn(0);
    surface_.index();
    return;
  case 'M':
    surface_.reverseIndex();
    return;
  case 'c':
    lineDrawing_ = savedLineDrawing_ = false;
    surface_.reset();
    return;
  default:
    return;
  }
}

// DECSET and DECRST.
void Escape::dispatchMode(unsigned mode, bool enabled) {
  switch (mode) {
  case 1:
    surface_.setMode(Mode::kApplicationCursor, enabled);
    return;
  case 7:
    surface_.setMode(Mode::kWrap, enabled);
    return;
  case 25:
    surface_.setMode(Mode::kCursorVisible, enabled);
    return;
  case 47:
  case 1047:
    surface_.setMode(Mode::kAlternateScreen, enabled);
    return;
  case 1048:
    enabled ? saveCursor() : restoreCursor();
    return;
  case 1049:
    // The cursor is saved on the screen left and restored on it.
    if (enabled) {
      saveCursor();
    }
    surface_.setMode(Mode::kAlternateScreen, enabled);
    if (!enabled) {
      restoreCursor();
    }
    return;
  case 2004:
    surface_.setMode(Mode::kBracketedPaste, enabled);
    return;
  default:
    return;
  }
}

void Escape::dispatch(char final) {
  if (!understood_) {
    return;
  }

  // A sequence with a private marker is a DEC private mode's, each parameter a mode, or is ignored.
  if (private_) {
    if ((final == 'h') || (final == 'l')) {
      for (size_t index = 0; index < count_; ++index) {
        dispatchMode(parameters_[index], final == 'h');
      }
    }
    return;
  }

  auto count = parameter(0, 1);
  auto distance = static_cast<int>(count);
  switch (final) {
  case '@':
    surface_.insertCells(count);
    return;
  case 'A':
    surface_.moveBy(0, -distance);
    return;
  case 'B':
  case 'e':
    surface_.moveBy(0, distance);
    return;
  case 'C':
  case 'a':
    surface_.moveBy(distance, 0);
    return;
  case 'D':
    surface_.moveBy(-distance, 0);
    return;
  case 'E':
    surface_.moveBy(0, distance);
    surface_.moveToColumn(0);
    return;
  case 'F':
    surface_.moveBy(0, -distance);
    surface_.moveToColumn(0);
    return;
  case 'G':
  case '`':
    surface_.moveToColumn(count - 1);
    return;
  case 'H':
  case 'f':
    surface_.moveTo(count - 1, parameter(1, 1) - 1);
    return;
  case 'I':
    surface_.moveByTabs(distance);
    return;
  case 'J':
    surface_.eraseDisplay(eraseFor(parameter(0, 0)));
    return;
  case 'K':
    surface_.eraseLine(eraseFor(parameter(0, 0)));
    return;
  case 'L':
    surface_.insertLines(count);
    return;
  case 'M':
    surface_.deleteLines(count);
    return;
  case 'P':
    surface_.deleteCells(count);
    return;
  case 'S':
    surface_.scrollBy(distance);
    return;
  case 'T':
    // With more parameters it is xterm's mouse highlighting, which is not supported.
    if (count_ <= 1) {
      surface_.scrollBy(-distance);
    }
    return;
  case 'X':
    surface_.eraseCells(count);
    return;
  case 'Z':
    surface_.moveByTabs(-distance);
    return;
  case 'b':
    // The character before is written again, as if the program had; parameters bound how often.
    for (unsigned copy = 0; last_ && copy < count; ++copy) {
      surface_.put(last_);
    }
    return;
  case 'd':
    surface_.moveToRow(count - 1);
    return;
  case 'h':
  case 'l':
    for (size_t index = 0; index < count_; ++index) {
      if (parameters_[index] == 4) {
        surface_.setMode(Mode::kInsert, final == 'h');
      }
    }
    return;
  case 'm':
    dispatchStyle();
    return;
  case 'n':
    // Whether the terminal is well, and where its cursor is.
    if (parameter(0, 0) == 5) {
      surface_.answer("\33[0n");
    } else if (parameter(0, 0) == 6) {
      surface_.answerCursor();
    }
    return;
  case 'r':
    surface_.setMargins(count - 1, parameter(1, kMaximumParameter));
    return;
  case 's':
    saveCursor();
    return;
  case 'u':
    restoreCursor();
    return;
  default:
    // An unimplemented sequence is consumed and dropped, rather than having its bytes sprayed
    // across the line.
    return;
  }
}

void Escape::dispatchStyle() {
  // An empty SGR is reset. Unsupported attributes are ignored independently of supported ones.
  auto total = count_ ? count_ : 1;
  for (size_t index = 0; index < total; ++index) {
    auto value = (index < count_) ? parameters_[index] : 0;
    if (value == 0) {
      surface_.resetForeground();
      surface_.resetBackground();
      for (auto style :
           {Style::kBold, Style::kItalic, Style::kUnderline, Style::kReverse, Style::kStruck}) {
        surface_.setStyle(style, false);
      }
    } else if ((value == 1) || (value == 22)) {
      surface_.setStyle(Style::kBold, value == 1);
    } else if ((value == 3) || (value == 23)) {
      surface_.setStyle(Style::kItalic, value == 3);
    } else if ((value == 4) || (value == 24)) {
      surface_.setStyle(Style::kUnderline, value == 4);
    } else if ((value == 7) || (value == 27)) {
      surface_.setStyle(Style::kReverse, value == 7);
    } else if ((value == 9) || (value == 29)) {
      surface_.setStyle(Style::kStruck, value == 9);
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
}

void Escape::dispatchString() {
  if (kind_ == String::kApplication) {
    if (string_.starts_with(description::kPiece)) {
      surface_.describe(std::string_view(string_).substr(description::kPiece.size()));
    }
    return;
  }
  if (kind_ != String::kSystem) {
    return;
  }
  if (string_.starts_with("0;") || string_.starts_with("2;")) {
    surface_.setTitle(std::string_view(string_).substr(2));
  } else if (string_.starts_with("7;")) {
    if (auto path = pathOfFileUrl(std::string_view(string_).substr(2))) {
      surface_.setDirectory(*path);
    }
  } else if (string_.starts_with("8;")) {
    // `8;params;URI`, the parameters (an id joining a link's parts) being unused: cells are
    // joined by their URI.
    auto uri = std::string_view(string_).substr(2);
    if (auto semicolon = uri.find(';'); semicolon != std::string_view::npos) {
      surface_.setLink(uri.substr(semicolon + 1));
    }
  } else if (string_.starts_with("7501;")) {
    auto report = std::string_view(string_).substr(5);
    if (report == "?") {
      surface_.answer(kReportSupport);
    } else {
      surface_.report(report);
    }
  } else if (string_.starts_with("9;4;") && string_.size() > 4 && string_[4] >= '0' &&
             string_[4] <= '4' && (string_.size() == 5 || string_[5] == ';')) {
    // ConEmu's progress, a state and a percentage. The rest of OSC 9 is other programs' messages.
    surface_.progress(
        static_cast<unsigned>(string_[4] - '0'),
        reports::percentage(std::string_view(string_).substr(std::min<size_t>(6, string_.size()))));
  } else if (string_.starts_with("133;") && string_.size() > 4 &&
             (string_.size() == 5 || string_[5] == ';')) {
    // FinalTerm's marks, `133;` and a letter, and for D the exit status. Other options, which some
    // shells add after a semicolon, and other letters are ignored.
    std::optional<int> status;
    if (string_[4] == 'D') {
      int value = 0;
      size_t digits = 0;
      for (size_t index = 6;
           index < string_.size() && string_[index] >= '0' && string_[index] <= '9' && digits < 9;
           ++index, ++digits) {
        value = value * 10 + (string_[index] - '0');
      }
      if (digits) {
        status = value;
      }
    }
    switch (string_[4]) {
    case 'A':
      surface_.commandMark(CommandMark::kPrompt, std::nullopt);
      break;
    case 'B':
      surface_.commandMark(CommandMark::kInput, std::nullopt);
      break;
    case 'C':
      surface_.commandMark(CommandMark::kOutput, std::nullopt);
      break;
    case 'D':
      surface_.commandMark(CommandMark::kFinished, status);
      break;
    default:
      break;
    }
  }
}

void Escape::put(char32_t character) {
  if (lineDrawing_ && (character >= '_') && (character <= '~')) {
    character = kLineDrawing[character - '_'];
  }
  last_ = character >= ' ' ? character : 0;
  surface_.put(character);
}

void Escape::flushText() {
  // Reuse the font library's scalar validation and one replacement per malformed byte. A short
  // buffer is flushed only when another byte interrupts it, never at a write boundary.
  auto text = std::string_view(utf8_, utf8Count_);
  for (size_t offset = 0; offset < text.size();) {
    put(desktop::text::next(text, offset));
  }
  utf8Count_ = 0;
}

void Escape::text(char byte) {
  auto value = static_cast<unsigned char>(byte);
  if (utf8Count_) {
    if ((value & 0xc0) == 0x80) {
      utf8_[utf8Count_++] = byte;
      if (utf8Count_ == utf8Length_) {
        flushText();
      }
      return;
    }
    flushText();
  }

  if (value < 0x80) {
    put(value);
  } else if (value >= 0xc2 && value <= 0xf4) {
    utf8_[0] = byte;
    utf8Count_ = 1;
    utf8Length_ = value < 0xe0 ? 2 : value < 0xf0 ? 3 : 4;
  } else {
    put(desktop::text::kReplacement);
  }
}

void Escape::write(char byte) {
  switch (state_) {
  case State::kText:
    // Finish malformed text before a control changes the cursor or attributes. The control byte
    // must still reach the escape parser rather than becoming part of a replacement character.
    if (utf8Count_ && static_cast<unsigned char>(byte) < 0x80) {
      flushText();
    }
    if (byte == '\33') {
      state_ = State::kEscape;
      return;
    }
    if (isDiscarded(byte)) {
      return;
    }
    text(byte);
    return;

  case State::kEscape:
    if (byte == '[') {
      state_ = State::kParameters;
      count_ = 0;
      digits_ = false;
      understood_ = true;
      private_ = false;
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
      kind_ = byte == ']' ? String::kSystem : byte == '_' ? String::kApplication : String::kOther;
      string_.clear();
      return;
    }

    // Intermediate bytes come before the final one, as in `ESC ( B`.
    if ((byte >= 0x20) && (byte < 0x30)) {
      state_ = State::kIntermediate;
      intermediate_ = byte;
      return;
    }

    // The byte completes the sequence, known or not, even if it is a second escape.
    state_ = State::kText;
    intermediate_ = 0;
    dispatchEscape(byte);
    return;

  case State::kIntermediate:
    // Only the first intermediate byte of a sequence decides anything here.
    if ((byte >= 0x20) && (byte < 0x30)) {
      return;
    }
    state_ = State::kText;
    dispatchEscape(byte);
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
    } else if (kind_ != String::kOther) {
      // Reject titles containing control bytes, including embedded NUL. Keep consuming the string
      // so an invalid or unsupported one cannot spill into terminal cells.
      auto value = static_cast<unsigned char>(byte);
      if (value < 0x20 || value == 0x7f) {
        kind_ = String::kOther;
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

    // `?` before any parameter marks a DEC private mode.
    if ((byte == '?') && !count_ && !digits_ && !private_) {
      private_ = true;
      return;
    }

    // Another private marker or an intermediate byte. No supported sequence has one, so the
    // sequence is consumed and ignored.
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
} // namespace desktop::terminal
