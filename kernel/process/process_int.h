/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstring>
#include <kernel/address_space.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/handle_table.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/process.h>
#include <kernel/runtime.h>
#include <list>

namespace desktop::kernel {
constexpr ptrdiff_t kMaxPriority = 8;
extern std::atomic<unsigned> NextId;
// The threads waiting for a processor, one queue per priority, oldest first.
using ThreadQueue = boost::intrusive::list<Thread, boost::intrusive::base_hook<ThreadQueueHook>>;
extern ThreadQueue *RunQueue[kMaxPriority + 1];

// The last stage of a thread's death, which cannot run on the thread itself.
//
// A thread's storage includes the kernel stack it is standing on, so the reference that keeps it
// alive while it runs cannot be the one released by the code that ends it: freeing the stack unmaps
// the pages under the current stack pointer and shoots the translations down, and the return from
// the shootdown faults, and pushing that fault's frame faults again. Ending a thread therefore
// hands it to the reaper, which is a thread of the system process and is standing somewhere else.
//
// The same argument covers the process. Its address space is what the dying thread is running in,
// so releasing it belongs on the reaper too, once the last thread has gone.
void createReaper();

// Takes ownership of a terminated thread. The reference the caller is transferring is the one
// Thread::start took; a thread that never started has none and is passed with its state already
// kTerminated.
void reapThread(Thread *thread);

// The reaper's body. It is named here, rather than being local to reaper.cpp, so that Process can
// befriend it: taking a process apart is the reaper's job and nobody else's.
int reaperThread(void *context);
} // namespace desktop::kernel
