/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console escape sequences
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

namespace desktop::console {

// How much of a line or a display an erase covers, counted from the cursor.
enum class Erase { kToEnd, kToStart, kAll };

// A terminal color after an ANSI palette entry has become pixels. Keeping the palette conversion
// in the escape parser makes an indexed color mean the same thing on every kind of screen.
struct Color {
  uint8_t red;
  uint8_t green;
  uint8_t blue;

  constexpr bool operator==(const Color &) const = default;
};

// What a sequence asks of a screen.
//
// The cursor and erase operations are what our termcap advertises. Colors also accept the standard
// ANSI forms programs emit directly, including the RGB form COLORTERM says this terminal supports.
class Surface {
public:
  virtual ~Surface() = default;

  // One character, which is a glyph or one of the control characters a screen has always known:
  // newline, carriage return, tab and backspace. Backspace moves and does not erase. No other
  // control character arrives -- the parser consumes those, so nothing has to decide what a bell
  // looks like.
  virtual void put(char character) = 0;

  // Relative and absolute cursor motion, clamped at the edges by whoever implements this. Rows and
  // columns count from zero here; the sequences count from one and this is where that stops.
  virtual void moveBy(int columns, int rows) = 0;
  virtual void moveTo(unsigned row, unsigned column) = 0;
  virtual void moveToColumn(unsigned column) = 0;

  virtual void eraseLine(Erase what) = 0;
  virtual void eraseDisplay(Erase what) = 0;

  virtual void setForeground(Color color) = 0;
  virtual void setBackground(Color color) = 0;
  virtual void resetForeground() = 0;
  virtual void resetBackground() = 0;
};

// The parser between a stream of bytes and a screen.
//
// It is a class of its own, with no framebuffer in it, for the reason Input is: what a sequence
// means is a rule, and a rule should be checkable without a display. A sequence split across two
// writes is the same sequence, so the state is here rather than in a caller.
class Escape {
public:
  explicit Escape(Surface &surface) : surface_(surface) {}

  void write(const char *bytes, size_t count);
  void write(char byte);

private:
  // Text, the byte after an escape, and the parameters of a control sequence. An unrecognised
  // sequence is consumed to its final byte and dropped rather than drawn, because half of a
  // sequence on the screen is worse than none of it.
  enum class State { kText, kEscape, kParameters };

  // Both halves of an RGB foreground/background pair, plus ordinary attributes around them.
  static constexpr size_t kMaximumParameters = 16;

  unsigned parameter(size_t index, unsigned fallback) const;
  void dispatch(char final);

  Surface &surface_;
  State state_ = State::kText;
  unsigned parameters_[kMaximumParameters] = {};
  size_t count_ = 0;
  bool digits_ = false;
  bool understood_ = true;
};
} // namespace desktop::console
