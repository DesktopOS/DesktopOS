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
#include <description/terminal.h>
#include <optional>
#include <string>
#include <string_view>

namespace desktop::terminal {

// How much of a line or a display an erase covers, counted from the cursor.
enum class Erase { kToEnd, kToStart, kAll };

// Where a shell's command has got to, as OSC 133 tells a terminal: a prompt began, the prompt ended
// and what is typed next is the command, the command's output began, and the command finished.
enum class CommandMark { kPrompt, kInput, kOutput, kFinished };

// How text is drawn, besides its colors and the line under it. Reverse exchanges the two colors
// when the text is drawn.
enum class Style { kBold, kDim, kItalic, kReverse, kStruck };

// The line under text.
enum class Underline : uint8_t { kNone, kSingle, kDouble, kCurly, kDotted, kDashed };

// What marks the cursor's cell: all of it, a line under it or a bar at its left.
enum class CursorShape : uint8_t { kBlock, kUnderline, kBar };

// What a program turns on and off for as long as it draws. See services/terminal.md#modes.
enum class Mode {
  // Characters written move what follows them along instead of replacing it.
  kInsert,
  // The arrows, Home and End send the sequences xterm's application mode does; see Keys.
  kApplicationCursor,
  // A character past the last column starts the next line, rather than replacing the last.
  kWrap,
  kCursorVisible,
  // Pasted text is marked so the program can tell it from typing. The screen keeps this for the
  // Terminal's paste; see services/terminal.md#copy-and-paste.
  kBracketedPaste,
  // The program draws on a screen of its own, without scrollback, and the one before comes back as
  // it was when this is reset.
  kAlternateScreen,
  // The program is told when the window gains and loses the keyboard.
  kFocusEvents,
  // What is written is not shown until this is reset, or has been set too long, so that a screen
  // drawn in several writes is seen whole.
  kSynchronized,
  // The program is told when the scheme changes, as answerScheme does.
  kSchemeEvents,
  // The program is told of the pointer's buttons and wheel; and too of motion with a button held;
  // and of all motion. Each is a mode of its own, and the most any set one asks for is told.
  kMousePresses,
  kMouseDrags,
  kMouseMotion,
  // The program is told of the pointer in the form that has no largest column.
  kMouseDecimal,
};

// What kitty's keyboard protocol has a program ask for, as the bits it writes. See
// services/terminal.md#the-keyboard-protocol.
enum KeyboardFlag : unsigned {
  // Keys whose bytes another key or a sequence has too are told apart.
  kDisambiguate = 1,
  // Repeats and releases are told from presses.
  kKeyEvents = 2,
  // The character a key types with Shift goes with the one it types without.
  kAlternateKeys = 4,
  // Every key is sent as a sequence, those that type text and modifiers among them.
  kEveryKey = 8,
  // The text a key types goes with it.
  kKeyText = 16,
  kKeyboardFlags = 31,
};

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
// Those full-screen programs use of xterm's, which TERM names. Colors include the RGB form
// COLORTERM advertises. See services/terminal.md#screen-operations.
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
  virtual void moveToRow(unsigned row) = 0;

  // Answers, as `answer` does, where the cursor is: `ESC [ row ; column R`, counting from one.
  virtual void answerCursor() = 0;

  // To the tab stop `stops` on, or back when negative, without drawing.
  virtual void moveByTabs(int stops) = 0;

  // Keeps the cursor's place and how text is drawn, and returns to them; to the top left and the
  // defaults when none were kept. Each screen of kAlternateScreen keeps its own.
  virtual void saveCursor() = 0;
  virtual void restoreCursor() = 0;

  virtual void eraseLine(Erase what) = 0;
  virtual void eraseDisplay(Erase what) = 0;

  // Blanks cells from the cursor on, or moves the rest of its line along to insert or delete them.
  virtual void eraseCells(unsigned count) = 0;
  virtual void insertCells(unsigned count) = 0;
  virtual void deleteCells(unsigned count) = 0;

  // Limits scrolling to rows [first, last), counting from zero, and moves the cursor to the top
  // left. `last` may be past the screen's end; fewer than two rows change nothing.
  virtual void setMargins(unsigned first, unsigned last) = 0;

  // Moves the cursor a row down or up in its column, scrolling the rows between the margins when it
  // is at that margin.
  virtual void index() = 0;
  virtual void reverseIndex() = 0;

  // Scrolls the rows between the margins up, or down when negative, leaving the cursor.
  virtual void scrollBy(int rows) = 0;

  // Inserts or deletes rows at the cursor's, moving those below it as far as the bottom margin.
  // Nothing with the cursor outside the margins.
  virtual void insertLines(unsigned count) = 0;
  virtual void deleteLines(unsigned count) = 0;

  virtual void setForeground(Color color) = 0;
  virtual void setBackground(Color color) = 0;
  virtual void resetForeground() = 0;
  virtual void resetBackground() = 0;
  virtual void setStyle(Style style, bool enabled) = 0;

  // The line under text, and its color, which is the text's own once reset.
  virtual void setUnderline(Underline underline) = 0;
  virtual void setUnderlineColor(Color color) = 0;
  virtual void resetUnderlineColor() = 0;

  virtual void setCursorShape(CursorShape shape) = 0;

  // The KeyboardFlags in force, which are the last pushed that has not been popped, or none; each
  // screen of kAlternateScreen has its own. Setting them replaces the last pushed.
  virtual unsigned keyboard() const = 0;
  virtual void setKeyboard(unsigned flags) = 0;
  virtual void pushKeyboard(unsigned flags) = 0;
  virtual void popKeyboard(unsigned count) = 0;

  virtual void setMode(Mode mode, bool enabled) = 0;
  virtual bool mode(Mode mode) const = 0;

  // The pixels text is drawn in, or on, where no color was set, for a program that asks for them;
  // and to answer, as `answer` does, whether they are dark or light: `ESC [ ? 997 ; 1 n` for text
  // on a dark background and 2 for text on a light one.
  virtual Color defaultForeground() const = 0;
  virtual Color defaultBackground() const = 0;
  virtual void answerScheme() = 0;

  // Returns to a blank screen with every mode, margin and color as it began.
  virtual void reset() = 0;

  // A completed OSC 0 or 2 names the window. Empty clears it; the bytes are UTF-8 as received.
  virtual void setTitle(std::string_view title) = 0;

  // A completed OSC 7 names the program's working directory, as a shell tells it after each
  // command: `file://host/path`, decoded here to an absolute path. Plumbing takes relative paths
  // from it. See services/terminal.md#opening-files.
  virtual void setDirectory(std::string_view path) = 0;

  // A completed OSC 133 marks the cursor's place in a shell's command, as a shell tells it around
  // each prompt and command. `status` is what kFinished reports the command exited with, when it
  // says. See services/terminal.md#shell-integration.
  virtual void commandMark(CommandMark mark, std::optional<int> status,
                           std::optional<uint64_t> milliseconds) = 0;

  // A completed OSC 8 makes the text written after it a link to `uri` until one with an empty URI
  // ends it. See services/terminal.md#links.
  virtual void setLink(std::string_view uri) = 0;

  // A completed OSC 7501 is a program's report of what it is doing, given as what follows the
  // number, and a completed OSC 9;4 its progress: a state from 0 to 4 and a percentage where there
  // is one. See services/terminal.md#status.
  virtual void report(std::string_view report) = 0;
  virtual void progress(unsigned state, std::optional<unsigned> percent) = 0;

  // A completed `ESC _ describe;... ST` is a piece of a table a command describes, given as what
  // follows the semicolon. See services/terminal.md#tables.
  virtual void describe(std::string_view piece) = 0;

  // A completed OSC 52 has text for the clipboard, any bytes and never none. See
  // services/terminal.md#copy-and-paste.
  virtual void setClipboard(std::string_view text) = 0;

  // The answer to a question a program asked of the terminal, which reads it as input.
  virtual void answer(std::string_view bytes) = 0;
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
  // Text, the byte after an escape, the rest of an escape sequence with intermediate bytes, such as
  // one choosing a character set, control sequence parameters, and the payload of a control
  // string (OSC, DCS, APC, PM or SOS) with the escape that may begin its terminator. An
  // unrecognized sequence is consumed through its final byte and dropped, since half a sequence on
  // screen is worse than none. Only OSC 0, 2, 7, 8, 9;4, 10, 11, 52, 133 and 7501, and an APC that
  // begins as a table's piece does, are dispatched; other control strings are dropped.
  enum class State { kText, kEscape, kIntermediate, kParameters, kString, kStringEscape };

  // Three RGB colors, text, background and underline, and ordinary attributes around them.
  static constexpr size_t kMaximumParameters = 32;

  // The longest control string acted on. A longer one, such as an image or copied text, is consumed
  // through its terminator and dropped, so none of it is drawn. Shell integration strings (a host
  // name and a directory) fit with room to spare, and a table's pieces are cut to fit.
  static constexpr size_t kMaximumString = 4096;
  static_assert(kMaximumString >= description::kMaximumPiece);

  // The longest that has text for the clipboard: 6 MB of it, in base64.
  static constexpr size_t kMaximumCopied = 8 * 1000 * 1000;

  // The parameter at `index`, or `fallback` for one absent, empty or zero.
  unsigned parameter(size_t index, unsigned fallback) const;
  void beginParameter();
  void text(char byte);
  void flushText();
  void put(char32_t character);
  void dispatchEscape(char final);
  void dispatch(char final);
  void dispatchMarked(char final);
  void dispatchMode(unsigned number, bool enabled);
  void answerMode(unsigned number);
  void dispatchStyle();
  void dispatchStyle(unsigned value);
  // The color parameters [first, first + count) give after a 38, 48 or 58, separated by colons or
  // not, and how many of them it took, zero for no color.
  std::optional<Color> colorIn(size_t first, size_t count, bool colons, size_t &taken) const;
  void setColor(unsigned which, Color color);
  // `terminator` is how the string ended, which an answer to it ends the same way.
  void dispatchString(std::string_view terminator);
  void saveCursor();
  void restoreCursor();

  Surface &surface_;
  State state_ = State::kText;
  // A control sequence's parameters, and whether each follows a colon, which makes it part of the
  // one before.
  unsigned parameters_[kMaximumParameters] = {};
  bool joined_[kMaximumParameters] = {};
  size_t count_ = 0;
  bool digits_ = false;
  bool colon_ = false;
  bool understood_ = true;
  // The private marker a control sequence began with, `<`, `=`, `>` or `?`, or zero.
  char marker_ = 0;
  // An escape or control sequence's first intermediate byte, or zero.
  char intermediate_ = 0;
  // Whether `_` to `~` are DEC's line drawing characters, and whether they were when the cursor was
  // last saved, since a saved cursor keeps its character set.
  bool lineDrawing_ = false;
  bool savedLineDrawing_ = false;
  // The character last drawn, which `ESC [ n b` repeats; zero once a control character follows it.
  char32_t last_ = 0;
  // The control string being read: which kind when it is one that may be dispatched, and its bytes.
  enum class String { kOther, kSystem, kApplication };
  String kind_ = String::kOther;
  std::string string_;

  // A UTF-8 character may span writes. Only text bytes enter this buffer; an ASCII byte interrupts
  // an incomplete character before it is handled as text, a control or an escape introducer.
  char utf8_[4] = {};
  size_t utf8Count_ = 0;
  size_t utf8Length_ = 0;
};
} // namespace desktop::terminal
