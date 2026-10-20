/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pseudoterminal ends in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/event.h>
#include <base/files.h>
#include <base/pageset.h>
#include <base/pseudoterminal.h>
#include <base/vmar.h>
#include <memory>
#include <stddef.h>
#include <string_view>

#include "rings.h"

// One end of a pseudoterminal as this process holds it, for files.cpp's descriptor table and for
// base::Pseudoterminal. See <base/pseudoterminal.h> for what the holders share and
// services/terminal.md#pseudoterminals for the behavior.
namespace desktop::files {

// The pages, mapped, and this end's event. Descriptors on the end share it, as they share an open
// file description, and a thread reading or writing holds a reference. It makes only system calls,
// so it can be used and released on any thread.
//
// Destroying it closes this process's handle to the end's event, which is how the other end learns
// this one has gone, once no other process holds it either.
class TerminalEnd {
public:
  TerminalEnd(const TerminalEnd &) = delete;
  TerminalEnd &operator=(const TerminalEnd &) = delete;

  // A new pseudoterminal, both ends in this process. Returns an errno.
  static int create(std::shared_ptr<TerminalEnd> &master, std::shared_ptr<TerminalEnd> &slave);

  // An end this process was given, which it now owns. Null if the pages do not hold a
  // pseudoterminal the event is an end of.
  static std::shared_ptr<TerminalEnd> adopt(base::Pageset pages, base::Event event);

  bool master() const { return master_; }

  // Which pseudoterminal this is: the pages' object ID, the same in every process holding it.
  uint64_t identity() const { return identity_; }

  // read() and write(), whose results are errno values. On the slave end a read returns what the
  // line discipline lets a reader have, and a write goes to the master; a read finding that the
  // terminal was interrupted or its window changed since this process last heard posts the event
  // to the process's attention object and returns EINTR, so the caller's blocking-call loop takes
  // what the process asked for (see <base/signal.h>). On the master end a write is typing, and a
  // read takes output.
  int read(void *into, size_t count, long *transferred);
  int write(const void *from, size_t count, long *transferred);

  // FIONREAD: what a read could take without waiting.
  int pending(int *bytes) const;

  // New handles to the pages and this end's event, owned by the caller, for giving the end to
  // another process. Returns an errno.
  int duplicate(PagesetHandle *pages, EventHandle *event) const;

  // The end poll() watches, which carries the bits in <base/readiness.h>.
  base::EventRef event() const { return event_; }

  base::TerminalSettings mode() const;
  void setMode(const base::TerminalSettings &mode);

  // Zero by zero until the master sets them.
  void windowSize(uint16_t &columns, uint16_t &rows) const;
  void setWindowSize(uint16_t columns, uint16_t rows);

  // The slave end: whether the interrupt character was typed since this process last heard of an
  // interrupt, by a read or by this. Clears kTerminalInterrupted on this end first.
  bool takeInterrupt();

  // The master end: room in the input ring, whether a reader of the slave end is waiting for input
  // (clearing kTerminalReading first), and whether the slave end has gone with all its output
  // read.
  size_t room() const;
  bool takeReading();
  bool ended() const;

  // O_NONBLOCK, shared by duplicates as the open file description's flags are.
  std::atomic<bool> nonblocking{false};

private:
  TerminalEnd(base::Pageset pages, base::Event event);

  // Whether the mapping succeeded and the header describes these pages and one of their ends.
  bool attach();

  RingAccess input() const { return {&header_->input, input_, event_}; }
  RingAccess output() const { return {&header_->output, output_, event_}; }

  // Whether a slave read would return without waiting for typing: a complete line, empty or not,
  // in canonical mode, or a byte in raw mode.
  bool inputReady() const;

  // Whether an interrupt or window change has happened that this process has not heard of, and
  // taking it: the signal owed for it, or zero.
  bool signalWaiting() const;
  int takeSignal();

  int readInput(void *into, size_t count, long *transferred);
  int type(const void *from, size_t count, long *transferred);

  // Puts the discipline's echo in the output ring, as much as fits.
  void echo(std::string_view bytes);

  base::Pageset pages_;
  base::Vmar mapping_;
  base::PseudoterminalHeader *header_ = nullptr;
  uint8_t *input_ = nullptr;
  uint8_t *output_ = nullptr;
  base::Event event_;
  bool master_ = false;
  uint64_t identity_ = 0;

  // What this process has heard of; see PseudoterminalHeader's counters.
  std::atomic<uint32_t> seenInterrupts_{0};
  std::atomic<uint32_t> seenWindowChanges_{0};
};
} // namespace desktop::files
