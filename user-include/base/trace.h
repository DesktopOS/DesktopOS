/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <desktop/trace_record.h>
#include <stdint.h>

namespace desktop::base {

// Tracing: where time went, as opposed to the current state of the machine.
//
// services/stats.md reports totals since boot with no internal structure, so it can say a process
// spent four milliseconds but not on what. Tracing shows what.
//
// In libbase rather than above the RPC stack because the Loader, which most needs tracing, has no
// Logger or RPC client. See library/trace.md.

// Whether this category is being recorded. Worth checking before building an expensive name; the
// calls below check again themselves.
//
// The first call reads DESKTOP_TRACE from the environment; later calls are a relaxed load of a
// mask.
Export bool traceEnabled(TraceCategory category);

// Opens and closes a span. The name is copied, since another program reads the buffer later, so it
// need not outlive the call. The end record carries the name too, so a mismatched pair is
// detectable.
//
// Prefer TraceScope, which cannot forget the end.
Export void traceBegin(TraceCategory category, const char *name);
Export void traceEnd(TraceCategory category, const char *name);

// A single moment.
Export void traceInstant(TraceCategory category, const char *name);

// Opens a span that does not nest, closed by the identity this returns.
//
// For overlapping work: two round trips from one executor are outstanding at once, and ordinary
// spans read as a stack would close the wrong one.
//
// Returns zero when the category is off, and traceAsyncEnd(0) does nothing, so callers need not
// check.
Export uint64_t traceAsyncBegin(TraceCategory category, const char *name);
Export void traceAsyncEnd(TraceCategory category, const char *name, uint64_t span);

// A named value at a moment: a queue depth, a byte count, a round trip count.
Export void traceCounter(TraceCategory category, const char *name, uint64_t value);

// The two ends of an operation crossing a thread or process boundary. The sender gets an identity
// from traceFlowOut and sends it along; the receiver records the same identity, so a reader can
// follow a request through an RPC.
//
// Identities are unique within the process and carry the process ID in their high bits, so
// processes cannot collide.
Export uint64_t traceFlowOut(TraceCategory category, const char *name);
Export void traceFlowIn(TraceCategory category, const char *name, uint64_t flow);

// Writes this thread's buffered records to the debug port and empties the buffer.
//
// Called automatically when the buffer fills. Call it at the end of something being measured so
// records are written at a chosen point rather than during the next measurement.
//
// The flush is itself traced, so its cost appears in the trace.
Export void traceFlush();

// The active categories, and setting them. Setting is for scoping tracing to a measured region;
// tracing is normally enabled with DESKTOP_TRACE, which the Loader passes to every process.
//
// Setting overrides the environment for this process only.
Export uint64_t traceCategories();
Export void traceSetCategories(uint64_t categories);

// Parses DESKTOP_TRACE: comma-separated category names, "all", or "none". Unknown names are
// ignored, so a newer category does not stop an older program from starting.
Export uint64_t traceParseCategories(const char *text);

// A span that closes itself.
//
// Stores the name pointer rather than a copy, which is safe for the literals every call site
// passes; the name must outlive the scope.
class TraceScope {
public:
  TraceScope(TraceCategory category, const char *name) : category_(category) {
    if (traceEnabled(category)) {
      name_ = name;
      traceBegin(category, name);
    }
  }

  ~TraceScope() {
    if (name_) {
      traceEnd(category_, name_);
    }
  }

  TraceScope(const TraceScope &) = delete;
  TraceScope &operator=(const TraceScope &) = delete;

private:
  TraceCategory category_;

  // Null if the span was not opened: a disabled category costs one branch here and one in the
  // destructor.
  const char *name_ = nullptr;
};

#define DESKTOP_TRACE_CONCAT_(a, b) a##b
#define DESKTOP_TRACE_NAME_(line) DESKTOP_TRACE_CONCAT_(traceScope_, line)

// Opens a span over the rest of the enclosing block.
#define DESKTOP_TRACE_SCOPE(category, name)                                                        \
  ::desktop::base::TraceScope DESKTOP_TRACE_NAME_(__LINE__)(category, name)
} // namespace desktop::base
