/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <deque>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <internal/object.h>
#include <list>
#include <muon/debug.h>
#include <muon/process.h>
#include <muon/runtime.h>

namespace desktop::kernel {
constexpr ptrdiff_t kMaxPriority = 8;
extern std::atomic<unsigned> NextId;
extern std::deque<Thread *> *RunQueue[kMaxPriority + 1];
} // namespace desktop::kernel
