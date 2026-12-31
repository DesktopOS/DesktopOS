/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pseudoterminals
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/event.h>
#include <base/files.h>
#include <base/pipe.h>
#include <desktop/export.h>
#include <memory>
#include <stddef.h>
#include <stdint.h>

// A pseudoterminal: a master end, held by a terminal emulator such as the Terminal, and a slave
// end, which programs are given as their terminal. Like a pipe it is a pageset and an event pair
// (see <base/pipe.h>), with no service behind it: two rings, the line discipline's state and the
// window size, all in the pages. Every holder of the slave end holds one end of the pair and every
// holder of the master end the other. See services/terminal.md#pseudoterminals.
//
// - What the master writes goes through the line discipline (library/base-cpp/discipline.h), which
//   runs in the master's process: canonical editing, echo, and the interrupt character. What it
//   lets a reader have goes into the input ring, and its echo into the output ring.
// - What the slave's holders write goes into the output ring, which the master reads, each newline
//   after a carriage return unless the mode says otherwise.
// - Either end may set the mode; the master sets the window size and says whether it draws tables.
// - The master's process posts the interrupt character, its window changes and its going away to
//   the terminal's session, a process it was given, as attention events (kernel/attention.md).
//
// As with a pipe, every holder can write every byte of the pages, so the rings' places and sizes
// are the constants below, and the discipline edits a copy of the line in private memory, bounded
// as it is copied. A holder that scribbles on the pages can garble the terminal or leave a lock
// held, but cannot make another holder copy outside them.
namespace desktop::base {

// On the master's end: a reader of the slave end has begun waiting for input, which a terminal
// emulator takes as its cue to show what has been drawn. Set by the reader; the master clears it.
// A hint, kept true only as far as a waiter count lets it be: one reader stopping as another
// starts can leave it set with nobody waiting, which the master finds when it looks.
inline constexpr uint32_t kTerminalReading = userSignal(10);

// The longest canonical line, its newline included, and how many complete lines may wait unread.
inline constexpr uint32_t kTerminalLine = 4096;
inline constexpr uint32_t kTerminalLineEnds = 1024;

// The line being edited in canonical mode, between runs of the discipline. Each run copies it out
// and back (terminal::EditedLine), so a length here past kTerminalLine is only a garbled line.
struct TerminalLine {
  std::atomic<uint32_t> length{0};
  char bytes[kTerminalLine];
};

// The mode as one word, so a reader can look at it without a lock: the TerminalSettings flags in
// the low bits and the minimum read size above them.
inline constexpr uint32_t encodeTerminalMode(const TerminalSettings &mode) {
  return (mode.canonical ? 1u : 0u) | (mode.echo ? 2u : 0u) | (mode.signals ? 4u : 0u) |
         (mode.translateReturn ? 8u : 0u) | (mode.processOutput ? 16u : 0u) |
         (mode.translateNewline ? 32u : 0u) | (uint32_t{mode.minimum} << 8);
}

inline constexpr TerminalSettings decodeTerminalMode(uint32_t word) {
  TerminalSettings mode;
  mode.canonical = (word & 1u) != 0;
  mode.echo = (word & 2u) != 0;
  mode.signals = (word & 4u) != 0;
  mode.translateReturn = (word & 8u) != 0;
  mode.processOutput = (word & 16u) != 0;
  mode.translateNewline = (word & 32u) != 0;
  mode.minimum = static_cast<uint8_t>(word >> 8);
  return mode;
}

struct PseudoterminalHeader {
  SharedStreamKind kind = SharedStreamKind::kTerminal;

  // The object IDs (ObjectInfo::id) of the two event ends, which is how a holder given an end
  // learns which one it holds.
  uint64_t masterEvent = 0;
  uint64_t slaveEvent = 0;

  // Typed input, from the master's line discipline to the slave's readers. Only the discipline
  // writes it, under `disciplineLock`, so the ring's own writer lock is unused. Its bytes start at
  // kPseudoterminalHeaderSize.
  RingHeader input;

  // From the slave's writers, and the discipline's echo, to the master. Its bytes follow the input
  // ring's.
  RingHeader output;

  // Held to run the discipline: to change the mode, the line being edited or the line ends, and to
  // add to the input ring. Taken before the input ring's reader lock, by a holder of either end.
  alignas(64) std::atomic<int> disciplineLock{0};

  // encodeTerminalMode's word. Changed holding both the discipline lock and the input ring's reader
  // lock, so either one keeps it from changing.
  std::atomic<uint32_t> mode{encodeTerminalMode({})};

  // Where each complete canonical line ends, as an input ring index, at
  // `ends[index % kTerminalLineEnds]`. `endHead` advances under the discipline lock, with release
  // order after its entry is stored; `endTail` under the input ring's reader lock. An end equal to
  // the one before it, or to the tail, is an empty line, which a canonical read returns as zero.
  std::atomic<uint32_t> endHead{0};
  std::atomic<uint32_t> endTail{0};
  uint32_t ends[kTerminalLineEnds] = {};

  // The discipline's.
  TerminalLine line;

  // Columns in the high 16 bits and rows in the low, zero until the master sets them.
  std::atomic<uint32_t> window{0};

  // Whether the master draws the tables commands describe; see terminalDescribes.
  std::atomic<bool> describes{false};
};

// The pages: the header, then the input ring, then the output ring.
inline constexpr uint32_t kPseudoterminalHeaderSize = 3 * 4096;
inline constexpr uint32_t kTerminalRingSize = 64 * 1024;
static_assert(sizeof(PseudoterminalHeader) <= kPseudoterminalHeaderSize);

// The master end of a new pseudoterminal, held by this process, for a terminal emulator. What it
// types goes through the line discipline to the slave end's readers; what they write, and what the
// discipline echoes, it reads. Nothing here waits: wait on event() and then read or type what can
// be. A program using descriptors instead calls openpty(); both are the same object.
class Export Pseudoterminal {
public:
  // A new pseudoterminal, its slave end held here until releaseSlave(). Null when the system is out
  // of memory or handles.
  static std::unique_ptr<Pseudoterminal> create();
  ~Pseudoterminal();

  Pseudoterminal(const Pseudoterminal &) = delete;
  Pseudoterminal &operator=(const Pseudoterminal &) = delete;

  // New handles to the slave end, owned by the caller, for a child's standard streams through
  // Loader.launch. Returns an errno.
  int slave(PagesetHandle *pages, EventHandle *event) const;

  // Closes this process's own hold on the slave end, once it has been handed out: the master
  // cannot see the slave end's holders all close it while this process is one of them.
  void releaseSlave();

  // Types bytes through the line discipline, taking only what fits. Returns how many were taken.
  size_t type(const void *bytes, size_t count);

  // How many bytes the input ring has room for, which is what typing in raw mode can take.
  size_t room() const;

  // Reads output that is buffered, up to `count` bytes. Returns how many were read.
  size_t read(void *into, size_t count);

  // Whether every holder of the slave end has closed it, the slave end has been released here, and
  // every byte of output has been read.
  bool ended() const;

  // Sets the window size, which a change posts to the session as a window change.
  void setWindowSize(uint16_t columns, uint16_t rows);

  // Says whether this terminal draws the tables commands describe, as terminalDescribes tells them.
  // Not until it is called.
  void setDescribes(bool describes);

  // The process told of what happens at the terminal, as attention events: the interrupt
  // character typed with signals enabled, a window change, and the master going away, which is a
  // hang-up. Usually the program started on the slave end; a shell passes them on to the command
  // it is running. A duplicate of `process` is kept, which needs kDuplicate and kAttention; an
  // invalid handle clears it. Without one, the interrupt character only discards input. Returns
  // an errno.
  int setSession(ProcessHandle process);

  // Posts a hang-up to the session now, as destroying this does: for a terminal emulator whose
  // window has closed, before it waits for the session to end.
  void hangUp();

  // The mode the slave's holders set.
  TerminalSettings mode() const;

  // Whether a reader of the slave end is waiting for input now. Clears kTerminalReading first, so
  // the next reader to begin waiting sets it again.
  bool takeReading();

  // The master end, which carries kReadinessReadable while output is buffered, kTerminalReading,
  // and kSignalPeerClosed once no holder of the slave end remains.
  EventRef event() const;

private:
  // The two ends, as library/base-cpp/terminals.h has them.
  struct Ends;

  explicit Pseudoterminal(std::unique_ptr<Ends> ends);

  std::unique_ptr<Ends> ends_;
};

// Whether a descriptor is a pseudoterminal whose master draws tables a command describes, as the
// Terminal does; see library/description/README.md#commands-output. Every other master, such as one
// that keeps what its programs write or sends it to another computer, leaves this false.
Export bool terminalDescribes(int descriptor);
} // namespace desktop::base
