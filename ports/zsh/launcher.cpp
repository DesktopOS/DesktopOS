#include "desktop.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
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

// The middle of a pipeline is a Stream service, not a kernel object. A write is kept pending when
// the 64 KiB buffer is full, and a read is kept pending when it is empty. Those pending RPC calls
// are the backpressure: neither child can outrun the other, and the shell never has to clone
// itself merely to wait on both sides of a byte queue.
class PipeStream : public rpc::Stream::Service {
public:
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

  struct Endpoint {
    base::Channel channel;
    std::unique_ptr<rpc::Stream::Server> server;
  };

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

public:
  explicit PipeStream(base::Executor &executor) : executor_(executor) {}

private:
  base::Executor &executor_;
  std::deque<kj::byte> buffer_;
  std::deque<WriteContext> writers_;
  std::deque<ReadContext> readers_;
  std::vector<std::unique_ptr<Endpoint>> endpoints_;
  bool writerOpen_ = true;
  bool readerOpen_ = true;
};

class Pipeline {
public:
  Pipeline(base::Executor &executor, const desktop_zsh_pipeline_stage *stages, size_t count,
           const std::vector<std::string> &environment, int statuses[])
      : executor_(executor), stages_(stages), count_(count), environment_(environment),
        statuses_(statuses), children_(count), ended_(count, false) {
    for (size_t index = 1; index < count_; ++index) {
      pipes_.push_back(std::make_unique<PipeStream>(executor_));
    }
  }

  base::Task run() {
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

      auto streamsReady = true;
      if (index) {
        request.handles.standardIn = pipes_[index - 1]->reader();
      } else {
        streamsReady = passStream(base::standardInChannel(), request.handles.standardIn);
      }

      if (index + 1 < count_) {
        request.handles.standardOut = pipes_[index]->writer();
      } else {
        streamsReady =
            streamsReady && passStream(base::standardOutChannel(), request.handles.standardOut);
      }

      if (stages_[index].pipe_error && index + 1 < count_) {
        request.handles.standardError = pipes_[index]->writer();
      } else {
        streamsReady =
            streamsReady && passStream(base::standardErrorChannel(), request.handles.standardError);
      }

      if (!streamsReady) {
        statuses_[index] = 127;
        failLaunch(index + 1);
        break;
      }

      auto launched = co_await request.send();
      if (!launched.ok()) {
        statuses_[index] = (launched.status() == SystemCallError::kAccess) ? 126 : 127;
        failLaunch(index + 1);
        break;
      }

      children_[index] = base::Process(base::ProcessRef(launched.handles.process));
      ++running_;
      executor_.spawn(wait(index));
    }

    loaderTransport.stop();
    base::handleClose(loaderHandle);
    launching_ = false;
    stopIfDone();
  }

private:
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

  void failLaunch(size_t unlaunched) {
    for (size_t index = unlaunched; index < count_; ++index) {
      statuses_[index] = 127;
    }
    for (size_t index = 0; index < count_; ++index) {
      if (index < pipes_.size()) {
        pipes_[index]->closeWriter();
        pipes_[index]->closeReader();
      }
      if (children_[index].valid() && !ended_[index]) {
        (void)base::processTerminate(children_[index].handle(), 127);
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
    for (auto &pipe : pipes_) {
      pipe->shutdown();
    }

    if (!pipes_.empty()) {
      auto timer = base::Timer::create();
      while (!std::all_of(pipes_.begin(), pipes_.end(),
                          [](const auto &pipe) { return pipe->finished(); })) {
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
  std::vector<std::unique_ptr<PipeStream>> pipes_;
  std::vector<base::Process> children_;
  std::vector<bool> ended_;
  size_t running_ = 0;
  bool launching_ = true;
  bool cleaning_ = false;
};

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
    if (!path.empty() && path.front() != '/') {
      path = std::string(current) + '/' + path;
    }
    paths.push_back(std::move(path));
  }

  std::vector<desktop_zsh_pipeline_stage> normalized;
  normalized.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    normalized.push_back({paths[index].c_str(), stages[index].arguments, stages[index].pipe_error});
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
  return 0;
}

} // namespace

extern "C" int desktop_zsh_launch(const char *path, char *const arguments[],
                                  char *const environment[]) {
  std::string absolute(path ? path : "");
  if (absolute.empty()) {
    return 127;
  }

  desktop_zsh_pipeline_stage stage{absolute.c_str(), arguments, false};
  int status = 127;
  (void)runPipeline(&stage, 1, environment, &status);
  return status;
}

extern "C" int desktop_zsh_launch_pipeline(const desktop_zsh_pipeline_stage *stages, size_t count,
                                           char *const environment[], int statuses[]) {
  return runPipeline(stages, count, environment, statuses);
}

} // namespace desktop
