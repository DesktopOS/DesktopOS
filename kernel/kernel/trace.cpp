/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing
 *   Desktop Kernel Core Component
 **********************************************************/
#include <atomic>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>
#include <kernel/trace.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <vector>

// See library/trace.md, and kernel/include/kernel/trace.h for how this half differs.
namespace desktop::kernel {
namespace {

// Per-processor buffer size. Large because nothing on a trace path may flush: buffers drain only on
// request, so they must hold everything being measured. 32K scheduling records each, which is
// minutes of an idle machine and seconds of a busy one, so tracing a whole boot will drop records
// (and report it). Enable tracing only around what is being measured; see traceControl.
constexpr size_t kBufferBytes = 1024 * 1024;

// As in the user-mode half: one line is one debugWrite, sized so the port's lock is held briefly.
constexpr size_t kBlockBytes = 768;
static_assert(kBlockBytes >= kMaxTraceRecordSpan, "a block must hold the largest record");

std::atomic_uint64_t Categories{0};

// Categories this half produces. A request naming only user-mode categories (loader, rpc, app)
// needs no buffers here, so no megabyte per processor is allocated for it.
constexpr uint64_t kKernelCategories =
    traceCategoryBit(TraceCategory::kSched) | traceCategoryBit(TraceCategory::kPager) |
    traceCategoryBit(TraceCategory::kCompress) | traceCategoryBit(TraceCategory::kPower) |
    traceCategoryBit(TraceCategory::kSample);

// What one processor records into, and a spare it drains from. Records go only into `bytes`, by
// the processor that owns it, with interrupts held off. Draining asks every processor to swap its
// two (see swap()), which is atomic with its appends, and reads the spare, which nothing appends
// to, at passive level and as slowly as the reader likes.
struct Buffer {
  uint8_t *bytes;
  size_t used;
  uint64_t sequence;
  uint64_t dropped;
  bool named;

  // Made by the first drain. What it holds runs from `spareRead` to `spareUsed`.
  uint8_t *spare;
  size_t spareUsed;
  size_t spareRead;
};

// Held by whoever drains, so the spares are read by one at a time and swapped only once empty.
std::atomic_bool Draining{false};

// Allocated on the first trace request and kept, since tracing is often toggled repeatedly during
// an investigation.
std::vector<Buffer> *Buffers = nullptr;

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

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

// Appends one record, or returns false if the buffer has no room for it, which the caller counts.
// The caller has already raised the level, so nothing on this processor can interrupt into the same
// buffer.
bool append(Buffer &into, TraceKind kind, TraceCategory category, const char *name, uint64_t thread,
            uint64_t argument, uint64_t timestamp, const uint64_t *values = nullptr,
            size_t count = 0) {
  size_t nameLength = name ? strlen(name) : 0;
  auto longest = count ? kMaxTraceValuedNameLength : kMaxTraceNameLength;
  if (nameLength > longest) {
    nameLength = longest;
  }

  // Measured before being written in place, since the record's length depends on it.
  if (count > kMaxTraceValues) {
    count = kMaxTraceValues;
  }
  auto dataLength = traceEncodeValues(values, count, nullptr);

  auto span = traceRecordSpan(nameLength, dataLength);
  if ((into.used + span) > kBufferBytes) {
    return false;
  }

  auto *record = reinterpret_cast<TraceRecord *>(into.bytes + into.used);
  record->timestamp = timestamp ? timestamp : getMonotonicTicks();
  record->thread = thread;
  record->argument = argument;
  record->kind = kind;
  record->category = category;

  // The field only the kernel can fill in, which makes switch records meaningful: the processor the
  // thread moved onto.
  record->processor = static_cast<uint8_t>(currentPcb()->number);
  record->nameLength = static_cast<uint8_t>(nameLength);
  record->dataLength = static_cast<uint16_t>(dataLength);
  record->reserved = 0;

  auto *into_ = into.bytes + into.used + sizeof(TraceRecord);
  if (nameLength) {
    memcpy(into_, name, nameLength);
  }

  traceEncodeValues(values, count, into_ + nameLength);

  auto written = nameLength + dataLength;
  memset(into_ + written, 0, span - sizeof(TraceRecord) - written);
  into.used += span;
  return true;
}

// Reports the records dropped since the last report, once the buffer has room to say so. Until then
// the count goes on growing, and a report that does not fit is not itself counted.
void reportDrops(Buffer &held, TraceCategory category, uint64_t timestamp) {
  if (held.dropped &&
      append(held, TraceKind::kDrop, category, "dropped", 0, held.dropped, timestamp)) {
    held.dropped = 0;
  }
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

// The longest line a block makes.
constexpr size_t kLineBytes = 64 + (((kBlockBytes + 2) / 3) * 4) + 2;

// One block as a line: the kernel is process ID zero, with per-processor rather than per-thread
// streams. The second field names a stream; the records carry the actual thread. Zero if it would
// not fit, which a block never does.
size_t formatBlock(const Buffer &held, unsigned processor, const uint8_t *from, size_t length,
                   char *line) {
  auto used = snprintf(line, kLineBytes, "%s0 %u %llu ", kTraceLinePrefix, processor,
                       static_cast<unsigned long long>(held.sequence));
  if ((used < 0) || (static_cast<size_t>(used) >= kLineBytes)) {
    return 0;
  }

  auto at = static_cast<size_t>(used);
  at += encodeBase64(from, length, line + at);
  line[at++] = '\n';
  return at;
}

// Run on every processor by ipiCall: the records so far become the spare's, and recording goes on
// into what the spare was. At IPI level, below what an append raises to, so never in the middle of
// one.
void swap(void *) {
  auto *buffers = Buffers;
  auto processor = currentPcb()->number;
  if (!buffers || (processor >= buffers->size())) {
    return;
  }

  InterruptProtection::Region protection(Irql::kHigh);
  auto &held = (*buffers)[processor];
  auto *drained = held.bytes;
  held.bytes = held.spare;
  held.spare = drained;
  held.spareUsed = held.used;
  held.spareRead = 0;
  held.used = 0;

  // Losses are reported in the next records, which need room to be; this is the first room.
  reportDrops(held, TraceCategory::kSched, 0);
}

// Hands `sink` each line of what the processors have recorded, oldest first for each, until it
// refuses one, which stays for the next drain. Swaps at most once, so a drain ends with what was
// recorded before it started even while recording goes on. False only if the spares could not be
// made.
template <typename Sink> bool drain(Sink &&sink) {
  auto *buffers = Buffers;
  if (!buffers) {
    return true;
  }

  // Waited for rather than refused: a drain is a reader's call or a test's flush, and both want
  // what is recorded.
  auto expected = false;
  while (!Draining.compare_exchange_weak(expected, true, std::memory_order_acquire)) {
    expected = false;
    cpuRelax();
  }

  auto ok = true;
  for (auto &held : *buffers) {
    if (!held.spare) {
      held.spare = new (std::nothrow) uint8_t[kBufferBytes];
      ok = ok && held.spare;
    }
  }

  for (auto swapped = false; ok;) {
    for (unsigned processor = 0; processor < buffers->size(); ++processor) {
      auto &held = (*buffers)[processor];
      while (held.spareRead < held.spareUsed) {
        auto end = blockEnd(held.spare, held.spareUsed, held.spareRead);
        char line[kLineBytes];
        auto length =
            formatBlock(held, processor, held.spare + held.spareRead, end - held.spareRead, line);
        if (length && !sink(line, length)) {
          Draining.store(false, std::memory_order_release);
          return true;
        }

        ++held.sequence;
        held.spareRead = end;
      }
    }

    if (swapped) {
      break;
    }

    ipiCall(swap);
    swapped = true;
  }

  Draining.store(false, std::memory_order_release);
  return ok;
}

} // namespace

bool traceEnabled(TraceCategory category) {
  return (Categories.load(std::memory_order_relaxed) & traceCategoryBit(category)) != 0;
}

void traceRecord(TraceKind kind, TraceCategory category, const char *name, uint64_t thread,
                 uint64_t argument, uint64_t timestamp, const uint64_t *values, size_t count) {
  auto *buffers = Buffers;
  if (!buffers) {
    return;
  }

  // Raised so an interrupt cannot land in the middle of an append to the same buffer. kHigh, like
  // the debug port's lock, because trace points are reachable at every level, including the
  // scheduler's.
  InterruptProtection::Region protection(Irql::kHigh);

  auto processor = currentPcb()->number;
  if (processor >= buffers->size()) {
    return;
  }

  auto &held = (*buffers)[processor];

  // Once per buffer, so the host shows the track by name rather than number.
  if (!held.named) {
    held.named = true;
    if (!append(held, TraceKind::kProcess, category, "Kernel", 0, 0, timestamp)) {
      ++held.dropped;
    }
  }

  reportDrops(held, category, timestamp);
  if (!append(held, kind, category, name, thread, argument, timestamp, values, count)) {
    ++held.dropped;
  }
}

void traceSpanRecord(TraceKind kind, TraceCategory category, const char *name) {
  auto *thread = currentThread();
  traceRecord(kind, category, name, thread ? thread->getId() : 0, 0, 0);
}

SystemCallError traceSetCategories(uint64_t categories, uint64_t *previous) {
  categories &= kTraceAllCategories;

  if ((categories & kKernelCategories) && !Buffers) {
    // Allocating is allowed here because this is only reached from the system call, at passive
    // level.
    auto made = new (std::nothrow) std::vector<Buffer>();
    if (!made) {
      return SystemCallError::kNoMemory;
    }

    for (uint_fast32_t index = 0; index < processorCount(); ++index) {
      auto *bytes = new (std::nothrow) uint8_t[kBufferBytes];
      if (!bytes) {
        for (auto &held : *made) {
          delete[] held.bytes;
        }

        delete made;
        return SystemCallError::kNoMemory;
      }

      made->push_back(Buffer{bytes, 0, 0, 0, false, nullptr, 0, 0});
    }

    // Published only once every buffer exists, so a trace point cannot see a half-built vector.
    Buffers = made;
  }

  auto was = Categories.exchange(categories, std::memory_order_relaxed);
  if (previous) {
    *previous = was;
  }

  // After the mask, so the processors armed find sampling on.
  auto sample = traceCategoryBit(TraceCategory::kSample);
  if ((categories & sample) && !(was & sample)) {
    startSampling();
  }

  return SystemCallError::kSuccess;
}

SystemCallError traceFlushAll() {
  // Each line written under the port's lock, outside any protection, since it would otherwise run
  // at high level for the whole transfer.
  auto ok = drain([](const char *line, size_t length) {
    debugWrite(line, length);
    return true;
  });
  return ok ? SystemCallError::kSuccess : SystemCallError::kNoMemory;
}

SystemCallError traceRead(char *into, size_t capacity, size_t &copied) {
  copied = 0;
  auto ok = drain([&](const char *line, size_t length) {
    if (length > capacity - copied) {
      return false;
    }

    memcpy(into + copied, line, length);
    copied += length;
    return true;
  });
  return ok ? SystemCallError::kSuccess : SystemCallError::kNoMemory;
}
} // namespace desktop::kernel
