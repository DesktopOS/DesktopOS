/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console
 *   Desktop Core Program
 **********************************************************/
#include "escape.h"
#include "input.h"
#include "screen.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <console.capnp.h>
#include <console.rpc.h>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <font/font.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <loader.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

// Terminal service: parses output, handles input and draws into compositor windows.
// Use Logger for diagnostics; printf would send output back to this service.
namespace {

using desktop::console::Screen;

// One caller's stream. Every caller writes to the same screen, because there is one screen -- what
// a caller has of its own is a channel, which is what will make redirection mean something when a
// process is handed one that is not this.
class StreamService : public desktop::rpc::Stream::Service {
  struct ForegroundConnection {
    desktop::base::Channel channel;
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::TerminalForeground::Client> client;
  };

public:
  StreamService(desktop::base::Executor &executor, Screen &screen, desktop::console::Input &input)
      : executor_(executor), screen_(screen), escape_(screen), input_(input) {}

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();

    // Through the parser rather than straight at the screen: what a caller writes is a stream of
    // bytes in which some of them mean where to put the next one. See services/terminal.md.
    escape_.write(reinterpret_cast<const char *>(data.begin()), data.size());

    // One flush for the whole write rather than one per character, which is what makes a line of
    // text a single round trip to the device. A device that refused has already been reported;
    // the bytes were still written, so the caller is told so.
    // show() places the cursor whenever there was drawing to put it after, so a write needs no
    // second message to say where it ended up.
    (void)co_await screen_.show();

    context.results().setWritten(data.size());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled read(ReadContext context) override {
    if (!context.params().getCount()) {
      replyRead(context);
      co_return;
    }

    if (interruptPending_) {
      interruptPending_ = false;
      replyEvent(context, ::ReadEvent::INTERRUPT);
      co_return;
    }

    if (input_.readable()) {
      replyRead(context);
      co_return;
    }

    // The context owns the call's message and reply target, so keeping it is keeping the read
    // pending. It is answered in FIFO order when Enter commits a line.
    readers_.push_back(std::move(context));
    (void)co_await settle();
    co_return;
  }

  desktop::base::rpc::Handled mode(ModeContext context) override {
    context.results().setTerminal(true);
    describe(context.results().initMode(), input_.mode());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setMode(SetModeContext context) override {
    auto wanted = context.params().getMode();
    desktop::console::Mode mode;
    mode.canonical = wanted.getCanonical();
    mode.echo = wanted.getEcho();
    mode.signals = wanted.getSignals();
    mode.minimum = wanted.getMinimum();
    input_.setMode(mode);

    // Whose it is, so that the console goes back to editing lines when they go away. A shell that
    // exited without putting the terminal back is otherwise a terminal nobody can type at.
    owner_ = context.replyTarget().server;

    context.results().setAccepted(true);
    context.reply();

    // A discipline that carried a typed-ahead line over is one a pending reader can now be
    // answered from.
    answerReaders();
    co_return;
  }

  desktop::base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(static_cast<uint16_t>(screen_.columns()));
    context.results().setRows(static_cast<uint16_t>(screen_.rows()));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(interruptPending_ || input_.readable());
    context.results().setWritable(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled claimForeground(ClaimForegroundContext context) override {
    desktop::base::Channel channel{desktop::base::ChannelRef(context.paramHandles.controller)};
    clearForeground();

    if (!channel.valid()) {
      context.results().setAccepted(false);
      context.reply();
      co_return;
    }

    foreground_ = std::make_unique<ForegroundConnection>();
    foreground_->channel = std::move(channel);
    foreground_->transport = std::make_unique<desktop::base::rpc::Client>(
        executor_, foreground_->channel.handle(), desktop::rpc::TerminalForeground::kInterfaceId);
    foreground_->client =
        std::make_unique<desktop::rpc::TerminalForeground::Client>(*foreground_->transport);
    foreground_->transport->start();
    foregroundOwner_ = context.replyTarget().server;

    context.results().setAccepted(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled releaseForeground(ReleaseForegroundContext context) override {
    auto accepted = foregroundOwner_ == context.replyTarget().server;
    if (accepted) {
      clearForeground();
    }
    context.results().setAccepted(accepted);
    context.reply();
    co_return;
  }

  // Said when a caller's channel has closed. The mode belongs to the terminal, but it does not
  // outlive the caller that asked for it.
  void forget(const desktop::base::rpc::Server *server) {
    if (server == foregroundOwner_) {
      clearForeground();
    }

    if (server == owner_) {
      owner_ = nullptr;
      input_.setMode({});
      answerReaders();
    }
  }

  // Said when the screen has changed size.
  //
  // Every reader waiting for a key receives a window-change event. A program blocked on the
  // terminal is the one place a console can reach a program that is not asking it anything.
  // Nothing typed is lost -- the line discipline's buffer is in Input and not in the pending call
  // -- so a caller that reads again gets what it would have got.
  desktop::base::Async<bool> resized() {
    auto waiting = std::move(readers_);
    readers_.clear();

    for (auto &context : waiting) {
      replyEvent(context, ::ReadEvent::WINDOW_CHANGED);
    }

    co_return co_await screen_.show();
  }

  // What the compositor sent this window. Only the keys are read: the console has nothing to do
  // with a pointer yet, and a window that is not being typed at is sent no keys at all -- which is
  // what the focus is for and why there is nothing here that asks about it.
  desktop::base::Async<bool> keys(const std::vector<desktop::window::Event> &events) {
    for (const auto &event : events) {
      if (event.kind != desktop::window::Input::kKey) {
        continue;
      }

      // The one place the window library's numbers become drivers/keyboard.capnp's enums again.
      // The library carries ordinals so that a program drawing into a window needs no schema; this
      // one has the schema, because a line discipline is written in terms of named keys.
      auto echo =
          input_.accept(static_cast<::Key>(event.key), static_cast<::KeyAction>(event.keyAction));
      escape_.write(echo.data(), echo.size());
      if (input_.takeInterrupt()) {
        (void)co_await interrupted();
      }
    }

    auto shown = co_await screen_.show();
    answerReaders();
    (void)co_await settle();
    co_return shown;
  }

private:
  // Where the cursor belongs is where somebody is about to type, which is exactly when a read is
  // waiting and nothing can answer it. Putting it on at every flush instead leaves one wherever a
  // write happened to stop: a program draws a frame in several writes -- vi sends the sequence for
  // the top left in a write of its own before the rest of one -- and the cursor would sit at each
  // of those places until the next write arrived.
  desktop::base::Async<bool> settle() {
    if (readers_.empty()) {
      co_return true;
    }

    co_return co_await screen_.showCursor();
  }

  static void describe(::TerminalMode::Builder into, const desktop::console::Mode &mode) {
    into.setCanonical(mode.canonical);
    into.setEcho(mode.echo);
    into.setSignals(mode.signals);
    into.setMinimum(mode.minimum);
  }

  void replyRead(ReadContext &context) {
    auto data = input_.read(context.params().getCount());
    auto result = context.results().initData(static_cast<unsigned>(data.size()));
    if (!data.empty()) {
      memcpy(result.begin(), data.data(), data.size());
    }
    context.results().setEvent(::ReadEvent::NONE);
    context.reply();
  }

  void replyEvent(ReadContext &context, ::ReadEvent event) {
    context.results().initData(0);
    context.results().setEvent(event);
    context.reply();
  }

  // With no foreground controller yet, Ctrl-C is an answer to a terminal read. If the shell is
  // between reads, remember one event so that it is not turned into an invisible key press.
  desktop::base::Async<bool> interrupted() {
    if (foreground_) {
      auto answered = co_await foreground_->client->interruptRequest().send();
      if (answered.ok()) {
        co_return true;
      }
      clearForeground();
    }

    if (readers_.empty()) {
      interruptPending_ = true;
      co_return false;
    }

    auto waiting = std::move(readers_);
    readers_.clear();
    for (auto &context : waiting) {
      replyEvent(context, ::ReadEvent::INTERRUPT);
    }
    co_return false;
  }

  void clearForeground() {
    foregroundOwner_ = nullptr;
    if (foreground_) {
      foreground_->transport->stop();
      foreground_->channel.close();
      retiredForegrounds_.push_back(std::move(foreground_));
    }

    // A Client's reader is a detached coroutine. Keep the object until that reader has observed
    // stop and ended; in particular, a claim can be replaced before its newly spawned reader has
    // had its first turn on the executor.
    std::erase_if(retiredForegrounds_,
                  [](const auto &connection) { return connection->transport->finished(); });
  }

  void answerReaders() {
    while (input_.readable() && !readers_.empty()) {
      auto context = std::move(readers_.front());
      readers_.pop_front();
      replyRead(context);
    }
  }

  desktop::base::Executor &executor_;
  Screen &screen_;
  desktop::console::Escape escape_;
  desktop::console::Input &input_;
  std::deque<ReadContext> readers_;
  const desktop::base::rpc::Server *owner_ = nullptr;
  bool interruptPending_ = false;
  std::unique_ptr<ForegroundConnection> foreground_;
  std::vector<std::unique_ptr<ForegroundConnection>> retiredForegrounds_;
  const desktop::base::rpc::Server *foregroundOwner_ = nullptr;
};

class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, StreamService &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    reap();

    auto server = std::make_unique<desktop::rpc::Stream::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

  desktop::ChannelHandle handout() {
    auto pair = desktop::base::Channel::create();
    auto server =
        std::make_unique<desktop::rpc::Stream::Server>(executor_, pair.first.release(), service_);
    server->start();
    callers_.push_back(std::move(server));
    return pair.second.release();
  }

  // Drops the callers whose channels have closed, which is what a process exiting does to the one
  // it was created holding. Nothing here is a subscription, so it is swept rather than notified:
  // when somebody connects, and before the next key is handled -- which is where a mode left behind
  // would otherwise still be in force.
  void reap() {
    for (auto caller = callers_.begin(); caller != callers_.end();) {
      if ((*caller)->finished()) {
        service_.forget(&(*caller)->transport());
        caller = callers_.erase(caller);
      } else {
        ++caller;
      }
    }
  }

private:
  desktop::base::Executor &executor_;
  StreamService &service_;
  std::vector<std::unique_ptr<desktop::rpc::Stream::Server>> callers_;
};

// Follows the window's configuration for as long as the console runs.
//
// A long-pending call and not a poll, exactly as readKeyboard is: the generation the console is
// laid out for goes out with the request, and the answer comes back when the compositor has put the
// window on a different one -- so a change that happened while this was busy repainting is one it
// still hears about. A screen somebody resized and a layout that moved the window are the same
// event here, which is the point of there being one call for both.
desktop::base::Task watchWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                                Screen &screen, StreamService &streams, const bool &stopping) {
  for (;;) {
    if (!co_await window.reconfigured()) {
      if (!stopping) {
        desktop::base::logError("The compositor stopped saying what this window should be.");
      }
      executor.stop();
      co_return;
    }

    if (!screen.resize()) {
      desktop::base::logDebug("Could not lay the console out on a %u by %u window.",
                              window.configuration().width, window.configuration().height);
      executor.stop();
      co_return;
    }

    desktop::base::logDebug("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                            screen.columns(), screen.rows(), screen.width(), screen.height(),
                            window.configuration().scale);
    (void)co_await streams.resized();
  }
}

// Gives the executor one more turn and ends it, which is how a stopped transport's waiters are
// drained: they are queued rather than resumed, so something has to run for them to come back on.
desktop::base::Task stopExecutor(desktop::base::Executor &executor) {
  executor.stop();
  co_return;
}

// Asks the compositor for a window, and stops the executor so that main can go on.
desktop::base::Task openWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                               bool &opened) {
  opened = co_await window.open("Console");
  executor.stop();
}

// What the compositor sends this window, for as long as the console runs.
//
// The keyboard is not opened here any more. There is one keyboard and more than one window could
// want it, so which of them is being typed at is the compositor's to decide -- and a console that
// read the device directly would be a console that went on receiving keys after something else had
// the focus.
desktop::base::Task readInput(desktop::base::Executor &executor, desktop::window::Window &window,
                              StreamService &streams, ProviderImplementation &callers) {
  std::vector<desktop::window::Event> events;

  for (;;) {
    if (!co_await window.input(events)) {
      executor.stop();
      co_return;
    }

    // Closing this window ends this Console instance and its stream connections.
    for (const auto &event : events) {
      if (event.kind == desktop::window::Input::kClose) {
        desktop::base::logInfo("The window was closed, so the console is going.");
        executor.stop();
        co_return;
      }
    }

    callers.reap();
    (void)co_await streams.keys(events);
  }
}
desktop::base::Task runChild(desktop::base::Executor &executor, ProviderImplementation &streams,
                             int argc, char **argv, char **envp, desktop::base::Process &child,
                             int &result, const bool &stopping) {
  using namespace desktop;
  base::rpc::Client registryTransport(executor, base::bootstrapChannel(),
                                      rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(registryTransport);
  registryTransport.start();
  auto open = registry.openRequest();
  open.setName("loader");
  auto opened = co_await open.send();
  registryTransport.stop();
  if (stopping) {
    if (opened.ok()) {
      desktop::base::handleClose(opened.handles.service);
    }
    co_return;
  }
  if (!opened.ok()) {
    result = 1;
    executor.stop();
    co_return;
  }
  base::Channel channel{base::ChannelRef(opened.handles.service)};
  base::rpc::Client transport(executor, channel.handle(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  transport.start();
  auto request = loader.launchRequest();
  request.setName(argc > 1 ? argv[1] : "/Desktop/Apps/zsh");
  auto args = request.initArguments(argc > 1 ? argc - 1 : 1);
  if (argc > 1) {
    for (int i = 1; i < argc; ++i) {
      args.set(i - 1, argv[i]);
    }
  } else {
    args.set(0, "zsh");
  }
  unsigned count = 0;
  while (envp && envp[count]) {
    ++count;
  }
  auto environment = request.initEnvironment(count);
  for (unsigned i = 0; i < count; ++i) {
    environment.set(i, envp[i]);
  }
  request.handles.standardIn = base::ChannelRef(streams.handout());
  request.handles.standardOut = base::ChannelRef(streams.handout());
  request.handles.standardError = base::ChannelRef(streams.handout());
  auto launched = co_await request.send();
  transport.stop();
  if (!launched.ok()) {
    result = 1;
    base::logError("Console could not launch its child (%ld).",
                   static_cast<long>(launched.status()));
    executor.stop();
    co_return;
  }
  child = base::Process{base::ProcessRef(launched.handles.process)};
  if (stopping) {
    (void)base::processTerminate(child.handle(), 0);
    co_return;
  }
  co_await base::Awaitable(executor, child.handle());
  long code = 1;
  child.tryExitCode(&code);
  result = static_cast<int>(code);
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *envp[]) {
  auto provider = desktop::base::providerChannel();

  auto bootstrap = desktop::base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    desktop::base::logWarning("Created holding no channel, so there is no compositor to reach.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  // Held for as long as this program runs: every frame is committed through it, and the memory the
  // console draws into is the window's.
  desktop::window::Window window(executor);
  auto opened = false;
  executor.spawn(openWindow(executor, window, opened));
  executor.run();

  if (!opened) {
    desktop::base::logError("There is no window to be a console in.");
    return 1;
  }

  Screen screen;
  if (!screen.attach(window)) {
    return 1;
  }

  desktop::base::logInfo("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                         screen.columns(), screen.rows(), screen.width(), screen.height(),
                         window.configuration().scale);

  desktop::console::Input input;
  StreamService streams(executor, screen, input);
  ProviderImplementation answering(executor, streams);
  std::unique_ptr<desktop::rpc::Provider::Server> server;
  desktop::base::Process child;
  int result = 0;
  bool stopping = false;
  if (provider.isValid()) {
    server = std::make_unique<desktop::rpc::Provider::Server>(executor, provider, answering);
    server->start();
  } else {
    executor.spawn(runChild(executor, answering, argc, argv, envp, child, result, stopping));
  }

  executor.spawn(watchWindow(executor, window, screen, streams, stopping));
  executor.spawn(readInput(executor, window, streams, answering));
  executor.run();

  // The loop ends when the window does -- because somebody closed it, or because the compositor
  // went away. Either way there is nowhere left to draw, and a console with nowhere to draw is a
  // process holding a port for nothing.
  //
  // Let go of the compositor before anything is destroyed. Whichever of the two loops above is
  // still suspended in a call is resumed by the run below, with everything it names still here; a
  // window destroyed first would be one they were resumed into after it had gone.
  stopping = true;
  if (child.valid()) {
    (void)desktop::base::processTerminate(child.handle(), 0);
  }
  window.stop();
  executor.spawn(stopExecutor(executor));
  executor.run();
  window.close();

  return result;
}
