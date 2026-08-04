/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <deque>
#include <desktop/debug.h>
#include <desktop/process.h>
#include <desktop/runtime.h>
#include <internal/address_space.h>
#include <internal/boot.h>
#include <internal/io.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <internal/object.h>
#include <list>

namespace desktop::kernel {
constexpr ptrdiff_t kMaxPriority = 8;
extern std::atomic<unsigned> NextId;
extern std::deque<Thread *> *RunQueue[kMaxPriority + 1];
} // namespace desktop::kernel
