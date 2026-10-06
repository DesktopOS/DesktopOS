/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Terminal escape sequences
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace desktop::terminal {

// How much of a line or a display an erase covers, counted from the cursor.
enum class Erase { kToEnd, kToStart, kAll };

// A terminal color after an ANSI palette entry is resolved to pixels. Resolving the palette in the
// parser makes an indexed color mean the same on every kind of screen.
struct Color {
  uint8_t red;
  uint8_t green;
  uint8_t blue;

  constexpr bool operator==(const Color &) const = default;
};

// Operations a sequence can request of a screen.
//
// The cursor and erase operations are those our termcap advertises. Colors also accept the standard
// ANSI forms programs emit directly, including the RGB form COLORTERM advertises.
class Surface {
public:
  virtual ~Surface() = default;

  // One Unicode codepoint: a glyph or one of the traditional control characters (newline, carriage
  // return, tab and backspace). Backspace moves without erasing. No other ASCII control byte
  // arrives; the parser consumes them, so the screen never has to draw a bell.
  virtual void put(char32_t character) = 0;

  // Relative and absolute cursor motion, clamped at the edges by the implementation. Rows and
  // columns count from zero here; the sequences count from one and are converted by the parser.
  virtual void moveBy(int columns, int rows) = 0;
  virtual void moveTo(unsigned row, unsigned column) = 0;
  virtual void moveToColumn(unsigned column) = 0;

  virtual void eraseLine(Erase what) = 0;
  virtual void eraseDisplay(Erase what) = 0;

  virtual void setForeground(Color color) = 0;
  virtual void setBackground(Color color) = 0;
  virtual void resetForeground() = 0;
  virtual void resetBackground() = 0;
  virtual void setBold(bool bold) = 0;

  // A completed OSC 0 or 2 names the window. Empty clears it; the bytes are UTF-8 as received.
  virtual void setTitle(std::string_view title) = 0;
};

// The parser between a byte stream and a screen.
//
// A separate class with no framebuffer, like Input, so what each sequence means can be tested
// without a display. A sequence split across writes is still one sequence, so the parser holds the
// state.
class Escape {
public:
  explicit Escape(Surface &surface) : surface_(surface) {}

  void write(const char *bytes, size_t count);
  void write(char byte);

private:
  // Text, the byte after an escape, control sequence parameters, and the payload of a control
  // string (OSC, DCS, APC, PM or SOS) with the escape that may begin its terminator. An
  // unrecognized sequence is consumed through its final byte and dropped, since half a sequence on
  // screen is worse than none. Only OSC 0 and 2 are dispatched; other control strings are dropped.
  enum class State { kText, kEscape, kParameters, kString, kStringEscape };

  // Both halves of an RGB foreground/background pair, plus ordinary attributes around them.
  static constexpr size_t kMaximumParameters = 16;

  // Past this many payload bytes a control string is abandoned and the rest drawn as text, so a
  // lost terminator costs a garbled line rather than all later output. Shell integration strings
  // (a host name and a directory) fit with room to spare.
  static constexpr size_t kMaximumString = 4096;

  unsigned parameter(size_t index, unsigned fallback) const;
  void text(char byte);
  void flushText();
  void dispatch(char final);
  void dispatchString();

  Surface &surface_;
  State state_ = State::kText;
  unsigned parameters_[kMaximumParameters] = {};
  size_t count_ = 0;
  bool digits_ = false;
  bool understood_ = true;
  size_t length_ = 0;
  bool osc_ = false;
  std::string string_;

  // A UTF-8 character may span writes. Only text bytes enter this buffer; an ASCII byte interrupts
  // an incomplete character before it is handled as text, a control or an escape introducer.
  char utf8_[4] = {};
  size_t utf8Count_ = 0;
  size_t utf8Length_ = 0;
};
} // namespace desktop::terminal
