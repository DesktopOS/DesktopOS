/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Starting a program, and waiting for it
 *   Desktop C++ Base Library
 **********************************************************/
#include "localsockets.h"
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/signal.h>
#include <base/spawn.h>
#include <base/suspend.h>
#include <base/system/attention.h>
#include <base/system/process.h>
#include <errno.h>
#include <limits.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <signal.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#include <thread>
#include <unistd.h>
#include <vector>

// Starting a program, waiting for it, and stopping and resuming it: posix_spawn, waitpid and kill
// for children, and what zsh starts its commands with (ports/zsh/launcher.cpp).
//
// Children receive channels and rings (see services/loader/loader.capnp) while POSIX callers have
// descriptors, so a pipe or pseudoterminal end passed to a child is given to it as a ring, one that
// can pass over a local socket (a local socket, a file, a device or a handle descriptor) as itself,
// a Stream this process was given as a new channel to the same service, and any other descriptor
// is served to it as a Stream from this side, which a child never takes for a terminal.
namespace desktop::base {
namespace {

// Whether a read or write that failed did so only because the descriptor is non-blocking, and it
// has since become ready for `events`. A child's stream blocks, so it would take EAGAIN passed on
// as nothing moved for an end of file, or for a write that took nothing.
bool waitedFor(int descriptor, short events) {
  if ((errno != EAGAIN) && (errno != EWOULDBLOCK)) {
    return false;
  }

  struct pollfd entry = {descriptor, events, 0};
  return ::poll(&entry, 1, -1) > 0;
}

// Serves one of this process's descriptors to a child as a Stream, and to whoever the child gives
// it to.
//
// Uses the C library's read and write rather than the file table directly, so whatever the
// descriptor is (a network socket, a here-document's bytes, an event counter) behaves as it would
// for this process, except that a non-blocking one is waited on as a blocking one would be: a
// program may make what it hands a child non-blocking, such as a network socket. Nothing that can
// be given to the child itself is served.
//
// Each channel is served by a server of its own, all on one executor: the child's, and one for each
// clone, which the child asks for when it gives the stream to a child of its own.
class DescriptorStream : public ::desktop::rpc::Stream::Service {
public:
  DescriptorStream(base::Executor &executor, int descriptor)
      : executor_(executor), descriptor_(descriptor) {}

  // Serves `channel` from now on. False if it could not be.
  bool serve(base::Channel channel) {
    try {
      auto &server = servers_.emplace_back(
          std::make_unique<::desktop::rpc::Stream::Server>(executor_, std::move(channel), *this));
      server->onEnded(&DescriptorStream::ended, this);
      server->start();
      ++serving_;
      return true;
    } catch (...) {
      return false;
    }
  }

  // The first channel's server, the child's.
  ::desktop::rpc::Stream::Server &first() { return *servers_.front(); }

  base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    uint32_t written = 0;
    if (data.size()) {
      ssize_t moved = 0;
      do {
        moved = ::write(descriptor_, data.begin(), data.size());
      } while ((moved < 0) && waitedFor(descriptor_, POLLOUT));
      written = (moved > 0) ? static_cast<uint32_t>(moved) : 0;
    }

    context.results().setWritten(written);
    context.reply();
    co_return;
  }

  // At most what one reply can carry, under the kernel's 64 KB message limit. The C library asks
  // for no more than this, but a child is not obliged to use it.
  base::rpc::Handled read(ReadContext context) override {
    constexpr uint32_t kMostPerReply = 32 * 1024;
    auto count = std::min(context.params().getCount(), kMostPerReply);
    std::vector<uint8_t> buffer(count);
    long moved = 0;
    if (count) {
      ssize_t got = 0;
      do {
        got = ::read(descriptor_, buffer.data(), buffer.size());
      } while ((got < 0) && waitedFor(descriptor_, POLLIN));
      moved = (got > 0) ? got : 0;
    }

    auto data = context.results().initData(static_cast<unsigned>(moved));
    for (long index = 0; index < moved; ++index) {
      data[static_cast<unsigned>(index)] = buffer[static_cast<size_t>(index)];
    }
    context.reply();
    co_return;
  }

  // The descriptor's own event, since it may be a stream with one: a child polling its input must
  // be told when nothing is there, or it spins. No event (a file) is always ready.
  base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    EventHandle event;
    if (const auto *files = fileOperations(); files && files->readinessEvent) {
      (void)files->readinessEvent(descriptor_, &event);
    }

    context.handles.event = base::Event(event);
    context.reply();
    co_return;
  }

  base::rpc::Handled clone(CloneContext context) override {
    auto pair = base::Channel::create();
    if (!pair.first.valid() || !serve(std::move(pair.first))) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    context.handles.stream = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  // A server's loop ended: its caller closed the channel, or the child exited (endWhenChildDoes).
  // The last stops the executor, ending the thread. Called on the executor's thread.
  static void ended(void *state) {
    auto &self = *static_cast<DescriptorStream *>(state);
    if (!--self.serving_) {
      self.executor_.stop();
    }
  }

  base::Executor &executor_;
  int descriptor_;

  // Destroyed only once the executor has stopped. No handler suspends, so a server whose loop has
  // ended is answering nothing.
  std::vector<std::unique_ptr<::desktop::rpc::Stream::Server>> servers_;
  size_t serving_ = 0;
};

// Closes the child's channel when the child exits, which also ends the thread if nothing it gave
// the stream to is still using a clone.
//
// The child's channel is closed rather than left to close itself, since a handle to it may outlive
// the child elsewhere. Runs on the serving thread's executor, since closing it from outside would
// race the loop reading it.
base::Task endWhenChildDoes(base::Executor &executor, ProcessHandle process,
                            ::desktop::rpc::Stream::Server &server) {
  co_await base::Awaitable(executor, process);
  server.close();
}

// One thread per served descriptor, which is why this uses threads rather than one loop.
//
// A child whose standard input is a stream nobody has written to leaves this blocked in ::read. If
// the same thread served the child's standard output, that output would go unserviced meanwhile,
// and a child that writes before reading would deadlock with it.
void serve(base::Channel channel, int descriptor, ProcessHandle process) {
  {
    base::Executor executor;
    DescriptorStream service(executor, descriptor);
    if (executor.valid() && service.serve(std::move(channel))) {
      executor.spawn(endWhenChildDoes(executor, process, service.first()));
      executor.run();
    }
  }
  base::handleClose(process);

  // This thread's duplicate may be the last descriptor on what it served, such as a network socket
  // the caller closed after handing it over, which closing ends.
  (void)::close(descriptor);
}

// A started child not yet collected.
//
// Stopped, as kill(SIGTSTP) and its relatives stop one, it is held by a suspension until
// kill(SIGCONT) closes it. Each change is reported once, to a waitpid() asking for it with
// WUNTRACED or WCONTINUED.
struct Child {
  enum class Change { kNone, kStopped, kContinued };

  base::Process process;
  base::Suspension stopped;
  int stopSignal = 0;
  Change change = Change::kNone;
};

std::mutex &registryLock() {
  static std::mutex lock;
  return lock;
}

std::map<uint64_t, Child> &children() {
  static std::map<uint64_t, Child> started;
  return started;
}

// Whether the child has ended, so that its exit code can be read.
bool hasEnded(const Child &child) {
  long code = 0;
  return base::processGetExitCode(child.process.handle(), &code) == SystemCallError::kSuccess;
}

// Forgets every child that has ended, if this process leaves none to collect (see
// endedChildrenReleased). Nothing watches for them in between, so one that has ended holds its
// handle until the process next starts, waits for or signals a child. Called with the registry lock
// held.
void releaseEnded() {
  if (!base::endedChildrenReleased()) {
    return;
  }
  for (auto child = children().begin(); child != children().end();) {
    child = hasEnded(child->second) ? children().erase(child) : std::next(child);
  }
}

// A pipe or pseudoterminal end given to a child as one of its streams.
struct RingHandout {
  base::Pageset pages;
  base::Event event;
};

// The handles a request gives the child, owned from the start of spawn so every way out closes
// them.
struct Given {
  std::vector<base::OwnedHandle> handles;
  std::vector<uint32_t> ids;
};

// Loader.launch's form of childPriority().
::LaunchPriority launchPriority() {
  switch (childPriority()) {
  case ProcessPriority::kIdle:
    return ::LaunchPriority::IDLE;
  case ProcessPriority::kLow:
    return ::LaunchPriority::LOW;
  default:
    return ::LaunchPriority::NORMAL;
  }
}

// What a refused launch means to a POSIX caller. The Loader answers kNotFound both for a name it
// cannot resolve and for an image it cannot start, kBusy for one something has open for writing, as
// execve's ETXTBSY, and kUnexpected for one that could not be read.
int launchError(SystemCallError status) {
  switch (status) {
  case SystemCallError::kInvalid:
    return EINVAL;
  case SystemCallError::kAccessDenied:
    return EACCES;
  case SystemCallError::kBusy:
    return ETXTBSY;
  case SystemCallError::kOutOfBounds:
    return E2BIG;
  case SystemCallError::kUnexpected:
    return EIO;
  default:
    return ENOENT;
  }
}

// Sends the launch request, a single message once the streams are ready.
base::Task launch(base::Executor &executor, const SpawnRequest &request, base::Channel streams[3],
                  RingHandout rings[3], Given &given, ProcessHandle &process,
                  SuspendHandle &suspension, int &error) {
  auto opened = co_await base::openService(executor, "loader");
  if (!opened.ok()) {
    // A restricted program not given `loader`.
    error = (opened.status() == SystemCallError::kAccessDenied) ? EACCES : ENOSYS;
    executor.stop();
    co_return;
  }

  base::rpc::Client loaderTransport(executor, opened.handles.service.take(),
                                    ::desktop::rpc::Loader::kInterfaceId);
  ::desktop::rpc::Loader::Client loader(loaderTransport);
  loaderTransport.start();

  auto message = loader.launchRequest();
  message.setName(request.name);
  message.setDebug(request.debugProcess != nullptr);
  message.setProfile(request.profile);
  message.setRemote(request.remote);
  message.setPriority(launchPriority());

  auto arguments = message.initArguments(static_cast<unsigned>(request.argumentCount));
  for (unsigned index = 0; index < arguments.size(); ++index) {
    arguments.set(index, request.arguments[index]);
  }

  auto environment = message.initEnvironment(static_cast<unsigned>(request.environmentCount));
  for (unsigned index = 0; index < environment.size(); ++index) {
    environment.set(index, request.environment[index]);
  }

  // An invalid stream is sent absent, so the child has none and writes to the debug port.
  message.handles.standardIn = std::move(streams[0]);
  message.handles.standardOut = std::move(streams[1]);
  message.handles.standardError = std::move(streams[2]);
  message.handles.standardInRing = std::move(rings[0].pages);
  message.handles.standardInRingEvent = std::move(rings[0].event);
  message.handles.standardOutRing = std::move(rings[1].pages);
  message.handles.standardOutRingEvent = std::move(rings[1].event);
  message.handles.standardErrorRing = std::move(rings[2].pages);
  message.handles.standardErrorRingEvent = std::move(rings[2].event);

  if (const auto *restriction = request.restriction) {
    auto restricted = message.initRestriction();
    auto uses = restricted.initUses(static_cast<unsigned>(restriction->useCount));
    for (unsigned index = 0; index < uses.size(); ++index) {
      uses.set(index, restriction->uses[index]);
    }
    auto optional = restricted.initOptional(static_cast<unsigned>(restriction->optionalCount));
    for (unsigned index = 0; index < optional.size(); ++index) {
      optional.set(index, restriction->optional[index]);
    }
    restricted.setJit(restriction->jit);
    restricted.setView(restriction->view);
    restricted.setMemory(restriction->memory);
    restricted.setBounds(restriction->bounds);
    if (restriction->temporary) {
      restricted.setTemporary(restriction->temporary);
    }
    auto files =
        restricted.initFiles(static_cast<unsigned>(restriction->view ? restriction->fileCount : 0));
    for (unsigned index = 0; index < files.size(); ++index) {
      files[index].setPath(restriction->files[index].path);
      files[index].setWrite(restriction->files[index].write);
    }
  }

  auto ids = message.initHandleIds(static_cast<unsigned>(given.ids.size()));
  for (unsigned index = 0; index < ids.size(); ++index) {
    ids.set(index, given.ids[index]);
    message.handles.handles.emplace_back(std::move(given.handles[index]));
  }

  auto launched = co_await message.send();
  loaderTransport.stop();
  if (!launched.ok()) {
    error = launchError(launched.status());
    executor.stop();
    co_return;
  }

  process = launched.handles.process.release();
  suspension = launched.handles.suspension.release();
  error = 0;
  executor.stop();
}

// `path` with `.` and `..` taken by name, as chdir() takes them here, so a directory reached
// through a link such as /Home keeps that name, and the Loader, which walks no dot components, can
// follow it.
std::string normalized(const std::string &path) {
  std::vector<std::string> parts;
  for (size_t start = 0; start <= path.size();) {
    auto end = std::min(path.find('/', start), path.size());
    auto part = path.substr(start, end - start);
    if (part == "..") {
      if (!parts.empty()) {
        parts.pop_back();
      }
    } else if (!part.empty() && (part != ".")) {
      parts.push_back(std::move(part));
    }
    start = end + 1;
  }

  std::string result;
  for (const auto &part : parts) {
    result += "/" + part;
  }
  return result.empty() ? "/" : result;
}

// The directory a child starts in: `requested` resolved against this process's working directory,
// or that directory itself. Checked here, as chdir() between fork and exec would be, so a missing
// one fails the spawn rather than leaving the child where no relative path resolves.
int childDirectory(const char *requested, std::string &directory) {
  char current[PATH_MAX];
  if (!::getcwd(current, sizeof(current))) {
    return errno;
  }
  if (!requested) {
    directory = current;
    return 0;
  }

  directory = normalized((requested[0] == '/') ? std::string(requested)
                                               : std::string(current) + "/" + requested);
  struct stat status{};
  if (::stat(directory.c_str(), &status)) {
    return errno;
  }
  return S_ISDIR(status.st_mode) ? 0 : ENOTDIR;
}

int waitChanged(uint64_t id, int options, uint64_t *ended, int *status,
                uint64_t *processorMicroseconds);

int wait(uint64_t id, int options, uint64_t *ended, int *status, uint64_t *processorMicroseconds) {
  return waitChanged(id, options, ended, status, processorMicroseconds);
}

int start(const SpawnRequest &request, uint64_t *id) { return spawn(request, id); }

// kill() of another process: a child as signalChild signals it, and any other through the Loader.
int signalAny(uint64_t id, int signal) {
  auto error = signalChild(id, signal);
  return (error == ESRCH) ? signalProgram(id, signal) : error;
}

constexpr SpawnOperations kOperations = {
    .start = start, .wait = wait, .signal = signalAny, .child = childProcess};

// Installed like library/base-cpp/files.cpp's table, for the same reason: the sysdep using it is in
// libbase, below this library.
struct Install {
  Install() { setSpawnOperations(&kOperations); }
};

const Install install;
} // namespace

int spawn(const SpawnRequest &request, uint64_t *id) {
  Given given;
  for (size_t index = 0; index < request.handleCount; ++index) {
    given.handles.emplace_back(request.handles[index].handle);
    given.ids.push_back(request.handles[index].id);
  }

  if (!request.name || !request.argumentCount ||
      ((request.debugProcess == nullptr) != (request.debugSuspension == nullptr))) {
    return EINVAL;
  }
  for (auto handleId : given.ids) {
    if (handleId >= kSystemStartupHandles) {
      return EINVAL;
    }
  }

  // The descriptors above the streams as they would cross a local socket, sent below with any
  // stream that can cross one, together on one channel the child's descriptor table reads them
  // back from. See localsockets.h.
  std::vector<files::PassedDescriptor> passed;
  std::vector<int> at;
  for (size_t index = 0; index < request.descriptorCount; ++index) {
    const auto &placed = request.descriptors[index];
    if ((placed.to <= 2) || (placed.to > 0xffff)) {
      return EBADF;
    }

    files::PassedDescriptor one;
    if (auto error = files::passDescriptor(placed.from, one)) {
      return error;
    }
    passed.push_back(std::move(one));
    at.push_back(placed.to);
  }

  const auto *files = fileOperations();
  if (!files || !files->duplicateHidden) {
    return ENOSYS;
  }

  // The working directory reaches the child as its PWD, every other entry as the caller gave it.
  // Without a directory of its own to give, the caller's environment goes as it is.
  std::string directory;
  if (int error = childDirectory(request.directory, directory); error && request.directory) {
    return error;
  }

  std::vector<std::string> entries;
  std::vector<const char *> environment;
  SpawnRequest launched = request;
  if (!directory.empty()) {
    for (size_t index = 0; index < request.environmentCount; ++index) {
      if (strncmp(request.environment[index], "PWD=", 4)) {
        environment.push_back(request.environment[index]);
      }
    }
    entries.push_back("PWD=" + directory);
    environment.push_back(entries.back().c_str());
    launched.environment = environment.data();
    launched.environmentCount = environment.size();
  }

  // The Loader takes bare names and absolute paths, so a relative path is made absolute from where
  // the child starts.
  std::string name;
  if ((request.name[0] != '/') && strchr(request.name, '/') && !directory.empty()) {
    name = normalized(directory + "/" + request.name);
    launched.name = name.c_str();
  }

  // -1 passes on what this process's descriptor of the same number is now, as a descriptor the
  // caller named is passed below: the stream this process was given, a file put there by dup2, and
  // so on. Only a stream this process was not given differs: the child has none either, so it
  // writes to the debug port as this process does.
  int descriptors[3] = {request.input, request.output, request.error};
  for (int index = 0; index < 3; ++index) {
    if (descriptors[index] >= 0) {
      continue;
    }

    int stream = -1;
    if (!files->streamIndex || files->streamIndex(index, &stream)) {
      continue;
    }
    const ChannelHandle given = (stream == 0)   ? base::standardInChannel()
                                : (stream == 1) ? base::standardOutChannel()
                                : (stream == 2) ? base::standardErrorChannel()
                                                : ChannelHandle();
    if ((stream < 0) || given.isValid()) {
      descriptors[index] = index;
    }
  }

  // For each stream that is one of our descriptors, the descriptor itself if it can be: a stream
  // this process was given as a channel of the child's own to its service, a pipe or pseudoterminal
  // end as its ring, and one that can pass over a local socket as it would, so a file shares its
  // position with this process. The child then shares it with whoever else holds it, and reads,
  // writes and polls it as it is. Otherwise a channel pair: the far end goes to the child in the
  // launch, and this end is served once the child exists. So is a given stream whose service makes
  // no channels, or has gone: sharing this process's own would let either take the other's replies.
  base::Channel handouts[3];
  RingHandout rings[3];
  base::Channel served[3];
  for (int index = 0; index < 3; ++index) {
    if (descriptors[index] < 0) {
      continue;
    }

    int stream = -1;
    if (files->streamIndex && !files->streamIndex(descriptors[index], &stream) && (stream >= 0) &&
        !files::cloneStream(stream, handouts[index])) {
      continue;
    }

    PagesetHandle pages;
    EventHandle event;
    if (files->ringEnd && !files->ringEnd(descriptors[index], &pages, &event)) {
      rings[index] = {base::Pageset(pages), base::Event(event)};
      continue;
    }

    files::PassedDescriptor itself;
    if (auto error = files::passDescriptor(descriptors[index], itself); !error) {
      passed.push_back(std::move(itself));
      at.push_back(index);
      continue;
    } else if (error != EOPNOTSUPP) {
      return error;
    }

    auto pair = base::Channel::create();
    served[index] = std::move(pair.first);
    handouts[index] = std::move(pair.second);
  }

  if (!passed.empty()) {
    Handle channel;
    if (auto error = files::writeSpawned(passed, at, &channel)) {
      return error;
    }
    given.ids.push_back(kDescriptorsStartupHandle);
    given.handles.emplace_back(channel);
  }

  base::Executor executor;
  if (!executor.valid()) {
    return ENOMEM;
  }

  ProcessHandle process;
  SuspendHandle suspension;
  int error = EIO;
  executor.spawn(launch(executor, launched, handouts, rings, given, process, suspension, error));
  executor.run();
  if (error) {
    return error;
  }

  base::Process child{base::ProcessRef(process)};
  base::Suspension held{suspension};
  ObjectInfo described;
  if (base::objectInfo(child.handle(), &described) != SystemCallError::kSuccess) {
    child.terminate(127);
    return EIO;
  }
  auto childId = described.id;

  // Started after the launch, since each waits on the child's handle to know when to stop and the
  // handle only exists once the launch replies. Anything the child sends first waits in the
  // channel.
  for (int index = 0; index < 3; ++index) {
    if (!served[index].valid()) {
      continue;
    }

    // Watching for the end is all the server does with it.
    ProcessHandle watched;
    if (base::handleDuplicate(child.handle(), ProcessRights::kObserve, &watched) !=
        SystemCallError::kSuccess) {
      continue;
    }

    // Keep a duplicate for the stream server, since the caller may close its descriptor as soon as
    // spawn returns (subprocess does this with its child pipe ends). A hidden one, since the caller
    // may also reuse a number this held, as a shell's `exec 3>&1` does: with an ordinary duplicate,
    // dup2() would replace it, and this thread would then serve and close the caller's descriptor.
    int held = -1;
    if (int error = files->duplicateHidden(descriptors[index], &held); error || (held < 0)) {
      base::handleClose(watched);
      continue;
    }

    // Detached rather than joined. A serving thread ends with its child (which is what the
    // duplicate above is for), except when blocked reading a pipe this process has neither written
    // nor closed, which never completes. Joining would turn that into a hang here.
    std::thread(serve, std::move(served[index]), held, watched).detach();
  }

  // The debugger's own handle, with every right the launch gave; the registry keeps the other.
  if (request.debugProcess) {
    ProcessHandle debugged;
    if (base::handleDuplicate(child.handle(), ProcessRights::kAll, &debugged) !=
        SystemCallError::kSuccess) {
      child.terminate(127);
      return EIO;
    }
    *request.debugProcess = debugged;
    *request.debugSuspension = held.release();
  }

  // SIGCHLD when it ends. The default drops it, so this costs a program that never asks nothing.
  if (base::attentionReportExit(child.handle()) != SystemCallError::kSuccess) {
    base::logWarning("A child's end will not be reported with SIGCHLD.");
  }

  {
    std::lock_guard locked(registryLock());
    releaseEnded();
    children().emplace(childId, Child{std::move(child)});
  }

  *id = childId;
  return 0;
}

namespace {

// Reports a stop or a resumption `options` asks for, as waitpid() encodes them, and forgets it.
// False, with nothing changed, if there is none to report. Called with the registry lock held.
bool reportChange(uint64_t id, Child &child, int options, uint64_t *ended, int *status,
                  uint64_t *processorMicroseconds) {
  if ((child.change == Child::Change::kStopped) && (options & WUNTRACED)) {
    *status = (child.stopSignal << 8) | 0x7f;
  } else if ((child.change == Child::Change::kContinued) && (options & WCONTINUED)) {
    *status = 0xffff;
  } else {
    return false;
  }
  child.change = Child::Change::kNone;
  *ended = id;
  if (processorMicroseconds) {
    *processorMicroseconds = 0;
  }
  return true;
}

// Forgets a child that has ended and reports it as waitpid() does: a child a signal ended (see
// exitSignal in <base/system/process.h>) as the signal in the low seven bits, which WIFSIGNALED and
// WTERMSIG read, and any other as its exit code in the second byte, which WIFEXITED and WEXITSTATUS
// read. Called with the registry lock held.
//
// Its processor time is read through the handle before it is closed: an ended process has left
// processList, but its object, and the total, last as long as a handle does.
//
// Collected once, so a second wait returns ECHILD, telling subprocess the child was already
// reaped.
void collect(uint64_t id, long code, uint64_t *ended, int *status,
             uint64_t *processorMicroseconds) {
  uint64_t used = 0;
  auto found = children().find(id);
  ObjectInfo described;
  if ((found != children().end()) &&
      (base::objectInfo(found->second.process.handle(), &described) == SystemCallError::kSuccess)) {
    used = described.process.processorMicroseconds;
  }
  addCollectedChildMicroseconds(used);

  children().erase(id);
  *ended = id;
  auto signal = exitSignal(code);
  *status = signal ? signal : static_cast<int>((code & 0xff) << 8);
  if (processorMicroseconds) {
    *processorMicroseconds = used;
  }
}

// waitFor(0): whichever child ends first.
//
// Each pass collects a child that has already ended, or binds every running child to a port of its
// own and waits for the first to report. Closing the port cancels the other bindings. The registry
// is checked again after waking rather than trusting the packet's key, since a thread waiting for
// one child by its ID may have collected it meanwhile.
//
// While ended children are released, each pass releases them instead, so the wait lasts until none
// is left and then fails with ECHILD.
int waitAny(int options, uint64_t *ended, int *status, uint64_t *processorMicroseconds) {
  auto block = !(options & WNOHANG);
  for (;;) {
    std::vector<std::pair<uint64_t, ProcessHandle>> running;
    {
      std::lock_guard held(registryLock());
      releaseEnded();
      if (children().empty()) {
        return ECHILD;
      }

      for (auto &[id, child] : children()) {
        if (reportChange(id, child, options, ended, status, processorMicroseconds)) {
          return 0;
        }
      }
      for (const auto &[id, child] : children()) {
        long code = 0;
        if (base::processGetExitCode(child.process.handle(), &code) == SystemCallError::kSuccess) {
          // One that ended after releaseEnded looked is released by the next pass.
          if (base::endedChildrenReleased()) {
            continue;
          }
          collect(id, code, ended, status, processorMicroseconds);
          return 0;
        }
        running.emplace_back(id, child.process.handle());
      }
    }

    if (!block) {
      *ended = 0;
      *status = 0;
      if (processorMicroseconds) {
        *processorMicroseconds = 0;
      }
      return 0;
    }

    PortHandle port;
    if (base::portCreate(&port) != SystemCallError::kSuccess) {
      return ENOMEM;
    }

    // kBadFile is a handle closed by a waiter that collected its child after the copy above, so
    // the next pass no longer sees it. Any other failure would recur on every pass.
    bool bound = false;
    auto waited = SystemCallError::kSuccess;
    for (const auto &[id, handle] : running) {
      auto binding = base::objectWaitAsync(handle, port, id, kSignalReady, kWaitOnce);
      if (binding == SystemCallError::kSuccess) {
        bound = true;
      } else if (binding != SystemCallError::kBadFile) {
        waited = binding;
      }
    }

    auto interrupted = false;
    if (bound && (waited == SystemCallError::kSuccess)) {
      base::AttentionWatch attention(port);
      PortPacket packet{};
      size_t count = 1;
      waited = base::portWait(port, &packet, &count, kDeadlineNever);
      interrupted = base::AttentionWatch::reports(packet);
    }
    base::handleClose(port);
    if (waited != SystemCallError::kSuccess) {
      return EIO;
    }
    if (interrupted) {
      return EINTR;
    }
  }
}
} // namespace

int waitFor(uint64_t id, bool block, uint64_t *ended, int *status,
            uint64_t *processorMicroseconds) {
  return waitChanged(id, block ? 0 : WNOHANG, ended, status, processorMicroseconds);
}

namespace {

// waitFor with waitpid()'s options: WNOHANG, and WUNTRACED and WCONTINUED for a stop or a
// resumption. A blocking wait wakes only for a child ending, since only this process stops and
// resumes its children.
int waitChanged(uint64_t id, int options, uint64_t *ended, int *status,
                uint64_t *processorMicroseconds) {
  auto block = !(options & WNOHANG);
  if (!id) {
    return waitAny(options, ended, status, processorMicroseconds);
  }

  ProcessHandle handle;
  {
    std::lock_guard held(registryLock());
    releaseEnded();
    auto found = children().find(id);
    if (found == children().end()) {
      return ECHILD;
    }
    if (reportChange(id, found->second, options, ended, status, processorMicroseconds)) {
      return 0;
    }
    handle = found->second.process.handle();
  }

  long code = 0;
  base::ProcessRef child(handle);
  if (!child.tryExitCode(&code)) {
    if (!block) {
      // WNOHANG with nothing to report: success, returning zero.
      *ended = 0;
      *status = 0;
      if (processorMicroseconds) {
        *processorMicroseconds = 0;
      }
      return 0;
    }

    // Interruptible as every blocking call is: EINTR for a caught attention event.
    if (auto error = base::awaitSignals(handle, kSignalReady, kDeadlineNever)) {
      return (error == EINTR) ? EINTR : EIO;
    }

    if (!child.tryExitCode(&code)) {
      return EIO;
    }
  }

  // ECHILD if another thread collected it meanwhile, or it was released because this process now
  // leaves its children uncollected.
  std::lock_guard held(registryLock());
  releaseEnded();
  if (!children().contains(id)) {
    return ECHILD;
  }
  collect(id, code, ended, status, processorMicroseconds);
  return 0;
}
} // namespace

ProcessPriority childPriority() {
  ObjectInfo self{};
  if (base::objectInfo(kCurrentProcess, &self) != SystemCallError::kSuccess) {
    return ProcessPriority::kNormal;
  }
  auto level = static_cast<ProcessPriority>(self.process.priority);
  return (level < ProcessPriority::kNormal) ? level : ProcessPriority::kNormal;
}

int childProcess(uint64_t id, ProcessHandle *child) {
  std::lock_guard held(registryLock());
  releaseEnded();
  auto found = children().find(id);
  if (found == children().end()) {
    return ESRCH;
  }
  auto error = base::handleDuplicate(found->second.process.handle(), kSameRights, child);
  return (error == SystemCallError::kSuccess)
             ? 0
             : ((error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE);
}

namespace {

// Stops a child as SIGSTOP and its relatives do, or resumes it as SIGCONT does, and tells this
// process with SIGCHLD, as a parent hears of either. Nothing is delivered to the child: it is
// suspended (processSuspend) whatever handler it has, and runs again when the suspension closes.
// Stopping one already stopped, or resuming one running, changes nothing. Called with the registry
// lock held.
int stopOrContinue(Child &child, int signal) {
  if (signal == SIGCONT) {
    if (!child.stopped.valid()) {
      return 0;
    }
    child.stopped.reset();
    child.change = Child::Change::kContinued;
  } else {
    if (child.stopped.valid()) {
      return 0;
    }
    SuspendHandle suspension;
    if (base::processSuspend(child.process.handle(), &suspension) != SystemCallError::kSuccess) {
      return EPERM;
    }
    child.stopped = base::Suspension(suspension);
    child.stopSignal = signal;
    child.change = Child::Change::kStopped;
  }
  (void)base::attentionPost(kCurrentProcess, kSignalChild);
  return 0;
}
} // namespace

int signalChild(uint64_t id, int signal) {
  ProcessHandle handle;
  {
    std::lock_guard held(registryLock());
    releaseEnded();
    auto found = children().find(id);
    if (found == children().end()) {
      return ESRCH;
    }
    switch (signal) {
    case SIGSTOP:
    case SIGTSTP:
    case SIGTTIN:
    case SIGTTOU:
    case SIGCONT:
      return stopOrContinue(found->second, signal);
    default:
      break;
    }
    handle = found->second.process.handle();
  }

  // Under no lock: a waiter collecting the child meanwhile closes the handle, which these then
  // find closed, as they would a child already gone.
  auto result = SystemCallError::kSuccess;
  if (signal == SIGKILL) {
    result = base::processTerminate(handle, signalledExitCode(SIGKILL));
  } else if (auto event = base::attentionEventOf(signal)) {
    result = base::attentionPost(handle, event);
  } else if (signal) {
    return EINVAL;
  }

  switch (result) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kAccessDenied:
    return EPERM;
  default:
    return ESRCH;
  }
}

namespace {
// Asks the Loader to post `events` to the program whose process is `id`, or to end it.
base::Task askLoaderToSignal(base::Executor &executor, uint64_t id, uint32_t events, bool end,
                             SystemCallError &status) {
  auto opened = co_await base::openService(executor, "loader");
  if (!opened.ok()) {
    status = opened.status();
    executor.stop();
    co_return;
  }

  base::rpc::Client transport(executor, opened.handles.service.take(),
                              ::desktop::rpc::Loader::kInterfaceId);
  ::desktop::rpc::Loader::Client loader(transport);
  transport.start();

  auto request = loader.signalRequest();
  request.setProcess(id);
  request.setEvents(events);
  request.setEnd(end);
  auto answer = co_await request.send();
  transport.stop();

  status = answer.ok() ? SystemCallError::kSuccess : answer.status();
  executor.stop();
}
} // namespace

int signalProgram(uint64_t id, int signal) {
  auto end = signal == SIGKILL;
  auto events = (signal && !end) ? base::attentionEventOf(signal) : 0;

  // A signal with no event, such as SIGUSR1 or SIGSTOP, only asks, so that an ID naming nothing is
  // ESRCH whatever the signal.
  auto status = SystemCallError::kUnexpected;
  base::Executor executor;
  executor.spawn(askLoaderToSignal(executor, id, events, end, status));
  executor.run();

  switch (status) {
  case SystemCallError::kSuccess:
    return (signal && !end && !events) ? EINVAL : 0;
  case SystemCallError::kNotFound:
    return ESRCH;
  case SystemCallError::kInvalid:
    return EINVAL;
  default:
    // Refused, or a restricted program not given `loader` at all.
    return EPERM;
  }
}
} // namespace desktop::base
