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

// A span that has already ended, from `start` to `end` in microseconds on the monotonic clock, for
// time measured from a moment something else recorded: a key's interrupt to the frame that showed
// it. Recorded as an asynchronous span, so it may overlap others on this thread.
Export void traceInterval(TraceCategory category, const char *name, uint64_t start, uint64_t end);

// Flows: one operation followed across threads and processes. See library/trace.md#flows.
//
// A flow is an identity for one operation, such as a Directory.open and everything VFS, desktopfs
// and the block driver do to answer it. Each thread has a current flow, which RPC calls made from
// it carry in their header and a service adopts while it handles them, so its own calls carry it
// on. An executor keeps a flow for each coroutine and makes it the thread's whenever it resumes
// one, so coroutines interleaving on one thread keep their own.
//
// Flows are carried whether or not anything is traced, so a process tracing nothing still passes
// on the flows of those that are.

// The thread's current flow, or zero for none.
Export uint64_t traceFlow();
Export void traceSetFlow(uint64_t flow);

// A new flow, for an operation starting here. Unique within the boot: the process ID is in bits 40
// to 62 and a counter below. A subject's flows are marked with kTraceFlowCaptured (see
// traceCapturing below).
Export uint64_t traceNewFlow();

// The two ends of one hop of a flow: something sent on its behalf leaving this thread, and arriving
// at another. `detail` tells apart hops of one flow with the same name, as an RPC's transaction
// does, and is recorded when it is not zero. Nothing is recorded for flow zero.
Export void traceFlowOut(TraceCategory category, const char *name, uint64_t flow,
                         uint64_t detail = 0);
Export void traceFlowIn(TraceCategory category, const char *name, uint64_t flow,
                        uint64_t detail = 0);

// Opens an asynchronous span for something sent on `flow` and records it leaving, as
// traceAsyncBegin and traceFlowOut would, at one timestamp: an RPC call, whose span lasts until its
// answer is taken. The flow record's values are `detail` and the span, which pairs the two. Returns
// the span, zero when the category is off.
Export uint64_t traceAsyncSend(TraceCategory category, const char *name, uint64_t flow,
                               uint64_t detail);

// Messages: a program's RPC messages recorded with their payloads, and those of the services its
// flows reach. See library/trace.md#messages.
//
// A process traced for its messages, the subject, records every message it writes or reads and
// marks the flows it starts or adopts with kTraceFlowCaptured. DESKTOP_TRACE_MESSAGES=1 in its
// environment makes a program one from the start, and grants it the messages category. Any other
// process records a message only when it has the messages category, from the boot command line,
// and the message's flow is marked.

// Whether this process is a subject, and making it one or not, which overrides the environment.
Export bool traceCapturing();
Export void traceSetCapturing(bool capturing);

// Whether a message on `flow` is recorded here.
Export bool traceCaptures(uint64_t flow);

// Records a kMessage on `flow` with `length` bytes of data: a TraceMessage, the message header and
// what follows, cut to kMaxTraceMessageData. `timestamp` is when the message was written or read,
// in microseconds on the monotonic clock, or zero for now. The RPC library calls this; nothing else
// should.
Export void traceMessage(uint64_t flow, const void *data, size_t length, uint64_t timestamp = 0);

// The deadline for a thread about to wait for work, such as an executor with nothing to run, after
// which it should call traceFlush if nothing has come: kDeadlineNever unless it recorded a message
// since it last flushed, and otherwise a short while from now. So a service's part of a traced flow
// reaches the console once the service has been quiet for that long, rather than when its buffer
// fills, and not while the call it is waiting on is answered, which would count the flush in the
// round trip.
Export uint64_t traceQuietDeadline();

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

// Makes `flow` the thread's current flow for the rest of a scope and restores the one before.
//
// A coroutine created inside takes the flow as its own, so creating a long-lived task under
// TraceFlowScope(0) keeps it from carrying the flow of whatever call it was started for.
class TraceFlowScope {
public:
  explicit TraceFlowScope(uint64_t flow) : previous_(traceFlow()) { traceSetFlow(flow); }
  ~TraceFlowScope() { traceSetFlow(previous_); }

  TraceFlowScope(const TraceFlowScope &) = delete;
  TraceFlowScope &operator=(const TraceFlowScope &) = delete;

private:
  uint64_t previous_;
};

#define DESKTOP_TRACE_CONCAT_(a, b) a##b
#define DESKTOP_TRACE_NAME_(line) DESKTOP_TRACE_CONCAT_(traceScope_, line)

// Opens a span over the rest of the enclosing block.
#define DESKTOP_TRACE_SCOPE(category, name)                                                        \
  ::desktop::base::TraceScope DESKTOP_TRACE_NAME_(__LINE__)(category, name)
} // namespace desktop::base
