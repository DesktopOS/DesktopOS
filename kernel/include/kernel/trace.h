/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Tracing
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <desktop/trace_record.h>
#include <stdint.h>

// The kernel's half of library/trace.md. It writes the same records to the same port as a program
// does, and what it has to say that no program can is which thread each processor is running --
// which is what turns a set of spans into a picture, because a span that waits and a span that
// computes are otherwise identical.
namespace desktop::kernel {

// Whether records in this category are being kept. One relaxed load.
bool traceEnabled(TraceCategory category);

// One record on this processor's buffer.
//
// The timestamp is the caller's rather than read here, because the point of the scheduling record
// is that it rides a clock read selectThread was already making. A caller with no clock reading of
// its own passes zero and pays for one.
void traceRecord(TraceKind kind, TraceCategory category, const char *name, uint64_t thread,
                 uint64_t argument, uint64_t timestamp);

inline void traceBegin(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    traceRecord(TraceKind::kBegin, category, name, 0, 0, 0);
  }
}

inline void traceEnd(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    traceRecord(TraceKind::kEnd, category, name, 0, 0, 0);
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
      traceRecord(TraceKind::kBegin, category, name, 0, 0, 0);
    }
  }

  ~TraceScope() {
    if (name_) {
      traceRecord(TraceKind::kEnd, category_, name_, 0, 0, 0);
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

// Sets what is traced, answering with what was traced before, and allocates the per-processor
// buffers the first time anything is turned on. Called from the system call and from nowhere else,
// because it allocates and so has to be at passive level.
SystemCallError traceSetCategories(uint64_t categories, uint64_t *previous);

// Writes every processor's buffer to the debug port and empties them.
//
// **Nothing on a trace path calls this.** A flush takes the port's lock at high level and writes
// kilobytes through an emulated device, and doing that from inside the scheduler would hold the
// scheduler's lock across it and distort the very thing being measured. So the kernel's buffers
// drain only when something asks, they are large, and what did not fit is counted and reported.
void traceFlushAll();
} // namespace desktop::kernel
