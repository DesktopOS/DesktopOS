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

// The C library's threads are pthreads and are what a program should reach for. This is the layer
// underneath: what a loader uses to put the first thread into a process it has built, and what the
// C library's own implementation is written on.
namespace desktop::base {

class ThreadRef;

// A thread this holds the last word on. Closing it does not stop the thread -- it gives up the
// ability to name one. Nothing owns the thread it is running in, which is kCurrentThread.
using Thread = Owned<ThreadRef>;

class ThreadRef : public ObjectRef<ThreadTag, ThreadRef> {
public:
  using ObjectRef::ObjectRef;

  // Runs a thread that was created suspended. One that has already been started is
  // InvalidParameterException rather than a silent success.
  void start() const { check(threadStart(handle_)); }

  // What it is called among the threads that exist at this moment. A number belonging to a thread
  // that has ended may be given to a later one, so it names a thread rather than outliving it.
  uint64_t id() const {
    uint64_t value = 0;
    check(threadGetId(handle_, &value));

    return value;
  }

  // A thread of `process`, suspended. It begins at `entryPoint` in ring three with `stackTop` in
  // the stack pointer and `argument` in the first argument register, and does not run until
  // start(). Creating it suspended is what leaves a window to prepare whatever it will find.
  //
  // The kernel allocates no stack: a thread's stack is memory in the address space like any other,
  // which the caller has already placed and knows the extent of.
  static Thread create(ProcessRef process, void *entryPoint, void *stackTop, void *argument) {
    ThreadHandle thread;
    check(threadCreate(process, entryPoint, stackTop, argument, &thread));

    return Thread(thread);
  }
};
} // namespace desktop::base
