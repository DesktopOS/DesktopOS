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
#include <cstdarg>
#include <cstdio>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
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

// The most recent text written, for debugLogRead. Written under PortLock; zero-initialized by the
// loader, like PortBusy, so the first write needs no constructor. Written counts every byte kept
// since boot, so a byte's position is its index modulo the ring's size.
constexpr size_t kLogRingSize = 1u << 20;
char LogRing[kLogRingSize];
uint64_t LogWritten;
} // namespace

// A bare newline is sent as carriage return plus newline, so a terminal on the other end of the
// port does not see a line feed with the column unchanged.
//
// The whole buffer is written under one lock. Everything the system logs passes through here
// (kernel printf, DbgPrintf, ACPICA, and user-space log lines via the debugWrite system call), so
// this keeps processors from interleaving mid-character.
void debugWrite(const char *buffer, size_t length) {
  PortLock lock;

  for (size_t i = 0; i < length; i++) {
    if (kernel::PanicInProgress.load(std::memory_order_relaxed)) {
      break;
    }

    LogRing[LogWritten++ % kLogRingSize] = buffer[i];

    if ((buffer[i] == '\n') && (!i || (buffer[i - 1] != '\r'))) {
      kernel::machineDebugPut('\r');
    }

    kernel::machineDebugPut(buffer[i]);

    // The same lock covers the console, keeping processors from interleaving mid-glyph as well.
    // Does nothing on a machine without a console.
    kernel::consolePut(buffer[i]);
  }
}

size_t debugLogCopy(uint64_t position, char *buffer, size_t capacity, uint64_t &start) {
  PortLock lock;

  auto oldest = (LogWritten > kLogRingSize) ? (LogWritten - kLogRingSize) : 0;
  start = std::max(position, oldest);
  if (start >= LogWritten) {
    start = LogWritten;
    return 0;
  }

  auto count = static_cast<size_t>(std::min<uint64_t>(capacity, LogWritten - start));
  for (size_t i = 0; i < count; ++i) {
    buffer[i] = LogRing[(start + i) % kLogRingSize];
  }

  return count;
}

// Takes no lock and reads no state, since the machine may be in any condition by now. Writes to the
// framebuffer console as well as the port, whether or not a display driver owns the display: there
// is no user space left by the time a panic runs, and on machines whose debug port goes nowhere the
// screen is the only reader.
void panicWrite(const char *message) {
  kernel::machineDebugPut('\r');
  kernel::machineDebugPut('\n');

  for (; *message; ++message) {
    // Straight to the port rather than through debugWrite, whose lock may be in any state by now.
    // consolePut follows the same rule.
    if (*message == '\n') {
      kernel::machineDebugPut('\r');
    }

    kernel::machineDebugPut(*message);
    kernel::consolePut(*message);
  }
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
