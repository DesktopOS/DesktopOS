/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

  // The thread's ID, unique among existing threads; an exited thread's ID may be reused.
  uint64_t id() const {
    uint64_t value = 0;
    check(threadGetId(handle_, &value));

    return value;
  }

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
// read. The reading makes three calls of its own, which a caller comparing two readings includes.
inline uint64_t threadSystemCalls() {
  uint64_t thread = 0;
  uint64_t process = 0;
  uint64_t parent = 0;
  if ((threadGetId(kCurrentThread, &thread) != SystemCallError::kSuccess) ||
      (processGetIds(kCurrentProcess, &process, &parent) != SystemCallError::kSuccess)) {
    return 0;
  }

  // Listing starts at an ID, so asking for one entry from this thread's returns this thread.
  ThreadListEntry entry = {};
  size_t reported = 0;
  if ((threadList(process, thread, &entry, 1, &reported) != SystemCallError::kSuccess) ||
      (reported != 1) || (entry.id != thread)) {
    return 0;
  }

  return entry.systemCalls;
}
} // namespace desktop::base
