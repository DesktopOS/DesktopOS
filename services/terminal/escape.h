/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal escape sequences
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace desktop::terminal {

// How much of a line or a display an erase covers, counted from the cursor.
enum class Erase { kToEnd, kToStart, kAll };

// Where a shell's command has got to, as OSC 133 tells a terminal: a prompt began, the prompt ended
// and what is typed next is the command, the command's output began, and the command finished.
enum class CommandMark { kPrompt, kInput, kOutput, kFinished };

// The absolute path a `file://host/path` URL names, decoding `%XX`, and in `host` the host if
// asked. Nothing for another scheme, or a URL that does not decode to an absolute path without
// NULs.
std::optional<std::string> pathOfFileUrl(std::string_view url, std::string *host = nullptr);

// A terminal color as a sequence names it: one of the sixteen ANSI palette entries, which a
// screen's color scheme gives pixels, or the pixels themselves. The indexed colors past the palette
// -- the xterm color cube and gray ramp -- are fixed, and the parser resolves them, so they mean
// the same in every scheme. The default colors are not a Color at all, but Surface's reset calls.
struct Color {
  static constexpr uint8_t kDirect = 0xff;

  uint8_t red = 0;
  uint8_t green = 0;
  uint8_t blue = 0;
  // The palette entry, 0-15, or kDirect for the components above.
  uint8_t entry = kDirect;

  static constexpr Color palette(unsigned index) { return {0, 0, 0, static_cast<uint8_t>(index)}; }
  constexpr bool direct() const { return entry == kDirect; }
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

  // A completed OSC 7 names the program's working directory, as a shell tells it after each
  // command: `file://host/path`, decoded here to an absolute path. Plumbing takes relative paths
  // from it. See services/terminal.md#opening-files.
  virtual void setDirectory(std::string_view path) = 0;

  // A completed OSC 133 marks the cursor's place in a shell's command, as a shell tells it around
  // each prompt and command. `status` is what kFinished reports the command exited with, when it
  // says. See services/terminal.md#shell-integration.
  virtual void commandMark(CommandMark mark, std::optional<int> status) = 0;

  // A completed OSC 8 makes the text written after it a link to `uri` until one with an empty URI
  // ends it. See services/terminal.md#links.
  virtual void setLink(std::string_view uri) = 0;

  // DEC private mode 2004, which asks for pasted text to be marked so the program can tell it from
  // typing. The screen keeps it for the terminal's paste; see services/terminal.md#copy-and-paste.
  virtual void setBracketedPaste(bool enabled) = 0;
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
  // screen is worse than none. Only OSC 0, 2, 7, 8 and 133 are dispatched; other control strings
  // are dropped.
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
  // The sequence began with `?`, a DEC private mode: only set and reset are dispatched.
  bool private_ = false;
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
