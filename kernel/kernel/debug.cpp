/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel debug port
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/pageset.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

// Debug output common to all boards. Each machine only supplies machineDebugPut.
namespace desktop {

namespace {
// Not a kernel::Spinlock: a global one has a dynamic initializer, and the first DbgPrintf runs
// before _init (the same window kernel/runtime/interop.cpp guards dl_iterate_phdr against). This is
// zero-initialized by the loader and needs no constructor.
std::atomic<bool> PortBusy;

// Long enough that an uncontended processor never reaches it, short enough that a stuck holder
// costs a pause rather than the log. When the budget runs out, the write proceeds anyway: a
// processor that faulted while holding this must not silence every other processor.
constexpr unsigned kSpinBudget = 1u << 20;

// Raises the level before taking the flag, so this processor cannot be interrupted by something
// that wants the same port. kHigh rather than kDevice because debug writes happen at every level,
// including the timer and IPI vectors.
class PortLock {
public:
  PortLock() : previousIrql_(kernel::InterruptProtection::raise(kernel::Irql::kHigh)) {
    for (unsigned spins = 0; spins < kSpinBudget; ++spins) {
      bool idle = false;
      if (PortBusy.compare_exchange_weak(idle, true, std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
        held_ = true;
        return;
      }

      kernel::cpuRelax();
    }
  }

  ~PortLock() {
    if (held_) {
      PortBusy.store(false, std::memory_order_release);
    }

    kernel::InterruptProtection::lower(previousIrql_);
  }

private:
  kernel::Irql previousIrql_;
  bool held_ = false;
};

// The most recent text written, for debugLogRead. A byte's position counts every byte kept since
// boot, so its place in the ring is its position modulo the ring's size.
constexpr size_t kLogRingSize = 1u << 20;

// Where the text is kept until debugKeepLog moves it into memory a reset leaves alone, and for good
// on a machine that has none. Zero-initialized by the loader, like PortBusy, so the first write
// needs no constructor.
char EarlyRing[kLogRingSize];
uint64_t EarlyWritten;

// The ring debugWrite and panicWrite add to, and the count of bytes written to it. Changed under
// PortLock, once.
char *Ring = EarlyRing;
uint64_t *Written = &EarlyWritten;

// The kept log's first page, which says what its ring holds, so the next boot can tell text from
// whatever else a reset leaves in memory. The ring follows it.
struct KeptLogHeader {
  uint64_t magic;
  uint64_t ringSize;
  uint64_t written;
};

// "DTOPLOG1", little endian. The digit changes with the layout.
constexpr uint64_t kKeptLogMagic = 0x31474f4c504f5444;
constexpr size_t kKeptLogHeaderSize = 0x1000;

// Null until debugKeepLog.
KeptLogHeader *KeptHeader;

// What the last boot left in the kept log, oldest byte first. Kept for the boot, for the Logger to
// read whenever it asks.
kernel::PagesetRef PreviousLog;
size_t PreviousLogLength;

void keep(char c) { Ring[(*Written)++ % kLogRingSize] = c; }

// What a page of the kept log held when it held no log, which says what became of it: memory the
// firmware cleared reads as zeros, a memory test leaves a byte repeated, a reset that lost the
// contents leaves noise with about half its bits set, and firmware that used the pages leaves its
// own data.
struct PageContents {
  enum class Kind { kZeros, kRepeated, kText, kOther };

  Kind kind;
  uint8_t byte;
  uint64_t ones;
};

PageContents classifyPage(const uint8_t *page) {
  bool repeated = true;
  size_t printable = 0;
  uint64_t ones = 0;
  for (size_t i = 0; i < kernel::kPageSize; ++i) {
    auto c = page[i];
    repeated = repeated && (c == page[0]);
    printable += ((c >= 0x20) && (c < 0x7f)) || (c == '\n') || (c == '\r') || (c == '\t');
    ones += std::popcount(c);
  }

  if (repeated) {
    return {page[0] ? PageContents::Kind::kRepeated : PageContents::Kind::kZeros, page[0], ones};
  }
  if (printable * 10 >= kernel::kPageSize * 9) {
    return {PageContents::Kind::kText, 0, ones};
  }
  return {PageContents::Kind::kOther, 0, ones};
}

// Describes `region` as runs of pages alike, the first few of them, into `text`.
void describeContents(const uint8_t *region, size_t size, char *text, size_t capacity) {
  constexpr unsigned kMostRuns = 8;
  size_t used = 0;
  unsigned runs = 0;
  auto add = [&](const PageContents &run, size_t pages) {
    if (runs++ >= kMostRuns || used >= capacity) {
      return;
    }

    auto *at = text + used;
    auto room = capacity - used;
    const char *separator = (runs > 1) ? ", " : "";
    const char *unit = (pages == 1) ? "page" : "pages";
    int length = 0;
    switch (run.kind) {
    case PageContents::Kind::kZeros:
      length = snprintf(at, room, "%s%zu %s of zeros", separator, pages, unit);
      break;
    case PageContents::Kind::kRepeated:
      length = snprintf(at, room, "%s%zu %s of %02x repeated", separator, pages, unit, run.byte);
      break;
    case PageContents::Kind::kText:
      length = snprintf(at, room, "%s%zu %s of text", separator, pages, unit);
      break;
    case PageContents::Kind::kOther:
      length = snprintf(
          at, room, "%s%zu %s of data with %llu%% of bits set", separator, pages, unit,
          static_cast<unsigned long long>(run.ones * 100 / (pages * kernel::kPageSize * 8)));
      break;
    }
    used += std::min<size_t>(std::max(length, 0), room);
  };

  PageContents run{};
  size_t pages = 0;
  for (size_t offset = 0; offset + kernel::kPageSize <= size; offset += kernel::kPageSize) {
    auto page = classifyPage(region + offset);
    if (pages && (page.kind == run.kind) && (page.byte == run.byte)) {
      run.ones += page.ones;
      ++pages;
      continue;
    }

    if (pages) {
      add(run, pages);
    }
    run = page;
    pages = 1;
  }
  if (pages) {
    add(run, pages);
  }

  if (runs > kMostRuns && used < capacity) {
    snprintf(text + used, capacity - used, ", and %u more runs", runs - kMostRuns);
  }
}

// Writes the ring bytes from `first` to the newest, and the count, out to memory, so a reset that
// follows finds them. Every write does this rather than waiting for a reset to ask, since a hang
// gives no warning.
void writeBackKept(uint64_t first) {
  if (!KeptHeader) {
    return;
  }

  auto last = *Written;
  if (last != first) {
    auto count = std::min<uint64_t>(last - first, kLogRingSize);
    auto start = static_cast<size_t>((last - count) % kLogRingSize);
    auto run = std::min<size_t>(count, kLogRingSize - start);
    kernel::writeBackToMemory(Ring + start, run);
    if (run < count) {
      kernel::writeBackToMemory(Ring, count - run);
    }
  }

  kernel::writeBackToMemory(&KeptHeader->written, sizeof(KeptHeader->written));
}

// Everything written so far moves across at the same positions, so a reader's position carries on.
// The header is invalid while that happens, in case the copy is cut short.
void moveRing(KeptLogHeader *header, char *ring) {
  PortLock lock;
  header->magic = 0;
  kernel::writeBackToMemory(&header->magic, sizeof(header->magic));

  auto count = static_cast<size_t>(std::min<uint64_t>(EarlyWritten, kLogRingSize));
  for (auto at = EarlyWritten - count; at < EarlyWritten; ++at) {
    ring[at % kLogRingSize] = EarlyRing[at % kLogRingSize];
  }

  header->ringSize = kLogRingSize;
  header->written = EarlyWritten;
  kernel::writeBackToMemory(header, kKeptLogHeaderSize + kLogRingSize);
  header->magic = kKeptLogMagic;
  kernel::writeBackToMemory(&header->magic, sizeof(header->magic));

  Ring = ring;
  Written = &header->written;
  KeptHeader = header;
}
} // namespace

// A bare newline is sent as carriage return plus newline, so a terminal on the other end of the
// port does not see a line feed with the column unchanged.
//
// The whole buffer is written under one lock. Everything the system logs passes through here
// (kernel printf, DbgPrintf, ACPICA, and user-space log lines via the debugWrite system call), so
// this keeps processors from interleaving mid-character.
void debugWrite(const char *buffer, size_t length) {
  PortLock lock;
  auto first = *Written;

  for (size_t i = 0; i < length; i++) {
    if (kernel::PanicInProgress.load(std::memory_order_relaxed)) {
      break;
    }

    keep(buffer[i]);

    if ((buffer[i] == '\n') && (!i || (buffer[i - 1] != '\r'))) {
      kernel::machineDebugPut('\r');
    }

    kernel::machineDebugPut(buffer[i]);

    // The same lock covers the console, keeping processors from interleaving mid-glyph as well.
    // Does nothing on a machine without a console.
    kernel::consolePut(buffer[i]);
  }

  writeBackKept(first);
}

size_t debugLogCopy(uint64_t position, char *buffer, size_t capacity, uint64_t &start) {
  PortLock lock;

  auto written = *Written;
  auto oldest = (written > kLogRingSize) ? (written - kLogRingSize) : 0;
  start = std::max(position, oldest);
  if (start >= written) {
    start = written;
    return 0;
  }

  auto count = static_cast<size_t>(std::min<uint64_t>(capacity, written - start));
  for (size_t i = 0; i < count; ++i) {
    buffer[i] = Ring[(start + i) % kLogRingSize];
  }

  return count;
}

void debugKeepLog(void *region, size_t size) {
  if (size < kKeptLogHeaderSize + kLogRingSize) {
    return;
  }

  auto *header = static_cast<KeptLogHeader *>(region);
  auto *ring = static_cast<char *>(region) + kKeptLogHeaderSize;

  // The last boot's text, if these pages hold any: after a cold start or on a machine that clears
  // memory, the header is whatever the memory came up as, and does not match. Then what the pages
  // do hold is described instead, before this boot's text replaces it.
  char contents[320] = {};
  uint64_t headerWords[2] = {header->magic, header->ringSize};
  if ((header->magic == kKeptLogMagic) && (header->ringSize == kLogRingSize) && header->written) {
    auto count = static_cast<size_t>(std::min<uint64_t>(header->written, kLogRingSize));
    auto oldest = header->written - count;
    try {
      auto pageset = kernel::Pageset::createContiguous(count, kernel::kNoAddressLimit);
      auto *into = static_cast<char *>(kernel::physicalAddressToVirtual(pageset->address()));
      for (size_t i = 0; i < count; ++i) {
        into[i] = ring[(oldest + i) % kLogRingSize];
      }

      PreviousLog = std::move(pageset);
      PreviousLogLength = count;
    } catch (...) {
      // Booting without the last boot's text is better than not booting.
    }
  } else {
    describeContents(static_cast<const uint8_t *>(region), kKeptLogHeaderSize + kLogRingSize,
                     contents, sizeof(contents));
  }

  moveRing(header, ring);

  if (contents[0]) {
    printf("Kept log: no text from the last boot. The header read %016llx %016llx, and the pages "
           "held %s.\n",
           static_cast<unsigned long long>(headerWords[0]),
           static_cast<unsigned long long>(headerWords[1]), contents);
  } else if (PreviousLog) {
    printf("Kept log: %zu bytes from the last boot.\n", PreviousLogLength);
  }
}

kernel::PagesetRef debugPreviousLog(size_t &length) {
  length = PreviousLogLength;
  return PreviousLog;
}

// Takes no lock and reads no state, since the machine may be in any condition by now. Writes to the
// framebuffer console as well as the port, whether or not a display driver owns the display: there
// is no user space left by the time a panic runs, and on machines whose debug port goes nowhere the
// screen is the only reader.
//
// Kept in the ring as well, without its lock, so the next boot can read why this one stopped. A
// processor still writing a line of its own can interleave a few characters with it.
void panicWrite(const char *message) {
  auto first = *Written;
  kernel::machineDebugPut('\r');
  kernel::machineDebugPut('\n');
  keep('\n');

  for (; *message; ++message) {
    // Straight to the port rather than through debugWrite, whose lock may be in any state by now.
    // consolePut follows the same rule.
    if (*message == '\n') {
      kernel::machineDebugPut('\r');
    }

    keep(*message);
    kernel::machineDebugPut(*message);
    kernel::consolePut(*message);
  }

  writeBackKept(first);
}

namespace {
// Formats one line after `prefix` and writes it with one debugWrite, so the line is the unit the
// lock protects.
void writeLine(const char *prefix, const char *text, va_list args) {
  char message[256];
  size_t used = 0;
  auto count = snprintf(message, countof(message), "%s", prefix);
  if (count > 0) {
    used = std::min(static_cast<size_t>(count), countof(message) - 1);
  }

  count = vsnprintf(message + used, countof(message) - used, text, args);
  if (count > 0) {
    used = std::min(used + static_cast<size_t>(count), countof(message) - 1);
  }

  message[used] = '\n';
  debugWrite(message, used + 1);
}
} // namespace

void reportPrintf(const char *text, ...) {
  va_list args;
  va_start(args, text);
  writeLine("", text, args);
  va_end(args);
}

#ifdef DBG

void debugPrintf(const char *filename, int line, const char *text, ...) {
  // No processor number in the prefix, even though it would help with several processors sharing
  // the port. Finding the caller's processor reads %gs:0, which an application processor has not
  // programmed until well into its bring-up, so logging would fault exactly when it is most needed.
  // debugWrite's lock keeps lines separate.
  char prefix[128];
  snprintf(prefix, countof(prefix), "%s <%d>: ", filename, line);

  va_list args;
  va_start(args, text);
  writeLine(prefix, text, args);
  va_end(args);
}

#else // DBG

// Still defined with DBG off (DbgPrintf compiles away at its call sites instead). The port itself
// is always present: user-space log lines and panics reach it in every build.
void debugPrintf(const char *filename, int line, const char *text, ...) {}

#endif
} // namespace desktop
