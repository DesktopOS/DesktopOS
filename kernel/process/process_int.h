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
// Threads waiting for a processor, one queue per priority, oldest first.
using ThreadQueue = boost::intrusive::list<Thread, boost::intrusive::base_hook<ThreadQueueHook>>;
extern ThreadQueue *RunQueue[kMaxPriority + 1];

// Creates the reaper, which performs the last stage of a thread's death on another thread.
//
// A thread's kernel stack is part of the thread, so the thread cannot free itself: freeing the
// stack unmaps the pages under the current stack pointer, and the return from the TLB shootdown
// would fault, and pushing that fault's frame would fault again. So exiting threads are handed to
// the reaper, a system process thread running elsewhere.
//
// The same applies to the process: the dying thread runs in its address space, so the reaper
// releases that too, once the last thread is gone.
void createReaper();

// Takes ownership of a terminated thread. The caller transfers the reference Thread::start took; a
// thread that never started has none and is passed already in state kTerminated.
void reapThread(Thread *thread);

// The reaper's body, declared here rather than locally in reaper.cpp so Process can befriend it:
// only the reaper tears down processes.
int reaperThread(void *context);
} // namespace desktop::kernel
