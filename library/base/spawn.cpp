/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Starting a program, as the C library needs it
 *   Desktop Base Library
 **********************************************************/
#include <base/spawn.h>

namespace desktop::base {
namespace {

// One pointer, set once by the library that can reach the Loader and read by the Waitpid system
// dependency. Not atomic and not locked, for the reason the one in files.cpp is not: it is written
// before the program's own code runs, from a static constructor, and only ever read afterwards.
const SpawnOperations *Installed = nullptr;
} // namespace

void setSpawnOperations(const SpawnOperations *operations) { Installed = operations; }

const SpawnOperations *spawnOperations() { return Installed; }
} // namespace desktop::base
