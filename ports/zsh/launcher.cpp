#include "desktop.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <console.rpc.h>
#include <deque>
#include <desktop/types.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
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

// The child's environment, with PWD replaced by where this shell actually is.
//
// A working directory is not something a process can be given: there is no kernel record of one,
// only the string the file library keeps, so what a child starts in is what its environment says --
// see the constructor of Files in library/base-files/files.cpp. This is the one place that knows
// the answer, so this is where it is written.
//
// Replaced rather than appended, because getenv() answers with the first match and zsh has its own
// PWD in here already. What zsh calls the directory and what getcwd() reports are the same string
// while there are no symbolic links, and if they ever differ it is getcwd() that is right.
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

bool passStream(ChannelHandle source, ChannelHandle &destination) {
  if (!source.isValid()) {
    return true;
  }
  return base::handleDuplicate(source, ChannelRights::kAll, &destination) ==
         SystemCallError::kSuccess;
}

// A Stream this process serves, and the channels it has handed out for it.
//
// A child is given channels rather than descriptors -- see services/loader/loader.capnp -- so
// anything the shell wants a child to read or write that is not already a channel has to be served
// from here. Each handout is a channel pair and a server of its own, because a channel is one per
// caller; what they have in common is the object below them.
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
  ChannelHandle endpoint() {
    auto pair = base::Channel::create();
    auto endpoint = std::make_unique<Endpoint>();
    endpoint->channel = std::move(pair.first);
    endpoint->server =
        std::make_unique<rpc::Stream::Server>(executor_, endpoint->channel.handle(), *this);
    endpoint->server->start();
    endpoints_.push_back(std::move(endpoint));
    return pair.second.release();
  }

  base::Executor &executor_;

private:
  struct Endpoint {
    base::Channel channel;
    std::unique_ptr<rpc::Stream::Server> server;
  };

  std::vector<std::unique_ptr<Endpoint>> endpoints_;
};

// The middle of a pipeline is a Stream service, not a kernel object. A write is kept pending when
// the 64 KiB buffer is full, and a read is kept pending when it is empty. Those pending RPC calls
// are the backpressure: neither child can outrun the other, and the shell never has to clone
// itself merely to wait on both sides of a byte queue.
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

  base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(!buffer_.empty() || !writerOpen_);
    context.results().setWritable((buffer_.size() < kCapacity) && readerOpen_);
    context.reply();
    co_return;
  }

  ChannelHandle writer() { return endpoint(); }
  ChannelHandle reader() { return endpoint(); }

  void closeWriter() {
    writerOpen_ = false;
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
    context.reply();
  }

  void answer(ReadContext &context) {
    auto moved = std::min(static_cast<size_t>(context.params().getCount()), buffer_.size());
    auto data = context.results().initData(static_cast<unsigned>(moved));
    for (size_t index = 0; index < moved; ++index) {
      data[index] = buffer_.front();
      buffer_.pop_front();
    }
    context.reply();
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
};

// A descriptor of this shell's, served to a child as the Stream it reads or writes.
//
// This is the other half of what redirection is here. zsh applies a redirection to its own
// descriptors in the ordinary way -- movefd, addfd, redup -- and then the descriptor is a file,
// which is not a channel and cannot be handed on. So the shell keeps it and answers for it.
//
// Only ever over a descriptor that is a file. A descriptor that is still one of the streams this
// process was given is passed on as the channel it already is: serving one from here would mean
// the file library sending a message on its own executor while this one is stopped inside the
// call, and if the two named the same stream neither would move again.
//
// A descriptor of -1 discards. That is what a child gets for `>&-`, which is not what POSIX says
// -- there the child's write fails -- but the alternative is a Stream whose writes never complete.
class FileStream : public ServedStream {
public:
  FileStream(base::Executor &executor, int descriptor)
      : ServedStream(executor), descriptor_(descriptor) {}

  ChannelHandle handout() { return endpoint(); }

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

  // A file is always ready, in both directions: reading it is a memcpy out of its pages and
  // writing it is a memcpy in. There is nothing here for poll() to wait on.
  base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(true);
    context.results().setWritable(true);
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

    auto bootstrap = base::bootstrapChannel();
    if (!bootstrap.isValid()) {
      failAll(127);
      co_return;
    }

    base::rpc::Client registryTransport(executor_, bootstrap, rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(registryTransport);
    registryTransport.start();

    auto open = registry.openRequest();
    open.setName("loader");
    auto opened = co_await open.send();
    registryTransport.stop();
    if (!opened.ok()) {
      failAll(127);
      co_return;
    }

    auto loaderHandle = opened.handles.service;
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

      // Where each of the three comes from: what the stage redirected, else the pipe if this
      // stage is joined on that side, else what the shell's own descriptor is.
      auto output = [&](ChannelHandle &into) {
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

      auto streamsReady = true;
      if (stages_[index].input >= 0) {
        request.handles.standardIn = fileStream(stages_[index].input);
      } else if (index) {
        request.handles.standardIn = pipes_[index - 1]->reader();
      } else {
        streamsReady = shellStream(0, request.handles.standardIn);
      }

      streamsReady = streamsReady && output(request.handles.standardOut);

      if (stages_[index].error >= 0) {
        request.handles.standardError = fileStream(stages_[index].error);
      } else if (stages_[index].pipe_error) {
        // Wherever the output went, asked for again rather than remembered: every one of the three
        // sources hands out a channel per caller, so a second one is a second reader or writer of
        // the same thing.
        streamsReady = streamsReady && output(request.handles.standardError);
      } else {
        streamsReady = streamsReady && shellStream(2, request.handles.standardError);
      }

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

      children_[index] = base::Process(base::ProcessRef(launched.handles.process));
      ++running_;
      executor_.spawn(wait(index));

      // The controller may have received Ctrl-C while the Loader was answering. It had no handle
      // for this child then; now it does, and the child must join the cancellation already chosen.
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

  // What a child's descriptor should be, given what the shell's own descriptor is now.
  //
  // zsh has already applied any redirection the ordinary way, to its own table, so asking the
  // descriptor is asking what the redirection said. One that is still a stream this process was
  // given is that channel, duplicated -- the ordinary case, and the one where an invalid handle
  // means the child opens the console for itself. One that is a file is served from here. One
  // that was closed is served as a stream that discards.
  // A descriptor this shell holds on a stage's behalf, served to the child that asked for it.
  ChannelHandle fileStream(int descriptor) {
    files_.push_back(std::make_unique<FileStream>(executor_, descriptor));
    return files_.back()->handout();
  }

  bool shellStream(int descriptor, ChannelHandle &into) {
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

  // One per redirected descriptor a child was given, kept until every child has ended: the child
  // holds a channel to it and this is what is on the other end.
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
    // The stage as it was given, with only the path replaced. Copied rather than rebuilt field by
    // field, so that a field added to the stage is carried without this having to be edited.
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
