/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The base library on the build machine
 *   Desktop Base Library
 **********************************************************/
#include "host.h"

#include <base/clock.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/trace.h>
#include <chrono>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

// The few parts of the base library that code compiled for the build machine needs when it was
// written against the base library and makes no system call of its own, as desktopfs's format code
// is (services/desktopfs/crashpoints.cpp): an executor whose queue drain() runs, AsyncMutex,
// logging, the monotonic clock, and tracing that is always off. The executor has no port, so run(),
// post() and every await on a kernel object are absent: whatever such code waits on must be
// something drain() resumes.
namespace desktop::base {
namespace {

HostLogSink Sink = nullptr;
void *SinkContext = nullptr;

void logLine(const char *level, bool shown, const char *format, va_list arguments) {
  char line[1024];
  vsnprintf(line, sizeof(line), format, arguments);
  if (Sink) {
    Sink(level, line, SinkContext);
  } else if (shown) {
    fprintf(stderr, "%s: %s\n", level, line);
  }
}
} // namespace

void setHostLogSink(HostLogSink sink, void *context) {
  Sink = sink;
  SinkContext = context;
}

void logDebug(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logLine("debug", false, format, arguments);
  va_end(arguments);
}

void logInfo(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logLine("info", false, format, arguments);
  va_end(arguments);
}

void logWarning(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logLine("warning", true, format, arguments);
  va_end(arguments);
}

void logError(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logLine("error", true, format, arguments);
  va_end(arguments);
}

void logFatal(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logLine("fatal", true, format, arguments);
  va_end(arguments);
}

bool traceEnabled(TraceCategory) { return false; }
void traceBegin(TraceCategory, const char *) {}
void traceEnd(TraceCategory, const char *) {}
uint64_t traceFlow() { return 0; }
void traceSetFlow(uint64_t) {}

// The same queue as executor.cpp's, with its checks: what the format code relies on is the order
// in which readied coroutines resume, which is first readied, first resumed.
Executor::Executor() {
  queue_.next_ = queue_.previous_ = &queue_;
  idle_.next_ = idle_.previous_ = &idle_;
}

Executor::~Executor() {
  for (auto *head : {&queue_, &idle_}) {
    while (head->next_ != head) {
      head->next_->unlink();
    }

    head->next_ = head->previous_ = nullptr;
  }
}

void Executor::ready(std::coroutine_handle<> handle) { queue(queue_, handle); }

void Executor::queue(ReadyLink &head, std::coroutine_handle<> handle) {
  if (!handle) {
    return;
  }

  auto &link = std::coroutine_handle<ReadyLink>::from_address(handle.address()).promise();
  if ((link.mark_ != ReadyLink::kMark) || handle.done() || link.queued()) {
    logFatal("A coroutine was readied that is gone, finished, queued already, or not a ReadyLink.");
    abort();
  }

  link.previous_ = head.previous_;
  link.next_ = &head;
  head.previous_->next_ = &link;
  head.previous_ = &link;
}

std::coroutine_handle<> Executor::next() {
  auto *link = queue_.next_;
  if (link == &queue_) {
    return {};
  }

  link->unlink();
  return std::coroutine_handle<ReadyLink>::from_promise(*link);
}

void Executor::drain() {
  while (auto handle = next()) {
    handle.resume();
  }
}

void Executor::flushWrites() {}

AsyncMutex::Guard::~Guard() {
  if (mutex_) {
    mutex_->unlock();
  }
}

bool AsyncMutex::Awaiter::await_ready() {
  if (mutex_.locked_) {
    return false;
  }

  mutex_.locked_ = true;
  return true;
}

void AsyncMutex::Awaiter::await_suspend(std::coroutine_handle<> waiter) {
  mutex_.waiters_.push_back(waiter);
}

void AsyncMutex::unlock() {
  if (waiters_.empty()) {
    locked_ = false;
    return;
  }

  auto next = waiters_.front();
  waiters_.pop_front();
  executor_.ready(next);
}
} // namespace desktop::base

// What the executor's port, which is never made here, would close with: there are no handles.
extern "C" long __desktop_handleClose(long handle) {
  (void)handle;
  return static_cast<long>(desktop::SystemCallError::kBadFile);
}

// The clock libbase answers in user space on the system, from the build machine's own.
extern "C" long __desktop_clockGet(long clock, void *nanoseconds) {
  (void)clock;
  auto now = std::chrono::steady_clock::now().time_since_epoch();
  *static_cast<uint64_t *>(nanoseconds) =
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
  return 0;
}
