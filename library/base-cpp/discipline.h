/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The terminal line discipline
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/files.h>
#include <base/pseudoterminal.h>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>

// What a terminal does with the bytes typed at it before a program reads them: canonical line
// editing, echo and the interrupt character. termios calls this the line discipline. It works on
// bytes, whoever sends them; turning keys into bytes is the terminal emulator's. See
// services/terminal.md#modes-and-reads for the behavior.
namespace desktop::terminal {

// The control characters, fixed: tcgetattr reports these and tcsetattr cannot change them.
inline constexpr char kInterrupt = 0x03; // VINTR, Ctrl-C
inline constexpr char kSuspend = 0x1a;   // VSUSP, Ctrl-Z
inline constexpr char kEndOfFile = 0x04; // VEOF, Ctrl-D
inline constexpr char kKill = 0x15;      // VKILL, Ctrl-U
inline constexpr char kErase = 0x7f;     // VERASE, what Backspace sends

// The longest canonical line, its newline included.
inline constexpr uint32_t kMaximumLine = base::kTerminalLine;

// The line being edited in canonical mode, in memory only its process can change. A pseudoterminal
// keeps it in its pages between runs of the discipline (base::TerminalLine) and copies it here for
// each one.
struct EditedLine {
  uint32_t length = 0;
  char bytes[kMaximumLine];
};

// Where the discipline puts what a reader may take, in order. A canonical reader takes at most up
// to the next line end; a raw reader ignores them.
class InputQueue {
public:
  virtual ~InputQueue() = default;

  // How many more bytes fit.
  virtual size_t room() const = 0;

  // Adds bytes, no more than room() says fit.
  virtual void add(std::string_view bytes) = 0;

  // Ends a line at the current end of the queue. Two with nothing between are an empty line, which
  // a canonical read returns as end of file. False when no more line ends fit.
  virtual bool endLine() = 0;

  // Whether another line end fits.
  virtual bool canEndLine() const = 0;

  // Drops everything queued and every line end.
  virtual void discard() = 0;

  // Removes everything queued and every line end, returning the bytes.
  virtual std::string drain() = 0;
};

// The rules, with the state they change passed in, so the same code serves a terminal whose state
// is in private memory and one whose state is in shared pages.
class Discipline {
public:
  // Applies typed bytes under `mode`, appending to `echo` what should be shown. Returns how many
  // bytes were taken: all of them, except in raw mode when the queue fills, where the rest wait.
  // With signals enabled, the interrupt and suspend characters add kSignalInterrupt or kSignalStop
  // to `signals`, for the caller to post to the terminal's session, and drop everything queued and
  // the line being edited, as POSIX has it without NOFLSH.
  //
  // In canonical mode, an escape sequence complete within these bytes, and any control character
  // with no editing meaning, is dropped: a key needing a cursor, or held with Control, has nothing
  // to do to a line the terminal edits. Carriage return ends a line as newline does. In raw mode,
  // with `translateReturn`, a carriage return is queued and echoed as a newline.
  static size_t accept(const base::TerminalSettings &mode, EditedLine &line, InputQueue &queue,
                       std::string_view bytes, std::string &echo, uint32_t &signals);

  // Changes from one mode to another, carrying what was typed and not yet read into the new one:
  // input typed while a program was starting belongs to the terminal whatever mode the program
  // then chooses. Leaving canonical mode makes the line being edited readable; entering it splits
  // what is queued into lines at each carriage return or newline and edits the rest.
  static void change(const base::TerminalSettings &from, const base::TerminalSettings &to,
                     EditedLine &line, InputQueue &queue);

  // What a program writes as the terminal is sent it with output processed: a carriage return
  // before each newline, so that a line ends at the first column.
  static std::string processed(std::string_view output);

private:
  static bool insert(EditedLine &line, const InputQueue &queue, std::string_view bytes);
  static bool commit(EditedLine &line, InputQueue &queue, bool newline);
};

// A queue in private memory, for checking the rules without a pseudoterminal.
class MemoryQueue : public InputQueue {
public:
  // The most bytes it holds: a pipe's worth.
  static constexpr size_t kCapacity = 64 * 1024;

  size_t room() const override { return kCapacity - bytes_.size(); }
  void add(std::string_view bytes) override { bytes_ += bytes; }
  bool endLine() override;
  bool canEndLine() const override { return ends_.size() < kCapacity; }
  void discard() override;
  std::string drain() override;

  // Whether a read would return something: a line, which may be empty, in canonical mode, and any
  // byte in raw mode.
  bool readable(bool canonical) const { return canonical ? !ends_.empty() : !bytes_.empty(); }

  // Takes up to `count` bytes: no further than the next line end in canonical mode, consuming that
  // end if it reaches it.
  std::string read(size_t count, bool canonical);

private:
  std::string bytes_;

  // Where each line ends, as a count of bytes from the front of `bytes_`.
  std::deque<size_t> ends_;
};
} // namespace desktop::terminal
