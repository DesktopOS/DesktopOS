/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal
 *   Desktop Core Program
 **********************************************************/
#include "../../library/base-cpp/discipline.h"
#include "escape.h"
#include "keys.h"
#include "screen.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/publisher.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <functional>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <loader.rpc.h>
#include <memory>
#include <settings/registry.h>
#include <settings/sandbox.h>
#include <settings/watcher.h>
#include <string>
#include <string_view>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#include <ui/appearance.h>
#include <ui/launcher/menu.h>
#include <ui/settings/window.h>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

// Terminal: runs one program, parses its output, handles input and draws into a compositor window.
// Use Logger for diagnostics; printf would write to whatever started this terminal.
namespace {

using desktop::terminal::Screen;

// What the terminal does with typing: keys become bytes, and the line discipline turns those into
// what its readers take and what it echoes.
struct Typing {
  desktop::terminal::Keys keys;
  desktop::base::TerminalSettings mode;
  desktop::terminal::EditedLine line;
  desktop::terminal::MemoryQueue queue;
  bool interrupted = false;

  // Returns what to echo.
  std::string type(std::string_view bytes) {
    std::string echo;
    (void)desktop::terminal::Discipline::accept(mode, line, queue, bytes, echo, interrupted);
    return echo;
  }

  bool readable() const { return queue.readable(mode.canonical); }
  std::string read(size_t count) { return queue.read(count, mode.canonical); }

  void setMode(const desktop::base::TerminalSettings &next) {
    desktop::terminal::Discipline::change(mode, next, line, queue);
    mode = next;
  }

  // Whether the interrupt character was typed since this was last asked.
  bool takeInterrupt() { return std::exchange(interrupted, false); }
};

// How long output must pause before it is presented, and the longest it is held while output
// continues, in microseconds. Programs draw a screen in several writes, and one presented between
// them shows a half-drawn screen. See services/terminal.md.
constexpr uint64_t kOutputQuiet = 5000;
constexpr uint64_t kOutputHeld = 25000;

uint64_t monotonicMicroseconds() {
  uint64_t nanoseconds = 0;
  if (desktop::base::clockGet(desktop::Clock::kMonotonic, &nanoseconds) !=
      desktop::SystemCallError::kSuccess) {
    return 0;
  }
  return nanoseconds / 1000;
}

// One caller's stream. All callers write to the same screen; each has its own channel, which is
// what makes redirection possible when a process is given a different one.
class StreamService : public desktop::rpc::Stream::Service {
  struct ForegroundConnection {
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::TerminalForeground::Client> client;
  };

public:
  StreamService(desktop::base::Executor &executor, desktop::window::Window &window, Screen &screen,
                Typing &typing)
      : executor_(executor), window_(window), screen_(screen), escape_(screen), typing_(typing) {}

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();

    // Through the escape parser rather than directly to the screen, since some bytes position the
    // next. See services/terminal.md.
    escape_.write(reinterpret_cast<const char *>(data.begin()), data.size());

    // Answered once the bytes are in the grid, not once they reach the display. The compositor
    // answers a commit when its frame is on screen, so waiting for it would hold every write for a
    // display refresh, and a program printing line by line would print a line per refresh.
    context.results().setWritten(data.size());
    context.reply();
    pace();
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

    if (typing_.readable()) {
      replyRead(context);
      co_return;
    }

    // The context owns the call's message and reply target, so keeping it keeps the read pending.
    // Readers are answered in FIFO order when Enter commits a line.
    readers_.push_back(std::move(context));
    (void)co_await settle();
    co_return;
  }

  desktop::base::rpc::Handled mode(ModeContext context) override {
    context.results().setTerminal(true);
    describe(context.results().initMode(), typing_.mode);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setMode(SetModeContext context) override {
    auto wanted = context.params().getMode();
    desktop::base::TerminalSettings mode;
    mode.canonical = wanted.getCanonical();
    mode.echo = wanted.getEcho();
    mode.signals = wanted.getSignals();
    mode.minimum = wanted.getMinimum();
    typing_.setMode(mode);

    // Records the owner, so the terminal returns to line editing when it goes away. Otherwise a
    // shell that exited without restoring the terminal would leave it unusable.
    owner_ = context.replyTarget().server;

    context.results().setAccepted(true);
    context.reply();

    // The discipline may have carried over a typed-ahead line that can answer a pending reader.
    answerReaders();
    co_return;
  }

  desktop::base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(static_cast<uint16_t>(screen_.columns()));
    context.results().setRows(static_cast<uint16_t>(screen_.rows()));
    context.reply();
    co_return;
  }

  // One state for every caller, since there is one keyboard. Writes never wait.
  desktop::base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.handles.event = desktop::base::Event(readiness_.subscribe());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled claimForeground(ClaimForegroundContext context) override {
    desktop::base::Channel channel = context.paramHandles.controller.take();
    clearForeground();

    if (!channel.valid()) {
      context.results().setAccepted(false);
      context.reply();
      co_return;
    }

    foreground_ = std::make_unique<ForegroundConnection>();
    foreground_->transport = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(channel), desktop::rpc::TerminalForeground::kInterfaceId);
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

  // Called when a caller's channel closes. The mode belongs to the terminal, but does not outlive
  // the caller that set it.
  void forget(const desktop::base::rpc::Server *server) {
    // Its waiting reads too, which would otherwise take the next line in place of a caller still
    // here, and keep its server from going idle until they did.
    std::erase_if(readers_, [server](const ReadContext &context) {
      return context.replyTarget().server == server;
    });

    if (server == foregroundOwner_) {
      clearForeground();
    }

    if (server == owner_) {
      owner_ = nullptr;
      typing_.setMode({});
      // Marked pastes too, which only a program that reads them should get.
      screen_.setBracketedPaste(false);
      answerReaders();
    }
  }

  // Called when the screen changes size.
  //
  // Every reader waiting for a key receives a window-change event; a program blocked on a terminal
  // read is the only kind the terminal can notify. No typed input is lost, since the line
  // discipline's buffer is in Input, not in the pending call, so a caller that reads again gets the
  // same result.
  desktop::base::Async<bool> resized() {
    auto waiting = std::move(readers_);
    readers_.clear();

    for (auto &context : waiting) {
      replyEvent(context, ::ReadEvent::WINDOW_CHANGED);
    }

    co_return co_await screen_.show(!pacing_);
  }

  // The compositor routes keys to the focused window and wheel events to the hovered window.
  // View navigation stays local; programs receive only the line discipline's input bytes.
  desktop::base::Async<bool> inputEvents(const std::vector<desktop::window::Event> &events) {
    for (const auto &event : events) {
      screen_.pointer(event, monotonicMicroseconds(), typing_.keys.shifted());
      if (event.kind == desktop::window::Input::kButton && event.button == 1) {
        ++repeatGeneration_;
        if (screen_.repeating()) {
          repeatTimer_.setAfter(std::chrono::microseconds(desktop::ui::ScrollBar::kRepeatDelay));
          if (!repeat_ || repeat_->await_ready()) {
            repeat_.reset(new desktop::base::Async<bool>(repeatBar()));
          }
        }
      }
      if (event.kind == desktop::window::Input::kUnfocused ||
          event.kind == desktop::window::Input::kReset) {
        typing_.keys.resetKeys();
        continue;
      }
      if (event.kind == desktop::window::Input::kScroll) {
        screen_.wheel(event.scrollVertical);
        continue;
      }
      // Waited for here, so keys typed after a paste reach the program after it.
      if (event.kind == desktop::window::Input::kCopy ||
          event.kind == desktop::window::Input::kCut) {
        (void)co_await copy();
        continue;
      }
      if (event.kind == desktop::window::Input::kPaste) {
        (void)co_await paste();
        continue;
      }
      if (event.kind != desktop::window::Input::kKey) {
        continue;
      }

      // Converts the window library's ordinals back to drivers/keyboard.capnp's enums. The library
      // uses ordinals so programs drawing into windows need no schema; this program uses the
      // schema, since the keys are named there.
      auto bytes = typing_.keys.accept(static_cast<::Key>(event.key),
                                       static_cast<::KeyAction>(event.keyAction), event.text);
      moveView();
      // Once the program has ended, keys only move the view: there is no one to read them.
      if (ended_) {
        continue;
      }
      auto echo = typing_.type(bytes);
      escape_.write(echo.data(), echo.size());
      if (typing_.takeInterrupt()) {
        (void)co_await interrupted();
      }
    }

    auto shown = co_await screen_.show(!pacing_);
    answerReaders();
    (void)co_await settle();
    co_return shown;
  }

  // The window menu's Copy and Paste, which work as Super+C and Super+V do.
  void copyFromMenu() { executor_.spawn(menuCommand(false)); }
  void pasteFromMenu() { executor_.spawn(menuCommand(true)); }

  // Keep the timer coroutines alive through Executor::drain: a timer completion may already have
  // queued a continuation. Their remaining waits are canceled when this service is destroyed.
  void stop() {
    stopped_ = true;
    pacing_ = false;
    screen_.cancelPointer();
  }
  void appearanceChanged() { present(); }

  // Shows that the program has ended, for a window kept open afterward. Typing no longer echoes.
  void ended(std::string_view note) {
    ended_ = true;
    escape_.write(note.data(), note.size());
    pace();
  }

private:
  // Puts the selected text on the clipboard. Cut does the same, since the screen is the program's
  // output and nothing can be taken out of it. See services/terminal.md#copy-and-paste.
  desktop::base::Async<bool> copy() {
    auto text = screen_.selection();
    if (text.empty()) {
      co_return false;
    }
    // The clipboard's bound, cut back to the last whole character.
    if (text.size() > desktop::window::kMaximumClipboardBytes) {
      auto end = desktop::window::kMaximumClipboardBytes;
      while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
        --end;
      }
      text.resize(end);
    }
    co_return co_await window_.writeClipboard(text);
  }

  // Types the clipboard's text, as Keys::paste describes. Only raw pastes are marked; a canonical
  // paste stops before a line too long for the line discipline, and a raw one the queue cannot hold
  // is dropped whole. See services/terminal.md#copy-and-paste.
  desktop::base::Async<bool> paste() {
    std::string text;
    if (!co_await window_.readClipboard(text) || stopped_ || ended_) {
      co_return false;
    }
    auto canonical = typing_.mode.canonical;
    auto bytes = typing_.keys.paste(text, screen_.bracketedPaste() && !canonical,
                                    canonical ? desktop::terminal::kMaximumLine : 0);
    moveView();
    if (!canonical && (bytes.size() > typing_.queue.room())) {
      co_return false;
    }
    auto echo = typing_.type(bytes);
    escape_.write(echo.data(), echo.size());
    co_return true;
  }

  desktop::base::Task menuCommand(bool pasting) {
    if (pasting) {
      if (!co_await paste() || stopped_) {
        co_return;
      }
      (void)co_await screen_.show(!pacing_);
      answerReaders();
      (void)co_await settle();
    } else {
      (void)co_await copy();
    }
  }

  // Moves the view as the last key or paste asked.
  void moveView() {
    using ViewCommand = desktop::terminal::Keys::ViewCommand;
    auto page = static_cast<int64_t>(screen_.rows() > 1 ? screen_.rows() - 1 : 1);
    switch (typing_.keys.viewCommand()) {
    case ViewCommand::kPageUp:
      screen_.scrollView(page);
      break;
    case ViewCommand::kPageDown:
      screen_.scrollView(-page);
      break;
    case ViewCommand::kOldest:
      screen_.scrollView(screen_.scrollbackRows());
      break;
    case ViewCommand::kLive:
      screen_.scrollView(-static_cast<int64_t>(screen_.scrollbackRows()));
      break;
    case ViewCommand::kNone:
      break;
    }
  }

  desktop::base::Async<bool> repeatBar() {
    while (!stopped_ && screen_.repeating()) {
      auto generation = repeatGeneration_;
      auto status = co_await desktop::base::Awaitable(executor_, repeatTimer_.handle());
      if (stopped_ || status != desktop::SystemCallError::kSuccess || !screen_.repeating()) {
        break;
      }
      // A new press rearms the delay even if the previous press's completion was already queued.
      if (generation != repeatGeneration_) {
        continue;
      }
      if (screen_.repeat()) {
        present();
      }
      repeatTimer_.setAfter(std::chrono::microseconds(desktop::ui::ScrollBar::kRepeatInterval));
    }
    co_return true;
  }

  // Queues one presentation of changes the terminal made itself, such as the scrollbar's. Output is
  // presented by pace() instead.
  void present() {
    if (presentQueued_) {
      return;
    }
    presentQueued_ = true;
    executor_.spawn(presentation());
  }

  desktop::base::Task presentation() {
    presentQueued_ = false;
    (void)co_await screen_.show(!pacing_);
  }

  // Holds output until it pauses, so a screen a program draws in several writes is presented once,
  // complete. vi clears the screen in a write of its own before redrawing it, and top prints a line
  // per write; presenting each write showed a blank or half-drawn screen with the cursor wherever
  // that write ended. Output that keeps arriving is presented every kOutputHeld without the cursor.
  //
  // Writes only note the time. The pacer compares against it when its deadline passes, so a burst
  // of writes costs one timer setting rather than one each.
  void pace() {
    lastOutput_ = monotonicMicroseconds();
    if (pacing_) {
      return;
    }
    pacing_ = true;
    firstOutput_ = lastOutput_;
    paceTimer_.set(desktop::base::Deadline(std::chrono::microseconds(lastOutput_ + kOutputQuiet)),
                   std::chrono::microseconds(kPaceSlack));
    if (!pacer_ || pacer_->await_ready()) {
      pacer_.reset(new desktop::base::Async<bool>(paced()));
    }
  }

  // Runs while output is held. A deadline settle() canceled before it passed leaves this waiting;
  // pace() arms the timer again, which wakes it.
  desktop::base::Async<bool> paced() {
    while (!stopped_) {
      auto status = co_await desktop::base::Awaitable(executor_, paceTimer_.handle());
      if (stopped_ || status != desktop::SystemCallError::kSuccess) {
        break;
      }
      // Nothing is held: the quiet presentation was made, or settle() presented after the deadline
      // had passed. The timer stays signaled, so waiting on it again would return at once.
      if (!pacing_) {
        break;
      }

      auto now = monotonicMicroseconds();
      auto quiet = lastOutput_ + kOutputQuiet;
      auto held = firstOutput_ + kOutputHeld;
      if (now >= quiet) {
        pacing_ = false;
        (void)co_await screen_.show(true);
        continue;
      }
      if (now < held) {
        paceTimer_.set(desktop::base::Deadline(std::chrono::microseconds(std::min(quiet, held))),
                       std::chrono::microseconds(kPaceSlack));
        continue;
      }

      // Still arriving: show what there is, and wait for the pause that shows the cursor.
      firstOutput_ = now;
      paceTimer_.set(
          desktop::base::Deadline(std::chrono::microseconds(std::min(quiet, now + kOutputHeld))),
          std::chrono::microseconds(kPaceSlack));
      (void)co_await screen_.show(false);
    }
    co_return true;
  }

  // A program waiting for input has finished drawing, so its output is presented at once with the
  // cursor where it left it, without waiting for the pause.
  desktop::base::Async<bool> settle() {
    if (readers_.empty()) {
      co_return true;
    }

    if (pacing_) {
      pacing_ = false;
      (void)paceTimer_.cancel();
    }
    co_return co_await screen_.show(true);
  }

  static void describe(::TerminalMode::Builder into, const desktop::base::TerminalSettings &mode) {
    into.setCanonical(mode.canonical);
    into.setEcho(mode.echo);
    into.setSignals(mode.signals);
    into.setMinimum(mode.minimum);
  }

  void replyRead(ReadContext &context) {
    auto data = typing_.read(context.params().getCount());
    auto result = context.results().initData(static_cast<unsigned>(data.size()));
    if (!data.empty()) {
      memcpy(result.begin(), data.data(), data.size());
    }
    context.results().setEvent(::ReadEvent::NONE);
    publishReadiness();
    context.reply();
  }

  void replyEvent(ReadContext &context, ::ReadEvent event) {
    context.results().initData(0);
    context.results().setEvent(event);
    publishReadiness();
    context.reply();
  }

  // Sets every caller's readiness bits from the input state. Called before any reply that consumed
  // input, so a caller that polls after its read returns sees the state after that read; see
  // <base/readiness.h>.
  void publishReadiness() {
    auto readable = interruptPending_ || typing_.readable();
    readiness_.publish(desktop::base::kReadinessWritable |
                       (readable ? desktop::base::kReadinessReadable : 0));
  }

  // With no foreground controller yet, Ctrl-C answers a terminal read. If the shell is between
  // reads, one event is remembered so it is not turned into an invisible key press.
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
      publishReadiness();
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
      foreground_->transport->close();
      retiredForegrounds_.push_back(std::move(foreground_));
    }

    // A Client's reader is a detached coroutine. Keep the object until that reader has observed
    // stop and ended; a claim can be replaced before its newly spawned reader has run.
    std::erase_if(retiredForegrounds_,
                  [](const auto &connection) { return connection->transport->finished(); });
  }

  // Also publishes readiness, since everything that can make input readable ends here: keys, a
  // mode change, and the mode's owner going away.
  void answerReaders() {
    while (typing_.readable() && !readers_.empty()) {
      auto context = std::move(readers_.front());
      readers_.pop_front();
      replyRead(context);
    }
    publishReadiness();
  }

  desktop::base::Executor &executor_;
  desktop::window::Window &window_;
  Screen &screen_;
  desktop::terminal::Escape escape_;
  Typing &typing_;
  std::deque<ReadContext> readers_;
  const desktop::base::rpc::Server *owner_ = nullptr;
  bool interruptPending_ = false;
  bool ended_ = false;
  desktop::base::ReadinessPublisher readiness_{desktop::base::kReadinessWritable};
  bool presentQueued_ = false;

  // Output pacing; see pace(). Times are monotonic microseconds.
  static constexpr uint64_t kPaceSlack = 1000;
  bool pacing_ = false;
  uint64_t firstOutput_ = 0;
  uint64_t lastOutput_ = 0;
  desktop::base::Timer paceTimer_ = desktop::base::Timer::create();
  std::unique_ptr<desktop::base::Async<bool>> pacer_;
  uint64_t repeatGeneration_ = 0;
  bool stopped_ = false;
  desktop::base::Timer repeatTimer_ = desktop::base::Timer::create();
  std::unique_ptr<desktop::base::Async<bool>> repeat_;
  std::unique_ptr<ForegroundConnection> foreground_;
  std::vector<std::unique_ptr<ForegroundConnection>> retiredForegrounds_;
  const desktop::base::rpc::Server *foregroundOwner_ = nullptr;
};

// The stream connections this terminal has handed out: the child's three, and any it passes on.
class Callers {
public:
  Callers(desktop::base::Executor &executor, StreamService &service)
      : executor_(executor), service_(service) {}

  desktop::base::Channel handout() {
    auto pair = desktop::base::Channel::create();
    auto server =
        std::make_unique<desktop::rpc::Stream::Server>(executor_, std::move(pair.first), service_);
    server->start();
    callers_.push_back(std::move(server));
    return std::move(pair.second);
  }

  // Drops callers whose channels have closed, as happens when a process exits. There are no
  // subscriptions, so this sweeps rather than being notified: before the next key is handled, where
  // a mode left behind would otherwise still apply.
  //
  // What a caller left is forgotten at once, but its server goes only once idle, since a read can
  // still be waiting for the cursor to be shown. Forgetting again on a later sweep changes nothing.
  void reap() {
    std::erase_if(callers_, [this](const auto &caller) {
      if (!caller->finished()) {
        return false;
      }
      service_.forget(&caller->transport());
      return caller->idle();
    });
  }

private:
  desktop::base::Executor &executor_;
  StreamService &service_;
  std::vector<std::unique_ptr<desktop::rpc::Stream::Server>> callers_;
};

// Follows the window's configuration while the terminal runs.
//
// A long-pending call rather than a poll: the request carries the generation the terminal is laid
// out for, and the reply arrives when the compositor moves the window to another, so changes made
// while the terminal was repainting are still seen. A screen resize and a layout change arrive as
// the same event.
desktop::base::Task watchWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                                Screen &screen, StreamService &streams, const bool &stopping) {
  for (;;) {
    if (!co_await window.reconfigured()) {
      if (!stopping) {
        desktop::base::logError("Watching the window configuration failed.");
      }
      executor.stop();
      co_return;
    }

    if (!screen.resize()) {
      desktop::base::logDebug("Could not lay out the terminal in a %ux%u window.",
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

// Redraws the screen in a changed terminal font. The cell size changes with it, so readers hear
// about it as they would a window resize.
desktop::base::Task restyle(desktop::base::Executor &executor, Screen &screen,
                            StreamService &streams, desktop::ui::Font font) {
  if (!screen.restyle(font)) {
    desktop::base::logError("Could not lay out the terminal in %s at %u units.",
                            font.family.c_str(), font.size);
    executor.stop();
    co_return;
  }

  (void)co_await streams.resized();
}

// The scheme the settings name, from the map of schemes they hold. A name no scheme has leaves the
// built-in scheme.
Screen::Scheme schemeFrom(const desktop::settings::Store &settings) {
  const auto *name = settings.get("scheme");
  const auto *schemes = settings.get("schemes");
  const auto *chosen =
      (name && name->isString() && schemes) ? schemes->find(name->asString()) : nullptr;
  return chosen ? Screen::Scheme::from(*chosen) : Screen::Scheme{};
}

// Applies what the settings say about the screen.
void applySettings(const desktop::settings::Store &settings, Screen &screen) {
  screen.setScheme(schemeFrom(settings));
  if (const auto *rows = settings.get("scrollback"); rows && rows->isInteger()) {
    screen.setScrollback(static_cast<uint32_t>(rows->asInteger()));
  }
  if (const auto *rows = settings.get("wheelRows"); rows && rows->isInteger()) {
    screen.setWheelRows(static_cast<uint32_t>(rows->asInteger()));
  }
}

// Asks the compositor for a window, then stops the executor so main can continue.
desktop::base::Task openWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                               bool &opened) {
  opened = co_await window.open("Terminal");
  executor.stop();
}

// Reads this window's events while the terminal runs.
//
// Keys come from the compositor rather than the keyboard device, since the compositor decides which
// window has focus; reading the device directly would keep receiving keys after another window took
// focus.
desktop::base::Task readInput(desktop::base::Executor &executor, desktop::window::Window &window,
                              StreamService &streams, Callers &callers,
                              desktop::ui::launcher::ApplicationMenu &menu,
                              const std::function<void()> &showSettings) {
  std::vector<desktop::window::Event> events;

  for (;;) {
    if (!co_await window.input(events)) {
      executor.stop();
      co_return;
    }

    // Closing this window ends this Terminal instance and its stream connections.
    for (const auto &event : events) {
      if (event.kind == desktop::window::Input::kClose) {
        desktop::base::logInfo("The window was closed; exiting.");
        executor.stop();
        co_return;
      }
    }

    // The menu's requests and Super+, are the window's, not the program's.
    std::erase_if(events, [&](const desktop::window::Event &event) {
      if (event.kind == desktop::window::Input::kSettings) {
        showSettings();
        return true;
      }
      return menu.accept(event);
    });

    callers.reap();
    (void)co_await streams.inputEvents(events);
  }
}

// Names the program a Loader launch request starts, with its arguments, the first being the name it
// is told it was started as, and this terminal's environment.
template <typename Request>
void describeLaunch(Request &request, const char *program,
                    const std::vector<const char *> &arguments, char **envp) {
  request.setName(program);
  auto args = request.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned i = 0; i < arguments.size(); ++i) {
    args.set(i, arguments[i]);
  }
  unsigned count = 0;
  while (envp && envp[count]) {
    ++count;
  }
  auto environment = request.initEnvironment(count);
  for (unsigned i = 0; i < count; ++i) {
    environment.set(i, envp[i]);
  }
}

// Starts the program this terminal runs, `program` with `arguments` (the first is the name it is
// told it was started as), under `profile`, and waits for it to end. Without `hold`, the terminal
// ends with it.
//
// A profile launch: the program has what the profile gives within what this Terminal was started
// with, not within the little the Terminal uses itself. See library/loader.md#profile-launches.
desktop::base::Task runChild(desktop::base::Executor &executor, Callers &callers,
                             StreamService &streams, const char *program,
                             std::vector<const char *> arguments, char **envp,
                             const desktop::settings::sandbox::Profile &profile, bool hold,
                             desktop::base::Process &child, int &result, const bool &stopping) {
  using namespace desktop;
  auto opened = co_await base::openService(executor, "loader");
  if (stopping) {
    if (opened.ok()) {
      desktop::base::handleClose(opened.handles.service.release());
    }
    co_return;
  }
  if (!opened.ok()) {
    result = 1;
    executor.stop();
    co_return;
  }
  base::Channel channel = opened.handles.service.take();
  base::rpc::Client transport(executor, std::move(channel), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  transport.start();
  auto request = loader.launchRequest();
  describeLaunch(request, program, arguments, envp);
  request.setProfile(true);
  if (!profile.full) {
    desktop::settings::sandbox::describe(profile, request.initRestriction());
  }
  request.handles.standardIn = callers.handout();
  request.handles.standardOut = callers.handout();
  request.handles.standardError = callers.handout();
  auto launched = co_await request.send();
  transport.stop();
  if (!launched.ok()) {
    result = 1;
    base::logError("Terminal could not launch its child (%ld).",
                   static_cast<long>(launched.status()));
    executor.stop();
    co_return;
  }
  child = launched.handles.process.take();
  if (stopping) {
    (void)base::processTerminate(child.handle(), 0);
    co_return;
  }
  co_await base::Awaitable(executor, child.handle());
  long code = 1;
  child.tryExitCode(&code);
  result = static_cast<int>(code);
  if (hold && !stopping) {
    std::string_view name = arguments.front();
    name = name.substr(name.rfind('/') + 1);
    streams.ended("\r\n[" + std::string(name) + " exited with status " + std::to_string(code) +
                  "]\r\n");
    co_return;
  }
  executor.stop();
}

// The Terminal's settings window, which this program runs as Terminal --settings, so it stays open
// when the window that opened it closes. One at a time from each Terminal: while the one it opened
// is still open, asking again opens no other.
class SettingsLauncher {
public:
  SettingsLauncher(desktop::base::Executor &executor, char **envp)
      : executor_(executor), envp_(envp) {}

  void show() {
    long code = 0;
    if (stopped_ || launching_ || (window_.valid() && !window_.tryExitCode(&code))) {
      return;
    }
    launching_ = true;
    executor_.spawn(launch());
  }

  // Launches nothing more; one already asked for is let go once the Loader answers.
  void stop() { stopped_ = true; }

private:
  desktop::base::Task launch() {
    using namespace desktop;
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok() || stopped_) {
      launching_ = false;
      if (opened.ok()) {
        base::handleClose(opened.handles.service.release());
      }
      co_return;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.launchRequest();
    // This program, from where the Loader found it, so a Terminal bundle opens its own window.
    const char *self = *base::programPath() ? base::programPath() : "Terminal";
    describeLaunch(request, self, {"Terminal", "--settings"}, envp_);
    auto launched = co_await request.send();
    transport.stop();
    launching_ = false;
    if (!launched.ok()) {
      base::logError("The Terminal's settings window could not be opened (%ld).",
                     static_cast<long>(launched.status()));
      co_return;
    }
    window_ = launched.handles.process.take();
  }

  desktop::base::Executor &executor_;
  char **envp_;
  desktop::base::Process window_;
  bool launching_ = false, stopped_ = false;
};

// What the Terminal's menu holds. See services/terminal.md#menu.
desktop::ui::launcher::Item menuOf(SettingsLauncher &settings, StreamService &streams) {
  desktop::ui::launcher::Item root;
  root.kind = desktop::ui::launcher::Item::Kind::kMenu;
  auto action = [&root](std::string name, std::string identity, std::string shortcut,
                        std::vector<std::string> keywords, std::function<void()> run) {
    desktop::ui::launcher::Item item;
    item.name = std::move(name);
    item.identity = std::move(identity);
    item.shortcut = std::move(shortcut);
    item.keywords = std::move(keywords);
    item.run = std::move(run);
    root.children.push_back(std::move(item));
  };
  action("Copy", "copy", "Super+C", {"clipboard", "selection"},
         [&streams] { streams.copyFromMenu(); });
  action("Paste", "paste", "Super+V", {"clipboard"}, [&streams] { streams.pasteFromMenu(); });
  action("Settings", "settings", "Super+,", {"preferences", "colors", "scheme", "scrollback"},
         [&settings] { settings.show(); });
  return root;
}
} // namespace

// Terminal --settings [--smoke]: the Terminal's settings window, a form over its own domain. With
// --smoke it presents one frame, applies and exits, for a test.
int settingsWindow(bool smoke) {
  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::openApplication(error);
  if (!store) {
    desktop::base::logError("The Terminal's settings could not be read: %s.",
                            error.format().c_str());
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::settings::Registry registry;
  registry.adopt("apps.terminal", std::move(store));
  desktop::settings::FormWindow window(executor, std::move(registry),
                                       {.name = "Terminal Settings", .smoke = smoke});
  executor.spawn(window.start());
  executor.run();
  window.stop();
  executor.drain();
  window.close();
  return window.result;
}

// Terminal [--profile <name>] [--hold] [program [arguments...]]
//
// Runs the program named, or the one its settings name (zsh unless changed), in a new window, under
// the sandbox profile named or the one its settings name (full access unless changed). The terminal
// ends when the program does, unless --hold keeps the window open until it is closed, so a
// program's last output can still be read.
int main(int argc, char *argv[], char *envp[]) {
  if ((argc > 1) && (std::strcmp(argv[1], "--settings") == 0)) {
    return settingsWindow((argc > 2) && (std::strcmp(argv[2], "--smoke") == 0));
  }
  int first = 1;
  const char *profileName = nullptr;
  if ((argc > 2) && (std::strcmp(argv[1], "--profile") == 0)) {
    profileName = argv[2];
    first = 3;
  }
  auto hold = (argc > first) && (std::strcmp(argv[first], "--hold") == 0);
  std::vector<const char *> arguments(argv + first + (hold ? 1 : 0), argv + argc);

  // The Terminal's own settings, at their defaults when the domain will not open. See
  // services/terminal.md#settings.
  desktop::settings::Diagnostic error;
  auto settings = desktop::settings::domain::openApplication(error);
  if (!settings) {
    desktop::base::logWarning("The Terminal's settings could not be read: %s.",
                              error.format().c_str());
  }
  std::string configured = "/Desktop/Apps/zsh";
  if (const auto *named = settings ? settings->get("program") : nullptr;
      named && named->isString()) {
    configured = named->asString();
  }
  const char *program = arguments.empty() ? configured.c_str() : arguments.front();

  // A profile that cannot be read runs nothing, rather than running the program with more than it
  // was meant to have.
  std::string profileWanted(desktop::settings::sandbox::kFullAccess);
  if (profileName) {
    profileWanted = profileName;
  } else if (const auto *named = settings ? settings->get("profile") : nullptr;
             named && named->isString()) {
    profileWanted = named->asString();
  }
  desktop::settings::sandbox::Profile profile;
  std::string profileError;
  if (!desktop::settings::sandbox::read(profileWanted, profile, profileError)) {
    desktop::base::logError("The Terminal's profile %s cannot be used: %s.", profileWanted.c_str(),
                            profileError.c_str());
    return 1;
  }
  // The name the program is told it was started by: the last part of its path.
  const auto told = configured.substr(configured.rfind('/') + 1);
  if (arguments.empty()) {
    arguments = {told.c_str()};
  }

  auto bootstrap = desktop::base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    desktop::base::logWarning("No bootstrap channel; cannot reach the compositor.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  // Kept for the program's lifetime: the terminal copies what changed in its private image into
  // frames acquired through this window, then commits the changed rows.
  desktop::window::Window window(executor);
  auto opened = false;
  executor.spawn(openWindow(executor, window, opened));
  executor.run();

  if (!opened) {
    desktop::base::logError("Could not open a terminal window.");
    return 1;
  }

  // The terminal font, and changes to it while the terminal runs.
  desktop::ui::AppearanceSettings appearance;
  Screen screen;
  if (!screen.attach(window, appearance.current().monospace)) {
    return 1;
  }
  screen.setColors(appearance.current().colors);
  if (settings) {
    applySettings(*settings, screen);
  }

  desktop::base::logInfo("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                         screen.columns(), screen.rows(), screen.width(), screen.height(),
                         window.configuration().scale);

  Typing typing;
  StreamService streams(executor, window, screen, typing);
  Callers callers(executor, streams);
  desktop::base::Process child;
  int result = 0;
  bool stopping = false;
  executor.spawn(runChild(executor, callers, streams, program, std::move(arguments), envp, profile,
                          hold, child, result, stopping));

  executor.spawn(watchWindow(executor, window, screen, streams, stopping));

  // The window's menu, which its caption icon and Super+M open, and its settings, which the menu
  // and Super+, open.
  SettingsLauncher settingsLauncher(executor, envp);
  std::function<void()> showSettings = [&settingsLauncher] { settingsLauncher.show(); };
  desktop::ui::launcher::ApplicationMenu menu(executor, window, appearance.current(),
                                              {.program = "Terminal"});
  menu.setRoot(menuOf(settingsLauncher, streams));

  auto font = appearance.current().monospace;
  appearance.follow(executor, [&] {
    if (stopping) {
      return;
    }
    menu.restyle();
    screen.setColors(appearance.current().colors);
    if (appearance.current().monospace != font) {
      font = appearance.current().monospace;
      executor.spawn(restyle(executor, screen, streams, font));
    } else {
      streams.appearanceChanged();
    }
  });
  // Followed while the terminal runs, so a scheme chosen in the settings window recolors it.
  std::unique_ptr<desktop::settings::Watcher> watcher;
  if (settings) {
    settings->subscribe("", [&](std::string_view, const desktop::settings::Value *,
                                const desktop::settings::Value *) {
      if (!stopping) {
        applySettings(*settings, screen);
        streams.appearanceChanged();
      }
    });
    watcher = std::make_unique<desktop::settings::Watcher>(
        executor, *settings, desktop::settings::Roots{}, "apps.terminal",
        [](const desktop::settings::Diagnostic &failure) {
          desktop::base::logWarning("The Terminal's settings were not reloaded: %s.",
                                    failure.format().c_str());
        });
  }
  executor.spawn(readInput(executor, window, streams, callers, menu, showSettings));
  executor.run();

  // The loop ends when the window does, because it was closed or the compositor went away. Either
  // way there is nowhere to draw, so the terminal exits.
  //
  // Release the compositor before destroying anything. The run below resumes whichever of the two
  // loops above is suspended in a call, with everything it references still alive; destroying the
  // window first would resume them into freed memory.
  stopping = true;
  watcher.reset();
  menu.stop();
  settingsLauncher.stop();
  streams.stop();
  if (child.valid()) {
    (void)desktop::base::processTerminate(child.handle(), 0);
  }
  window.stop();
  executor.drain();
  window.close();

  return result;
}
