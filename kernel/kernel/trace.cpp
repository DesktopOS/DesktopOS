/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Tracing
 *   Desktop Kernel Core Component
 **********************************************************/
#include <atomic>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/trace.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <vector>

// See library/trace.md, and kernel/include/kernel/trace.h for what is different about this half.
namespace desktop::kernel {
namespace {

// Per processor, and large, because nothing on a trace path may flush: the buffers drain only when
// asked, so what they hold has to cover the whole of whatever is being measured. Thirty-two
// thousand scheduling records apiece, which is minutes of an idle machine and seconds of a busy
// one -- so a whole boot traced end to end will drop, and says so. Scoping tracing to what is being
// measured is what avoids that; see traceControl.
constexpr size_t kBufferBytes = 1024 * 1024;

// As in the user-mode half: one line is one debugWrite, sized so the port's lock is held briefly.
constexpr size_t kBlockBytes = 768;

std::atomic_uint64_t Categories{0};

// What this half actually produces. A request naming only categories a program emits -- loader,
// rpc, app -- needs no buffers here, and allocating a megabyte a processor for records that will
// never be written is a cost somebody would have to explain.
constexpr uint64_t kKernelCategories = traceCategoryBit(TraceCategory::kSched) |
                                       traceCategoryBit(TraceCategory::kPager) |
                                       traceCategoryBit(TraceCategory::kCompress);

struct Buffer {
  uint8_t *bytes;
  size_t used;
  uint64_t sequence;
  uint64_t dropped;
  bool named;
};

// Allocated once, on the first request to trace anything, and kept afterwards. Turning tracing off
// and on again is a thing somebody does repeatedly while investigating, and freeing these in
// between would be churn for no gain.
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

// Appends one record. The caller has already raised, so nothing on this processor can interrupt
// into the same buffer.
void append(Buffer &into, TraceKind kind, TraceCategory category, const char *name, uint64_t thread,
            uint64_t argument, uint64_t timestamp) {
  size_t nameLength = name ? strlen(name) : 0;
  if (nameLength > kMaxTraceNameLength) {
    nameLength = kMaxTraceNameLength;
  }

  auto span = (sizeof(TraceRecord) + nameLength + 7) & ~size_t{7};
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

  // The one field the kernel can fill in and a program cannot, and the reason a switch record means
  // anything: it says which processor the thread went onto.
  record->processor = static_cast<uint8_t>(currentPcb()->number);
  record->nameLength = static_cast<uint8_t>(nameLength);
  record->reserved = 0;

  auto *into_ = into.bytes + into.used + sizeof(TraceRecord);
  if (nameLength) {
    memcpy(into_, name, nameLength);
  }

  memset(into_ + nameLength, 0, span - sizeof(TraceRecord) - nameLength);
  into.used += span;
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

void writeBlock(Buffer &held, unsigned processor, const uint8_t *from, size_t length) {
  char line[64 + (((kBlockBytes + 2) / 3) * 4) + 2];

  // The kernel is identity zero, and its streams are per processor rather than per thread. What the
  // second field names is a stream and not a thread; the records inside carry the real one.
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
                 uint64_t argument, uint64_t timestamp) {
  auto *buffers = Buffers;
  if (!buffers) {
    return;
  }

  // Raised so that an interrupt on this processor cannot land in the middle of an append to the
  // same buffer. kHigh for the reason the debug port's lock uses it: a trace point is reachable
  // from every level there is, the scheduler's included.
  InterruptProtection::Region protection(Irql::kHigh);

  auto processor = currentPcb()->number;
  if (processor >= buffers->size()) {
    return;
  }

  auto &held = (*buffers)[processor];

  // Once per buffer, so the host has a name for the track rather than a number.
  if (!held.named) {
    held.named = true;
    append(held, TraceKind::kProcess, category, "Kernel", 0, 0, timestamp);
  }

  if (held.dropped) {
    auto lost = held.dropped;
    held.dropped = 0;
    append(held, TraceKind::kDrop, category, "dropped", 0, lost, timestamp);
  }

  append(held, kind, category, name, thread, argument, timestamp);
}

SystemCallError traceSetCategories(uint64_t categories, uint64_t *previous) {
  categories &= kTraceAllCategories;

  if ((categories & kKernelCategories) && !Buffers) {
    // At passive level and from the system call only, which is what makes allocating here allowed.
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

    // Published only once every buffer exists, so a trace point that runs between the two cannot
    // see a half-built vector.
    Buffers = made;
  }

  auto was = Categories.exchange(categories, std::memory_order_relaxed);
  if (previous) {
    *previous = was;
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

    // Taken away from the trace points under protection, so that what is written out is a buffer
    // nothing is still appending to. The write itself is outside, because it takes the port's lock
    // and would otherwise be done at high level for the whole of a long transfer.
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

    // Now that there is room. A drop is otherwise reported by the next record to be appended, and a
    // buffer that filled and stayed full has no next record -- so the count of what a run lost
    // would be the one thing the run failed to mention.
    InterruptProtection::Region protection(Irql::kHigh);
    if (held.dropped) {
      auto lost = held.dropped;
      held.dropped = 0;
      append(held, TraceKind::kDrop, TraceCategory::kSched, "dropped", 0, lost, 0);
    }
  }
}
} // namespace desktop::kernel
