/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting a program, and waiting for it
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/process.h>
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// A handle given to a child beyond its streams, and the identifier it takes it by; see
// takeStartupHandle in <base/process.h>.
struct SpawnHandle {
  uint32_t id = 0;
  Handle handle;
};

// One of this process's descriptors given to a child under another number above standard error, as
// posix_spawn's adddup2 asks.
struct SpawnDescriptor {
  int from = -1;
  int to = -1;
};

// One subtree of a restricted child's file view (Loader's FileGrant): an absolute path, and whether
// what is below it may be changed.
struct SpawnFileGrant {
  const char *path = nullptr;
  bool write = false;
};

// What a restricted child may do instead of what its manifest declares (Loader.launch's
// `restriction`): `uses` entries as a manifest writes them, with the baseline services it keeps
// named, whether it may make executable memory, and, if `view`, the file view `files` rather than
// this process's. See library/loader.md#restricted-launch and services/files.md#file-views.
struct SpawnRestriction {
  const char *const *uses = nullptr;
  size_t useCount = 0;
  bool jit = false;
  bool view = false;
  const SpawnFileGrant *files = nullptr;
  size_t fileCount = 0;

  // A private /tmp of this name inside the one this process sees, or null for that one itself.
  const char *temporary = nullptr;

  // Entries written as `uses` are, which the child goes without, rather than the launch failing,
  // if its manifest and this process do not both allow them.
  const char *const *optional = nullptr;
  size_t optionalCount = 0;

  // The most memory, in bytes, the child may own, or zero for none of its own. This process's own
  // ceiling still bounds it. A child reaching it is ended.
  uint64_t memory = 0;

  // Whether the rest only bounds the child, as a sandbox profile does: it has what of it its
  // manifest and this process both allow, rather than the launch failing for what they do not.
  bool bounds = false;
};

// Arguments for starting a program, and the result.
//
// This is the Loader's launch (services/loader/loader.capnp) with one translation for POSIX
// callers: the Loader gives a child channels and pipe ends, while a caller here has descriptors.
// Each stream below is either one of this process's descriptors, given to the child as itself if it
// is a pipe or pseudoterminal end or passes over a local socket, and served to it otherwise, or -1
// to pass on this process's own stream.
//
// It is not fork() and cannot become one: the child is never a copy of the caller, so there is no
// pre-exec hook, no shared memory, and no descriptor beyond these three that the request does not
// name. Processes here are built, not divided.
struct SpawnRequest {
  // Resolved by the Loader: a bare name within /Desktop/Apps, or an absolute path through the
  // namespace. A relative path with a slash is taken from the child's working directory below, as
  // exec would take it after a chdir. argv[0] is arguments[0], chosen by the caller, which makes
  // multicall binaries work.
  const char *name = nullptr;

  const char *const *arguments = nullptr;
  size_t argumentCount = 0;
  const char *const *environment = nullptr;
  size_t environmentCount = 0;

  // The child's working directory, absolute or relative to this process's, or null for this
  // process's own. A child learns its working directory from PWD (library/base-cpp/files.cpp), so
  // spawn replaces whatever PWD `environment` holds with this one, resolved and checked to be a
  // directory.
  const char *directory = nullptr;

  // Descriptors in this process, or -1 to pass on this process's descriptor of the same number. One
  // that is still the stream this process was given is passed as a new channel to that stream's
  // service, or served if it makes none, and one given no stream, which writes to the debug port,
  // leaves the child with none either.
  int input = -1;
  int output = -1;
  int error = -1;

  // Handles given to the child as they are (Loader.launch's `handles`): at most kMaxStartupHandles,
  // each identifier once and below kSystemStartupHandles. spawn owns every one from the call, and
  // closes them if it fails, so the caller closes none.
  const SpawnHandle *handles = nullptr;
  size_t handleCount = 0;

  // Descriptors given to the child above standard error, each a duplicate of `from` at `to`, of
  // the kinds SCM_RIGHTS passes (services/local-sockets.md#what-can-be-passed): a local socket, a
  // handle descriptor, a regular file or a device. The child shares the socket's connection, the
  // handle, the device or the file and its position, and keeps its own flags. They travel together,
  // with any stream given as itself, as one startup handle (kDescriptorsStartupHandle).
  const SpawnDescriptor *descriptors = nullptr;
  size_t descriptorCount = 0;

  // Null for a child with its manifest's permissions bounded by this process's authority (see
  // library/loader.md#bounded-launches), or what it may do instead.
  const SpawnRestriction *restriction = nullptr;

  // Whether what bounds the child is where this process was started rather than its own authority,
  // as Loader.launch's `profile` says, for a program given `loader:profile`
  // (library/loader.md#profile-launches).
  bool profile = false;

  // The remote session the child belongs to, or zero for this process's own, for a program given
  // `loader:remote` (library/loader.md#remote-sessions).
  uint64_t remote = 0;

  // Non-null to start the child for a debugger, as Loader.launch's `debug` does: `*debugProcess`
  // receives a handle to it with every right, and `*debugSuspension` the suspension that keeps its
  // threads from running until the caller closes it (see kernel/exceptions.md). Both or neither.
  // The child is still waited for and collected as any other is.
  ProcessHandle *debugProcess = nullptr;
  SuspendHandle *debugSuspension = nullptr;
};

// Starts the program. `id` receives the child's process ID, which waitFor takes and POSIX calls a
// pid.
//
// A pipe or pseudoterminal end, and a descriptor that passes over a local socket
// (services/local-sockets.md#what-can-be-passed), is the child's to read, write and poll directly,
// and this process is not involved once the child has it. A regular file given so shares its
// position with this process, as a forked child's would, so a shell's `{ a; b } > file` writes b's
// output after a's. Each other descriptor, such as a network socket or a here-document's bytes, is
// relayed by a thread in this process, one per stream, for as long as the child holds it. One each
// rather than one shared: if the child's standard input were a stream nobody had written to, a
// shared thread blocked reading it would leave standard output unserviced, a deadlock. A child
// polling a relayed stream sees the descriptor's readiness event, or always ready for one with
// none.
//
// Returns zero or an errno: ENOENT if the Loader cannot resolve the name or start what it names,
// EACCES if this process may not start programs or the restriction asks for more than the child may
// have, EOPNOTSUPP for a descriptor that cannot be given, EBADF for one that is not open, EIO if
// the service behind a file or device given as itself would not open it again for the child,
// EINVAL for handles it refuses, E2BIG for a request too large for one message, and what resolving
// the directory failed with (ENOENT, ENOTDIR) if it cannot.
Export int spawn(const SpawnRequest &request, uint64_t *id);

// waitpid(). `block` false is WNOHANG.
//
// `status` is encoded the POSIX way: a child a signal ended (exitSignal in <base/system/process.h>)
// as the signal, which WIFSIGNALED and WTERMSIG read, and any other with its exit code in the
// second byte, which WIFEXITED and WEXITSTATUS read. A stopped child is reported only to the C
// library's waitpid(), when it asks with WUNTRACED; see signalChild.
//
// `ended` receives the ID that ended, or zero if `block` was false and the child is still running
// (WNOHANG's "no child has changed state").
//
// `id` zero waits for whichever child ends first, as waitpid(-1) does; ECHILD if no child is left
// to collect. Process ID zero is the kernel, never a child.
//
// ECHILD for an ID this process did not start or has already collected, so waiting twice fails
// rather than hangs.
//
// `processorMicroseconds`, if given, receives how long the collected child's threads ran, as
// wait4() reports it; zero when nothing was collected. Each child collected adds its time to
// collectedChildrenMicroseconds().
Export int waitFor(uint64_t id, bool block, uint64_t *ended, int *status,
                   uint64_t *processorMicroseconds = nullptr);

// The processor time of every child this process has collected, in microseconds: what
// getrusage(RUSAGE_CHILDREN) and times() report for children. A child's own children are not
// included, unlike POSIX, since nothing passes their time up when it collects them.
Export uint64_t collectedChildrenMicroseconds();

// Adds a collected child's processor time to that total. waitFor calls it; the total is kept in
// libbase, beside the C library that reports it.
Export void addCollectedChildMicroseconds(uint64_t microseconds);

// Whether a child that ends is released rather than kept for waitFor() to collect: what POSIX has
// for a process whose SIGCHLD is ignored, or caught with SA_NOCLDWAIT. setSignalAction sets it.
// While it is set, waitFor() of a child waits for it to end and then fails with ECHILD, and of any
// child (`id` zero) waits until none is left.
Export void setEndedChildrenReleased(bool released);
Export bool endedChildrenReleased();

// kill() of a child spawn() started and waitFor() has not collected: the attention signals (SIGINT,
// SIGTERM, SIGHUP, SIGWINCH, SIGALRM, SIGCHLD and SIGTSTP's event aside) are posted to its
// attention object (kernel/attention.md), SIGKILL ends it with 137, and zero only checks that it is
// there.
//
// SIGSTOP, SIGTSTP, SIGTTIN and SIGTTOU stop it, with processSuspend, whatever handler it has, and
// SIGCONT resumes it; this process is posted SIGCHLD for each, and waitpid() reports the stop with
// WUNTRACED and the resumption with WCONTINUED, once each. A child's own handler for these never
// runs, and one can only be stopped by the process that started it. EPERM if it cannot be
// suspended. ESRCH for any other ID, EINVAL for any other signal.
Export int signalChild(uint64_t id, int signal);

// kill() of any other process: asks the Loader to post the attention signal to it, or with SIGKILL
// to end it with 137, or with zero only whether this process may (Loader.signal). The process may
// be any program the Loader started other than an essential one, and this process must have been
// given `loader:signal`, which full access carries (library/loader.md#ending-a-chosen-program).
// EPERM if it was not, or for an essential program; ESRCH, whether or not it was, for an ID naming
// no running program the Loader started, such as the kernel's, the Loader's own or a child already
// collected; EINVAL for any other signal, since stopping and resuming are only for a child.
Export int signalProgram(uint64_t id, int signal);

// A new handle, owned by the caller, to a child spawn() started and waitFor() has not collected,
// which can post to its attention object and wait for it. ESRCH for any other ID.
Export int childProcess(uint64_t id, ProcessHandle *child);

// The level a child this process starts runs at, which spawn() asks the Loader for: this process's
// own when that is below normal, as a Unix child inherits its parent's niceness, and otherwise
// normal, since a level above it is a service's, set from its manifest. A program that calls
// Loader.launch itself passes it as `priority`. See kernel/scheduling.md#from-user-space.
Export ProcessPriority childPriority();

// The C library's hooks for the functions above, as a function table: posix_spawn() starts
// through `start` (library/base/mlibc/spawn.cpp), waitpid() collects through `wait`, kill()
// reaches another process through `signal`, signalChild for a child and otherwise signalProgram,
// and setpriority() a child through `child`.
//
// As with <base/files.h>: the sysdeps are in libbase, below the RPC stack, while reaching the
// Loader needs a Cap'n Proto client on an executor. libbase-cpp installs this before a program's
// code runs; a program without it gets ENOSYS.
//
// `wait` takes waitpid()'s options: WNOHANG, WUNTRACED and WCONTINUED.
struct SpawnOperations {
  int (*start)(const SpawnRequest &request, uint64_t *id);
  int (*wait)(uint64_t id, int options, uint64_t *ended, int *status,
              uint64_t *processorMicroseconds);
  int (*signal)(uint64_t id, int signal);
  int (*child)(uint64_t id, ProcessHandle *child);
};

Export void setSpawnOperations(const SpawnOperations *operations);
Export const SpawnOperations *spawnOperations();
} // namespace desktop::base
