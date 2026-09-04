/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Tracing
 *   Desktop Base Library
 **********************************************************/
#include <atomic>
#include <base/log.h>
#include <base/system/debug.h>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <base/trace.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Where a program's measurements are buffered, and how they leave it. The kernel's half is in
// kernel/kernel/trace.cpp and writes the same records to the same port; the host reads both back
// with tools/trace-report.py. See library/trace.md.
namespace desktop::base {
namespace {

// One buffer per thread, so that recording never contends. A profiler that takes a lock is one that
// measures itself, and the cost would land on exactly the paths worth measuring.
constexpr size_t kBufferBytes = 64 * 1024;

// Raw bytes per line on the port, chosen so that a line is about a kilobyte of base64.
//
// A flush is many lines rather than one, because debugWrite holds a spinlock at high interrupt
// level for the whole call and a single call carrying sixty kilobytes would hold it for far too
// long. It has to be whole lines, though: the lock is what keeps one line from interleaving with
// another processor's, and a line split across two calls could not be put back together.
constexpr size_t kBlockBytes = 768;

// Categories are read from the environment on first use. The top bit says that has not happened
// yet, so the common path is one relaxed load and a test rather than a load of a separate flag.
constexpr uint64_t kUnread = uint64_t{1} << 63;

std::atomic_uint64_t Categories{kUnread};

// Flow identities are minted here and made unique across the system by the process in their high
// bits, so that two processes tracing at once cannot name the same flow.
std::atomic_uint64_t NextFlow{1};

uint64_t ProcessId = 0;

struct Buffer {
  uint8_t *bytes = nullptr;
  size_t used = 0;

  // Block sequence, per thread: what lets the host tell that a line was lost rather than quietly
  // joining the two either side of it.
  uint64_t sequence = 0;

  uint64_t thread = 0;
  bool named = false;

  // Records that were not kept because they arrived during a flush. Reported rather than forgotten:
  // a trace with a hole in it must say so, or the hole reads as a quiet period.
  uint64_t dropped = 0;
};

// Trivially destructible, so no thread-exit registration is needed and nothing here depends on
// __cxa_thread_atexit being reachable. What that costs is the tail of a thread that ends without
// flushing, which is why traceFlush is worth calling at the end of something measured.
thread_local Buffer *Current = nullptr;
thread_local bool Flushing = false;

uint64_t nowMicroseconds() {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  if (clockGet(kSystemCallClockMonotonic, &seconds, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return (seconds * 1000000) + (nanoseconds / 1000);
}

void initialize() {
  // Set before parsing, so that anything reached from here -- an allocation, a system call wrapper
  // -- cannot recurse into this and read the sentinel a second time.
  Categories.store(0, std::memory_order_relaxed);

  uint64_t parentId = 0;
  processGetIds(kCurrentProcess, &ProcessId, &parentId);

  const char *requested = getenv("DESKTOP_TRACE");
  if (!requested) {
    return;
  }

  Categories.store(traceParseCategories(requested), std::memory_order_relaxed);
}

uint64_t categoriesNow() {
  auto value = Categories.load(std::memory_order_relaxed);
  if (value & kUnread) {
    initialize();
    value = Categories.load(std::memory_order_relaxed);
  }

  return value;
}

Buffer *buffer() {
  if (Current) {
    return Current;
  }

  auto *made = static_cast<Buffer *>(calloc(1, sizeof(Buffer)));
  if (!made) {
    return nullptr;
  }

  made->bytes = static_cast<uint8_t *>(malloc(kBufferBytes));
  if (!made->bytes) {
    free(made);
    return nullptr;
  }

  // Once per thread rather than once per record, which is the whole reason it is kept here: it is a
  // system call, and a record that cost one would be measuring the trap as much as the work.
  threadGetId(kCurrentThread, &made->thread);

  Current = made;
  return made;
}

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Encodes `length` bytes, returning how many characters were written. `into` must have room for
// four characters per three bytes, rounded up.
size_t encodeBase64(const uint8_t *from, size_t length, char *into) {
  size_t at = 0;
  size_t index = 0;

  for (; (index + 3) <= length; index += 3) {
    uint32_t group = (uint32_t{from[index]} << 16) | (uint32_t{from[index + 1]} << 8) |
                     uint32_t{from[index + 2]};
    into[at++] = kBase64[(group >> 18) & 0x3f];
    into[at++] = kBase64[(group >> 12) & 0x3f];
    into[at++] = kBase64[(group >> 6) & 0x3f];
    into[at++] = kBase64[group & 0x3f];
  }

  auto remaining = length - index;
  if (!remaining) {
    return at;
  }

  uint32_t group = uint32_t{from[index]} << 16;
  if (remaining == 2) {
    group |= uint32_t{from[index + 1]} << 8;
  }

  into[at++] = kBase64[(group >> 18) & 0x3f];
  into[at++] = kBase64[(group >> 12) & 0x3f];
  into[at++] = (remaining == 2) ? kBase64[(group >> 6) & 0x3f] : '=';
  into[at++] = '=';
  return at;
}

// How far a block starting at `at` may reach: as many whole records as fit, and never part of one.
//
// The alternative -- cutting at a fixed length and having the reader join the pieces -- makes every
// record after a lost line unreadable, which on a transport that is a shared console is not a rare
// case. A record is at most 288 bytes and a block is 768, so this always advances.
size_t blockEnd(const uint8_t *bytes, size_t used, size_t at) {
  auto end = at;
  while (end < used) {
    const auto *record = reinterpret_cast<const TraceRecord *>(bytes + end);
    auto span = (sizeof(TraceRecord) + record->nameLength + 7) & ~size_t{7};
    if (((end - at) + span) > kBlockBytes) {
      break;
    }

    end += span;
  }

  return (end > at) ? end : used;
}

// Writes one line to the port in one call. Everything above depends on this being a single
// debugWrite: see the note on kBlockBytes.
void writeBlock(Buffer *held, const uint8_t *from, size_t length) {
  char line[64 + (((kBlockBytes + 2) / 3) * 4) + 2];

  auto used = snprintf(line, sizeof(line), "%s%llu %llu %llu ", kTraceLinePrefix,
                       static_cast<unsigned long long>(ProcessId),
                       static_cast<unsigned long long>(held->thread),
                       static_cast<unsigned long long>(held->sequence));
  if ((used < 0) || (static_cast<size_t>(used) >= sizeof(line))) {
    return;
  }

  auto at = static_cast<size_t>(used);
  at += encodeBase64(from, length, line + at);
  line[at++] = '\n';

  size_t written = 0;
  debugWrite(line, at, &written);
  ++held->sequence;
}

// Reserves room for one record and its name, writing the fixed part. Returns whether the record
// was kept.
//
// The timestamp is the caller's rather than read here, because the one caller that matters is the
// flush: it has to say when it started, and by the time it can record that it has already finished.
bool reserve(Buffer *held, uint64_t timestamp, TraceKind kind, TraceCategory category,
             const char *name, uint64_t argument) {
  size_t nameLength = name ? strlen(name) : 0;
  if (nameLength > kMaxTraceNameLength) {
    nameLength = kMaxTraceNameLength;
  }

  // Padded so that the record after this one starts aligned, which is what lets the host walk a
  // block without anything having to say where each record begins.
  auto span = (sizeof(TraceRecord) + nameLength + 7) & ~size_t{7};

  if ((held->used + span) > kBufferBytes) {
    traceFlush();

    // A flush that could not happen -- one already in progress on this thread -- leaves the buffer
    // as it was, and the record has nowhere to go.
    if ((held->used + span) > kBufferBytes) {
      ++held->dropped;
      return false;
    }
  }

  auto *record = reinterpret_cast<TraceRecord *>(held->bytes + held->used);
  record->timestamp = timestamp;
  record->thread = held->thread;
  record->argument = argument;
  record->kind = kind;
  record->category = category;
  record->processor = kTraceUnknownProcessor;
  record->nameLength = static_cast<uint8_t>(nameLength);
  record->reserved = 0;

  auto *into = held->bytes + held->used + sizeof(TraceRecord);
  if (nameLength) {
    memcpy(into, name, nameLength);
  }

  // The padding is written rather than left alone, so that two runs of the same work produce the
  // same bytes and one trace can be compared with another.
  memset(into + nameLength, 0, span - sizeof(TraceRecord) - nameLength);

  held->used += span;
  return true;
}

void record(TraceKind kind, TraceCategory category, const char *name, uint64_t argument) {
  auto *held = buffer();
  if (!held) {
    return;
  }

  // A record produced while this thread is flushing would be writing into the buffer being read.
  // It is counted and reported instead. Nothing in this file traces, but the RPC and system call
  // layers do, and a flush goes through both.
  if (Flushing) {
    ++held->dropped;
    return;
  }

  auto now = nowMicroseconds();

  // Once per thread, so that the host can label a track with a name rather than a number.
  if (!held->named) {
    held->named = true;
    const auto *tag = logTag();
    reserve(held, now, TraceKind::kProcess, category, tag ? tag : "?", ProcessId);
  }

  if (held->dropped) {
    auto lost = held->dropped;
    held->dropped = 0;
    reserve(held, now, TraceKind::kDrop, category, "dropped", lost);
  }

  reserve(held, now, kind, category, name, argument);
}

} // namespace

bool traceEnabled(TraceCategory category) {
  return (categoriesNow() & traceCategoryBit(category)) != 0;
}

uint64_t traceCategories() { return categoriesNow(); }

void traceSetCategories(uint64_t categories) {
  // Reads first, so that a caller setting categories before anything else has traced does not lose
  // the process identity initialize() collects.
  categoriesNow();
  Categories.store(categories & kTraceAllCategories, std::memory_order_relaxed);
}

uint64_t traceParseCategories(const char *text) {
  if (!text || !*text) {
    return 0;
  }

  uint64_t mask = 0;
  const char *at = text;

  while (*at) {
    const char *end = at;
    while (*end && (*end != ',')) {
      ++end;
    }

    auto length = static_cast<size_t>(end - at);
    if (length) {
      if ((length == 3) && !strncmp(at, "all", 3)) {
        mask = kTraceAllCategories;
      } else if ((length == 4) && !strncmp(at, "none", 4)) {
        mask = 0;
      } else {
        // An unrecognised name is ignored rather than refused. A category added later should not
        // stop an older program from starting, and a misspelling that quietly traces nothing is a
        // better failure than one that will not boot.
        for (unsigned index = 0; index < static_cast<unsigned>(TraceCategory::kCount); ++index) {
          const auto *name = kTraceCategoryNames[index];
          if ((strlen(name) == length) && !strncmp(at, name, length)) {
            mask |= uint64_t{1} << index;
            break;
          }
        }
      }
    }

    at = *end ? (end + 1) : end;
  }

  return mask;
}

void traceBegin(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    record(TraceKind::kBegin, category, name, 0);
  }
}

void traceEnd(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    record(TraceKind::kEnd, category, name, 0);
  }
}

void traceInstant(TraceCategory category, const char *name) {
  if (traceEnabled(category)) {
    record(TraceKind::kInstant, category, name, 0);
  }
}

void traceCounter(TraceCategory category, const char *name, uint64_t value) {
  if (traceEnabled(category)) {
    record(TraceKind::kCounter, category, name, value);
  }
}

namespace {

// The process in the high bits and a counter in the low ones. Two processes tracing at once cannot
// mint the same identity, which is what lets a reader pair the two ends of one without knowing
// anything about who is talking to whom.
uint64_t mintIdentity() {
  return (ProcessId << 40) | (NextFlow.fetch_add(1, std::memory_order_relaxed) & 0xffffffffff);
}

} // namespace

uint64_t traceFlowOut(TraceCategory category, const char *name) {
  if (!traceEnabled(category)) {
    return 0;
  }

  auto flow = mintIdentity();
  record(TraceKind::kFlowOut, category, name, flow);
  return flow;
}

uint64_t traceAsyncBegin(TraceCategory category, const char *name) {
  if (!traceEnabled(category)) {
    return 0;
  }

  auto span = mintIdentity();
  record(TraceKind::kAsyncBegin, category, name, span);
  return span;
}

void traceAsyncEnd(TraceCategory category, const char *name, uint64_t span) {
  // Zero is what an open answered with while the category was off. Testing here rather than at
  // every call site is what lets a caller keep an identity it does not have to look at.
  if (span && traceEnabled(category)) {
    record(TraceKind::kAsyncEnd, category, name, span);
  }
}

void traceFlowIn(TraceCategory category, const char *name, uint64_t flow) {
  if (flow && traceEnabled(category)) {
    record(TraceKind::kFlowIn, category, name, flow);
  }
}

void traceFlush() {
  auto *held = Current;
  if (!held || !held->used || Flushing) {
    return;
  }

  auto started = nowMicroseconds();

  Flushing = true;
  size_t at = 0;
  while (at < held->used) {
    auto end = blockEnd(held->bytes, held->used, at);
    writeBlock(held, held->bytes + at, end - at);
    at = end;
  }

  held->used = 0;
  Flushing = false;

  // The flush is expensive and happens in the middle of whatever is being measured, so it goes into
  // the trace as a span of its own, starting when it started. An unexplained gap would otherwise be
  // charged to whichever enclosing span happened to contain it.
  auto finished = nowMicroseconds();
  reserve(held, started, TraceKind::kBegin, TraceCategory::kApp, "traceFlush", 0);
  reserve(held, finished, TraceKind::kEnd, TraceCategory::kApp, "traceFlush", 0);
}
} // namespace desktop::base
