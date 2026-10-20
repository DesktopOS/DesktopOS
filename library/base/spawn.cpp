/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting a program, as the C library needs it
 *   Desktop Base Library
 **********************************************************/
#include <atomic>
#include <base/spawn.h>

namespace desktop::base {
namespace {

// Set once by the library that can reach the Loader, and read by the Waitpid sysdep. Neither atomic
// nor locked, as in files.cpp: it is written by a static constructor before the program's code
// runs, and only read afterward.
const SpawnOperations *Installed = nullptr;

// Added to by whichever thread collects a child, and read by getrusage() and times().
std::atomic<uint64_t> CollectedChildren = 0;
} // namespace

void setSpawnOperations(const SpawnOperations *operations) { Installed = operations; }

const SpawnOperations *spawnOperations() { return Installed; }

uint64_t collectedChildrenMicroseconds() {
  return CollectedChildren.load(std::memory_order_relaxed);
}

void addCollectedChildMicroseconds(uint64_t microseconds) {
  CollectedChildren.fetch_add(microseconds, std::memory_order_relaxed);
}
} // namespace desktop::base
