/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting a program, as the C library needs it
 *   Desktop Base Library
 **********************************************************/
#include <base/spawn.h>

namespace desktop::base {
namespace {

// Set once by the library that can reach the Loader, and read by the Waitpid sysdep. Neither atomic
// nor locked, as in files.cpp: it is written by a static constructor before the program's code
// runs, and only read afterward.
const SpawnOperations *Installed = nullptr;
} // namespace

void setSpawnOperations(const SpawnOperations *operations) { Installed = operations; }

const SpawnOperations *spawnOperations() { return Installed; }
} // namespace desktop::base
