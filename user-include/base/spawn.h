/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Starting a program, and waiting for it
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// What a caller has to say to start a program, and what it gets back.
//
// This is the Loader's launch -- services/loader/loader.capnp -- with the one translation a POSIX
// caller needs: a child there is given *channels*, and a caller here has *descriptors*. So each of
// the three below is either a descriptor of this process's to serve to the child, or -1 to give it
// whatever this process was given.
//
// It is not fork() and cannot be made into one. There is no moment at which the child is a copy of
// the caller, so nothing between the two calls -- no pre-exec hook, no inherited descriptor beyond
// the three named here, no shared memory. That is what a caller gets for a system where a process
// is built rather than divided.
struct SpawnRequest {
  // Resolved by the Loader: a bare name within /Desktop/Apps, an absolute name through the
  // namespace. argv[0] is arguments[0] and is the caller's to choose, which is what makes a
  // multicall binary work.
  const char *name = nullptr;

  const char *const *arguments = nullptr;
  size_t argumentCount = 0;
  const char *const *environment = nullptr;
  size_t environmentCount = 0;

  // Descriptors of this process's, or -1 to hand on the corresponding stream of its own.
  int input = -1;
  int output = -1;
  int error = -1;
};

// Starts it. `id` receives the child's process id, which is what waitFor below is asked about and
// what a POSIX caller calls a pid.
//
// A served descriptor is read and written by a thread of this process's own, one per stream, for
// as long as the child holds it. One thread each and not one between them: a child whose standard
// input is a pipe nothing has written to yet would otherwise have its standard output unattended
// while that read waits, which is a deadlock rather than a delay.
//
// Returns zero, or an errno. ENOENT for a name the Loader cannot resolve.
Export int spawn(const SpawnRequest &request, uint64_t *id);

// waitpid(). `block` false is WNOHANG.
//
// `status` receives it in the shape POSIX encodes: the exit code in the second byte, which is what
// WIFEXITED and WEXITSTATUS read. Nothing here is stopped or signalled, so no other shape occurs.
//
// `ended` receives the id that ended, and is zero when `block` was false and the child is still
// running -- which is the "no child has changed state" WNOHANG reports as zero.
//
// ECHILD for an id this process did not start or has already collected, which is what makes a
// second wait on the same child an error rather than a hang.
Export int waitFor(uint64_t id, bool block, uint64_t *ended, int *status);

// What the C library needs of the two above, as a table of function pointers rather than as calls.
//
// For the reason <base/files.h> has one: the sysdeps are in libbase, below the RPC stack, and
// reaching the Loader means a Cap'n Proto client on an executor, which is above it. libbase-cpp
// installs this before a program's own code runs, and a program that links none of it leaves the
// table empty and gets ENOSYS.
struct SpawnOperations {
  int (*wait)(uint64_t id, bool block, uint64_t *ended, int *status);
};

Export void setSpawnOperations(const SpawnOperations *operations);
Export const SpawnOperations *spawnOperations();
} // namespace desktop::base
