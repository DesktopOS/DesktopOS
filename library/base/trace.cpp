/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing
 *   Desktop Base Library
 **********************************************************/
#include <atomic>
#include <base/log.h>
#include <base/system/debug.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <base/trace.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Buffers a program's trace records and writes them out. The kernel's half,
// kernel/kernel/trace.cpp, writes the same records to the same port, and the host reads both with
// tools/trace-report.py. See library/trace.md.
namespace desktop::base {
namespace {

// One buffer per thread, so recording never contends. A profiler taking a lock would measure
// itself, on exactly the paths worth measuring.
constexpr size_t kBufferBytes = 64 * 1024;

// Raw bytes per port line, so each line is about a kilobyte of base64.
//
// A flush is many lines because debugWrite holds a spinlock at high interrupt level for the whole
// call, and one call carrying 60 KB would hold it far too long. Lines must be whole, since the
// lock is what keeps lines from interleaving with other processors', and a line split across calls
// could not be reassembled.
constexpr size_t kBlockBytes = 768;
static_assert(kBlockBytes >= kMaxTraceRecordSpan, "a block must hold the largest record");

// Categories are read from the environment on first use. The top bit marks that this has not
// happened, so the common path is one relaxed load and a test.
constexpr uint64_t kUnread = uint64_t{1} << 63;

std::atomic_uint64_t Categories{kUnread};

// Flow and span identities are counted here and made system-unique by the process ID in their high
// bits.
std::atomic_uint64_t NextFlow{1};

uint64_t ProcessId = 0;

// Whether this process is traced for its messages; see traceCapturing.
std::atomic_bool Capturing{false};

struct Buffer {
  uint8_t *bytes = nullptr;
  size_t used = 0;

  // Per-thread block sequence number, so the host can detect a lost line instead of joining its
  // neighbors.
  uint64_t sequence = 0;

  uint64_t thread = 0;
  bool named = false;

  // Records dropped because they arrived during a flush. Reported, since an unreported gap looks
  // like a quiet period.
  uint64_t dropped = 0;
};

// Trivially destructible, so no thread-exit registration is needed and nothing depends on
// __cxa_thread_atexit. The cost is losing the tail of a thread that exits without flushing, which
// is why traceFlush should be called at the end of a measurement.
thread_local Buffer *Current = nullptr;
thread_local bool Flushing = false;

// The thread's current flow; see traceFlow. Kept apart from the buffer, since it is carried whether
// or not anything is traced.
thread_local uint64_t CurrentFlow = 0;

// Whether the thread has recorded a message since it last flushed; see traceQuietDeadline.
thread_local bool Captured = false;

uint64_t nowMicroseconds() {
  uint64_t nanoseconds = 0;
  if (clockGet(Clock::kMonotonic, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return nanoseconds / 1000;
}

void initialize() {
  // Set before parsing, so anything reached from here (an allocation, a system call wrapper) cannot
  // recurse and read the sentinel again.
  Categories.store(0, std::memory_order_relaxed);

  ObjectInfo self;
  if (objectInfo(kCurrentProcess, &self) == SystemCallError::kSuccess) {
    ProcessId = self.id;
  }

  uint64_t categories = 0;
  if (const char *requested = getenv("DESKTOP_TRACE")) {
    categories = traceParseCategories(requested);
  }

  // A program traced for its messages records its own whatever the boot permits, since they are its
  // own data.
  const char *messages = getenv("DESKTOP_TRACE_MESSAGES");
  if (messages && *messages && strcmp(messages, "0")) {
    Capturing.store(true, std::memory_order_relaxed);
    categories |= traceCategoryBit(TraceCategory::kMessages);
  }

  Categories.store(categories, std::memory_order_relaxed);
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

  // Once per thread rather than per record, since it is a system call and a record costing a trap
  // would measure the trap.
  ObjectInfo self;
  if (objectInfo(kCurrentThread, &self) == SystemCallError::kSuccess) {
    made->thread = self.id;
  }

  Current = made;
  return made;
}

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Encodes `length` bytes and returns the number of characters written. `into` needs four characters
// per three bytes, rounded up.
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

// The end of a block starting at `at`: as many whole records as fit, never a partial one.
//
// Splitting at a fixed length would make every record after a lost line unreadable, which is common
// on a shared console. A block holds the largest record, so this always makes progress.
size_t blockEnd(const uint8_t *bytes, size_t used, size_t at) {
  auto end = at;
  while (end < used) {
    auto span = traceRecordSpan(*reinterpret_cast<const TraceRecord *>(bytes + end));
    if (((end - at) + span) > kBlockBytes) {
      break;
    }

    end += span;
  }

  return (end > at) ? end : used;
}

// Writes one line to the port in one debugWrite call, which everything above depends on (see
// kBlockBytes).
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

// Reserves room for one record, its name and its values, and writes them. Returns whether the
// record was kept.
//
// The caller supplies the timestamp because the flush must record when it started, which it can
// only do after finishing.
//
// `raw` is data written as it is rather than as values, for a kMessage, cut to kMaxTraceMessageData
// and carried with no name.
bool reserve(Buffer *held, uint64_t timestamp, TraceKind kind, TraceCategory category,
             const char *name, uint64_t argument, const uint64_t *values = nullptr,
             size_t count = 0, const void *raw = nullptr, size_t rawLength = 0) {
  size_t nameLength = (name && !raw) ? strlen(name) : 0;
  auto longest = count ? kMaxTraceValuedNameLength : kMaxTraceNameLength;
  if (nameLength > longest) {
    nameLength = longest;
  }

  if (count > kMaxTraceValues) {
    count = kMaxTraceValues;
  }
  if (raw) {
    count = 0;
  }
  if (rawLength > kMaxTraceMessageData) {
    rawLength = kMaxTraceMessageData;
  }
  auto dataLength = raw ? rawLength : traceEncodeValues(values, count, nullptr);

  // Padded so the next record is aligned, letting the host walk a block without explicit offsets.
  auto span = traceRecordSpan(nameLength, dataLength);

  if ((held->used + span) > kBufferBytes) {
    traceFlush();

    // A flush that could not run (one is already in progress on this thread) leaves the buffer
    // full, and the record is dropped.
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
  record->dataLength = static_cast<uint16_t>(dataLength);
  record->reserved = 0;

  auto *into = held->bytes + held->used + sizeof(TraceRecord);
  if (nameLength) {
    memcpy(into, name, nameLength);
  }

  if (raw) {
    memcpy(into + nameLength, raw, rawLength);
  } else {
    traceEncodeValues(values, count, into + nameLength);
  }

  // Padding is zeroed so identical work produces identical bytes and traces can be compared.
  auto written = nameLength + dataLength;
  memset(into + written, 0, span - sizeof(TraceRecord) - written);

  held->used += span;
  return true;
}

// The buffer to record into, with the records that must come first already in it, or null when
// nothing can be recorded now. `now` is the time they are given.
Buffer *prepare(TraceCategory category, uint64_t now) {
  auto *held = buffer();
  if (!held) {
    return nullptr;
  }

  // A record made while this thread flushes would write into the buffer being read, so it is
  // counted and reported instead. Nothing in this file traces, but the RPC and system call layers a
  // flush goes through do.
  if (Flushing) {
    ++held->dropped;
    return nullptr;
  }

  // Once per thread, so the host can label a track by name.
  if (!held->named) {
    held->named = true;
    const auto *tag = logTag();
    reserve(held, now, TraceKind::kProcess, category, tag ? tag : "?", ProcessId);
  }

  // A report that does not fit keeps the count for the next, without counting itself.
  if (held->dropped) {
    auto lost = held->dropped;
    held->dropped = 0;
    if (!reserve(held, now, TraceKind::kDrop, category, "dropped", lost)) {
      held->dropped = lost;
    }
  }

  return held;
}

void record(TraceKind kind, TraceCategory category, const char *name, uint64_t argument,
            const uint64_t *values = nullptr, size_t count = 0) {
  auto now = nowMicroseconds();
  if (auto *held = prepare(category, now)) {
    reserve(held, now, kind, category, name, argument, values, count);
  }
}

} // namespace

bool traceEnabled(TraceCategory category) {
  return (categoriesNow() & traceCategoryBit(category)) != 0;
}

uint64_t traceCategories() { return categoriesNow(); }

void traceSetCategories(uint64_t categories) {
  // Read first, so setting categories before anything has traced does not lose the process ID
  // initialize() collects.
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
        // Unknown names are ignored rather than rejected: a newer category should not stop an older
        // program starting, and a misspelling that traces nothing is better than one that fails to
        // boot.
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

// The process ID in the high bits and a counter in the low bits, so processes cannot collide and a
// reader can pair a flow's ends without knowing who talks to whom.
//
// The process ID keeps below bit 63, which marks a flow traced for its messages.
uint64_t mintIdentity() {
  return ((ProcessId & 0x7fffff) << 40) |
         (NextFlow.fetch_add(1, std::memory_order_relaxed) & 0xffffffffff);
}

// A hop's values: its detail, when it has one, then anything after it.
size_t hopValues(uint64_t detail, uint64_t span, uint64_t *into) {
  size_t count = 0;
  if (detail || span) {
    into[count++] = detail;
  }
  if (span) {
    into[count++] = span;
  }
  return count;
}

} // namespace

uint64_t traceFlow() { return CurrentFlow; }

void traceSetFlow(uint64_t flow) { CurrentFlow = flow; }

uint64_t traceNewFlow() {
  // Read first, for the process ID initialize() collects.
  categoriesNow();
  auto flow = mintIdentity();
  if (Capturing.load(std::memory_order_relaxed)) {
    flow |= kTraceFlowCaptured;
  }
  return flow;
}

bool traceCapturing() {
  categoriesNow();
  return Capturing.load(std::memory_order_relaxed);
}

void traceSetCapturing(bool capturing) {
  // Read first, so the environment read later cannot undo this.
  categoriesNow();
  Capturing.store(capturing, std::memory_order_relaxed);
}

bool traceCaptures(uint64_t flow) {
  if (!(categoriesNow() & traceCategoryBit(TraceCategory::kMessages))) {
    return false;
  }

  return (flow & kTraceFlowCaptured) || Capturing.load(std::memory_order_relaxed);
}

void traceMessage(uint64_t flow, const void *data, size_t length, uint64_t timestamp) {
  auto now = timestamp ? timestamp : nowMicroseconds();
  auto *held = prepare(TraceCategory::kMessages, now);
  if (!held || !reserve(held, now, TraceKind::kMessage, TraceCategory::kMessages, nullptr, flow,
                        nullptr, 0, data, length)) {
    return;
  }

  // A traced program writes each message out as it records it, as strace prints each call: one
  // that leaves through _exit, as toybox's commands do, or crashes keeps every record, and nothing
  // waits for it to go quiet. The report leaves the flushes out of its round trips. Services
  // following its flows write theirs once quiet; see traceQuietDeadline.
  if (Capturing.load(std::memory_order_relaxed)) {
    traceFlush();
  } else {
    Captured = true;
  }
}

uint64_t traceQuietDeadline() {
  // Long enough to outlast most traced round trips, so a caller waiting for an answer flushes after
  // it rather than during it.
  constexpr uint64_t kQuietNanoseconds = 20'000'000;

  uint64_t now = 0;
  if (!Captured || (clockGet(Clock::kMonotonic, &now) != SystemCallError::kSuccess)) {
    return kDeadlineNever;
  }
  return now + kQuietNanoseconds;
}

void traceFlowOut(TraceCategory category, const char *name, uint64_t flow, uint64_t detail) {
  if (flow && traceEnabled(category)) {
    uint64_t values[2];
    record(TraceKind::kFlowOut, category, name, flow, values, hopValues(detail, 0, values));
  }
}

void traceFlowIn(TraceCategory category, const char *name, uint64_t flow, uint64_t detail) {
  if (flow && traceEnabled(category)) {
    uint64_t values[2];
    record(TraceKind::kFlowIn, category, name, flow, values, hopValues(detail, 0, values));
  }
}

uint64_t traceAsyncBegin(TraceCategory category, const char *name) {
  if (!traceEnabled(category)) {
    return 0;
  }

  auto span = mintIdentity();
  record(TraceKind::kAsyncBegin, category, name, span);
  return span;
}

uint64_t traceAsyncSend(TraceCategory category, const char *name, uint64_t flow, uint64_t detail) {
  if (!traceEnabled(category)) {
    return 0;
  }

  auto span = mintIdentity();
  auto now = nowMicroseconds();
  auto *held = prepare(category, now);
  if (!held) {
    return span;
  }

  reserve(held, now, TraceKind::kAsyncBegin, category, name, span);
  if (flow) {
    uint64_t values[2];
    reserve(held, now, TraceKind::kFlowOut, category, name, flow, values,
            hopValues(detail, span, values));
  }

  return span;
}

void traceInterval(TraceCategory category, const char *name, uint64_t start, uint64_t end) {
  if (!traceEnabled(category) || (end < start)) {
    return;
  }

  // The begin carries when it was recorded, which marks it as recorded late: a reader sorting by
  // time would otherwise take it as starting inside whatever this thread was doing at `start`.
  auto span = mintIdentity();
  auto now = nowMicroseconds();
  auto *held = prepare(category, now);
  if (held) {
    reserve(held, start, TraceKind::kAsyncBegin, category, name, span, &now, 1);
    reserve(held, end, TraceKind::kAsyncEnd, category, name, span);
  }
}

void traceAsyncEnd(TraceCategory category, const char *name, uint64_t span) {
  // Zero is what an open returned while the category was off. Checking here saves callers from
  // checking.
  if (span && traceEnabled(category)) {
    record(TraceKind::kAsyncEnd, category, name, span);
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
  Captured = false;

  // A flush is expensive and happens mid-measurement, so it is recorded as its own span. Otherwise
  // the gap would be charged to whichever span contained it.
  auto finished = nowMicroseconds();
  reserve(held, started, TraceKind::kBegin, TraceCategory::kApp, "traceFlush", 0);
  reserve(held, finished, TraceKind::kEnd, TraceCategory::kApp, "traceFlush", 0);
}
} // namespace desktop::base
