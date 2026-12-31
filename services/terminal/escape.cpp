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
#include <algorithm>
#include <charconv>
#include <cstdio>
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

// The mode a DEC private mode's number stands for, if a screen has it. Those of the alternate
// screen also keep the cursor, or do not.
std::optional<Mode> modeFor(unsigned number) {
  switch (number) {
  case 1:
    return Mode::kApplicationCursor;
  case 7:
    return Mode::kWrap;
  case 25:
    return Mode::kCursorVisible;
  case 47:
  case 1047:
  case 1049:
    return Mode::kAlternateScreen;
  case 1000:
    return Mode::kMousePresses;
  case 1002:
    return Mode::kMouseDrags;
  case 1003:
    return Mode::kMouseMotion;
  case 1004:
    return Mode::kFocusEvents;
  case 1006:
    return Mode::kMouseDecimal;
  case 2004:
    return Mode::kBracketedPaste;
  case 2026:
    return Mode::kSynchronized;
  case 2031:
    return Mode::kSchemeEvents;
  default:
    return std::nullopt;
  }
}

// A color as X names one, each component as sixteen bits: `rgb:RRRR/GGGG/BBBB`.
std::string nameOf(Color color) {
  char name[24];
  snprintf(name, sizeof(name), "rgb:%02x%02x/%02x%02x/%02x%02x", color.red, color.red, color.green,
           color.green, color.blue, color.blue);
  return name;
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

void Escape::beginParameter() {
  if (count_ == kMaximumParameters) {
    understood_ = false;
    return;
  }
  parameters_[count_] = 0;
  joined_[count_++] = colon_;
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
void Escape::dispatchMode(unsigned number, bool enabled) {
  // Alone or with the alternate screen, the cursor is kept, and returned to on the screen it was
  // kept on.
  auto cursor = number == 1048 || number == 1049;
  if (cursor && enabled) {
    saveCursor();
  }
  if (auto mode = modeFor(number)) {
    surface_.setMode(*mode, enabled);
  }
  if (cursor && !enabled) {
    restoreCursor();
  }
}

// DECRQM: whether a mode is set (1) or reset (2), or not one there is (0).
void Escape::answerMode(unsigned number) {
  auto mode = modeFor(number);
  auto state = !mode ? "0" : surface_.mode(*mode) ? "1" : "2";
  surface_.answer("\33[?" + std::to_string(number) + ";" + state + "$y");
}

// A sequence with a private marker, an intermediate byte or both, which are part of what it is.
void Escape::dispatchMarked(char final) {
  if (marker_ == '?' && !intermediate_) {
    if (final == 'h' || final == 'l') {
      for (size_t index = 0; index < count_; ++index) {
        dispatchMode(parameters_[index], final == 'h');
      }
    } else if (final == 'n' && parameter(0, 0) == 996) {
      surface_.answerScheme();
    } else if (final == 'u') {
      surface_.answer("\33[?" + std::to_string(surface_.keyboard()) + "u");
    }
  } else if (marker_ == '?' && intermediate_ == '$') {
    if (final == 'p') {
      answerMode(parameter(0, 0));
    }
  } else if (final == 'u' && !intermediate_) {
    // kitty's keyboard protocol: to begin with some flags, go back to those before, or change them.
    auto flags = parameter(0, 0) & kKeyboardFlags;
    if (marker_ == '>') {
      surface_.pushKeyboard(flags);
    } else if (marker_ == '<') {
      surface_.popKeyboard(parameter(0, 1));
    } else if (auto how = parameter(1, 1); marker_ == '=' && how <= 3) {
      auto now = surface_.keyboard();
      surface_.setKeyboard(how == 1 ? flags : how == 2 ? now | flags : now & ~flags);
    }
  } else if (!marker_ && intermediate_ == ' ' && final == 'q') {
    // DECSCUSR, in pairs whose first blinks, which nothing here does. Zero is the default.
    auto shape = parameter(0, 1);
    if (shape <= 6) {
      surface_.setCursorShape(shape <= 2   ? CursorShape::kBlock
                              : shape <= 4 ? CursorShape::kUnderline
                                           : CursorShape::kBar);
    }
  }
}

void Escape::dispatch(char final) {
  if (!understood_) {
    return;
  }
  if (marker_ || intermediate_) {
    dispatchMarked(final);
    return;
  }
  // Only a style's parameters have parts.
  if (final != 'm' && std::find(joined_, joined_ + count_, true) != joined_ + count_) {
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
  case 'c':
    // DA1, what kind of terminal this is: a VT220, with color (22) and a clipboard programs can
    // write (52).
    if (!parameter(0, 0)) {
      surface_.answer("\33[?62;22;52c");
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
  if (!count_) {
    dispatchStyle(0);
  }
  for (size_t index = 0; index < count_;) {
    // A parameter and the parts of it that follow colons.
    auto value = parameters_[index];
    auto next = index + 1;
    while (next < count_ && joined_[next]) {
      ++next;
    }
    auto parts = next - index - 1;
    if (value == 38 || value == 48 || value == 58) {
      // Without colons, a color's parts are the parameters after it.
      auto plain = next;
      while (!parts && plain < count_ && !joined_[plain]) {
        ++plain;
      }
      size_t taken = 0;
      if (auto color = colorIn(index + 1, parts ? parts : plain - next, parts != 0, taken)) {
        setColor(value, *color);
      }
      next += parts ? 0 : taken;
    } else if (value == 4 && parts) {
      auto line = parameters_[index + 1];
      if (line <= static_cast<unsigned>(Underline::kDashed)) {
        surface_.setUnderline(static_cast<Underline>(line));
      }
    } else if (!parts) {
      dispatchStyle(value);
    }
    index = next;
  }
}

std::optional<Color> Escape::colorIn(size_t first, size_t count, bool colons, size_t &taken) const {
  const auto *part = parameters_ + first;
  if (count >= 2 && part[0] == 5) {
    taken = 2;
    return part[1] <= 255 ? std::optional(indexedColor(part[1])) : std::nullopt;
  }
  if (count < 4 || part[0] != 2) {
    return std::nullopt;
  }
  taken = 4;
  // Written as the standard has it, with colons, the color space comes before the components.
  part += colons && count >= 5 ? 2 : 1;
  if (part[0] > 255 || part[1] > 255 || part[2] > 255) {
    return std::nullopt;
  }
  return Color{static_cast<uint8_t>(part[0]), static_cast<uint8_t>(part[1]),
               static_cast<uint8_t>(part[2])};
}

void Escape::setColor(unsigned which, Color color) {
  if (which == 38) {
    surface_.setForeground(color);
  } else if (which == 48) {
    surface_.setBackground(color);
  } else {
    surface_.setUnderlineColor(color);
  }
}

void Escape::dispatchStyle(unsigned value) {
  switch (value) {
  case 0:
    surface_.resetForeground();
    surface_.resetBackground();
    surface_.resetUnderlineColor();
    surface_.setUnderline(Underline::kNone);
    for (auto style :
         {Style::kBold, Style::kDim, Style::kItalic, Style::kReverse, Style::kStruck}) {
      surface_.setStyle(style, false);
    }
    return;
  case 1:
    surface_.setStyle(Style::kBold, true);
    return;
  case 2:
    surface_.setStyle(Style::kDim, true);
    return;
  case 22:
    surface_.setStyle(Style::kBold, false);
    surface_.setStyle(Style::kDim, false);
    return;
  case 3:
  case 23:
    surface_.setStyle(Style::kItalic, value == 3);
    return;
  case 4:
    surface_.setUnderline(Underline::kSingle);
    return;
  case 21:
    surface_.setUnderline(Underline::kDouble);
    return;
  case 24:
    surface_.setUnderline(Underline::kNone);
    return;
  case 7:
  case 27:
    surface_.setStyle(Style::kReverse, value == 7);
    return;
  case 9:
  case 29:
    surface_.setStyle(Style::kStruck, value == 9);
    return;
  case 39:
    surface_.resetForeground();
    return;
  case 49:
    surface_.resetBackground();
    return;
  case 59:
    surface_.resetUnderlineColor();
    return;
  default:
    break;
  }
  if (value >= 30 && value <= 37) {
    surface_.setForeground(indexedColor(value - 30));
  } else if (value >= 40 && value <= 47) {
    surface_.setBackground(indexedColor(value - 40));
  } else if (value >= 90 && value <= 97) {
    surface_.setForeground(indexedColor(value - 90 + 8));
  } else if (value >= 100 && value <= 107) {
    surface_.setBackground(indexedColor(value - 100 + 8));
  }
}

void Escape::dispatchString(std::string_view terminator) {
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
  } else if (string_ == "10;?" || string_ == "11;?") {
    // What the default colors are, which a program goes by to choose ones that can be read.
    auto color = string_ == "10;?" ? surface_.defaultForeground() : surface_.defaultBackground();
    surface_.answer("\33]" + string_.substr(0, 3) + nameOf(color) + std::string(terminator));
  } else if (string_.starts_with("52;")) {
    // `52;selections;base64`, which is for the clipboard when it names that, the selection, for
    // which this system has nothing else, or neither. A question about what is there is not
    // answered.
    auto rest = std::string_view(string_).substr(3);
    auto semicolon = rest.find(';');
    if (semicolon == std::string_view::npos) {
      return;
    }
    auto selections = rest.substr(0, semicolon);
    if (!selections.empty() && selections.find_first_of("cs") == std::string_view::npos) {
      return;
    }
    if (auto text = reports::fromBase64(rest.substr(semicolon + 1)); text && !text->empty()) {
      surface_.setClipboard(*text);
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
      surface_.commandMark(CommandMark::kPrompt, std::nullopt, std::nullopt);
      break;
    case 'B':
      surface_.commandMark(CommandMark::kInput, std::nullopt, std::nullopt);
      break;
    case 'C':
      surface_.commandMark(CommandMark::kOutput, std::nullopt, std::nullopt);
      break;
    case 'D': {
      // How long it took, which only what the Terminal keeps of its text says.
      std::optional<uint64_t> milliseconds;
      constexpr std::string_view kTook = ";duration=";
      if (auto at = string_.find(kTook); at != std::string::npos) {
        uint64_t value = 0;
        auto from = string_.data() + at + kTook.size(), to = string_.data() + string_.size();
        if (std::from_chars(from, to, value).ec == std::errc()) {
          milliseconds = value;
        }
      }
      surface_.commandMark(CommandMark::kFinished, status, milliseconds);
      break;
    }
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
      digits_ = colon_ = false;
      understood_ = true;
      marker_ = intermediate_ = 0;
      return;
    }

    // OSC, DCS, APC, PM and SOS all carry a string through a terminator rather than ending at a
    // final byte.
    if ((byte == ']') || (byte == 'P') || (byte == '_') || (byte == '^') || (byte == 'X')) {
      state_ = State::kString;
      kind_ = byte == ']' ? String::kSystem : byte == '_' ? String::kApplication : String::kOther;
      string_.clear();
      if (string_.capacity() > 2 * kMaximumString) {
        string_.shrink_to_fit();
      }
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
      dispatchString("\7");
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
    if (kind_ != String::kOther) {
      // Reject a string that is too long or holds a control byte, an embedded NUL among them. Keep
      // consuming it, as an unsupported one is, so it cannot spill into terminal cells.
      auto value = static_cast<unsigned char>(byte);
      auto full = string_.size() >= kMaximumString &&
                  (string_.size() == kMaximumCopied || kind_ != String::kSystem ||
                   !string_.starts_with("52;"));
      if (value < 0x20 || value == 0x7f || full) {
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
      dispatchString("\33\\");
      state_ = State::kText;
      return;
    }
    state_ = State::kEscape;
    string_.clear();
    write(byte);
    return;

  case State::kParameters:
    // Parameters come before any intermediate byte.
    if ((byte >= '0') && (byte <= '9') && !intermediate_) {
      if (!digits_) {
        digits_ = true;
        beginParameter();
      }
      auto &value = parameters_[count_ - 1];
      value = std::min(value * 10 + static_cast<unsigned>(byte - '0'), kMaximumParameter);
      return;
    }

    if ((byte == ';' || byte == ':') && !intermediate_) {
      if (!digits_) {
        beginParameter();
      }
      digits_ = false;
      colon_ = byte == ':';
      return;
    }

    if ((byte >= '<') && (byte <= '?') && !count_ && !marker_ && !intermediate_) {
      marker_ = byte;
      return;
    }

    if ((byte >= 0x20) && (byte < 0x30) && !intermediate_) {
      intermediate_ = byte;
      return;
    }

    // Out of its place, or a second intermediate byte: the sequence is consumed and ignored.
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
