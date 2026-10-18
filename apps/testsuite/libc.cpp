/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <cstdint>
#include <pthread.h>

// C library calls that language runtimes and browsers depend on and nothing else in the suite
// reaches: what each thread's stack bounds are.
namespace desktop {
int useStackBounds();

namespace {

struct Checks {
  const char *topic;
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("%s: %s (errno %d).", topic, message, errno);
      ++failures;
    }
    return okay;
  }
};

constexpr size_t kPageSize = 0x1000;

struct StackBounds {
  uintptr_t low = 0;
  size_t size = 0;
  size_t guard = 0;
  int error = 0;
};

StackBounds stackOf(pthread_t thread) {
  StackBounds bounds;
  pthread_attr_t attributes;
  bounds.error = pthread_getattr_np(thread, &attributes);
  if (bounds.error) {
    return bounds;
  }

  void *low = nullptr;
  bounds.error = pthread_attr_getstack(&attributes, &low, &bounds.size);
  if (!bounds.error) {
    bounds.error = pthread_attr_getguardsize(&attributes, &bounds.guard);
  }
  pthread_attr_destroy(&attributes);
  bounds.low = reinterpret_cast<uintptr_t>(low);
  return bounds;
}

// Whether the caller's frame is inside `bounds` and near its top, which is where a thread that has
// only just started runs. A collector scans from the stack pointer to the top, so a top reported
// below the real one would miss the frames above it.
bool frameNearTop(const StackBounds &bounds, size_t within) {
  volatile char local = 0;
  auto at = reinterpret_cast<uintptr_t>(&local);
  auto top = bounds.low + bounds.size;
  return (at > bounds.low) && (at < top) && (top - at < within);
}

struct ThreadReport {
  pthread_t main;
  StackBounds own;
  StackBounds ofMain;
  bool nearTop = false;
};

void *reportStacks(void *argument) {
  auto *report = static_cast<ThreadReport *>(argument);
  report->own = stackOf(pthread_self());
  report->nearTop = !report->own.error && frameNearTop(report->own, 16 * kPageSize);
  report->ofMain = stackOf(report->main);
  return nullptr;
}
} // namespace

int useStackBounds() {
  Checks checks{"Stack bounds"};

  // The first thread's stack is the Loader's, at least 1 MiB (library/loader.md).
  auto main = stackOf(pthread_self());
  checks.check(!main.error, "pthread_getattr_np failed on the main thread");
  if (!main.error) {
    checks.check(main.size >= 256 * kPageSize && !(main.size % kPageSize) &&
                     !(main.low % kPageSize),
                 "the main thread's stack is not whole pages of at least 1 MiB");
    checks.check(frameNearTop(main, main.size), "the main thread runs outside its reported stack");
  }

  // A created thread's stack is reported above its guard and ending at its real top.
  ThreadReport report{pthread_self(), {}, {}, false};
  pthread_t thread;
  auto error = pthread_create(&thread, nullptr, reportStacks, &report);
  if (!checks.check(!error, "pthread_create failed")) {
    return checks.failures;
  }
  pthread_join(thread, nullptr);
  checks.check(!report.own.error, "pthread_getattr_np failed on a created thread");
  checks.check(report.own.guard == kPageSize, "a created thread's guard is not one page");
  checks.check(report.nearTop, "a created thread does not run near the top of its reported stack");

  // Asked from another thread, the main thread's stack is the same.
  checks.check(!report.ofMain.error && report.ofMain.low == main.low &&
                   report.ofMain.size == main.size,
               "another thread sees a different main thread stack");

  // A stack the program supplies is reported as given.
  constexpr size_t kSuppliedSize = 64 * kPageSize;
  alignas(16) static char supplied[kSuppliedSize];
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstack(&attributes, supplied, sizeof(supplied));
  ThreadReport suppliedReport{pthread_self(), {}, {}, false};
  error = pthread_create(&thread, &attributes, reportStacks, &suppliedReport);
  pthread_attr_destroy(&attributes);
  if (checks.check(!error, "pthread_create with a supplied stack failed")) {
    pthread_join(thread, nullptr);
    checks.check(suppliedReport.own.low == reinterpret_cast<uintptr_t>(supplied) &&
                     suppliedReport.own.size == sizeof(supplied) && !suppliedReport.own.guard,
                 "a supplied stack is not reported as given");
    checks.check(suppliedReport.nearTop, "a thread on a supplied stack runs outside it");
  }

  desktop::base::logInfo("The main thread's stack is %zu KiB at %#lx.", main.size / 1024,
                         static_cast<unsigned long>(main.low));
  return checks.failures;
}
} // namespace desktop
