/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Tracing
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <desktop/trace_record.h>
#include <stdint.h>

namespace desktop::base {

// Where time went, as distinct from what the machine is doing now.
//
// services/stats.md answers the second question and cannot answer the first: every number it
// reports is a total since boot with no structure inside it, so it can say that a process spent
// four milliseconds and not what the four milliseconds were. This says what they were.
//
// It is in libbase rather than above the RPC stack because the process this most needs to see
// inside is the Loader, which has no Logger and no client. See library/trace.md.

// Whether records in this category are being kept. Worth asking before building an expensive name
// and not worth asking before an ordinary one -- the calls below ask again themselves.
//
// The first call decides whether tracing is on at all, by reading DESKTOP_TRACE out of the
// environment. Every call after it is a relaxed load of a mask.
Export bool traceEnabled(TraceCategory category);

// Opens and closes a span. The name is a pointer to a string that need not outlive the call: it is
// copied into the buffer, because the buffer is read by another program after this one has moved
// on. The end carries the name too, so that a mismatched pair is detectable.
//
// Prefer TraceScope below, which cannot forget the end.
Export void traceBegin(TraceCategory category, const char *name);
Export void traceEnd(TraceCategory category, const char *name);

// A moment rather than a period.
Export void traceInstant(TraceCategory category, const char *name);

// Opens a span that does not nest, and closes it by the identity the open answered with.
//
// For work that overlaps rather than encloses: two round trips issued from one executor are both
// outstanding at once, and a pair of ordinary spans read as a stack would close the wrong one.
//
// The identity is zero when the category is off, and traceAsyncEnd of zero does nothing, so a
// caller need not test.
Export uint64_t traceAsyncBegin(TraceCategory category, const char *name);
Export void traceAsyncEnd(TraceCategory category, const char *name, uint64_t span);

// A named number at a moment: a queue depth, a byte count, a number of round trips.
Export void traceCounter(TraceCategory category, const char *name, uint64_t value);

// The two ends of one operation crossing a thread or a process boundary. The sender takes an
// identity from traceFlowOut and puts it where the receiver will find it; the receiver names the
// same identity. What this buys is a reader that can follow a request through an RPC instead of
// seeing two spans it has to guess are related.
//
// The identity is unique within this process and carries the process in its high bits, so two
// processes cannot mint the same one.
Export uint64_t traceFlowOut(TraceCategory category, const char *name);
Export void traceFlowIn(TraceCategory category, const char *name, uint64_t flow);

// Writes this thread's buffered records to the debug port and empties the buffer.
//
// Called automatically when the buffer fills. Worth calling by hand at the end of something being
// measured, so that the records reach the port at a point of the caller's choosing rather than in
// the middle of the next measurement.
//
// The flush is itself traced, so its cost appears in the trace rather than being an unexplained gap
// in it.
Export void traceFlush();

// The categories in force, and setting them. Setting is for a program scoping tracing to a region
// it is measuring; the ordinary way to turn tracing on is DESKTOP_TRACE in the environment, which
// the Loader passes to every process it builds.
//
// A caller that sets these is overriding the environment for itself alone.
Export uint64_t traceCategories();
Export void traceSetCategories(uint64_t categories);

// Parses the DESKTOP_TRACE syntax: category names separated by commas, or "all", or "none". An
// unrecognised name is ignored rather than refused, so that a category added later does not stop an
// older program from starting.
Export uint64_t traceParseCategories(const char *text);

// A span that closes itself.
//
// It holds the name it was given rather than a copy, which is safe for the literal every call site
// passes and is the reason the parameter is documented as needing to outlive the scope.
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

  // Null when the span was never opened, which is what a disabled category costs: one branch here
  // and one in the destructor.
  const char *name_ = nullptr;
};

#define DESKTOP_TRACE_CONCAT_(a, b) a##b
#define DESKTOP_TRACE_NAME_(line) DESKTOP_TRACE_CONCAT_(traceScope_, line)

// Opens a span over the rest of the enclosing block.
#define DESKTOP_TRACE_SCOPE(category, name)                                                        \
  ::desktop::base::TraceScope DESKTOP_TRACE_NAME_(__LINE__)(category, name)
} // namespace desktop::base
