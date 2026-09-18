/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// Everything above the one character a board's port takes. Both machines had a byte-identical copy
// of this, and only machineDebugPut ever differed.
namespace desktop {

namespace {
// Not a kernel::Spinlock: a global one has a dynamic initializer, and the first DbgPrintf runs
// before _init -- the same window kernel/runtime/interop.cpp guards dl_iterate_phdr against. This
// is zero initialized by the loader and needs no constructor to be usable.
std::atomic<bool> PortBusy;

// Long enough that an uncontended processor never reaches it, short enough that a wedged one costs
// a pause rather than the log. What follows the budget running out is writing anyway: a processor
// that faulted holding this must not be able to silence every other processor.
constexpr unsigned kSpinBudget = 1u << 20;

// Raised before the flag is taken, so this processor cannot be interrupted into something that
// wants the same port. kHigh rather than kDevice because a debug write is reachable from every
// level there is, including the timer and the inter-processor vectors.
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
} // namespace

// A bare newline goes out as a carriage return and a newline. The console treats the two
// characters separately, so callers that only ever send '\n' would otherwise reach a terminal on
// the other end of the port as a line feed with the column left where it was.
//
// The whole buffer goes out under one lock. This is the single point every byte the system says
// about itself passes through -- kernel printf, DbgPrintf, ACPICA, and a log line from user space
// by way of the debugWrite system call -- so holding it here is what stops four processors
// interleaving mid-character.
void debugWrite(const char *buffer, size_t length) {
  PortLock lock;

  for (size_t i = 0; i < length; i++) {
    if (kernel::PanicInProgress.load(std::memory_order_relaxed)) {
      break;
    }
    if ((buffer[i] == '\n') && (!i || (buffer[i - 1] != '\r'))) {
      kernel::machineDebugPut('\r');
    }

    kernel::machineDebugPut(buffer[i]);

    // The same lock covers both, which is what keeps four processors from interleaving mid-glyph
    // as well as mid-character. A machine with no console does nothing here.
    kernel::consolePut(buffer[i]);
  }
}

// Holds no lock and reads no state, because the machine may be in any condition at all by the time
// this runs. It draws on the framebuffer console as well as the port, whether or not a display
// driver has taken the display: at the point a panic runs there is no user space left whose display
// it could be, and on a machine whose debug port decodes nothing the screen is the only reader.
void panicWrite(const char *message) {
  kernel::machineDebugPut('\r');
  kernel::machineDebugPut('\n');

  for (; *message; ++message) {
    // Straight to the port rather than through debugWrite, which takes a lock. The machine may be
    // in any condition at all by the time this runs, that lock included. consolePut holds to the
    // same rule.
    if (*message == '\n') {
      kernel::machineDebugPut('\r');
    }

    kernel::machineDebugPut(*message);
    kernel::consolePut(*message);
  }
}

#ifdef DBG

void debugPrintf(const char *filename, int line, const char *text, ...) {
  char message[256];

  // No processor number in the prefix, though four processors sharing a port is exactly when one
  // would help. Naming the caller means reading %gs:0, and an application processor does not have
  // that programmed until well into its bring-up -- so the one thing that has to work when nothing
  // else does would start faulting in the window it is most needed. debugWrite's lock is what
  // keeps the lines apart; which processor wrote one is not worth that trade.
  size_t used = 0;
  auto count = snprintf(message, countof(message), "%s <%d>: ", filename, line);
  if (count > 0) {
    used = std::min(static_cast<size_t>(count), countof(message) - 1);
  }

  va_list args;
  va_start(args, text);
  count = vsnprintf(message + used, countof(message) - used, text, args);
  va_end(args);

  if (count > 0) {
    used = std::min(used + static_cast<size_t>(count), countof(message) - 1);
  }

  // One write rather than three, which is what makes a line the unit the lock protects.
  message[used] = '\n';
  debugWrite(message, used + 1);
}

#else // DBG

// Still callable with DBG off, though DbgPrintf compiles away at its call sites rather than here.
// The port above it does not: a log line from user space and a panic both reach it whatever this
// build is.
void debugPrintf(const char *filename, int line, const char *text, ...) {}

#endif
} // namespace desktop
