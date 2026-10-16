/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Threads
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/process.h>
#include <base/system/thread.h>
#include <stdint.h>

// Programs should use the C library's pthreads. This is the layer below: what a loader uses to
// create a process's first thread, and what the C library's threads are built on.
namespace desktop::base {

class ThreadRef;

// An owned thread handle. Closing it does not stop the thread; it only drops the reference. The
// current thread (kCurrentThread) has no owner.
using Thread = Owned<ThreadRef>;

class ThreadRef : public ObjectRef<ThreadTag, ThreadRef> {
public:
  using ObjectRef::ObjectRef;

  // Starts a suspended thread. Starting one already started throws InvalidParameterException.
  void start() const { check(threadStart(handle_)); }

  // Creates a suspended thread in `process`, starting in ring three at `entryPoint` with `stackTop`
  // as its stack pointer and `argument` in the first argument register once start() is called.
  // Starting suspended leaves time to prepare what it needs.
  //
  // The kernel allocates no stack; the caller has placed it and knows its extent.
  static Thread create(ProcessRef process, void *entryPoint, void *stackTop, void *argument) {
    ThreadHandle thread;
    check(threadCreate(process, entryPoint, stackTop, argument, &thread));

    return Thread(thread);
  }
};

// System calls the calling thread has made, as threadList counts them, or zero if they cannot be
// read. The reading makes two calls of its own, which a caller comparing two readings includes.
inline uint64_t threadSystemCalls() {
  ObjectInfo self;
  if (objectInfo(kCurrentThread, &self) != SystemCallError::kSuccess) {
    return 0;
  }

  auto thread = self.id;
  auto process = self.thread.processId;

  // Listing starts at an ID, so asking for one entry from this thread's returns this thread.
  ThreadListEntry entry = {};
  size_t reported = 1;
  if ((threadList(process, thread, &entry, &reported) != SystemCallError::kSuccess) ||
      (reported != 1) || (entry.id != thread)) {
    return 0;
  }

  return entry.systemCalls;
}
} // namespace desktop::base
