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

struct Buffer {
  uint8_t *bytes;
  size_t used;
  uint64_t sequence;
  uint64_t dropped;
  bool named;
};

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

// Appends one record. The caller has already raised the level, so nothing on this processor can
// interrupt into the same buffer.
void append(Buffer &into, TraceKind kind, TraceCategory category, const char *name, uint64_t thread,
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
    ++into.dropped;
    return;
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

void writeBlock(Buffer &held, unsigned processor, const uint8_t *from, size_t length) {
  char line[64 + (((kBlockBytes + 2) / 3) * 4) + 2];

  // The kernel is process ID zero, with per-processor rather than per-thread streams. The second
  // field names a stream; the records carry the actual thread.
  auto used = snprintf(line, sizeof(line), "%s0 %u %llu ", kTraceLinePrefix, processor,
                       static_cast<unsigned long long>(held.sequence));
  if ((used < 0) || (static_cast<size_t>(used) >= sizeof(line))) {
    return;
  }

  auto at = static_cast<size_t>(used);
  at += encodeBase64(from, length, line + at);
  line[at++] = '\n';

  debugWrite(line, at);
  ++held.sequence;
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
    append(held, TraceKind::kProcess, category, "Kernel", 0, 0, timestamp);
  }

  if (held.dropped) {
    auto lost = held.dropped;
    held.dropped = 0;
    append(held, TraceKind::kDrop, category, "dropped", 0, lost, timestamp);
  }

  append(held, kind, category, name, thread, argument, timestamp, values, count);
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

      made->push_back(Buffer{bytes, 0, 0, 0, false});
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

void traceFlushAll() {
  auto *buffers = Buffers;
  if (!buffers) {
    return;
  }

  for (unsigned processor = 0; processor < buffers->size(); ++processor) {
    auto &held = (*buffers)[processor];

    // Taken from the trace points under protection, so nothing is appending to the buffer being
    // written. The write itself happens outside, since it takes the port's lock and would otherwise
    // run at high level for the whole transfer.
    size_t used = 0;
    {
      InterruptProtection::Region protection(Irql::kHigh);
      used = held.used;
      held.used = 0;
    }

    for (size_t at = 0; at < used;) {
      auto end = blockEnd(held.bytes, used, at);
      writeBlock(held, processor, held.bytes + at, end - at);
      at = end;
    }

    // Report drops now that there is room. Otherwise a drop is reported by the next appended
    // record, and a buffer that filled and stayed full has none, so the run's losses would go
    // unreported.
    InterruptProtection::Region protection(Irql::kHigh);
    if (held.dropped) {
      auto lost = held.dropped;
      held.dropped = 0;
      append(held, TraceKind::kDrop, TraceCategory::kSched, "dropped", 0, lost, 0);
    }
  }
}
} // namespace desktop::kernel
