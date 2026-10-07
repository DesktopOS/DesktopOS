#include "desktop.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/process.h>
#include <base/publisher.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <deque>
#include <desktop/types.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <terminal.rpc.h>
#include <unistd.h>
#include <vector>

namespace desktop {
namespace {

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
      endpoint->server->stop();
      endpoint->channel.close();
    }
  }

  bool finished() const {
    return std::all_of(endpoints_.begin(), endpoints_.end(),
                       [](const auto &endpoint) { return endpoint->server->finished(); });
  }

protected:
  base::Channel endpoint() {
    auto pair = base::Channel::create();
    auto endpoint = std::make_unique<Endpoint>();
    endpoint->channel = std::move(pair.first);
    endpoint->server =
        std::make_unique<rpc::Stream::Server>(executor_, endpoint->channel.handle(), *this);
    endpoint->server->start();
    endpoints_.push_back(std::move(endpoint));
    return std::move(pair.second);
  }

  base::Executor &executor_;

private:
  struct Endpoint {
    base::Channel channel;
    std::unique_ptr<rpc::Stream::Server> server;
  };

  std::vector<std::unique_ptr<Endpoint>> endpoints_;
};

// The middle of a pipeline is a Stream service, not a kernel object. A write stays pending while
// the 64 KB buffer is full, and a read while it is empty. Those pending calls provide
// backpressure, so neither child outruns the other and the shell never needs to clone itself to
// wait on both sides.
class PipeStream : public ServedStream {
public:
  using ServedStream::ServedStream;

  base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    if (!data.size() || !readerOpen_) {
      context.results().setWritten(0);
      context.reply();
      co_return;
    }

    if (buffer_.size() == kCapacity) {
      writers_.push_back(std::move(context));
      co_return;
    }

    accept(context);
    answerReaders();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    if (!context.params().getCount() || !buffer_.empty() || !writerOpen_) {
      answer(context);
      acceptWriters();
      co_return;
    }

    readers_.push_back(std::move(context));
    co_return;
  }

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

  // Both endpoints watch one state: the reader asks about readable and the writer about writable.
  base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.handles.event = base::Event(readiness_.subscribe());
    context.reply();
    co_return;
  }

  base::Channel writer() { return endpoint(); }
  base::Channel reader() { return endpoint(); }

  void closeWriter() {
    writerOpen_ = false;
    publish();
    while (!writers_.empty()) {
      auto context = std::move(writers_.front());
      writers_.pop_front();
      context.results().setWritten(0);
      context.reply();
    }
    answerReaders();
  }

  void closeReader() {
    readerOpen_ = false;
    buffer_.clear();
    publish();
    while (!writers_.empty()) {
      auto context = std::move(writers_.front());
      writers_.pop_front();
      context.results().setWritten(0);
      context.reply();
    }
    while (!readers_.empty()) {
      auto context = std::move(readers_.front());
      readers_.pop_front();
      answer(context);
    }
  }

private:
  static constexpr size_t kCapacity = 64 * 1024;

  void accept(WriteContext &context) {
    auto data = context.params().getData();
    auto moved = std::min(static_cast<size_t>(data.size()), kCapacity - buffer_.size());
    buffer_.insert(buffer_.end(), data.begin(), data.begin() + moved);
    context.results().setWritten(static_cast<uint32_t>(moved));
    publish();
    context.reply();
  }

  void answer(ReadContext &context) {
    auto moved = std::min(static_cast<size_t>(context.params().getCount()), buffer_.size());
    auto data = context.results().initData(static_cast<unsigned>(moved));
    for (size_t index = 0; index < moved; ++index) {
      data[index] = buffer_.front();
      buffer_.pop_front();
    }
    publish();
    context.reply();
  }

  // Sets the bits before the reply that changed them is sent; see <base/readiness.h>. A closed
  // reader makes a write return at once, so it counts as writable.
  void publish() {
    bool readable = !buffer_.empty() || !writerOpen_;
    bool writable = (buffer_.size() < kCapacity) || !readerOpen_;
    readiness_.publish((readable ? base::kReadinessReadable : 0) |
                       (writable ? base::kReadinessWritable : 0));
  }

  void answerReaders() {
    while (!readers_.empty() && (!buffer_.empty() || !writerOpen_)) {
      auto context = std::move(readers_.front());
      readers_.pop_front();
      answer(context);
      acceptWriters();
    }
  }

  void acceptWriters() {
    while (readerOpen_ && !writers_.empty() && buffer_.size() < kCapacity) {
      auto context = std::move(writers_.front());
      writers_.pop_front();
      accept(context);
    }
  }

private:
  std::deque<kj::byte> buffer_;
  std::deque<WriteContext> writers_;
  std::deque<ReadContext> readers_;
  bool writerOpen_ = true;
  bool readerOpen_ = true;
  base::ReadinessPublisher readiness_{base::kReadinessWritable};
};

// Serves a shell descriptor to a child as a Stream. Existing inherited streams pass their channels
// directly to avoid executor reentrancy. A descriptor of -1 discards writes for >&-; unlike POSIX
// close redirection, those writes do not fail.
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

  // The descriptor's own event, which a pipe has. A file has none and is always ready: reading and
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

class Pipeline : public rpc::TerminalForeground::Service {
public:
  Pipeline(base::Executor &executor, const desktop_zsh_pipeline_stage *stages, size_t count,
           const std::vector<std::string> &environment, int statuses[], int terminal)
      : executor_(executor), stages_(stages), count_(count), environment_(environment),
        statuses_(statuses), terminal_(terminal), children_(count), ended_(count, false) {
    for (size_t index = 1; index < count_; ++index) {
      pipes_.push_back(std::make_unique<PipeStream>(executor_));
    }
  }

  base::rpc::Handled interrupt(InterruptContext context) override {
    interrupted_ = true;
    for (size_t index = 0; index < count_; ++index) {
      if (children_[index].valid() && !ended_[index]) {
        (void)base::processTerminate(children_[index].handle(), 130);
      }
    }
    context.reply();
    co_return;
  }

  base::Task run() {
    takeForeground();

    if (!base::bootstrapChannel().isValid()) {
      failAll(127);
      co_return;
    }

    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      failAll(127);
      co_return;
    }

    auto loaderHandle = opened.handles.service.release();
    base::rpc::Client loaderTransport(executor_, loaderHandle, rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(loaderTransport);
    loaderTransport.start();

    for (size_t index = 0; index < count_; ++index) {
      if (interrupted_) {
        abortLaunch(index, 130);
        break;
      }

      auto request = loader.launchRequest();
      request.setName(stages_[index].path);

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
      auto outputOf = [&](base::Channel &into) {
        if (stages_[index].output >= 0) {
          into = fileStream(stages_[index].output);
          return true;
        }
        if (index + 1 < count_) {
          into = pipes_[index]->writer();
          return true;
        }
        return shellStream(1, into);
      };

      base::Channel input;
      base::Channel output;
      base::Channel error;
      auto streamsReady = true;
      if (stages_[index].input >= 0) {
        input = fileStream(stages_[index].input);
      } else if (index) {
        input = pipes_[index - 1]->reader();
      } else {
        streamsReady = shellStream(0, input);
      }

      streamsReady = streamsReady && outputOf(output);

      if (stages_[index].error >= 0) {
        error = fileStream(stages_[index].error);
      } else if (stages_[index].pipe_error) {
        // The output source is requested again rather than reused: each of the three sources hands
        // out a channel per caller, so a second request gives a second reader or writer of the same
        // stream.
        streamsReady = streamsReady && outputOf(error);
      } else {
        streamsReady = streamsReady && shellStream(2, error);
      }

      request.handles.standardIn = std::move(input);
      request.handles.standardOut = std::move(output);
      request.handles.standardError = std::move(error);

      if (!streamsReady) {
        statuses_[index] = 127;
        abortLaunch(index + 1, 127);
        break;
      }

      auto launched = co_await request.send();
      if (!launched.ok()) {
        statuses_[index] = (launched.status() == SystemCallError::kAccess) ? 126 : 127;
        abortLaunch(index + 1, 127);
        break;
      }

      children_[index] = launched.handles.process.take();
      ++running_;
      executor_.spawn(wait(index));

      // The controller may have received Ctrl-C while the Loader was answering, before it had a
      // handle for this child. It has one now, and the child must join the cancellation already
      // decided.
      if (interrupted_) {
        (void)base::processTerminate(children_[index].handle(), 130);
        abortLaunch(index + 1, 130);
        break;
      }
    }

    loaderTransport.stop();
    base::handleClose(loaderHandle);
    launching_ = false;
    stopIfDone();
  }

private:
  void takeForeground() {
    const auto *files = base::fileOperations();
    if ((terminal_ < 0) || !files || !files->claimTerminalForeground) {
      return;
    }

    auto pair = base::Channel::create();
    controllerChannel_ = std::move(pair.first);
    controllerServer_ = std::make_unique<rpc::TerminalForeground::Server>(
        executor_, controllerChannel_.handle(), *this);
    controllerServer_->start();

    if (files->claimTerminalForeground(terminal_, pair.second.release())) {
      controllerServer_->stop();
      controllerChannel_.close();
      return;
    }
    foreground_ = true;
  }

  void releaseForeground() {
    if (foreground_) {
      const auto *files = base::fileOperations();
      if (files && files->releaseTerminalForeground) {
        (void)files->releaseTerminalForeground(terminal_);
      }
      foreground_ = false;
    }
    if (controllerServer_) {
      controllerServer_->stop();
    }
    controllerChannel_.close();
  }

  // Serves a descriptor this shell holds on a stage's behalf to the child that requested it.
  base::Channel fileStream(int descriptor) {
    files_.push_back(std::make_unique<FileStream>(executor_, descriptor));
    return files_.back()->handout();
  }

  // What a child's descriptor should be, given the shell's current descriptor.
  //
  // zsh has already applied any redirection to its own table, so the descriptor reflects it. A
  // descriptor that is still a stream this process was given is passed as a duplicate of that
  // channel, the common case, where an invalid handle means the child opens the terminal itself. A
  // file is served from here. A closed descriptor is served as a stream that discards writes.
  bool shellStream(int descriptor, base::Channel &into) {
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
      return passStream(given, into);
    }

    into = fileStream(closed ? -1 : descriptor);
    return true;
  }

  base::Task wait(size_t index) {
    auto child = children_[index].handle();
    if (co_await base::Awaitable(executor_, child) == SystemCallError::kSuccess) {
      long code = 127;
      if (base::processGetExitCode(child, &code) == SystemCallError::kSuccess) {
        statuses_[index] = static_cast<int>(code & 0xff);
      }
    }

    ended_[index] = true;
    if (index) {
      pipes_[index - 1]->closeReader();
      if (!ended_[index - 1]) {
        (void)base::processTerminate(children_[index - 1].handle(), 141);
      }
    }
    if (index + 1 < count_) {
      pipes_[index]->closeWriter();
    }

    --running_;
    stopIfDone();
    co_return;
  }

  void failAll(int status) {
    std::fill(statuses_, statuses_ + count_, status);
    launching_ = false;
    stopIfDone();
  }

  void abortLaunch(size_t unlaunched, int status) {
    for (size_t index = unlaunched; index < count_; ++index) {
      statuses_[index] = status;
    }
    for (size_t index = 0; index < count_; ++index) {
      if (index < pipes_.size()) {
        pipes_[index]->closeWriter();
        pipes_[index]->closeReader();
      }
      if (children_[index].valid() && !ended_[index]) {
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
    releaseForeground();

    std::vector<ServedStream *> served;
    for (auto &pipe : pipes_) {
      served.push_back(pipe.get());
    }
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
        timer.set(kSystemCallTimerRelative, 1);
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
  int terminal_;
  std::vector<std::unique_ptr<PipeStream>> pipes_;
  base::Channel controllerChannel_;
  std::unique_ptr<rpc::TerminalForeground::Server> controllerServer_;

  // One per redirected descriptor given to a child, kept until every child has ended: the child
  // holds a channel to it.
  std::vector<std::unique_ptr<FileStream>> files_;
  std::vector<base::Process> children_;
  std::vector<bool> ended_;
  size_t running_ = 0;
  bool launching_ = true;
  bool cleaning_ = false;
  bool foreground_ = false;
  bool interrupted_ = false;
};

int runPipeline(const desktop_zsh_pipeline_stage *stages, size_t count, char *const environment[],
                int statuses[], int terminal) {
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
    if (!path.empty() && path.front() != '/') {
      path = std::string(current) + '/' + path;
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
  Pipeline pipeline(executor, normalized.data(), count, values, statuses, terminal);
  executor.spawn(pipeline.run());
  executor.run();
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
                                  char *const environment[], int terminal) {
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
  (void)runPipeline(&stage, 1, environment, &status, terminal);
  return status;
}

extern "C" int desktop_zsh_launch_pipeline(const desktop_zsh_pipeline_stage *stages, size_t count,
                                           char *const environment[], int statuses[],
                                           int terminal) {
  return runPipeline(stages, count, environment, statuses, terminal);
}

} // namespace desktop
