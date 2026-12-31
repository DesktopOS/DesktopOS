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
#include "findbar.h"
#include "keys.h"
#include "outputs.h"
#include "popupmenu.h"
#include "screen.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/pseudoterminal.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/signal.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/worker.h>
#include <cmath>
#include <cstdlib>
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
#include <open.rpc.h>
#include <open/instance.h>
#include <open/intent.h>
#include <settings/drafts.h>
#include <settings/registry.h>
#include <settings/sandbox.h>
#include <settings/watcher.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <ui/appearance.h>
#include <ui/commands.h>
#include <ui/draft.h>
#include <ui/files/browser.h>
#include <ui/input.h>
#include <ui/launcher/menu.h>
#include <ui/settings/window.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

// Terminal: runs one program, parses its output, handles input and draws into a compositor window.
// Use Logger for diagnostics; printf would write to whatever started this terminal.
namespace {

using desktop::terminal::Mode;
using desktop::terminal::monotonicMicroseconds;
using desktop::terminal::Screen;

// How long output must pause before it is presented, and the longest it is held while output
// continues, in microseconds. Programs draw a screen in several writes, and one presented between
// them shows a half-drawn screen. See services/terminal.md.
constexpr uint64_t kOutputQuiet = 5000;
constexpr uint64_t kOutputHeld = 25000;

// How long after output what is shown is written to disk for the window to come back with. The
// computer stopping writes it at once, so this is what a crash loses.
constexpr auto kSavedAfter = std::chrono::seconds(30);

// Whether a command can be typed for a person to run again: one line of text, and not what stopped
// the computer.
bool offerable(const std::string &command) {
  auto name = desktop::terminal::commandName(command);
  return !command.empty() && command.size() <= desktop::base::kTerminalLine &&
         std::ranges::none_of(command,
                              [](char character) {
                                auto byte = static_cast<unsigned char>(character);
                                return byte < 0x20 || byte == 0x7f;
                              }) &&
         name != "shutdown" && name != "sysinstall";
}

// Text cut to the clipboard's bound, back to its last whole character.
std::string clipped(std::string text) {
  if (text.size() > desktop::window::kMaximumClipboardBytes) {
    auto end = desktop::window::kMaximumClipboardBytes;
    while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
      --end;
    }
    text.resize(end);
  }
  return text;
}

// The master end of the pseudoterminal the program runs on, and what is drawn from it. Keys become
// bytes and are typed at the master end, whose line discipline echoes them; whatever the program,
// its descendants and the discipline write is read back and drawn. See
// services/terminal.md#pseudoterminals.
class Session {
public:
  Session(desktop::base::Executor &executor, desktop::window::Window &window, Screen &screen,
          desktop::base::Pseudoterminal &terminal, const desktop::ui::Appearance &appearance)
      : executor_(executor), window_(window), screen_(screen), escape_(screen), terminal_(terminal),
        appearance_(appearance), findBar_({.changed = [this] { findChanged(); },
                                           .older = [this] { findStep(true); },
                                           .newer = [this] { findStep(false); },
                                           .closed = [this] { closeFind(); }}),
        menu_(executor, window, appearance), files_(executor, "outputs") {}

  // Starts reading output, and tells the slave end the window's size.
  void start() {
    terminal_.setWindowSize(static_cast<uint16_t>(screen_.columns()),
                            static_cast<uint16_t>(screen_.rows()));
    output_.reset(new desktop::base::Async<bool>(watchOutput()));
  }

  // Shows what a window this one comes back to showed, before the program starts, and types the
  // command that was running there, if any, at the first prompt, for a person to run or not. See
  // services/terminal.md#after-a-restart.
  void restore(std::string_view transcript, std::string command) {
    // As the pseudoterminal gives what a program writes.
    auto text = desktop::terminal::Discipline::processed(transcript);
    escape_.write(text.data(), text.size());
    // What the shell's marks in it say ended was told then.
    screen_.reports() = {};
    offered_ = std::move(command);
  }

  // Says why nothing runs in the window, which stays open to be read.
  void refuse(const std::string &why) {
    ended_ = true;
    escape_.write(why.data(), why.size());
    queuePresent();
  }

  // Hears each time there was output.
  void whenOutput(std::function<void()> heard) { heard_ = std::move(heard); }

  // Whether the program has ended, in a window kept open afterward.
  bool over() const { return ended_; }

  // Draws what has been written before the screen changes size, which was written for the size it
  // has.
  void catchUp() { (void)drain(); }

  // Called when the screen changes size: the slave end's readers hear of it as a window change.
  desktop::base::Async<bool> resized() {
    terminal_.setWindowSize(static_cast<uint16_t>(screen_.columns()),
                            static_cast<uint16_t>(screen_.rows()));
    if (findBar_.shown()) {
      // The bar's pixels and its scale are both the window's.
      findBar_.restyle(appearance_, window_.configuration().scale);
      paintFindBar();
    }
    co_return co_await screen_.show(!pacing_);
  }

  // The compositor routes keys to the focused window and wheel events to the hovered window.
  // View navigation stays local; the program receives only the bytes keys send.
  desktop::base::Async<bool> inputEvents(const std::vector<desktop::window::Event> &events) {
    // A copy or paste a command asks for meanwhile is waited for here, in order with the keys.
    reading_ = true;
    for (const auto &event : events) {
      heardStatus(event);
      // Files dropped are given to the program and typed as their paths, and text dropped is typed
      // as a paste types it. See services/terminal.md#dropping-files.
      if (event.kind == desktop::window::Input::kDragEnter ||
          event.kind == desktop::window::Input::kDragMotion) {
        if (event.kind == desktop::window::Input::kDragEnter) {
          dragFormats_ = event.formats;
        }
        (void)co_await window_.acceptDrag(dropAction(event.dragActions));
        continue;
      }
      if (event.kind == desktop::window::Input::kDrop) {
        (void)co_await drop();
        continue;
      }
      if (event.kind == desktop::window::Input::kDragLeave) {
        continue;
      }

      // The Terminal's commands' keys come before the find bar and the program; a key pressed with
      // Super, as Super+C and Super+V, goes to the find bar first while that has a use for it.
      auto pressed = chords_.accept(event);
      bool request = pressed && event.kind != desktop::window::Input::kKey;
      if (pressed && !request && commands_ && commands_->press(*pressed)) {
        (void)co_await asked();
        continue;
      }
      if (pickInput(event)) {
        continue;
      }
      if (findBarInput(event)) {
        if (findBar_.clipboardPending()) {
          (void)co_await findBar_.clipboard(window_);
          paintFindBar();
        }
        continue;
      }
      // A program that asked for the mouse has it, but for what is the Terminal's own.
      if (std::string report;
          !ended_ && !terminal_.mode().canonical &&
          screen_.reportPointer(event, {keys_.shifted(), keys_.alt(), keys_.control()}, report)) {
        (void)send(report);
        if (event.kind != desktop::window::Input::kMotion) {
          continue;
        }
      }
      // Control+click follows a link, or opens the URL or file the text names, instead of selecting
      // it.
      if (event.kind == desktop::window::Input::kButton && event.button == 1 &&
          event.buttonAction == 1 && keys_.control()) {
        if (auto link = screen_.linkAt(event.x, event.y); !link.empty()) {
          sendToPlumbing(plumbableLink(link));
          continue;
        }
        if (auto named = screen_.openableAt(event.x, event.y)) {
          open(*named);
          continue;
        }
      }
      screen_.pointer(event, monotonicMicroseconds(), keys_.shifted());
      if (auto command = screen_.takeTyped(); !command.empty()) {
        typeCommand(command);
      }
      if (auto asked = screen_.takeAskedMark()) {
        openMarkMenu(*asked);
      }
      if (auto move = screen_.takeCursorMove()) {
        moveCursor(move);
      }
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
        keys_.resetKeys();
        continue;
      }
      keys_.setApplicationCursor(screen_.mode(Mode::kApplicationCursor));
      keys_.setKeyboard(screen_.keyboard());
      if (event.kind == desktop::window::Input::kScroll) {
        if (screen_.alternate()) {
          // A program's own screen has no scrollback, so the wheel moves in the program.
          auto rows = screen_.wheelRows(event.scrollVertical);
          auto bytes = keys_.arrows(rows > 0 ? ::Key::UP : ::Key::DOWN,
                                    static_cast<uint32_t>(std::abs(rows)));
          if (!terminal_.mode().canonical) {
            (void)send(bytes);
          }
        } else {
          screen_.wheel(event.scrollVertical);
        }
        continue;
      }
      // Waited for here, so keys typed after a paste reach the program after it. Cut copies, since
      // nothing can be taken out of the program's output; the other requests are the commands'.
      if (request && commands_ && commands_->press(*pressed)) {
        (void)co_await asked();
        continue;
      }
      if (event.kind == desktop::window::Input::kCut) {
        (void)co_await copy();
        continue;
      }
      // Not waited for, since opening may wait for a person to answer a review sheet.
      if (event.kind == desktop::window::Input::kPlumb) {
        auto link = screen_.linkToOpen();
        sendToPlumbing(link.empty() ? screen_.selection() : plumbableLink(link));
        continue;
      }
      // Typed as it is, unmarked, since a person chose it rather than pasting it.
      if (event.kind == desktop::window::Input::kText) {
        if (!ended_ && typeText(event.text, false)) {
          offered_.clear();
        }
        continue;
      }
      if (event.kind != desktop::window::Input::kKey) {
        continue;
      }

      // Converts the window library's ordinals back to drivers/keyboard.capnp's enums. The library
      // uses ordinals so programs drawing into windows need no schema; this program uses the
      // schema, since the keys are named there.
      auto bytes = keys_.accept(static_cast<::Key>(event.key),
                                static_cast<::KeyAction>(event.keyAction), event.text);
      moveView();
      refreshFindBar();
      // Once the program has ended, keys only move the view: there is no one to read them.
      if (!ended_ && !bytes.empty()) {
        offered_.clear();
        (void)terminal_.type(bytes.data(), bytes.size());
      }
    }

    // And a copy or paste the menu asked for while a paste here was being waited for.
    (void)co_await asked();
    reading_ = false;
    screen_.setFollowing(keys_.control());

    // The echo, shown at once rather than paced: typing is answered by what it typed.
    drain();
    co_return co_await present(terminal_.takeReading());
  }

  // The window's commands, whose keys input runs. See services/terminal.md#menu.
  void setCommands(desktop::ui::Commands &commands) { commands_ = &commands; }

  // The directory New Terminal Here starts in, which the program last named with OSC 7.
  const std::string &directory() const { return screen_.directory(); }

  // The program this terminal runs, as its services know it, whose files a selection plumbed from
  // here names.
  void setProgram(uint64_t session) { program_ = session; }

  // The Copy and Paste commands, which Super+C and Super+V run as well as the menu: from the keys,
  // in order with what is typed after them.
  void copyFromMenu() {
    if (reading_) {
      clipboardAsked_ = false;
    } else {
      executor_.spawn(menuCommand(false));
    }
  }
  void pasteFromMenu() {
    if (reading_) {
      clipboardAsked_ = true;
    } else {
      executor_.spawn(menuCommand(true));
    }
  }

  // The menu's commands that move the view or select, as their keys do.
  void jumpFromMenu(bool older) {
    if (screen_.jumpPrompt(older)) {
      queuePresent();
    }
  }
  void findFromMenu() {
    openFind();
    queuePresent();
  }
  // The next match toward older or newer output, or the bar, where there is nothing to find yet.
  void findAgainFromMenu(bool older) {
    if (!findBar_.shown() || findBar_.text().empty()) {
      openFind();
    } else {
      findStep(older);
    }
    queuePresent();
  }
  void selectOutputFromMenu() {
    if (screen_.selectOutput()) {
      queuePresent();
    }
  }

  // Labels what is in view, for one to be opened, copied or typed, or takes the labels away.
  void pickFromMenu() {
    if (screen_.picking()) {
      screen_.stopPicking();
    } else {
      pickShift_ = false;
      (void)screen_.startPicking();
    }
    queuePresent();
  }
  // Opens the next place in a file that the last command's output names.
  void nextErrorFromMenu() {
    if (auto named = screen_.nextReference()) {
      open(*named);
      queuePresent();
    }
  }

  // The colors and font of what is over the text follow the appearance, as the screen's do.
  void restyleControls() {
    menu_.restyle();
    if (findBar_.shown()) {
      findBar_.restyle(appearance_, window_.configuration().scale);
      paintFindBar();
    }
  }

  // Keep the timer coroutines alive through Executor::drain: a timer completion may already have
  // queued a continuation. Their remaining waits are canceled when this is destroyed. The output
  // watcher is woken to see it should stop.
  void stop() {
    stopped_ = true;
    pacing_ = false;
    menu_.stop();
    screen_.cancelPointer();
    terminal_.event().signal(0, desktop::base::kTerminalReading);
  }

  // The colors, the font of what is over the text or the settings are other ones.
  void appearanceChanged() {
    answer();
    queuePresent();
  }

  // The program this terminal runs has begun, and `name` is what its window's status calls it.
  void began(std::string name) {
    screen_.reports().began(std::move(name), monotonicMicroseconds());
  }

  // Shows that the program has ended, for a window kept open afterward, after anything it wrote
  // that is still to be read. Typing no longer reaches anyone. `status` is what a shell would call
  // how it ended.
  void ended(std::string_view name, int status) {
    drain();
    ended_ = true;
    auto note =
        "\r\n[" + std::string(name) + " exited with status " + std::to_string(status) + "]\r\n";
    escape_.write(note.data(), note.size());
    screen_.reports().finished(status, monotonicMicroseconds());
    screen_.reports().prompt();
    tellStatus();
    pace();
  }

  // Whether the program drew on a screen of its own and has left nothing to read.
  bool leftNothing() {
    drain();
    return screen_.leftNothing();
  }

private:
  // Reads what the program and its descendants write, until every holder of the slave end has
  // closed it.
  desktop::base::Async<bool> watchOutput() {
    using desktop::base::kReadinessReadable;
    using desktop::base::kTerminalReading;
    while (!stopped_) {
      auto drew = drain();
      // A program waiting for input has finished drawing, so its output is presented at once with
      // the cursor where it left it, without waiting for the pause.
      if (terminal_.takeReading()) {
        (void)co_await settle();
      } else if (drew) {
        pace();
      }
      if (stopped_ || terminal_.ended()) {
        break;
      }
      auto status = co_await desktop::base::Awaitable(executor_, terminal_.event().handle(),
                                                      kReadinessReadable | kTerminalReading |
                                                          desktop::kSignalPeerClosed);
      if (status != desktop::SystemCallError::kSuccess) {
        break;
      }
    }
    co_return true;
  }

  // Draws all the output there is. Whether there was any.
  bool drain() {
    auto drew = false;
    for (;;) {
      auto got = terminal_.read(buffer_, sizeof(buffer_));
      if (!got) {
        if (drew) {
          refreshFindBar();
          answer();
          copyOut();
          tellStatus();
          if (heard_) {
            heard_();
          }
        }
        return drew;
      }
      // Through the escape parser rather than directly to the screen, since some bytes position the
      // next. See services/terminal.md.
      escape_.write(buffer_, got);
      drew = true;
    }
  }

  // Types what the program's questions were answered with, unless there is no room for it.
  void answer() { (void)send(screen_.takeAnswer()); }

  // Types bytes a person did not, all of them or none. Whether they were typed.
  bool send(std::string_view bytes) {
    if (ended_ || bytes.empty() || bytes.size() > terminal_.room()) {
      return false;
    }
    (void)terminal_.type(bytes.data(), bytes.size());
    return true;
  }

  // Puts what a program wrote for the clipboard there, the latest of several, from one coroutine at
  // a time. Only the window a person is typing in may. See services/terminal.md#copy-and-paste.
  void copyOut() {
    auto text = screen_.takeCopied();
    if (!text || !focused_) {
      return;
    }
    copied_ = std::move(text);
    if (!copying_ && !stopped_) {
      copying_ = true;
      executor_.spawn(copyingOut());
    }
  }

  desktop::base::Task copyingOut() {
    while (copied_ && !stopped_) {
      auto text = std::move(*copied_);
      copied_.reset();
      (void)co_await window_.writeClipboard(text);
    }
    copying_ = false;
  }

  // What input says of the window's status: a person looking at it ends the news in it.
  void heardStatus(const desktop::window::Event &event) {
    using desktop::window::Input;
    if (event.kind == Input::kFocused || event.kind == Input::kUnfocused) {
      auto focused = event.kind == Input::kFocused;
      if (focused != focused_ && screen_.mode(Mode::kFocusEvents)) {
        (void)send(focused ? "\33[I" : "\33[O");
      }
      focused_ = focused;
    } else if (event.kind == Input::kStatusSeen) {
      // The compositor has taken it away.
      if (desktop::window::endsOnceSeen(told_.state)) {
        told_ = {};
      }
      screen_.reports().seen();
    } else {
      return;
    }
    tellStatus();
  }

  // Tells the compositor the window's status when it has changed, from one coroutine at a time. See
  // services/terminal.md#status.
  void tellStatus() {
    if (focused_) {
      screen_.reports().seen();
    }
    if (!telling_ && !stopped_ && screen_.reports().status() != told_) {
      telling_ = true;
      executor_.spawn(tellingStatus());
    }
  }

  desktop::base::Task tellingStatus() {
    using desktop::window::StatusState;
    while (!stopped_) {
      auto status = screen_.reports().status();
      if (status == told_) {
        break;
      }
      told_ = status;
      auto shown = co_await window_.setStatus(std::move(status));
      if (!shown) {
        break;
      }
      // A person is looking at the window, though not by its own focus, as with its menu open.
      if (*shown == StatusState::kNone && desktop::window::endsOnceSeen(told_.state)) {
        told_ = {};
        screen_.reports().seen();
      }
    }
    telling_ = false;
  }

  // What the Find bar says, kept current with what output changes.
  void refreshFindBar() {
    if (findBar_.shown()) {
      paintFindBar();
    }
  }

  void paintFindBar() {
    using desktop::terminal::FindBar;
    if (!findBar_.shown()) {
      return;
    }
    findBar_.setStatus(screen_.findStatus());
    auto logicalWidth =
        std::min(FindBar::kWidth, static_cast<float>(screen_.textWidth()) *
                                      desktop::window::kUnitScale / window_.configuration().scale);
    if (auto *canvas = screen_.showPanel(logicalWidth, findBar_.height())) {
      findBar_.paint(*canvas, logicalWidth);
    }
    desktop::window::Rectangle typing;
    if (auto caret = findBar_.caret()) {
      typing = {static_cast<int32_t>(std::floor(screen_.panelX() + caret->x)),
                static_cast<int32_t>(std::floor(screen_.panelY() + caret->y)), 1,
                static_cast<uint32_t>(std::ceil(caret->height))};
    }
    screen_.setPanelCaret(typing);
  }

  // Shows the bar, or moves the keyboard back to it. What was found is searched for again, for any
  // output since it closed.
  void openFind() {
    if (!findBar_.shown()) {
      findBar_.restyle(appearance_, window_.configuration().scale);
    }
    findBar_.open();
    if (!findBar_.text().empty()) {
      screen_.find(findBar_.text());
    }
    paintFindBar();
  }

  // What was found stays selected, for Super+C to take.
  void closeFind() {
    findBar_.close();
    screen_.endFind();
    screen_.hidePanel();
  }

  void findChanged() {
    screen_.find(findBar_.text());
    paintFindBar();
  }

  void findStep(bool older) {
    (void)screen_.findNext(older);
    paintFindBar();
  }

  // Gives an event to the Find bar if it is the bar's, and whether it was: a key while the bar has
  // the keyboard, a pointer event over it or dragging out of it. A press in the text beside it
  // takes the keyboard away, and is not the bar's.
  bool findBarInput(const desktop::window::Event &event) {
    using desktop::window::Input;
    if (!findBar_.shown()) {
      findBarPressed_ = false;
      return false;
    }
    if (event.kind == Input::kFocused || event.kind == Input::kUnfocused ||
        event.kind == Input::kReset) {
      findBar_.accept(event, false);
      paintFindBar();
      return false; // The text still needs to hear it.
    }
    auto pointing = event.kind == Input::kMotion || event.kind == Input::kEnter ||
                    event.kind == Input::kLeave ||
                    (event.kind == Input::kButton && event.button == 1);
    if (pointing) {
      auto over = screen_.overPanel(event.x, event.y);
      auto press = event.kind == Input::kButton && event.buttonAction == 1;
      if (press && !over) {
        findBar_.blur();
        paintFindBar();
        return false;
      }
      if (!over && !findBarPressed_) {
        // Tell the bar the pointer left it, once, and let the text have the event.
        if (findBarHover_) {
          findBarHover_ = false;
          auto left = event;
          left.kind = Input::kLeave;
          findBar_.accept(left, false);
          paintFindBar();
        }
        return false;
      }
      if (press) {
        findBarPressed_ = true;
        findBar_.focus();
      } else if (event.kind == Input::kButton) {
        findBarPressed_ = false;
      }
      findBarHover_ = true;
      auto translated = event;
      translated.x -= static_cast<int32_t>(screen_.panelX());
      translated.y -= static_cast<int32_t>(screen_.panelY());
      findBar_.accept(translated, false);
      paintFindBar();
      return true;
    }
    if (!findBar_.focused()) {
      return false;
    }
    if (event.kind == Input::kSelectAll || event.kind == Input::kPaste ||
        event.kind == Input::kCut || event.kind == Input::kText ||
        (event.kind == Input::kCopy && findBar_.hasSelection())) {
      findBar_.accept(event, false);
      paintFindBar();
      return true;
    }
    // Undoing in the field. Any other key with Super is the Terminal's commands'.
    if (event.kind == Input::kChord) {
      if (!findBar_.accept(event, false)) {
        return false;
      }
      paintFindBar();
      return true;
    }
    if (event.kind == Input::kKey) {
      auto bytes = keys_.accept(static_cast<::Key>(event.key),
                                static_cast<::KeyAction>(event.keyAction), event.text);
      auto command = keys_.viewCommand();
      // What would have typed goes to the field; only the Terminal's own commands act here.
      if (bytes.empty() && command != desktop::terminal::Keys::ViewCommand::kNone) {
        moveView();
      } else {
        findBar_.accept(event, keys_.shifted());
      }
      paintFindBar();
      return true;
    }
    return false;
  }

  // Gives an event to the labels over the text if it is theirs, and whether it was: keys, which
  // type a label and do not reach the program. Shift counts once pressed again, as the keys that
  // show the labels may still be held.
  bool pickInput(const desktop::window::Event &event) {
    using desktop::window::Input;
    if (!screen_.picking()) {
      return false;
    }
    auto press = event.kind == Input::kButton && event.buttonAction == 1;
    if (press || event.kind == Input::kScroll || event.kind == Input::kUnfocused ||
        event.kind == Input::kText || event.kind == Input::kPaste) {
      screen_.stopPicking();
      return false;
    }
    if (event.kind != Input::kKey) {
      return false;
    }
    auto key = static_cast<::Key>(event.key);
    auto action = static_cast<::KeyAction>(event.keyAction);
    if (key == ::Key::LEFT_SHIFT || key == ::Key::RIGHT_SHIFT) {
      pickShift_ = action != ::KeyAction::RELEASE;
    }
    if (key == ::Key::LEFT_SHIFT || key == ::Key::RIGHT_SHIFT || key == ::Key::LEFT_CONTROL ||
        key == ::Key::RIGHT_CONTROL || key == ::Key::LEFT_ALT || key == ::Key::RIGHT_ALT) {
      (void)keys_.accept(key, action, event.text);
      return true;
    }
    if (action != ::KeyAction::PRESS) {
      return true;
    }
    if (key == ::Key::ESCAPE) {
      screen_.stopPicking();
    } else if (key >= ::Key::A && key <= ::Key::Z) {
      auto letter = 'a' + static_cast<int>(key) - static_cast<int>(::Key::A);
      if (auto named = screen_.pick(static_cast<char>(letter))) {
        take(*named, pickShift_, keys_.alt());
      }
    }
    return true;
  }

  // Does with something picked what the keys asked for. What cannot be opened is copied.
  void take(const Screen::Named &named, bool copying, bool typing) {
    if (typing) {
      // A home directory a shell is to expand is left out of the quotes.
      auto text = plumbableLink(named.typed);
      size_t home = text.starts_with("~/") && text.size() > 2 ? 2 : 0;
      if (!ended_) {
        (void)typeText(
            text.substr(0, home) + desktop::terminal::shellQuoted(text.substr(home)) + " ", false);
      }
    } else if (copying || named.opened.empty()) {
      executor_.spawn(copyText(plumbableLink(named.copied)));
    } else {
      open(named);
    }
  }

  void open(const Screen::Named &named) {
    sendToPlumbing(plumbableLink(named.opened), named.folder);
  }

  // Shows what changed: at once with the cursor if a reader is waiting, and otherwise without the
  // cursor if output is still being held.
  desktop::base::Async<bool> present(bool waiting) {
    if (waiting) {
      co_return co_await settle();
    }
    co_return co_await screen_.show(!pacing_);
  }

  // Puts the selected text on the clipboard. Cut does the same, since the screen is the program's
  // output and nothing can be taken out of it. See services/terminal.md#copy-and-paste.
  // What a link is plumbed as: a file link on this machine is the path it names, since the plumbing
  // rules take paths, and anything else is the URL it is.
  static std::string plumbableLink(const std::string &uri) {
    std::string host;
    auto path = desktop::terminal::pathOfFileUrl(uri, &host);
    if (!path) {
      return uri;
    }
    char here[256];
    if (!host.empty() && host != "localhost" &&
        (gethostname(here, sizeof(here)) != 0 || host != here)) {
      return uri;
    }
    return *path;
  }

  // One plumbing request at a time. A relative path is taken from `folder`, or without one from the
  // directory the program last named.
  void sendToPlumbing(std::string text, std::string folder = {}) {
    if (!plumbing_ || plumbing_->await_ready()) {
      plumbing_.reset(new desktop::base::Async<bool>(
          plumb(std::move(text), folder.empty() ? screen_.directory() : std::move(folder))));
    }
  }

  // Sends text to the Open service to be opened, as Super+Shift+O and a followed link ask: a path
  // must be one the program sees. See services/terminal.md#opening-files.
  desktop::base::Async<bool> plumb(std::string text, std::string folder) {
    if (text.empty() || (text.size() > desktop::open::kMaximumPlumb)) {
      co_return false;
    }
    auto opened = co_await desktop::base::openService(executor_, "open");
    if (!opened.ok() || stopped_) {
      co_return false;
    }
    desktop::base::rpc::Client transport(executor_, opened.handles.service.take(),
                                         desktop::rpc::Open::kInterfaceId);
    desktop::rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.plumbRequest();
    request.setText(text.c_str());
    request.setFolder(folder.c_str());
    request.setProgram(program_);
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      desktop::base::logInfo("The selection was not opened: %ld.",
                             static_cast<long>(answer.status()));
    }
    co_return answer.ok();
  }

  desktop::base::Async<bool> copy() {
    auto text = screen_.selection();
    if (text.empty()) {
      co_return false;
    }
    co_return co_await window_.writeClipboard(clipped(std::move(text)));
  }

  // The same with any text.
  desktop::base::Task copyText(std::string text) {
    (void)co_await window_.writeClipboard(clipped(std::move(text)));
  }

  // Opens the menu of a finished command, below its mark. See
  // services/terminal.md#shell-integration.
  void openMarkMenu(const Screen::AskedMark &asked) {
    auto typed = screen_.typedFor(asked.command);
    auto wrote = !screen_.outputOf(asked.command).empty();
    auto command = asked.command;
    const auto &area = asked.area;
    menu_.open(
        {area.x, area.y, area.width, area.height},
        {{"Copy Command", !typed.empty(), [this, typed] { executor_.spawn(copyText(typed)); }},
         {"Copy Output", wrote,
          [this, command] { executor_.spawn(copyText(screen_.outputOf(command))); }},
         {"Open Output in Editor", wrote,
          [this, command, typed] {
            executor_.spawn(
                editOutput(desktop::terminal::commandName(typed), screen_.outputOf(command)));
          }},
         {"Run Again", !ended_ && screen_.prompted() && offerable(typed), [this, typed] {
            typeCommand(typed);
            queuePresent();
          }}});
  }

  // Opens what a command wrote, as a file, in the application chosen for text.
  desktop::base::Task editOutput(std::string name, std::string text) {
    if (text.empty()) {
      co_return;
    }
    auto [path, error] = co_await files_.run([name = std::move(name), text = std::move(text)] {
      auto kept = desktop::terminal::keepOutput(name, text + "\n");
      return std::pair{kept, kept.empty() ? errno : 0};
    });
    if (stopped_) {
      co_return;
    }
    if (path.empty()) {
      desktop::base::logWarning("The output could not be written to a file: %s.",
                                std::strerror(error));
      co_return;
    }
    auto opened = co_await desktop::base::openService(executor_, "open");
    if (!opened.ok() || stopped_) {
      co_return;
    }
    desktop::base::rpc::Client transport(executor_, opened.handles.service.take(),
                                         desktop::rpc::Open::kInterfaceId);
    desktop::rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.filesRequest();
    auto files = request.initFiles(1);
    files[0].setPath(path.c_str());
    files[0].setWrite(true);
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      desktop::base::logInfo("The output was not opened: %ld.", static_cast<long>(answer.status()));
    }
  }

  // Moves the cursor of what a person is typing to where they clicked, as the arrow keys would.
  void moveCursor(int64_t characters) {
    if (terminal_.mode().canonical || keys_.control() || keys_.alt()) {
      return;
    }
    keys_.setApplicationCursor(screen_.mode(Mode::kApplicationCursor));
    keys_.setKeyboard(screen_.keyboard());
    (void)send(keys_.arrows(characters > 0 ? ::Key::RIGHT : ::Key::LEFT,
                            static_cast<uint32_t>(std::abs(characters))));
  }

  // Types the clipboard's text, as typePasted does.
  desktop::base::Async<bool> paste() {
    std::string text;
    if (!co_await window_.readClipboard(text) || stopped_ || ended_) {
      co_return false;
    }
    co_return typePasted(text);
  }

  // Types text as a paste, as Keys::paste describes. Only raw pastes are marked; a canonical paste
  // stops before a line too long for the line discipline, and a raw one the input ring cannot hold
  // is dropped whole. See services/terminal.md#copy-and-paste.
  bool typePasted(std::string_view text) { return typeText(text, true); }

  // The same, marked as a paste only where `pasted`.
  bool typeText(std::string_view text, bool pasted) {
    auto canonical = terminal_.mode().canonical;
    auto bytes = keys_.paste(text, pasted && screen_.mode(Mode::kBracketedPaste) && !canonical,
                             canonical ? desktop::base::kTerminalLine : 0);
    moveView();
    if (!canonical && (bytes.size() > terminal_.room())) {
      return false;
    }
    (void)terminal_.type(bytes.data(), bytes.size());
    return true;
  }

  // Types the command a table's button names, at the prompt it is only offered at, for a person to
  // run or not. One typed before it goes; anything else typed there stays, with the command after
  // it. See services/terminal.md#tables.
  void typeCommand(const std::string &command) {
    auto typed = screen_.typedAtPrompt();
    std::string bytes;
    if (!typed.empty() && typed == chosen_) {
      // As many times as it has characters, whose bytes after the first continue them.
      bytes.assign(static_cast<size_t>(std::ranges::count_if(
                       typed, [](char byte) { return (byte & 0xc0) != 0x80; })),
                   '\x7f');
    } else if (!typed.empty() && !typed.ends_with(' ')) {
      bytes = " ";
    }
    bytes += command;
    if (ended_ || !screen_.prompted() || bytes.size() > terminal_.room()) {
      return;
    }
    (void)terminal_.type(bytes.data(), bytes.size());
    chosen_ = command;
    screen_.scrollView(-static_cast<int64_t>(screen_.scrollbackRows()));
  }

  // What a drop here would do, of the actions offered: a copy, or else a link, of files or text,
  // which leaves them where they are; nothing once the program has ended.
  uint8_t dropAction(uint8_t offered) const {
    auto useful = std::ranges::any_of(dragFormats_, [](const std::string &format) {
      return format == desktop::ui::files::kClipboardFiles ||
             format == desktop::window::kClipboardText;
    });
    if (ended_ || !useful) {
      return desktop::window::kDragNone;
    }
    return (offered & desktop::window::kDragCopy)   ? desktop::window::kDragCopy
           : (offered & desktop::window::kDragLink) ? desktop::window::kDragLink
                                                    : desktop::window::kDragNone;
  }

  // Types what was dropped: files' paths, quoted for a shell, each followed by a space, once the
  // program has been given them, or else the text.
  desktop::base::Async<bool> drop() {
    std::vector<desktop::window::ClipboardItem> items;
    if (!co_await window_.dropped(items) || stopped_ || ended_) {
      co_return false;
    }
    std::optional<desktop::ui::files::FileList> files;
    std::string text;
    for (const auto &item : items) {
      if (item.format == desktop::ui::files::kClipboardFiles) {
        files = desktop::ui::files::parseClipboard(item.data);
      } else if (item.format == desktop::window::kClipboardText) {
        text = item.data;
      }
    }
    if (files) {
      (void)co_await share(files->paths);
      if (stopped_ || ended_) {
        co_return false;
      }
      text.clear();
      for (const auto &path : files->paths) {
        text += desktop::terminal::shellQuoted(path) + " ";
      }
    }
    co_return !text.empty() && typePasted(text);
  }

  // Gives the program files dropped here, which this Terminal was given as they were dropped, so a
  // shell in a sandbox, and what it runs, can reach them. See library/loader.md#sharing-files.
  desktop::base::Async<bool> share(const std::vector<std::string> &paths) {
    if (!program_ || paths.empty() || (paths.size() > desktop::window::kMaximumDragFiles)) {
      co_return false;
    }
    auto opened = co_await desktop::base::openService(executor_, "loader");
    if (!opened.ok() || stopped_) {
      co_return false;
    }
    desktop::base::rpc::Client transport(executor_, opened.handles.service.take(),
                                         desktop::rpc::Loader::kInterfaceId);
    desktop::rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.shareRequest();
    request.setSession(program_);
    auto list = request.initPaths(static_cast<unsigned>(paths.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list.set(index, paths[index].c_str());
    }
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      desktop::base::logInfo("The files dropped were not given to the program: %ld.",
                             static_cast<long>(answer.status()));
    }
    co_return answer.ok();
  }

  // Carries out a copy or paste a command asked for while input was being read.
  desktop::base::Async<bool> asked() {
    auto pasting = std::exchange(clipboardAsked_, std::nullopt);
    if (!pasting) {
      co_return false;
    }
    co_return *pasting ? co_await paste() : co_await copy();
  }

  desktop::base::Task menuCommand(bool pasting) {
    if (pasting) {
      if (!co_await paste() || stopped_) {
        co_return;
      }
      drain();
      (void)co_await present(terminal_.takeReading());
    } else {
      (void)co_await copy();
    }
  }

  // Moves the view as the last key or paste asked.
  void moveView() {
    using ViewCommand = desktop::terminal::Keys::ViewCommand;
    auto page = static_cast<int64_t>(screen_.rows() > 1 ? screen_.rows() - 1 : 1);
    switch (keys_.viewCommand()) {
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
      screen_.clearJump();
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
        queuePresent();
      }
      repeatTimer_.setAfter(std::chrono::microseconds(desktop::ui::ScrollBar::kRepeatInterval));
    }
    co_return true;
  }

  // Queues one presentation of changes the terminal made itself, such as the scrollbar's. Output is
  // presented by pace() instead.
  void queuePresent() {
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
  // complete. An editor may clear the screen in a write of its own before redrawing it, and top
  // prints a line per write; presenting each write would show a blank or half-drawn screen with the
  // cursor wherever that write ended. Output that keeps arriving is presented every kOutputHeld
  // without the cursor.
  //
  // Reading output only notes the time. The pacer compares against it when its deadline passes, so
  // a burst costs one timer setting rather than one each.
  void pace() {
    lastOutput_ = monotonicMicroseconds();
    // Waiting for a program to say what it writes is whole, which it may just have.
    auto held = std::exchange(held_, false);
    if (pacing_ && !held) {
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
      // A program that has it held is waited for, up to a point. See services/terminal.md#modes.
      if (auto until = screen_.heldUntil(); until && now >= until) {
        screen_.setMode(Mode::kSynchronized, false);
      } else if (until && now >= quiet) {
        held_ = true;
        paceTimer_.set(desktop::base::Deadline(std::chrono::microseconds(until)),
                       std::chrono::microseconds(kPaceSlack));
        continue;
      }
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

  // Types the command a window this one comes back to was running, once the shell waits at a
  // prompt. It is one line, so nothing runs until a person presses Enter.
  void offer() {
    if (!offered_.empty() && !ended_ && screen_.prompted()) {
      auto command = std::exchange(offered_, {});
      (void)terminal_.type(command.data(), command.size());
    }
  }

  // Presents at once with the cursor shown, ending any held output.
  desktop::base::Async<bool> settle() {
    offer();
    if (screen_.heldUntil()) {
      pace();
      co_return true;
    }
    if (pacing_) {
      pacing_ = false;
      (void)paceTimer_.cancel();
    }
    co_return co_await screen_.show(true);
  }

  desktop::base::Executor &executor_;
  desktop::window::Window &window_;
  Screen &screen_;
  desktop::terminal::Escape escape_;
  desktop::terminal::Keys keys_;
  desktop::base::Pseudoterminal &terminal_;
  bool ended_ = false;
  std::string offered_;
  std::string chosen_;
  std::function<void()> heard_;
  bool presentQueued_ = false;
  char buffer_[16 * 1024];
  std::unique_ptr<desktop::base::Async<bool>> output_;

  // Output pacing; see pace(). Times are monotonic microseconds.
  static constexpr uint64_t kPaceSlack = 1000;
  bool pacing_ = false;
  bool held_ = false; // Whether paceTimer_ waits for heldUntil().
  uint64_t firstOutput_ = 0;
  uint64_t lastOutput_ = 0;
  desktop::base::Timer paceTimer_ = desktop::base::Timer::create();
  std::unique_ptr<desktop::base::Async<bool>> pacer_;
  uint64_t repeatGeneration_ = 0;
  bool stopped_ = false;

  // Whether the window has the keyboard, the status the compositor was last told, and whether it is
  // being told one.
  bool focused_ = false;
  desktop::window::Status told_;
  bool telling_ = false;

  // What a program wrote for the clipboard and is still to be put there, and whether some is being.
  std::optional<std::string> copied_;
  bool copying_ = false;

  desktop::base::Timer repeatTimer_ = desktop::base::Timer::create();
  std::unique_ptr<desktop::base::Async<bool>> repeat_;
  std::unique_ptr<desktop::base::Async<bool>> plumbing_;
  uint64_t program_ = 0;
  // The formats of the drag over the window, as it came.
  std::vector<std::string> dragFormats_;
  desktop::ui::ChordReader chords_;
  desktop::ui::Commands *commands_ = nullptr;
  // Whether input is being read, and a copy (false) or paste (true) a command asked for meanwhile.
  bool reading_ = false;
  std::optional<bool> clipboardAsked_;
  const desktop::ui::Appearance &appearance_;
  desktop::terminal::FindBar findBar_;
  bool findBarPressed_ = false;
  bool findBarHover_ = false;
  // Whether Shift has been pressed since labels were shown.
  bool pickShift_ = false;
  // The menu of a finished command, and what writes its output to a file.
  desktop::terminal::PopupMenu menu_;
  desktop::base::Worker files_;
};

// Follows the window's configuration while the terminal runs.
//
// A long-pending call rather than a poll: the request carries the generation the terminal is laid
// out for, and the reply arrives when the compositor moves the window to another, so changes made
// while the terminal was repainting are still seen. A screen resize and a layout change arrive as
// the same event.
desktop::base::Task watchWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                                Screen &screen, Session &session, const bool &stopping) {
  for (;;) {
    if (!co_await window.reconfigured()) {
      if (!stopping) {
        desktop::base::logError("Watching the window configuration failed.");
      }
      executor.stop();
      co_return;
    }

    session.catchUp();
    if (!screen.resize()) {
      desktop::base::logDebug("Could not lay out the terminal in a %ux%u window.",
                              window.configuration().width, window.configuration().height);
      executor.stop();
      co_return;
    }

    desktop::base::logDebug("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                            screen.columns(), screen.rows(), screen.width(), screen.height(),
                            window.configuration().scale);
    (void)co_await session.resized();
  }
}

// Redraws the screen in a changed terminal font. The cell size changes with it, so readers hear
// about it as they would a window resize.
desktop::base::Task restyle(desktop::base::Executor &executor, Screen &screen, Session &session,
                            desktop::ui::Font font) {
  session.catchUp();
  if (!screen.restyle(font)) {
    desktop::base::logError("Could not lay out the terminal in %s at %u units.",
                            font.family.c_str(), font.size);
    executor.stop();
    co_return;
  }

  (void)co_await session.resized();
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
  if (const auto *drawn = settings.get("tables"); drawn && drawn->isBoolean()) {
    screen.setTables(drawn->asBoolean());
  }
}

// Asks the compositor for a window that comes back as `restore` says, then stops the executor so
// main can continue. `kept` is whether it does come back, which one a program started does not.
desktop::base::Task openWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                               desktop::window::Restore restore, bool &opened, bool &kept) {
  opened = co_await window.open("Terminal");
  if (opened) {
    (void)co_await window.setRestore(std::move(restore), &kept);
  }
  executor.stop();
}

// Removes what was kept for Terminals that are no more: those neither open, which hold theirs, nor
// asleep.
desktop::base::Task forgetClosed(desktop::window::Window &window) {
  using namespace desktop::settings;
  auto asleep = co_await window.asleep();
  if (!asleep) {
    co_return;
  }
  auto directory = drafts::directory("Terminal");
  for (const auto &left : drafts::list(directory)) {
    if (!left.held && !std::ranges::contains(*asleep, left.id)) {
      drafts::Hold::take(directory, left.id).remove();
    }
  }
}

// Writes what the window comes back with, then stops the executor so main can continue.
desktop::base::Task keepDraft(desktop::base::Executor &executor, desktop::ui::Draft &draft,
                              bool &written) {
  (void)co_await draft.keep();
  written = true;
  executor.stop();
}

// What the window comes back with: where the shell was, the command that was running, and the text
// if it is to be kept.
desktop::settings::drafts::Draft keptOf(std::string directory, std::string command,
                                        std::string transcript) {
  desktop::settings::Value about(desktop::settings::Value::Object{});
  about.set("directory", desktop::settings::Value(std::move(directory)));
  about.set("command", desktop::settings::Value(std::move(command)));
  return {std::move(about), std::move(transcript)};
}

std::string textIn(const desktop::settings::Value &about, std::string_view key) {
  const auto *value = about.find(key);
  return value && value->isString() ? value->asString() : std::string();
}

// Reads this window's events while the terminal runs.
//
// Keys come from the compositor rather than the keyboard device, since the compositor decides which
// window has focus; reading the device directly would keep receiving keys after another window took
// focus.
//
// `stopping` is set where the window closes because the computer is stopping.
desktop::base::Task readInput(desktop::base::Executor &executor, desktop::window::Window &window,
                              Session &session, desktop::ui::launcher::ApplicationMenu &menu,
                              desktop::ui::CommandExport &exported, bool &stopping) {
  std::vector<desktop::window::Event> events;

  for (;;) {
    if (!co_await window.input(events)) {
      executor.stop();
      co_return;
    }

    // Closing this window ends this Terminal instance, and with it the master end: a hangup for
    // everything still holding the slave end.
    for (const auto &event : events) {
      if (event.kind == desktop::window::Input::kClose) {
        desktop::base::logInfo("The window was closed; exiting.");
        stopping = event.stopping;
        executor.stop();
        co_return;
      }
    }

    // The menu's requests, and the commands the launcher chose, are the window's, not the
    // program's.
    std::erase_if(events, [&](const desktop::window::Event &event) {
      return menu.accept(event) || exported.accept(event);
    });

    (void)co_await session.inputEvents(events);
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
// ends with it. `keepsOpen` is asked, once it has succeeded, whether `hold` keeps the window open.
//
// A profile launch: the program has what the profile gives within what this Terminal was started
// with, not within the little the Terminal uses itself. See library/loader.md#profile-launches.
desktop::base::Task runChild(desktop::base::Executor &executor,
                             desktop::base::Pseudoterminal &terminal, Session &session,
                             const char *program, std::vector<const char *> arguments, char **envp,
                             const desktop::settings::sandbox::Profile &profile, bool hold,
                             std::function<bool()> keepsOpen, desktop::base::Process &child,
                             int &result, const bool &stopping) {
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
  // The slave end as all three, each its own handles to it.
  auto slave = [&terminal](auto &pages, auto &event) {
    PagesetHandle pagesHandle;
    EventHandle eventHandle;
    if (!terminal.slave(&pagesHandle, &eventHandle)) {
      pages = base::Pageset(pagesHandle);
      event = base::Event(eventHandle);
    }
  };
  slave(request.handles.standardInRing, request.handles.standardInRingEvent);
  slave(request.handles.standardOutRing, request.handles.standardOutRingEvent);
  slave(request.handles.standardErrorRing, request.handles.standardErrorRingEvent);
  auto launched = co_await request.send();
  transport.stop();

  // The child holds the slave end now, and the master can only see it go once this process does
  // not hold it too.
  terminal.releaseSlave();
  if (!launched.ok()) {
    result = 1;
    base::logError("Terminal could not launch its child (%ld).",
                   static_cast<long>(launched.status()));
    executor.stop();
    co_return;
  }
  child = launched.handles.process.take();
  session.setProgram(launched.results().getSession());
  std::string name = arguments.front();
  name.erase(0, name.rfind('/') + 1);
  session.began(name);
  if (stopping) {
    (void)base::processTerminate(child.handle(), 0);
    co_return;
  }

  // The program hears of the interrupt character, window changes and the window closing as
  // attention events, as a session hears of its terminal's signals.
  (void)terminal.setSession(child.handle());
  co_await base::Awaitable(executor, child.handle());
  long code = 1;
  child.tryExitCode(&code);
  result = static_cast<int>(code);
  if (hold && !stopping && (code != 0 || (keepsOpen() && !session.leftNothing()))) {
    auto signal = desktop::exitSignal(code);
    session.ended(name, signal ? 128 + signal : static_cast<int>(code));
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

// Starts another Terminal in a directory, as New Terminal Here does: with a profile launch, so that
// its shell has what this one's would, under the same `--profile` if this one was given one. See
// services/terminal.md#shell-integration.
class TerminalLauncher {
public:
  TerminalLauncher(desktop::base::Executor &executor, char **envp, const char *profile)
      : executor_(executor), envp_(envp), profile_(profile) {}

  void open(const std::string &directory) {
    if (!stopped_) {
      executor_.spawn(launch(directory));
    }
  }

  void stop() { stopped_ = true; }

private:
  desktop::base::Task launch(std::string directory) {
    using namespace desktop;
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok() || stopped_) {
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

    // The working directory is the environment's PWD, which what it starts inherits.
    std::vector<std::string> environment;
    for (char **entry = envp_; entry && *entry; ++entry) {
      if (directory.empty() || std::strncmp(*entry, "PWD=", 4) != 0) {
        environment.emplace_back(*entry);
      }
    }
    if (!directory.empty()) {
      environment.push_back("PWD=" + directory);
    }
    std::vector<char *> pointers;
    for (auto &entry : environment) {
      pointers.push_back(entry.data());
    }
    pointers.push_back(nullptr);

    const char *self = *base::programPath() ? base::programPath() : "Terminal";
    std::vector<const char *> arguments = {"Terminal"};
    if (profile_) {
      arguments.push_back("--profile");
      arguments.push_back(profile_);
    }
    describeLaunch(request, self, arguments, pointers.data());
    request.setProfile(true);
    auto launched = co_await request.send();
    transport.stop();
    if (!launched.ok()) {
      base::logError("A new Terminal could not be opened (%ld).",
                     static_cast<long>(launched.status()));
    }
  }

  desktop::base::Executor &executor_;
  char **envp_;
  const char *profile_;
  bool stopped_ = false;
};

// The Terminal's commands, which its menu holds and its keys run. See services/terminal.md#menu.
std::vector<desktop::ui::Command> commandsOf(SettingsLauncher &settings,
                                             TerminalLauncher &terminals, Session &session,
                                             std::function<void()> close) {
  using desktop::ui::Chord;
  auto chord = [](std::string_view text) { return Chord::parse(text).value_or(Chord()); };
  std::vector<desktop::ui::Command> commands;
  commands.push_back({.id = "copy",
                      .title = "Copy",
                      .keywords = {"clipboard", "selection"},
                      .chord = Chord::request('c'),
                      .run = [&session] { session.copyFromMenu(); }});
  commands.push_back({.id = "paste",
                      .title = "Paste",
                      .keywords = {"clipboard"},
                      .chord = Chord::request('v'),
                      .run = [&session] { session.pasteFromMenu(); }});
  commands.push_back({.id = "find",
                      .title = "Find",
                      .separated = true,
                      .keywords = {"search", "scrollback"},
                      .chord = chord("Super+F"),
                      .run = [&session] { session.findFromMenu(); }});
  commands.push_back({.id = "find-older",
                      .title = "Find Older",
                      .keywords = {"search", "next", "again"},
                      .chord = chord("Super+G"),
                      .repeats = true,
                      .run = [&session] { session.findAgainFromMenu(true); }});
  commands.push_back({.id = "find-newer",
                      .title = "Find Newer",
                      .keywords = {"search", "previous", "again"},
                      .chord = chord("Super+Shift+G"),
                      .repeats = true,
                      .run = [&session] { session.findAgainFromMenu(false); }});
  commands.push_back({.id = "previous-prompt",
                      .title = "Previous Prompt",
                      .keywords = {"command", "history", "jump"},
                      .chord = chord("Ctrl+Shift+Up"),
                      .repeats = true,
                      .run = [&session] { session.jumpFromMenu(true); }});
  commands.push_back({.id = "next-prompt",
                      .title = "Next Prompt",
                      .keywords = {"command", "history", "jump"},
                      .chord = chord("Ctrl+Shift+Down"),
                      .repeats = true,
                      .run = [&session] { session.jumpFromMenu(false); }});
  commands.push_back({.id = "select-output",
                      .title = "Select Output",
                      .keywords = {"command", "copy"},
                      .chord = chord("Ctrl+Shift+O"),
                      .run = [&session] { session.selectOutputFromMenu(); }});
  commands.push_back({.id = "pick",
                      .title = "Pick from Screen",
                      .keywords = {"labels", "hints", "open", "copy", "path", "link"},
                      .chord = chord("Ctrl+Shift+Space"),
                      .run = [&session] { session.pickFromMenu(); }});
  commands.push_back({.id = "next-error",
                      .title = "Next Error",
                      .keywords = {"reference", "line", "compiler", "build"},
                      .chord = chord("Ctrl+Shift+E"),
                      .run = [&session] { session.nextErrorFromMenu(); }});
  commands.push_back({.id = "new-terminal",
                      .title = "New Terminal Here",
                      .separated = true,
                      .keywords = {"shell", "window", "directory"},
                      .chord = chord("Ctrl+Shift+N"),
                      .run = [&terminals, &session] { terminals.open(session.directory()); }});
  commands.push_back({.id = "settings",
                      .title = "Settings",
                      .keywords = {"preferences", "colors", "scheme", "scrollback"},
                      .chord = Chord::request(','),
                      .run = [&settings] { settings.show(); }});
  commands.push_back(
      {.id = "close", .title = "Close", .chord = chord("Super+W"), .run = std::move(close)});
  return commands;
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
// the sandbox profile named or the one its settings name (full access unless changed). Opened with
// a file and no program, it runs the editor its settings name (Vim unless changed) on the file, and
// opened with a folder, the shell in it. The
// terminal ends when the program does, unless --hold keeps the window open until it is closed, so a
// program's last output can still be read. One that succeeded closes it all the same if it drew on
// a screen of its own and left nothing to read, or if the `keepOpen` setting is off.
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
  // A file the Terminal was opened with, which the Open service chose it for as text, is edited,
  // and a folder is where the shell starts. See services/terminal.md#opening-files.
  std::string editing, starting;
  uint32_t line = 0, column = 0;
  // One that comes back to a window runs a shell, whatever the window ran, and has the file again.
  // See services/terminal.md#after-a-restart.
  auto left = desktop::open::restoring();
  std::vector<desktop::window::RestoreFile> given;
  if (!left.empty()) {
    arguments.clear();
  }
  if (arguments.empty()) {
    if (auto intent = desktop::open::takeIntent(); intent && !intent->files.empty()) {
      const auto &file = intent->files.front();
      given.push_back({file.path, file.line, file.column});
      if (struct stat about{}; ::stat(file.path.c_str(), &about) == 0 && S_ISDIR(about.st_mode)) {
        starting = file.path;
      } else if (left.empty()) {
        editing = file.path;
        line = file.line;
        column = file.column;
      }
    }
  }
  // Where the file is to be edited from, for an editor that can be told: `lineArgument` with
  // {line} and {column} filled in, before the file.
  std::string startAt;
  if (const auto *written = (settings && line) ? settings->get("lineArgument") : nullptr;
      written && written->isString()) {
    for (std::string_view rest = written->asString(); !rest.empty();) {
      if (rest.starts_with("{line}")) {
        startAt += std::to_string(line);
        rest.remove_prefix(6);
      } else if (rest.starts_with("{column}")) {
        startAt += std::to_string(column ? column : 1);
        rest.remove_prefix(8);
      } else {
        startAt.push_back(rest.front());
        rest.remove_prefix(1);
      }
    }
  }
  std::string configured = editing.empty() ? "/Desktop/Tools/zsh" : "/Desktop/Tools/vim";
  if (const auto *named =
          settings ? settings->get(editing.empty() ? "program" : "editor") : nullptr;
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
    if (left.empty()) {
      return 1;
    }
  }
  // Whether it runs something other than a shell of its own.
  auto asked = !arguments.empty() || !editing.empty();
  // The name the program is told it was started by: the last part of its path.
  const auto told = configured.substr(configured.rfind('/') + 1);
  if (arguments.empty()) {
    arguments = {told.c_str()};
    if (!editing.empty()) {
      if (!startAt.empty()) {
        arguments.push_back(startAt.c_str());
      }
      arguments.push_back(editing.c_str());
    }
  }
  std::string ran;
  for (const auto *argument : arguments) {
    ran += (ran.empty() ? "" : " ") + desktop::terminal::shellQuoted(argument);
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
  auto opened = false, kept = false;

  // What the window comes back with, kept under the window's restore id, and held before the window
  // opens, so that no other Terminal takes it for one of a window that is no more. See
  // services/terminal.md#after-a-restart.
  desktop::ui::Draft::Make make;
  desktop::ui::Draft draft(
      executor, desktop::settings::drafts::directory("Terminal"),
      [&make] { return make ? make() : std::nullopt; }, kSavedAfter);
  std::optional<desktop::settings::drafts::Draft> found;
  if (!left.empty()) {
    (void)draft.take(left, found);
  }
  executor.spawn(openWindow(
      executor, window,
      {.id = draft.id(), .arguments = {"--profile", profileWanted}, .files = std::move(given)},
      opened, kept));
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
  screen.setInterface(appearance.current().ui);
  if (settings) {
    applySettings(*settings, screen);
  }

  desktop::base::logInfo("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                         screen.columns(), screen.rows(), screen.width(), screen.height(),
                         window.configuration().scale);

  // The program's terminal. See services/terminal.md#pseudoterminals.
  auto terminal = desktop::base::Pseudoterminal::create();
  if (!terminal) {
    desktop::base::logError("Could not create a pseudoterminal.");
    return 1;
  }
  terminal->setDescribes(screen.tables());
  Session session(executor, window, screen, *terminal, appearance.current());
  auto directory = starting;
  if (found) {
    session.restore(found->text, textIn(found->about, "command"));
    directory = textIn(found->about, "directory");
    found.reset();
  }
  session.start();
  desktop::base::Process child;
  int result = 0;
  bool stopping = false;
  // Whether the background is light or dark, which programs such as Vim choose their colors by. It
  // is said as rxvt does, with the text and then the background as palette entries, here white on
  // black or black on white.
  std::string colors = screen.scheme().isDark() ? "COLORFGBG=15;0" : "COLORFGBG=0;15";
  std::vector<char *> environment;
  for (auto entry = envp; entry && *entry; ++entry) {
    if (!std::string_view(*entry).starts_with("COLORFGBG=")) {
      environment.push_back(*entry);
    }
  }
  environment.push_back(colors.data());
  // Which Terminal this is, the same one when it comes back, for `linux` to go on in.
  auto identity = "TERM_SESSION_ID=" + draft.id();
  std::erase_if(environment, [](const char *entry) {
    return std::string_view(entry).starts_with("TERM_SESSION_ID=");
  });
  environment.push_back(identity.data());
  // Where the shell was, or is to start, if that is still there. The working directory is the
  // environment's PWD.
  std::string workingDirectory;
  if (struct stat about{};
      !directory.empty() && ::stat(directory.c_str(), &about) == 0 && S_ISDIR(about.st_mode)) {
    workingDirectory = "PWD=" + directory;
    std::erase_if(environment,
                  [](const char *entry) { return std::string_view(entry).starts_with("PWD="); });
    environment.push_back(workingDirectory.data());
  }
  environment.push_back(nullptr);
  auto keepsOpen = [&settings] {
    const auto *wanted = settings ? settings->get("keepOpen") : nullptr;
    return !wanted || !wanted->isBoolean() || wanted->asBoolean();
  };
  if (profileError.empty()) {
    executor.spawn(runChild(executor, *terminal, session, program, std::move(arguments),
                            environment.data(), profile, hold, keepsOpen, child, result, stopping));
  } else {
    session.refuse("The sandbox profile cannot be used: " + profileError + ".\r\n");
  }

  if (kept) {
    make = [&]() -> std::optional<desktop::settings::drafts::Draft> {
      const auto *wanted = settings ? settings->get("keepScrollback") : nullptr;
      auto text = !wanted || !wanted->isBoolean() || wanted->asBoolean();
      auto command = screen.running();
      if (command.empty() && asked && !session.over()) {
        command = ran;
      }
      const char *started = std::getenv("PWD");
      auto where = !screen.directory().empty() ? screen.directory()
                   : !directory.empty()        ? directory
                                               : std::string(started ? started : "");
      return keptOf(std::move(where), offerable(command) ? command : std::string(),
                    text ? screen.transcript() : std::string());
    };
    session.whenOutput([&draft] { draft.changed(); });
    executor.spawn(forgetClosed(window));
  }

  executor.spawn(watchWindow(executor, window, screen, session, stopping));

  // The window's commands, which its keys run and its menu holds, which its caption icon and
  // Super+M open; Settings is one, which Super+, runs too.
  SettingsLauncher settingsLauncher(executor, envp);
  TerminalLauncher terminalLauncher(executor, envp, profileName);
  desktop::ui::Commands commands([&] {
    return commandsOf(settingsLauncher, terminalLauncher, session, [&] { executor.stop(); });
  });
  desktop::ui::rebind(commands, settings.get(), "Terminal");
  session.setCommands(commands);
  desktop::ui::launcher::ApplicationMenu menu(executor, window, commands, appearance.current(),
                                              {.program = "Terminal"});

  auto font = appearance.current().monospace;
  appearance.follow(executor, [&] {
    if (stopping) {
      return;
    }
    menu.restyle();
    screen.setColors(appearance.current().colors);
    screen.setInterface(appearance.current().ui);
    if (appearance.current().monospace != font) {
      font = appearance.current().monospace;
      executor.spawn(restyle(executor, screen, session, font));
    } else {
      session.appearanceChanged();
    }
    session.restyleControls();
  });
  // Followed while the terminal runs, so a scheme chosen in the settings window recolors it.
  std::unique_ptr<desktop::settings::Watcher> watcher;
  if (settings) {
    settings->subscribe("", [&](std::string_view, const desktop::settings::Value *,
                                const desktop::settings::Value *) {
      if (!stopping) {
        applySettings(*settings, screen);
        terminal->setDescribes(screen.tables());
        desktop::ui::rebind(commands, settings.get(), "Terminal");
        session.appearanceChanged();
        // Whether the text is kept may have changed.
        if (make) {
          draft.changed();
        }
      }
    });
    watcher = std::make_unique<desktop::settings::Watcher>(
        executor, *settings, desktop::settings::Roots{}, "apps.terminal",
        [](const desktop::settings::Diagnostic &failure) {
          desktop::base::logWarning("The Terminal's settings were not reloaded: %s.",
                                    failure.format().c_str());
        });
  }
  // The compositor is told the commands, for the launcher and the guide to the keys, and again
  // whenever the settings rebind them.
  desktop::ui::CommandExport exported(commands);
  bool exporting = false;
  auto exportCommands = [&] {
    if (exporting || stopping || !exported.pending()) {
      return;
    }
    exporting = true;
    executor.spawn([](desktop::window::Window &window, desktop::ui::CommandExport &exported,
                      bool &exporting) -> desktop::base::Task {
      while (exported.pending()) {
        (void)co_await exported.send(window);
      }
      exporting = false;
    }(window, exported, exporting));
  };
  desktop::ui::Lifetime watching;
  commands.watch(watching.token(), [&](desktop::ui::Commands::Heard heard) {
    if (heard == desktop::ui::Commands::Heard::kChanged) {
      exportCommands();
    }
  });
  exportCommands();
  auto computerStops = false;
  executor.spawn(readInput(executor, window, session, menu, exported, computerStops));
  executor.run();

  // Before the program hears that its terminal has gone, what is there is kept for when the
  // computer starts again, or let go as the window closes for good.
  session.whenOutput({});
  if (kept && computerStops) {
    auto written = false;
    executor.spawn(keepDraft(executor, draft, written));
    while (!written) {
      executor.run();
    }
  } else {
    draft.discard();
  }
  draft.whenIdle([&executor] { executor.stop(); });
  draft.stop();
  while (!draft.idle()) {
    executor.run();
  }

  // The loop ends when the window does, because it was closed or the compositor went away. Either
  // way there is nowhere to draw, so the terminal exits.
  //
  // Release the compositor before destroying anything. The run below resumes whichever of the two
  // loops above is suspended in a call, with everything it references still alive; destroying the
  // window first would resume them into freed memory.
  stopping = true;
  watching.cancel();
  watcher.reset();
  menu.stop();
  settingsLauncher.stop();
  terminalLauncher.stop();
  session.stop();
  // A closed window is a hang-up, which the program is given a moment to act on (a shell passes it
  // to the command it runs) before it is ended.
  if (child.valid()) {
    terminal->hangUp();
    long code = 0;
    if (!child.tryExitCode(&code) &&
        desktop::base::awaitSignals(
            child.handle(), desktop::kSignalReady,
            desktop::base::systemDeadline(desktop::base::deadlineAfter(std::chrono::seconds(2))))) {
      (void)desktop::base::processTerminate(child.handle(), 0);
    }
  }
  window.stop();
  executor.drain();
  window.close();

  return result;
}
