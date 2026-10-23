#include "desktop.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/object.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/spawn.h>
#include <base/system/attention.h>
#include <base/timer.h>
#include <desktop/types.h>
#include <errno.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <memory>
#include <optional>
#include <pthread.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <signal.h>
#include <string>
#include <terminal.rpc.h>
#include <unistd.h>
#include <vector>

// zsh's own warning, which prefixes the shell's name and the script position as its other
// diagnostics do (Src/utils.c).
extern "C" void zwarn(const char *format, ...);

namespace desktop {
namespace {

// The level a stage starts at, as base::spawn would ask for it: the shell's own when that is below
// normal.
::LaunchPriority launchPriority() {
  switch (base::childPriority()) {
  case ProcessPriority::kIdle:
    return ::LaunchPriority::IDLE;
  case ProcessPriority::kLow:
    return ::LaunchPriority::LOW;
  default:
    return ::LaunchPriority::NORMAL;
  }
}

size_t vectorLength(char *const values[]) {
  size_t count = 0;
  if (values) {
    while (values[count]) {
      ++count;
    }
  }
  return count;
}

// Replaced rather than appended, since getenv() returns the first match and zsh already has its own
// PWD here. zsh's directory name and getcwd()'s agree when there are no symbolic links; if they
// differ, getcwd() is correct.
std::vector<std::string> childEnvironment(char *const environment[], const std::string &directory) {
  std::vector<std::string> values;
  auto replaced = false;

  for (size_t index = 0; index < vectorLength(environment); ++index) {
    std::string entry(environment[index]);
    if (entry.starts_with("PWD=")) {
      entry = "PWD=" + directory;
      replaced = true;
    }
    values.push_back(std::move(entry));
  }

  if (!replaced) {
    values.push_back("PWD=" + directory);
  }

  return values;
}

bool passStream(ChannelHandle source, base::Channel &destination) {
  if (!source.isValid()) {
    return true;
  }
  ChannelHandle duplicate;
  if (base::handleDuplicate(source, ChannelRights::kAll, &duplicate) != SystemCallError::kSuccess) {
    return false;
  }
  destination = base::Channel(duplicate);
  return true;
}

// A Stream this process serves, and the channels handed out for it.
//
// Children receive channels rather than descriptors (see services/loader/loader.capnp), so anything
// the shell wants a child to read or write that is not already a channel is served from here. Each
// handout is a channel pair with its own server, since a channel serves one caller; they share the
// object below.
class ServedStream : public rpc::Stream::Service {
public:
  explicit ServedStream(base::Executor &executor) : executor_(executor) {}

  void shutdown() {
    for (auto &endpoint : endpoints_) {
      endpoint->server->close();
    }
  }

  // Whether every endpoint's loop has ended. Their servers need not be idle as well: no handler
  // here suspends.
  bool finished() const {
    return std::all_of(endpoints_.begin(), endpoints_.end(),
                       [](const auto &endpoint) { return endpoint->server->finished(); });
  }

protected:
  base::Channel endpoint() {
    auto pair = base::Channel::create();
    auto endpoint = std::make_unique<Endpoint>();
    endpoint->server =
        std::make_unique<rpc::Stream::Server>(executor_, std::move(pair.first), *this);
    endpoint->server->start();
    endpoints_.push_back(std::move(endpoint));
    return std::move(pair.second);
  }

  base::Executor &executor_;

private:
  struct Endpoint {
    std::unique_ptr<rpc::Stream::Server> server;
  };

  std::vector<std::unique_ptr<Endpoint>> endpoints_;
};

// One of a child's three streams: a channel, or a pipe or pseudoterminal end's pages and event (see
// services/loader/loader.capnp).
struct Handout {
  base::Channel channel;
  base::Pageset pages;
  base::Event event;
};

// A pipe or pseudoterminal end this shell holds as `descriptor`, given to a child as it is, so the
// child reads or writes it itself. False for a descriptor that is neither.
bool ringHandout(int descriptor, Handout &into) {
  const auto *files = base::fileOperations();
  PagesetHandle pages;
  EventHandle event;
  if ((descriptor < 0) || !files || !files->ringEnd || files->ringEnd(descriptor, &pages, &event)) {
    return false;
  }
  into.pages = base::Pageset(pages);
  into.event = base::Event(event);
  return true;
}

// Serves a shell descriptor to a child as a Stream. Existing inherited streams pass their channels
// directly to avoid executor reentrancy, and pipe and pseudoterminal ends are given as they are. A
// descriptor of -1 discards writes for >&-; unlike POSIX close redirection, those writes do not
// fail.
class FileStream : public ServedStream {
public:
  FileStream(base::Executor &executor, int descriptor)
      : ServedStream(executor), descriptor_(descriptor) {}

  base::Channel handout() { return endpoint(); }

  base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    auto written = static_cast<uint32_t>(data.size());
    if (data.size() && (descriptor_ >= 0)) {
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
    if (count && (descriptor_ >= 0)) {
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

  // The descriptor's own event, if it has one. A file has none and is always ready: reading and
  // writing are copies to and from its pages, so there is nothing for poll() to wait on.
  base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    EventHandle event;
    if (const auto *files = base::fileOperations();
        files && files->readinessEvent && (descriptor_ >= 0)) {
      (void)files->readinessEvent(descriptor_, &event);
    }

    context.handles.event = base::Event(event);
    context.reply();
    co_return;
  }

private:
  int descriptor_;
};

// The interrupts, window changes and hang-ups a pipeline is given while it runs. They reach the
// shell as attention events, from its terminal or whoever started it, and were meant for what is in
// front of the terminal: the command. See services/terminal.md#interrupts-and-window-changes.
constexpr uint32_t kForwarded = kSignalInterrupt | kSignalWindowChange | kSignalHangUp;

// The external commands of one pipeline, started together and waited for.
//
// While they run, the shell holds SIGINT, SIGWINCH and SIGHUP, so its own handlers do not run for
// them, and passes each one to every stage still running instead, as a terminal gives its signals
// to the foreground job. A stage's own action decides what follows: by default an interrupt ends
// it with 130, the status SIGINT gives.
//
// It holds SIGCHLD too, and posts it to itself as each stage ends, so the shell's handler runs as
// the pipeline finishes, where a forking shell's runs while it waits for its foreground job.
class Pipeline {
public:
  Pipeline(base::Executor &executor, const desktop_zsh_pipeline_stage *stages, size_t count,
           const std::vector<std::string> &environment, int statuses[])
      : executor_(executor), stages_(stages), count_(count), environment_(environment),
        statuses_(statuses), joints_(count ? count - 1 : 0), children_(count),
        ended_(count, false) {}

  ~Pipeline() {
    for (size_t index = 0; index < joints_.size(); ++index) {
      closeJoint(index);
    }

    // What arrived after the watch ended is the shell's again, and its handler runs here if one is
    // waiting.
    if (holding_) {
      (void)pthread_sigmask(SIG_SETMASK, &held_, nullptr);
    }
  }

  base::Task run() {
    watchAttention();

    if (!base::bootstrapChannel().isValid() || !makeJoints()) {
      failAll(127);
      co_return;
    }

    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      failAll(127);
      co_return;
    }

    base::rpc::Client loaderTransport(executor_, opened.handles.service.take(),
                                      rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(loaderTransport);
    loaderTransport.start();

    for (size_t index = 0; index < count_; ++index) {
      if (interrupted_) {
        abortLaunch(index, 130, false);
        break;
      }

      auto request = loader.launchRequest();
      request.setName(stages_[index].path);
      request.setPriority(launchPriority());

      auto argumentList =
          request.initArguments(static_cast<unsigned>(vectorLength(stages_[index].arguments)));
      for (unsigned argument = 0; argument < argumentList.size(); ++argument) {
        argumentList.set(argument, stages_[index].arguments[argument]);
      }

      auto environmentList = request.initEnvironment(static_cast<unsigned>(environment_.size()));
      for (unsigned entry = 0; entry < environmentList.size(); ++entry) {
        environmentList.set(entry, environment_[entry].c_str());
      }

      // Each of the three comes from the stage's redirection, else the pipe if the stage is
      // connected on that side, else the shell's own descriptor.
      auto outputOf = [&](Handout &into) {
        if (stages_[index].output >= 0) {
          into = fileStream(stages_[index].output);
          return true;
        }
        if (index + 1 < count_) {
          return ringHandout(joints_[index].write, into);
        }
        return shellStream(1, into);
      };

      Handout input;
      Handout output;
      Handout error;
      auto streamsReady = true;
      if (stages_[index].input >= 0) {
        input = fileStream(stages_[index].input);
      } else if (index) {
        streamsReady = ringHandout(joints_[index - 1].read, input);
      } else {
        streamsReady = shellStream(0, input);
      }

      streamsReady = streamsReady && outputOf(output);

      if (stages_[index].error >= 0) {
        error = fileStream(stages_[index].error);
      } else if (stages_[index].pipe_error) {
        // The output source is requested again rather than reused: each source hands out new
        // handles per caller, so a second request gives a second writer of the same stream.
        streamsReady = streamsReady && outputOf(error);
      } else {
        streamsReady = streamsReady && shellStream(2, error);
      }

      request.handles.standardIn = std::move(input.channel);
      request.handles.standardOut = std::move(output.channel);
      request.handles.standardError = std::move(error.channel);
      request.handles.standardInRing = std::move(input.pages);
      request.handles.standardInRingEvent = std::move(input.event);
      request.handles.standardOutRing = std::move(output.pages);
      request.handles.standardOutRingEvent = std::move(output.event);
      request.handles.standardErrorRing = std::move(error.pages);
      request.handles.standardErrorRingEvent = std::move(error.event);

      // The stage now holds its ends of the pipes on either side, and the shell keeps none: a
      // stage's reader sees the end of its input once the stage before it and any process it passed
      // its output to are done, and a writer whose reader has gone fails with EPIPE.
      if (index) {
        closeDescriptor(joints_[index - 1].read);
      }
      if (index + 1 < count_) {
        closeDescriptor(joints_[index].write);
      }

      if (!streamsReady) {
        statuses_[index] = 127;
        abortLaunch(index + 1, 127);
        break;
      }

      auto launched = co_await request.send();
      if (!launched.ok()) {
        refusal_ = launched.status();
        refused_ = index;
        statuses_[index] = (refusal_ == SystemCallError::kAccessDenied) ? 126 : 127;
        abortLaunch(index + 1, 127);
        break;
      }

      children_[index] = launched.handles.process.take();
      ++running_;
      executor_.spawn(wait(index));

      // The interrupt may have been typed while the Loader was answering, before there was a
      // handle for this child. There is one now, and the child is told of it as the others were.
      if (interrupted_) {
        (void)base::attentionPost(children_[index].handle(), kSignalInterrupt);
        abortLaunch(index + 1, 130, false);
        break;
      }
    }

    loaderTransport.close();
    launching_ = false;
    stopIfDone();
  }

  // The stage the Loader refused to start, and why, for the shell to report as an exec failure
  // would be: once the pipeline is done, since the report is a write to the shell's own standard
  // error, which may be a stream this executor is not serving.
  std::optional<size_t> refused() const { return refused_; }
  int refusalError() const {
    switch (refusal_) {
    case SystemCallError::kAccessDenied:
      return EACCES;
    case SystemCallError::kBusy:
      return ETXTBSY;
    case SystemCallError::kOutOfBounds:
      return E2BIG;
    default:
      return ENOENT;
    }
  }

private:
  // Passes `events` to every stage still running. An interrupt also stops the pipeline launching
  // what it has not yet.
  void forward(uint32_t events) {
    if (events & kSignalInterrupt) {
      interrupted_ = true;
    }
    for (size_t index = 0; index < count_; ++index) {
      if (children_[index].valid() && !ended_[index]) {
        (void)base::attentionPost(children_[index].handle(), events);
      }
    }
  }

  // Holds the forwarded signals and SIGCHLD, and watches the shell's attention object for the
  // forwarded ones until the pipeline is done. Holding is what keeps them waiting to be taken here:
  // one with no handler would otherwise end the shell, and one with a handler would run it at the
  // shell's next blocking call. One that arrived after the line was entered and before this began
  // counts too: the shell had stopped reading, so it was meant for the command.
  void watchAttention() {
    sigset_t kept;
    sigemptyset(&kept);
    sigaddset(&kept, SIGINT);
    sigaddset(&kept, SIGWINCH);
    sigaddset(&kept, SIGHUP);
    sigaddset(&kept, SIGCHLD);
    holding_ = !pthread_sigmask(SIG_BLOCK, &kept, &held_);

    AttentionHandle attention;
    if (!holding_ || (base::attentionOpen(&attention) != SystemCallError::kSuccess)) {
      return;
    }
    attention_ = base::OwnedHandle(attention);
    watching_ = true;
    executor_.spawn(watch());
  }

  base::Task watch() {
    while (!cleaning_) {
      uint32_t taken = 0;
      if ((base::attentionTake(kForwarded, &taken) == SystemCallError::kSuccess) && taken) {
        forward(taken);
      }
      if (co_await base::Awaitable(executor_, attention_.handle(), kForwarded) !=
          SystemCallError::kSuccess) {
        break;
      }
    }
    watching_ = false;
  }

  // A descriptor this shell holds on a stage's behalf, for the child that requested it: the end
  // itself if it is a pipe end, and otherwise served from here.
  Handout fileStream(int descriptor) {
    Handout into;
    if (!ringHandout(descriptor, into)) {
      files_.push_back(std::make_unique<FileStream>(executor_, descriptor));
      into.channel = files_.back()->handout();
    }
    return into;
  }

  // A pipe between each stage and the next, held in this shell's descriptor table until both its
  // stages have their ends. Each launch closes what it was given, and an aborted pipeline closes
  // the rest.
  bool makeJoints() {
    const auto *files = base::fileOperations();
    for (auto &joint : joints_) {
      int ends[2] = {-1, -1};
      if (!files || !files->pipe || files->pipe(ends)) {
        return false;
      }
      joint.read = ends[0];
      joint.write = ends[1];
    }
    return true;
  }

  static void closeDescriptor(int &descriptor) {
    if (descriptor >= 0) {
      (void)::close(descriptor);
      descriptor = -1;
    }
  }

  void closeJoint(size_t index) {
    closeDescriptor(joints_[index].read);
    closeDescriptor(joints_[index].write);
  }

  // What a child's descriptor should be, given the shell's current descriptor.
  //
  // zsh has already applied any redirection to its own table, so the descriptor reflects it. A
  // descriptor that is still a stream this process was given is passed as a duplicate of that
  // channel, the common case; given none, the child has none either. A pipe end, including one
  // this shell was started with, is given as it is. A file is served from here. A closed
  // descriptor is served as a stream that discards writes.
  bool shellStream(int descriptor, Handout &into) {
    int stream = -1;
    const auto *files = base::fileOperations();
    auto closed = !files || !files->streamIndex || files->streamIndex(descriptor, &stream);

    if (!closed && (stream >= 0)) {
      ChannelHandle given;
      switch (stream) {
      case 0:
        given = base::standardInChannel();
        break;
      case 1:
        given = base::standardOutChannel();
        break;
      default:
        given = base::standardErrorChannel();
        break;
      }
      return passStream(given, into.channel);
    }

    into = fileStream(closed ? -1 : descriptor);
    return true;
  }

  base::Task wait(size_t index) {
    auto child = children_[index].handle();
    if (co_await base::Awaitable(executor_, child) == SystemCallError::kSuccess) {
      long code = 127;
      if (base::processGetExitCode(child, &code) == SystemCallError::kSuccess) {
        // A stage a signal ended reports 128 plus the signal, as a shell reports one.
        auto signal = exitSignal(code);
        statuses_[index] = signal ? 128 + signal : static_cast<int>(code & 0xff);
      }
    }

    // The stage before one that has ended is ended as SIGPIPE ends one, status 141. Its next
    // write to the pipe would raise SIGPIPE and end it so itself, but it may not write again: it
    // may be ignoring SIGPIPE, or waiting on something else.
    ended_[index] = true;
    if (index && !ended_[index - 1]) {
      (void)base::processTerminate(children_[index - 1].handle(), signalledExitCode(SIGPIPE));
    }

    // SIGCHLD, held until the pipeline is done. Posted here rather than reported with
    // attentionReportExit, whose post follows this wait's wake and could land at any later
    // blocking call. zsh's handler collects with wait(), which finds no child, since zsh starts
    // none itself.
    (void)base::attentionPost(kCurrentProcess, kSignalChild);

    --running_;
    stopIfDone();
    co_return;
  }

  void failAll(int status) {
    std::fill(statuses_, statuses_ + count_, status);
    launching_ = false;
    stopIfDone();
  }

  // Gives up on the stages from `unlaunched` on, which report `status`. Those already running are
  // ended with it too unless `endLaunched` is false, as after an interrupt, which they were told of
  // and whose action is theirs.
  void abortLaunch(size_t unlaunched, int status, bool endLaunched = true) {
    for (size_t index = unlaunched; index < count_; ++index) {
      statuses_[index] = status;
    }
    for (size_t index = 0; index < count_; ++index) {
      if (index < joints_.size()) {
        closeJoint(index);
      }
      if (endLaunched && children_[index].valid() && !ended_[index]) {
        (void)base::processTerminate(children_[index].handle(), status);
      }
    }
  }

  void stopIfDone() {
    if (!launching_ && !running_ && !cleaning_) {
      cleaning_ = true;
      executor_.spawn(cleanup());
    }
  }

  base::Task cleanup() {
    // Closing the watched handle cancels the watcher's wait, and it ends on its next turn.
    attention_.reset();
    if (watching_) {
      auto timer = base::Timer::create();
      while (watching_) {
        timer.setAfter(std::chrono::microseconds(1));
        (void)co_await base::Awaitable(executor_, timer.handle());
      }
    }

    std::vector<ServedStream *> served;
    for (auto &file : files_) {
      served.push_back(file.get());
    }

    for (auto *stream : served) {
      stream->shutdown();
    }

    if (!served.empty()) {
      auto timer = base::Timer::create();
      while (!std::all_of(served.begin(), served.end(),
                          [](const auto *stream) { return stream->finished(); })) {
        timer.setAfter(std::chrono::microseconds(1));
        (void)co_await base::Awaitable(executor_, timer.handle());
      }
    }

    executor_.stop();
  }

  base::Executor &executor_;
  const desktop_zsh_pipeline_stage *stages_;
  size_t count_;
  const std::vector<std::string> &environment_;
  int *statuses_;

  // The pipe between stage i and i + 1, by descriptor in this shell's table, -1 once given away.
  struct Joint {
    int read = -1;
    int write = -1;
  };
  std::vector<Joint> joints_;

  // The shell's attention object, watched while the pipeline runs, and the mask to restore once it
  // is done.
  base::OwnedHandle attention_;
  bool watching_ = false;
  sigset_t held_{};
  bool holding_ = false;

  // One per redirected descriptor given to a child, kept until every child has ended: the child
  // holds a channel to it.
  std::vector<std::unique_ptr<FileStream>> files_;
  std::vector<base::Process> children_;
  std::vector<bool> ended_;
  size_t running_ = 0;
  bool launching_ = true;
  bool cleaning_ = false;
  bool interrupted_ = false;
  std::optional<size_t> refused_;
  SystemCallError refusal_ = SystemCallError::kSuccess;
};

// `path` with `.` and `..` taken by name, as posix_spawn takes a relative program name
// (library/base-cpp/spawn.cpp): the Loader walks no dot components, so `./prog` reaches it as
// `/directory/prog`.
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

int runPipeline(const desktop_zsh_pipeline_stage *stages, size_t count, char *const environment[],
                int statuses[]) {
  if (!stages || !count || !statuses) {
    return 127;
  }

  char current[1024];
  if (!getcwd(current, sizeof(current))) {
    std::fill(statuses, statuses + count, 127);
    return 127;
  }

  auto values = childEnvironment(environment, current);
  std::vector<std::string> paths;
  paths.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    std::string path(stages[index].path ? stages[index].path : "");
    if (!path.empty()) {
      path = normalized((path.front() == '/') ? path : std::string(current) + '/' + path);
    }
    paths.push_back(std::move(path));
  }

  std::vector<desktop_zsh_pipeline_stage> normalized;
  normalized.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    // The stage as given, with only the path replaced. Copied rather than rebuilt field by field,
    // so fields added to the stage are carried over without editing this.
    normalized.push_back(stages[index]);
    normalized.back().path = paths[index].c_str();
  }

  base::Executor executor;
  if (!executor.valid()) {
    std::fill(statuses, statuses + count, 127);
    return 127;
  }

  std::fill(statuses, statuses + count, 127);
  Pipeline pipeline(executor, normalized.data(), count, values, statuses);
  executor.spawn(pipeline.run());
  executor.run();

  // As upstream reports an exec that failed: "zsh: no such file or directory: ./prog".
  if (auto refused = pipeline.refused()) {
    zwarn("%e: %s", pipeline.refusalError(), stages[*refused].path);
  }
  return 0;
}

} // namespace

extern "C" int desktop_zsh_here_descriptor(const char *bytes, size_t length) {
  const auto *files = base::fileOperations();
  if (!files || !files->openMemory) {
    return -1;
  }

  int descriptor = -1;
  return files->openMemory(bytes, length, &descriptor) ? -1 : descriptor;
}

extern "C" int desktop_zsh_launch(const char *path, char *const arguments[],
                                  char *const environment[]) {
  std::string absolute(path ? path : "");
  if (absolute.empty()) {
    return 127;
  }

  desktop_zsh_pipeline_stage stage{};
  stage.path = absolute.c_str();
  stage.arguments = arguments;
  stage.input = -1;
  stage.output = -1;
  stage.error = -1;
  int status = 127;
  (void)runPipeline(&stage, 1, environment, &status);
  return status;
}

extern "C" int desktop_zsh_launch_pipeline(const desktop_zsh_pipeline_stage *stages, size_t count,
                                           char *const environment[], int statuses[]) {
  return runPipeline(stages, count, environment, statuses);
}

} // namespace desktop
