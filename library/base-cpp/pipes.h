/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pipes in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/event.h>
#include <base/pageset.h>
#include <base/pipe.h>
#include <base/vmar.h>
#include <memory>
#include <stddef.h>

#include "rings.h"

// One end of a pipe as this process holds it, for files.cpp's descriptor table. See <base/pipe.h>
// for what the holders share and services/files.md#pipes for the behavior.
namespace desktop::files {

// The pages, mapped, and this end's event. Descriptors on the end share it, as they share an open
// file description, and a thread reading or writing holds a reference, so it can outlive every
// descriptor. It makes only system calls, so it can be used and released on any thread.
//
// Destroying it closes this process's handle to the end's event, which is how the other end learns
// this one has gone, once no other process holds it either.
class PipeEnd {
public:
  PipeEnd(const PipeEnd &) = delete;
  PipeEnd &operator=(const PipeEnd &) = delete;

  // A new pipe, both ends in this process. Returns an errno.
  static int create(std::shared_ptr<PipeEnd> &reader, std::shared_ptr<PipeEnd> &writer);

  // An end this process was given, which it now owns. Null if the pages do not hold a pipe the
  // event is an end of.
  static std::shared_ptr<PipeEnd> adopt(base::Pageset pages, base::Event event);

  bool writer() const { return writer_; }

  // read() and write(). The results are errno values. A read returns what is buffered, waiting
  // only while nothing is; a write returns once all of it is in the ring, unless it is
  // nonblocking (see services/files.md#pipes).
  int read(void *into, size_t count, long *transferred);
  int write(const void *from, size_t count, long *transferred);

  // FIONREAD: bytes waiting to be read. Zero on the write end.
  int pending(int *bytes) const;

  // New handles to the pages and this end's event, owned by the caller, for giving the end to
  // another process. Returns an errno.
  int duplicate(PagesetHandle *pages, EventHandle *event) const;

  // The end poll() watches, which carries the bits in <base/readiness.h>.
  base::EventRef event() const { return event_; }

  // O_NONBLOCK, shared by duplicates as the open file description's flags are. Another process's
  // descriptors on the same end have their own.
  std::atomic<bool> nonblocking{false};

private:
  PipeEnd(base::Pageset pages, base::Event event);

  // Whether the mapping succeeded, the pages are large enough and say they hold a pipe, and the
  // event is one of its ends.
  bool attach();

  RingAccess access() const;

  base::Pageset pages_;
  base::Vmar mapping_;
  base::PipeHeader *header_ = nullptr;
  uint8_t *ring_ = nullptr;
  base::Event event_;
  bool writer_ = false;
};
} // namespace desktop::files
