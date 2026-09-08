/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Starting a program, and waiting for it
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/spawn.h>
#include <console.capnp.h>
#include <console.rpc.h>
#include <errno.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <map>
#include <memory>
#include <mutex>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

// Starting a program, for anything that is not a shell.
//
// ports/zsh/launcher.cpp got here first and stays where it is: what it does is bound up with being
// a shell -- pipelines of several stages joined by buffers, a terminal handed to the foreground,
// interrupts turned into terminations, `2>&1` worked out from zsh's own descriptor table. What is
// here is the part underneath all of that, which is what anything else needs: start one program,
// give it these three streams, tell me when it has ended.
//
// The one translation is the same one the shell makes. A child is given *channels* -- see
// services/loader/loader.capnp -- and a POSIX caller has *descriptors*, so a descriptor that is to
// reach a child is served to it as a Stream from this side.
namespace desktop::base {
namespace {

// Serves one of this process's descriptors to a child, as the Stream a child reads and writes.
//
// Reads and writes go through the C library rather than reaching into the file table, so whatever
// the descriptor turns out to be -- a pipe, a file, one of this process's own streams -- answers
// the way it would if this process were using it.
class DescriptorStream : public ::desktop::rpc::Stream::Service {
public:
  explicit DescriptorStream(int descriptor) : descriptor_(descriptor) {}

  base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    uint32_t written = 0;
    if (data.size()) {
      auto moved = ::write(descriptor_, data.begin(), data.size());
      written = (moved > 0) ? static_cast<uint32_t>(moved) : 0;
    }

    context.results().setWritten(written);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto count = context.params().getCount();
    std::vector<uint8_t> buffer(count);
    long moved = 0;
    if (count) {
      auto got = ::read(descriptor_, buffer.data(), buffer.size());
      moved = (got > 0) ? got : 0;
    }

    auto data = context.results().initData(static_cast<unsigned>(moved));
    for (long index = 0; index < moved; ++index) {
      data[static_cast<unsigned>(index)] = buffer[static_cast<size_t>(index)];
    }
    context.reply();
    co_return;
  }

  // None of these is a terminal. A child given one of these for its standard output is a child
  // whose isatty() says no, which is what a program checks before laying its output out for a
  // screen.
  base::rpc::Handled mode(ModeContext context) override {
    context.results().setTerminal(false);
    context.reply();
    co_return;
  }

  base::rpc::Handled setMode(SetModeContext context) override {
    context.results().setAccepted(false);
    context.reply();
    co_return;
  }

  base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(0);
    context.results().setRows(0);
    context.reply();
    co_return;
  }

  // Asked of the descriptor rather than answered yes, because it may be a pipe: a child polling
  // its own input has to be told when there is nothing there, or it spins.
  base::rpc::Handled readiness(ReadinessContext context) override {
    bool readable = true;
    bool writable = true;
    if (const auto *files = fileOperations(); files && files->readiness) {
      (void)files->readiness(descriptor_, &readable, &writable);
    }

    context.results().setReadable(readable);
    context.results().setWritable(writable);
    context.reply();
    co_return;
  }

private:
  int descriptor_;
};

// Ends the serving thread's loop when the child it was serving has gone.
//
// On that thread's own executor, because stopping one from outside would not wake it: it is
// sitting in a port wait for the child's next request, and Executor::stop only takes effect
// between packets.
base::Task endWhenChildDoes(base::Executor &executor, ProcessHandle process) {
  co_await base::Awaitable(executor, process);
  executor.stop();
}

// One thread per served descriptor, which is the whole reason this is threads and not one loop.
//
// A child whose standard input is a pipe nothing has written to yet leaves this blocked inside
// ::read until something does. Were the same thread serving the child's standard output, that
// output would go unattended for as long as the read waited -- and a child that writes before it
// reads would then be waiting for a thread that is waiting for it.
void serve(ChannelHandle channel, int descriptor, ProcessHandle process) {
  base::Executor executor;
  if (!executor.valid()) {
    base::handleClose(channel);
    base::handleClose(process);
    (void)::close(descriptor);
    return;
  }

  DescriptorStream service(descriptor);
  ::desktop::rpc::Stream::Server server(executor, channel, service);
  server.start();
  executor.spawn(endWhenChildDoes(executor, process));
  executor.run();

  server.stop();
  base::handleClose(process);

  // The duplicate this thread was given, and the last thing holding that end of a pipe open: the
  // caller's own descriptor went as soon as it had handed it over. Closing it here is what tells
  // whoever is at the other end that the child has finished with it.
  (void)::close(descriptor);
}

// What was started and has not been collected.
struct Child {
  base::Process process;
};

std::mutex &registryLock() {
  static std::mutex lock;
  return lock;
}

std::map<uint64_t, Child> &children() {
  static std::map<uint64_t, Child> started;
  return started;
}

// The launch itself, which is one message once the streams are ready.
base::Task launch(base::Executor &executor, const SpawnRequest &request,
                  const ChannelHandle streams[3], ProcessHandle &process, int &error) {
  auto bootstrap = base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    error = ENOSYS;
    executor.stop();
    co_return;
  }

  base::rpc::Client registryTransport(executor, bootstrap,
                                      ::desktop::rpc::ServiceRegistry::kInterfaceId);
  ::desktop::rpc::ServiceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto open = registry.openRequest();
  open.setName("loader");
  auto opened = co_await open.send();
  registryTransport.stop();
  if (!opened.ok()) {
    error = ENOSYS;
    executor.stop();
    co_return;
  }

  base::rpc::Client loaderTransport(executor, opened.handles.service,
                                    ::desktop::rpc::Loader::kInterfaceId);
  ::desktop::rpc::Loader::Client loader(loaderTransport);
  loaderTransport.start();

  auto message = loader.launchRequest();
  message.setName(request.name);

  auto arguments = message.initArguments(static_cast<unsigned>(request.argumentCount));
  for (unsigned index = 0; index < arguments.size(); ++index) {
    arguments.set(index, request.arguments[index]);
  }

  auto environment = message.initEnvironment(static_cast<unsigned>(request.environmentCount));
  for (unsigned index = 0; index < environment.size(); ++index) {
    environment.set(index, request.environment[index]);
  }

  // Absent means the child finds the console itself, which is what -1 asked for.
  if (streams[0].isValid()) {
    message.handles.standardIn = base::ChannelRef(streams[0]);
  }
  if (streams[1].isValid()) {
    message.handles.standardOut = base::ChannelRef(streams[1]);
  }
  if (streams[2].isValid()) {
    message.handles.standardError = base::ChannelRef(streams[2]);
  }

  auto launched = co_await message.send();
  loaderTransport.stop();
  if (!launched.ok()) {
    error = ENOENT;
    executor.stop();
    co_return;
  }

  process = launched.handles.process;
  error = 0;
  executor.stop();
}

base::Task waitForEnd(base::Executor &executor, ProcessHandle process, int &error) {
  error = (co_await base::Awaitable(executor, process) == SystemCallError::kSuccess) ? 0 : EIO;
  executor.stop();
}

int wait(uint64_t id, bool block, uint64_t *ended, int *status) {
  return waitFor(id, block, ended, status);
}

constexpr SpawnOperations kOperations = {.wait = wait};

// Installed the way library/base-cpp/files.cpp installs its own, and for the same reason: the
// sysdep that needs it is in libbase, below this.
struct Install {
  Install() { setSpawnOperations(&kOperations); }
};

const Install install;
} // namespace

int spawn(const SpawnRequest &request, uint64_t *id) {
  if (!request.name || !request.argumentCount) {
    return EINVAL;
  }

  // A channel pair per stream that is a descriptor of ours: the far end goes to the child in the
  // launch, and this side is served once the child exists.
  const int descriptors[3] = {request.input, request.output, request.error};
  base::Channel served[3];
  ChannelHandle handouts[3];

  for (int index = 0; index < 3; ++index) {
    if (descriptors[index] < 0) {
      continue;
    }

    auto pair = base::Channel::create();
    served[index] = std::move(pair.first);
    handouts[index] = pair.second.release();
  }

  const auto *files = fileOperations();
  if (!files || !files->duplicate) {
    return ENOSYS;
  }

  base::Executor executor;
  if (!executor.valid()) {
    return ENOMEM;
  }

  ProcessHandle process;
  int error = EIO;
  executor.spawn(launch(executor, request, handouts, process, error));
  executor.run();
  if (error) {
    return error;
  }

  base::Process child{base::ProcessRef(process)};
  uint64_t childId = 0;
  uint64_t parentId = 0;
  if (base::processGetIds(child.handle(), &childId, &parentId) != SystemCallError::kSuccess) {
    child.terminate(127);
    return EIO;
  }

  // Started after the launch rather than before it, because each one waits on the child's handle
  // to know when to stop and there is no handle until the launch has answered. Anything the child
  // sends before its thread is running waits in the channel, which is what a channel is for.
  for (int index = 0; index < 3; ++index) {
    if (descriptors[index] < 0) {
      continue;
    }

    ProcessHandle watched;
    if (base::handleDuplicate(child.handle(), ProcessRights::kAll, &watched) !=
        SystemCallError::kSuccess) {
      continue;
    }

    // **A duplicate of the descriptor, not the descriptor.**
    //
    // A caller closes its copy of what it gave the child as soon as it has given it -- that is
    // what a caller does after fork(), where the child got copies of its own and the parent's are
    // the ones it must not keep. Here there is no fork and no copies, so the descriptor the
    // caller closes is the one this thread is reading and writing. Without this,
    // Lib/subprocess.py's own _close_pipe_fds turns every served stream into EBADF the moment the
    // child starts -- and, for a pipe, drops the count of the ends holding it open, so the caller
    // reads end of file instead of the child's output.
    //
    // Duplicating is what fork was doing. This is the same thing, said where the copy has to be
    // made on purpose.
    int held = -1;
    if (int error = files->duplicate(descriptors[index], 0, &held); error || (held < 0)) {
      base::handleClose(watched);
      continue;
    }

    // Detached rather than joined. A serving thread ends when the child does -- that is what the
    // duplicate above is for -- except when it is inside a read of a pipe this process has neither
    // written to nor closed, which nothing can complete. Joining would make that a hang here
    // instead of a thread nobody is waiting for.
    std::thread(serve, served[index].release(), held, watched).detach();
  }

  {
    std::lock_guard held(registryLock());
    children().emplace(childId, Child{std::move(child)});
  }

  *id = childId;
  return 0;
}

int waitFor(uint64_t id, bool block, uint64_t *ended, int *status) {
  ProcessHandle handle;
  {
    std::lock_guard held(registryLock());
    auto found = children().find(id);
    if (found == children().end()) {
      return ECHILD;
    }
    handle = found->second.process.handle();
  }

  long code = 0;
  base::ProcessRef child(handle);
  if (!child.tryExitCode(&code)) {
    if (!block) {
      // WNOHANG with nothing to report, which is a success answering zero rather than an error.
      *ended = 0;
      *status = 0;
      return 0;
    }

    base::Executor executor;
    if (!executor.valid()) {
      return ENOMEM;
    }

    int error = EIO;
    executor.spawn(waitForEnd(executor, handle, error));
    executor.run();
    if (error) {
      return error;
    }

    if (!child.tryExitCode(&code)) {
      return EIO;
    }
  }

  // Collected once, so that a second wait on the same child is ECHILD rather than the same answer
  // twice -- which is what tells subprocess it has already reaped this one.
  {
    std::lock_guard held(registryLock());
    children().erase(id);
  }

  // The shape POSIX encodes: the code in the second byte, which is what WIFEXITED reads as a
  // normal exit and WEXITSTATUS reads as the number. Nothing here is stopped or signalled.
  *ended = id;
  *status = static_cast<int>((code & 0xff) << 8);
  return 0;
}
} // namespace desktop::base
