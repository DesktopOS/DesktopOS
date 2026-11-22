/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <desktop/trace_record.h>
#include <stddef.h>
#include <stdint.h>

// The kernel's half of library/trace.md. It writes the same records to the same port as programs
// do, and adds what only the kernel knows: which thread each processor is running. Without that, a
// span that waits looks the same as one that computes.
namespace desktop::kernel {

// Whether records in this category are being kept. One relaxed load.
bool traceEnabled(TraceCategory category);

// Appends one record to this processor's buffer.
//
// The caller supplies the timestamp so the scheduling record can reuse the clock read selectThread
// already makes. A caller without one passes zero and one is read. A sample or image passes its
// values, of which at most kMaxTraceValues are kept.
void traceRecord(TraceKind kind, TraceCategory category, const char *name, uint64_t thread,
                 uint64_t argument, uint64_t timestamp, const uint64_t *values = nullptr,
                 size_t count = 0);

// Appends a span's begin or end record naming the calling thread, so the host pairs a span's two
// records by thread: one that blocks can end on another processor.
void traceSpanRecord(TraceKind kind, TraceCategory category, const char *name);

inline void traceBegin(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    traceSpanRecord(TraceKind::kBegin, category, name);
  }
}

inline void traceEnd(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    traceSpanRecord(TraceKind::kEnd, category, name);
  }
}

inline void traceCounter(TraceCategory category, const char *name, uint64_t value) {
  if (traceEnabled(category)) {
    traceRecord(TraceKind::kCounter, category, name, 0, value, 0);
  }
}

// A span over the rest of the enclosing block.
class TraceScope {
public:
  TraceScope(TraceCategory category, const char *name) : category_(category) {
    if (traceEnabled(category)) {
      name_ = name;
      traceSpanRecord(TraceKind::kBegin, category, name);
    }
  }

  ~TraceScope() {
    if (name_) {
      traceSpanRecord(TraceKind::kEnd, category_, name_);
    }
  }

  TraceScope(const TraceScope &) = delete;
  TraceScope &operator=(const TraceScope &) = delete;

private:
  TraceCategory category_;
  const char *name_ = nullptr;
};

#define KERNEL_TRACE_CONCAT_(a, b) a##b
#define KERNEL_TRACE_NAME_(line) KERNEL_TRACE_CONCAT_(kernelTraceScope_, line)
#define KERNEL_TRACE_SCOPE(category, name)                                                         \
  ::desktop::kernel::TraceScope KERNEL_TRACE_NAME_(__LINE__)(category, name)

// Sets the traced categories, returns the previous set, and allocates the per-processor buffers on
// first use. Only called from the system call, since it allocates and so must run at passive level.
SystemCallError traceSetCategories(uint64_t categories, uint64_t *previous);

// Writes every processor's buffer to the debug port and empties them.
//
// Never called from a trace path. A flush takes the port's lock at high level and writes kilobytes
// through an emulated device; doing that inside the scheduler would hold its lock throughout and
// distort what is being measured. So the buffers are large, drain only on request, and count what
// did not fit.
SystemCallError traceFlushAll();

// Copies what the processors recorded into `into`, as the lines traceFlushAll writes, as many
// whole lines as fit, and removes them. Each call takes what the last left, then, if there is room,
// what was recorded until it was made. `copied` is zero once nothing is left. kNoMemory if the
// buffers to drain into could not be made. See library/trace.md#sampling-a-running-system.
SystemCallError traceRead(char *into, size_t capacity, size_t &copied);
} // namespace desktop::kernel
