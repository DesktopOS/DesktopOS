/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui
 *   Desktop Automation Utility
 **********************************************************/
#include "layout.h"
#include "view.h"

#include <algorithm>
#include <applications/catalog.h>
#include <atomic>
#include <automation/automation.h>
#include <base/async.h>
#include <base/executor.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <description/description.h>
#include <memory>
#include <open.rpc.h>
#include <optional>
#include <poll.h>
#include <settings/launching.h>
#include <settings/registry.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

// Shows a window's controls as text, and takes keys for them. See apps/tui/README.md.
namespace {

using namespace desktop;
using description::Action;
using description::Node;

// The least time between two reads of a window that keeps changing, so one that follows the pointer
// or draws a graph is not read for every change.
constexpr std::chrono::milliseconds kRereadAfter{50};

// How long an Escape waits for the rest of a longer sequence before it is the key.
constexpr std::chrono::milliseconds kEscapeAfter{50};

// The columns a window is given where it is not shown on a terminal.
constexpr int kPrintedColumns = 100;

// The paths of the list of windows and the list of applications, which this program shows as tables
// of its own.
constexpr const char *kWindows = "windows";
constexpr const char *kApplications = "applications";

// This program's name, which its list of applications leaves out, and what it is called: the title
// of its lists, and the name of the workspace it keeps windows in.
constexpr const char *kProgram = "tui";
constexpr const char *kName = "Text UI";

// How often the windows are looked through for one an application opens; for how long; how long one
// has to offer its controls; and how long an application already running has to open another before
// one it has is shown.
constexpr std::chrono::milliseconds kLookAgain{100};
constexpr int kOpeningLooks = 100, kOfferingLooks = 30, kRunningLooks = 5;

// A move of more rows than this chooses the row at its end by name.
constexpr int kFarther = 64;

int usage(int status) {
  fprintf(status ? stderr : stdout,
          "usage: tui [--here] [<window>]\n"
          "  show a window as text, or list the windows and applications to choose from\n"
          "  <window>  its number, application or title\n"
          "  --here    fail where the windows are out of reach, instead of opening Text UI\n"
          "\n"
          "keys:\n"
          "  Tab, arrows  move between controls\n"
          "  Enter        use a control\n"
          "  h, v, x      hide, view or close the window\n"
          "  q            go back, or quit\n"
          "  Ctrl+C       quit\n"
          "\n"
          "Prints the window once when input or output is not a terminal.\n");
  return status;
}

std::string why(SystemCallError status) {
  switch (status) {
  case SystemCallError::kAccessDenied:
    return "permission denied; open it from the launcher";
  case SystemCallError::kNotFound:
    return "it is no longer there";
  case SystemCallError::kNoCall:
    return "it does not do that";
  case SystemCallError::kNotReady:
    return "it is disabled";
  case SystemCallError::kBusy:
    return "another program has the terminal";
  case SystemCallError::kInvalid:
    return "it does not take that value";
  case SystemCallError::kNoMemory:
    return "there is no room for it";
  case SystemCallError::kPeerClosed:
  case SystemCallError::kCanceled:
    return "the window has closed";
  default:
    return "error " + std::to_string(static_cast<long>(status));
  }
}

std::string sentence(std::string text) {
  if (!text.empty() && text.front() >= 'a' && text.front() <= 'z') {
    text.front() = static_cast<char>(text.front() - 'a' + 'A');
  }
  return text + ".";
}

// The last part of an application's name, which is a path for one installed elsewhere.
std::string programOf(const automation::Window &window) {
  return window.application.substr(window.application.rfind('/') + 1);
}
std::string titleOf(const automation::Window &window) {
  return window.title.empty() ? programOf(window) : window.title;
}

// The terminal as a full-screen program has it: keys as they are typed, unechoed, and a screen of
// its own, which is given back when this goes.
class Terminal {
public:
  bool open() {
    if (tcgetattr(STDIN_FILENO, &original_)) {
      return false;
    }
    auto raw = original_;
    cfmakeraw(&raw);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw)) {
      return false;
    }
    opened_ = true;
    write("\033[?1049h\033[?2004h\033[?25l\033[2J");
    return true;
  }
  ~Terminal() { close(); }
  void close() {
    if (opened_) {
      write("\033[0m\033[?25h\033[?2004l\033[?1049l");
      tcsetattr(STDIN_FILENO, TCSANOW, &original_);
      opened_ = false;
    }
  }

  // Draws the rows that differ from those last drawn, in one write.
  void draw(const tui::View::Screen &screen) {
    const auto &canvas = screen.canvas;
    std::string output = "\033[?25l";
    if (canvas.width() != width_ || static_cast<size_t>(canvas.height()) != rows_.size()) {
      width_ = canvas.width();
      rows_.assign(static_cast<size_t>(canvas.height()), {});
      output += "\033[0m\033[2J";
    }
    for (int row = 0; row < canvas.height(); ++row) {
      auto line = canvas.drawn(row);
      auto &before = rows_[static_cast<size_t>(row)];
      if (line != before) {
        output += "\033[" + std::to_string(row + 1) + ";1H" + line;
        before = std::move(line);
      }
    }
    if (screen.caret) {
      output += "\033[" + std::to_string(screen.caret->first + 1) + ";" +
                std::to_string(screen.caret->second + 1) + "H\033[?25h";
    }
    write(output);
  }

  // Forgets what is on the screen, so the next drawing is of all of it.
  void forget() { rows_.clear(); }

private:
  static void write(std::string_view text) {
    while (!text.empty()) {
      auto count = ::write(STDOUT_FILENO, text.data(), text.size());
      if (count < 0 && errno == EINTR) {
        continue;
      }
      if (count <= 0) {
        return;
      }
      text.remove_prefix(static_cast<size_t>(count));
    }
  }

  termios original_ = {};
  bool opened_ = false;
  int width_ = 0;
  std::vector<std::string> rows_;
};

std::atomic<bool> resized = false;
std::atomic<bool> ended = false;
void signaled(int signal) { (signal == SIGWINCH ? resized : ended) = true; }

class Program {
public:
  Program(std::string name, bool here) : name_(std::move(name)), here_(here), desktop_(executor_) {}

  int run(bool interactive) {
    if (!executor_.valid()) {
      fprintf(stderr, "tui: could not start\n");
      return 1;
    }
    interactive_ = interactive;
    executor_.spawn(start());
    executor_.run();

    running_ = false;
    if (broker_) {
      broker_->stop();
    }
    if (keyboard_.joinable()) {
      (void)::write(stop_[1], "", 1);
      keyboard_.join();
      ::close(stop_[0]);
      ::close(stop_[1]);
    }
    desktop_.stop();
    forget();
    executor_.drain();
    terminal_.close();
    if (!said_.empty()) {
      fprintf(stderr, "tui: %s\n", said_.c_str());
    }
    return result_;
  }

private:
  base::Task start() {
    auto status = co_await desktop_.open();
    if (status == SystemCallError::kSuccess) {
      status = co_await desktop_.windows(windows_, 0, &listed_);
    }
    if (status == SystemCallError::kSuccess) {
      status = co_await desktop_.workspaces(workspaces_, 0, &arranged_);
    }
    if (status == SystemCallError::kAccessDenied && interactive_ && !here_) {
      co_await openItself();
      co_return;
    }
    if (status != SystemCallError::kSuccess) {
      finish("the windows could not be listed: " + why(status));
      co_return;
    }
    if (!name_.empty()) {
      const auto *window = automation::findWindow(windows_, name_);
      if (!window || !window->automatable) {
        finish(window ? name_ + " does not offer its controls" : "no window is named " + name_);
        co_return;
      }
      chosen_ = window->identifier;
    }
    if (!interactive_) {
      executor_.spawn(print());
      co_return;
    }
    if (!terminal_.open() || ::pipe(stop_)) {
      finish("the terminal could not be used");
      co_return;
    }
    keyboard_ = std::thread([this] { readKeys(); });
    (void)co_await desktop_.lendWorkspace(kName);
    if (!running_) {
      co_return;
    }
    look();
    executor_.spawn(followWindows());
    executor_.spawn(followWorkspaces());
  }

  // Ends the program, saying why once the terminal is as it was.
  // Has the Open service open this as itself, with the windows whoever started it could not lend:
  // in a remote session on a second terminal there, whose end this waits for, and on the desktop in
  // a Terminal of its own. See services/ssh.md#a-second-terminal.
  base::Async<bool> openItself() {
    (void)catalog_.read();
    auto entries = catalog_.entries();
    auto entry = std::ranges::find_if(entries, [](const applications::Entry &each) {
      return each.bundle.empty() && each.kept.empty() && (each.program == "tui");
    });
    auto opened = co_await base::openService(executor_, "open");
    auto status = opened.status();
    if (opened.ok() && (entry != entries.end())) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Open::kInterfaceId);
      transport.start();
      auto request = rpc::Open::Client(transport).applicationRequest();
      request.setPath(entry->path.c_str());
      request.setEntry(entry->name.c_str());
      auto answer = co_await request.send();
      transport.stop();
      if (answer.ok()) {
        auto ended = 0l;
        if (answer.results().getAttached()) {
          auto process = answer.handles.process.take();
          (void)co_await base::Awaitable(executor_, process.handle());
          (void)process.tryExitCode(&ended);
        }
        finish();
        auto signal = exitSignal(ended);
        result_ = signal ? 128 + signal : static_cast<int>(ended & 0xff);
        co_return true;
      }
      status = answer.status();
    }
    finish(status == SystemCallError::kNotReady ? "this needs a terminal: ssh -t"
           : status == SystemCallError::kBusy   ? "another program has this terminal"
           : status == SystemCallError::kTimedOut
               ? "the terminal did not answer"
               : "the windows could not be listed: " + why(SystemCallError::kAccessDenied));
    co_return false;
  }

  void finish(std::string said = {}) {
    result_ = said.empty() ? 0 : 1;
    said_ = std::move(said);
    running_ = false;
    executor_.stop();
  }

  // Prints the window as it is, or the list of windows, once.
  base::Task print() {
    Node tree;
    if (!chosen_) {
      tree = listing();
    } else {
      base::Channel channel;
      auto status = co_await desktop_.automate(chosen_, channel);
      if (status == SystemCallError::kSuccess) {
        controls_ = std::make_shared<automation::Controls>(executor_, std::move(channel));
        auto controls = controls_;
        uint64_t generation = 0;
        status = co_await controls->get("", tree, automation::kEveryLevel, &generation);
        if (status == SystemCallError::kSuccess) {
          (void)co_await readRows(controls, tree, 0);
        }
      }
      if (status != SystemCallError::kSuccess) {
        finish(name_ + " could not be read: " + why(status));
        co_return;
      }
    }
    int width = kPrintedColumns;
    if (const auto *columns = getenv("COLUMNS"); columns && atoi(columns) > 0) {
      width = std::min(atoi(columns), 1000);
    }
    auto laid = tui::lay(tree, width, std::nullopt, {});
    for (int row = 0; row < laid.canvas.height(); ++row) {
      printf("%s\n", laid.canvas.text(row).c_str());
    }
    finish();
  }

  // Reads the rows each table is drawn with, and the lines each text is. `height` is the screen's,
  // or none to draw each as tall as it is in the window.
  base::Async<bool> readRows(std::shared_ptr<automation::Controls> controls, Node &node,
                             int height) {
    auto rows = view_.wanted(node, height ? height : static_cast<int>(node.bounds.height / 10) + 1);
    if (node.lines) {
      description::Lines lines;
      if (co_await controls->lines(node.path, lines, rows.first, rows.count) ==
          SystemCallError::kSuccess) {
        node.lines = std::move(lines);
      }
    }
    if (node.table) {
      description::Table table;
      if (co_await controls->rows(node.path, table, rows.first, rows.count) ==
          SystemCallError::kSuccess) {
        node.table = std::move(table);
      }
    }
    for (auto &child : node.children) {
      (void)co_await readRows(controls, child, height);
    }
    co_return true;
  }

  const automation::Window *windowOf(uint32_t identifier) const {
    auto found = std::ranges::find(windows_, identifier, &automation::Window::identifier);
    return found == windows_.end() ? nullptr : &*found;
  }

  // A list as a table, with a row for each thing and one of them chosen for the keyboard to start
  // from on a terminal.
  Node tableOf(const char *path, description::Table rows, size_t &row) const {
    Node table;
    table.path = path;
    table.role = description::Role::Table;
    table.enabled = table.focusable = true;
    table.actions = {Action::Activate, Action::Increment, Action::Decrement};
    rows.count = rows.rows.size();
    if (!rows.rows.empty()) {
      row = std::min(row, rows.rows.size() - 1);
      rows.rows[row].selected = interactive_;
      table.current = static_cast<float>(row);
      table.value = rows.rows[row].cells.front();
    }
    table.table = std::move(rows);
    return table;
  }

  // The windows that can be shown, under the name of the workspace each is in where any is in
  // another than a person is.
  description::Table windowRows() {
    description::Table rows;
    rows.columns = {{.key = "title", .title = "Window"},
                    {.key = "program", .title = "Program"},
                    {.key = "number", .title = "#", .alignEnd = true}};
    offered_.clear();
    std::vector<const automation::Window *> windows;
    for (const auto &window : windows_) {
      if (window.automatable &&
          (window.kind == automation::Kind::Window || window.kind == automation::Kind::Panel)) {
        windows.push_back(&window);
      }
    }
    auto add = [&](const automation::Window &window, unsigned depth) {
      offered_.push_back({window.workspace, window.identifier});
      rows.rows.push_back(
          {.cells = {titleOf(window), programOf(window), std::to_string(window.identifier)},
           .values = {},
           .identity = {},
           .depth = depth});
    };
    auto holds = [&](const automation::Workspace &workspace) {
      return std::ranges::contains(windows, workspace.identifier, &automation::Window::workspace);
    };
    grouped_ = std::ranges::any_of(workspaces_, [&](const automation::Workspace &workspace) {
      return !workspace.current && holds(workspace);
    });
    for (const auto &workspace : workspaces_) {
      if (!grouped_ || !holds(workspace)) {
        continue;
      }
      auto closed = std::ranges::contains(closed_, workspace.identifier);
      offered_.push_back({workspace.identifier, 0});
      rows.rows.push_back(
          {.cells = {workspace.name, "", ""},
           .values = {},
           .identity = {},
           .disclosure = closed ? description::Disclosure::Closed : description::Disclosure::Open});
      for (const auto *window : windows) {
        if (window->workspace == workspace.identifier && !closed) {
          add(*window, 1);
        }
      }
    }
    // Those in no workspace, as the panel is, after the rest.
    for (auto held : {true, false}) {
      for (const auto *window : windows) {
        auto known = std::ranges::contains(workspaces_, window->workspace,
                                           &automation::Workspace::identifier);
        if (known == held && !(known && grouped_)) {
          add(*window, 0);
        }
      }
    }
    choose();
    return rows;
  }

  // Keeps the row selected on the window or workspace it was on, wherever that went: at first a
  // window of the workspace a person is in.
  void choose() {
    auto row = std::ranges::find(offered_, picked_);
    if (row == offered_.end() && picked_.window) {
      row = std::ranges::find(offered_, picked_.window, &Row::window);
    }
    if (row == offered_.end() && !picked_.workspace && !picked_.window) {
      auto here = std::ranges::find(workspaces_, true, &automation::Workspace::current);
      row = std::ranges::find_if(offered_, [&](const Row &each) {
        return each.window && (here == workspaces_.end() || each.workspace == here->identifier);
      });
      if (row == offered_.end()) {
        row = std::ranges::find_if(offered_, [](const Row &each) { return each.window != 0; });
      }
    }
    if (row != offered_.end()) {
      row_ = static_cast<size_t>(row - offered_.begin());
    }
    row_ = std::min(row_, offered_.empty() ? 0 : offered_.size() - 1);
    // In place of a window that closed, a window rather than the name above it.
    if (row == offered_.end() && picked_.window && row_ + 1 < offered_.size() &&
        !offered_[row_].window && offered_[row_ + 1].window) {
      ++row_;
    }
    picked_ = offered_.empty() ? Row{} : offered_[row_];
  }

  // The windows, and beside them on a terminal the applications to open, as tables to choose from.
  Node listing() {
    Node root;
    root.role = description::Role::Column;
    root.bounds = {0, 0, 600, 400};
    root.children.push_back(tableOf(kWindows, windowRows(), row_));
    root.children[0].bounds = root.bounds;
    if (grouped_) {
      root.children[0].actions.insert(root.children[0].actions.end(),
                                      {Action::Expand, Action::Collapse});
    }
    if (interactive_) {
      description::Table names;
      names.columns = {{.key = "name", .title = "Application"}};
      for (const auto &entry : applications_) {
        names.rows.push_back({.cells = {entry.name}, .values = {}, .identity = {}});
      }
      root.children.push_back(tableOf(kApplications, std::move(names), application_));
      root.children[0].bounds.width = 360;
      root.children[1].bounds = {370, 0, 230, 400};
    }
    root.children[offered_.empty() && interactive_ ? 1 : 0].focused = true;
    return root;
  }

  // Reads the applications to open, those the launcher lists but for this program. An entry an
  // application keeps for itself, as for a web page, is left to the launcher.
  void readApplications() {
    (void)catalog_.read();
    applications_ = catalog_.entries();
    settings::Diagnostic error;
    auto store = settings::domain::open({}, settings::launching::kDomain, error);
    const auto hidden = settings::launching::hidden(store.get());
    std::erase_if(applications_, [&](const applications::Entry &entry) {
      return !entry.kept.empty() || (entry.bundle.empty() && entry.program == kProgram) ||
             std::ranges::contains(hidden, entry.identity());
    });
  }

  // Opens an application as the launcher does, as itself, but in this program's workspace, as the
  // Terminal's keys go on coming here, and shows the window it opens unless something else was
  // chosen since.
  base::Task open(applications::Entry entry) {
    auto opening = ++opening_;
    silent_ = 0;
    auto still = [&] { return running_ && listing_ && opening == opening_; };
    auto say = [&](std::string said) {
      view_.say(std::move(said));
      draw();
    };
    say("Opening " + entry.name + "...");
    auto before = windows_;
    auto status = SystemCallError::kSuccess;
    if (!broker_) {
      auto opened = co_await base::openService(executor_, "open");
      if (!running_) {
        co_return;
      }
      status = opened.status();
      if (opened.ok() && !broker_) {
        broker_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                      rpc::Open::kInterfaceId);
        broker_->start();
      }
    }
    auto delivered = false;
    if (status == SystemCallError::kSuccess) {
      auto request = rpc::Open::Client(*broker_).applicationRequest();
      request.setPath(entry.path.c_str());
      request.setEntry(entry.name.c_str());
      request.setBehind(true);
      auto answer = co_await request.send();
      status = answer.status();
      delivered = answer.ok() && answer.results().getDelivered();
    }
    if (!still()) {
      co_return;
    }
    if (status != SystemCallError::kSuccess) {
      say(status == SystemCallError::kCanceled
              ? entry.name + " was not opened."
              : entry.name + " could not be opened: " + why(status) + ".");
      co_return;
    }

    const auto &application = entry.bundle.empty() ? entry.program : entry.path;
    auto timer = base::Timer::create();
    int hidden = 0; // For how many looks it has had a window that does not offer its controls.
    for (int look = 0; look < kOpeningLooks && hidden < kOfferingLooks; ++look) {
      const automation::Window *found = nullptr;
      uint32_t there = 0;
      for (const auto &window : windows_) {
        if (window.application != application || window.owner) {
          continue;
        }
        auto had =
            std::ranges::contains(before, window.identifier, &automation::Window::identifier);
        if (had && !(delivered && look >= kRunningLooks)) {
          continue;
        }
        there = window.identifier;
        if (window.automatable && (!found || window.identifier > found->identifier)) {
          found = &window;
        }
      }
      if (found) {
        chosen_ = found->identifier;
        picked_ = {found->workspace, chosen_};
        view_.say({});
        this->look();
        co_return;
      }
      hidden += there ? 1 : 0;
      silent_ = there;
      timer.setAfter(kLookAgain);
      (void)co_await base::Awaitable(executor_, timer.handle());
      if (!still()) {
        co_return;
      }
    }
    say(hidden ? entry.name + " does not offer its controls. Press v to view it."
               : entry.name + " opened no window.");
    look();
  }

  // Shows a window that the one shown opened, or a program it had open something, as it would take
  // the focus on the screen, unless something is being typed here.
  void arrive() {
    const auto *window = windowOf(arrived_);
    if (!window || !chosen_) {
      arrived_ = 0;
      return;
    }
    if (window->automatable && !view_.busy()) {
      before_.push_back(chosen_);
      chosen_ = arrived_;
      picked_ = {window->workspace, chosen_};
      arrived_ = 0;
      view_.say({});
      return;
    }
    // It is not done opening, or stays as it is.
    view_.say(titleOf(*window) + " is open in the workspace " + kName + ".");
    if (view_.busy()) {
      arrived_ = 0;
    }
  }

  // Goes back to the window that opened the one shown, if it is still there; false where none is.
  bool back() {
    while (!before_.empty()) {
      auto window = before_.back();
      before_.pop_back();
      if (windowOf(window)) {
        chosen_ = window;
        return true;
      }
    }
    return false;
  }

  // Shows what there is to show now: the list of windows, or the window chosen or what it opened
  // over itself.
  void look() {
    if (chosen_ && !windowOf(chosen_)) {
      if (!back()) {
        if (!name_.empty()) {
          finish();
          return;
        }
        chosen_ = 0;
      }
      view_.say("The window has closed.");
    }
    auto wanted = chosen_ ? over(chosen_) : 0;
    if (wanted != shown_ || (!wanted && !listing_)) {
      if (!wanted) {
        readApplications();
      }
      forget();
      shown_ = wanted;
      listing_ = !wanted;
      const auto *window = windowOf(wanted);
      // `q` goes back to the window that opened this one, or to the list; or from that, or from a
      // window named on the command line, quits.
      view_.open(window ? titleOf(*window) : kName,
                 {.quits = !wanted || (!name_.empty() && before_.empty())});
      view_.closes(wanted != chosen_);
      if (wanted) {
        executor_.spawn(follow(wanted, ++inspection_));
      }
    }
    if (listing_) {
      view_.show(listing());
    } else if (const auto *window = windowOf(shown_)) {
      view_.rename(titleOf(*window));
    }
    // What is open over the window that is not shown here, such as a context menu, Escape can still
    // close.
    const auto *waiting = dialogOver(shown_);
    auto dialog = waiting && waiting->kind == automation::Kind::Dialog;
    view_.closes(shown_ != chosen_ || (waiting && !dialog));
    if (dialog) {
      view_.say("A dialog is waiting: " + titleOf(*waiting) + ". Press v to view it.");
    } else if (waiting) {
      view_.say("A menu is open in the window. Press Escape to close it.");
    }
    // The windows there are keys for: the one shown, or in the lists the row's, and beside the
    // applications the last opened that cannot be shown here.
    std::vector<tui::View::Real> real;
    auto has = [&](std::string on, uint32_t identifier) {
      if (const auto *window = windowOf(identifier); window && window->workspace) {
        real.push_back({std::move(on), window->aside});
      }
    };
    if (listing_) {
      has(kWindows, picked_.window);
      has(kApplications, silent_);
    } else {
      has({}, chosen_);
    }
    view_.has(std::move(real));
    if (chosen_ != using_) {
      using_ = chosen_;
      executor_.spawn(use(using_));
    }
    draw();
  }

  base::Task use(uint32_t window) { (void)co_await desktop_.use(window); }

  // Hides a window or brings it back, goes to it, or closes it.
  base::Task act(tui::Request::Kind kind, uint32_t identifier) {
    const auto *window = windowOf(identifier);
    if (!window) {
      co_return;
    }
    auto hidden = window->aside;
    auto status = SystemCallError::kSuccess;
    std::string said;
    switch (kind) {
    case tui::Request::Kind::Hide:
      status = co_await desktop_.setAside(identifier, !hidden);
      said = hidden ? "The window is back."
                    : "The window is in the workspace " + std::string(kName) + ".";
      break;
    case tui::Request::Kind::Visit:
      status = co_await desktop_.show(identifier);
      break;
    default:
      status = co_await desktop_.close(identifier);
      break;
    }
    if (running_) {
      view_.say(status == SystemCallError::kSuccess ? said : sentence(why(status)));
      draw();
    }
  }

  // The newest dialog, popup or menu of a window.
  const automation::Window *dialogOver(uint32_t identifier) const {
    const automation::Window *newest = nullptr;
    for (const auto &window : windows_) {
      if (identifier && window.owner == identifier &&
          (window.kind == automation::Kind::Dialog || window.kind == automation::Kind::Popup ||
           window.kind == automation::Kind::Menu) &&
          (!newest || window.identifier > newest->identifier)) {
        newest = &window;
      }
    }
    return newest;
  }

  // What a window has open over it that can be shown, or itself.
  uint32_t over(uint32_t identifier) const {
    const auto *window = dialogOver(identifier);
    return window && window->automatable ? over(window->identifier) : identifier;
  }

  // Stops reading the window shown.
  void forget() {
    ++inspection_;
    requests_.clear();
    if (controls_) {
      controls_->stop();
      retired_.push_back(std::move(controls_));
    }
    // Each goes once its reader has ended and no coroutine holds it.
    std::erase_if(retired_, [](const std::shared_ptr<automation::Controls> &each) {
      return each.use_count() == 1 && each->finished();
    });
  }

  base::Task followWindows() {
    while (running_) {
      std::vector<automation::Window> windows;
      auto status = co_await desktop_.windows(windows, listed_, &listed_);
      if (!running_) {
        break;
      }
      if (status != SystemCallError::kSuccess) {
        finish("the windows could not be listed: " + why(status));
        break;
      }
      for (const auto &window : windows) {
        // One can open before the compositor hears who opened it, and is moved then.
        const auto *before = windowOf(window.identifier);
        if (window.aside && window.kind == automation::Kind::Window &&
            window.identifier != chosen_ && !(before && before->aside)) {
          arrived_ = window.identifier;
        }
      }
      windows_ = std::move(windows);
      if (arrived_) {
        arrive();
      }
      look();
    }
  }

  // The workspaces' names and order, which only the list of windows shows.
  base::Task followWorkspaces() {
    while (running_) {
      std::vector<automation::Workspace> workspaces;
      auto status = co_await desktop_.workspaces(workspaces, arranged_, &arranged_);
      if (!running_ || status != SystemCallError::kSuccess) {
        break;
      }
      workspaces_ = std::move(workspaces);
      if (listing_) {
        look();
      }
    }
  }

  // Reads a window's controls, and again after each change, until another is shown.
  base::Task follow(uint32_t window, uint64_t inspection) {
    auto still = [&] { return running_ && inspection == inspection_; };
    base::Channel channel;
    auto status = co_await desktop_.automate(window, channel);
    if (!still()) {
      co_return;
    }
    // Shared with this coroutine, so a call it is waiting on outlives forget, which stops it.
    std::shared_ptr<automation::Controls> controls;
    if (status == SystemCallError::kSuccess) {
      controls = std::make_shared<automation::Controls>(executor_, std::move(channel));
      controls_ = controls;
    }
    auto timer = base::Timer::create();
    uint64_t generation = 0;
    while (status == SystemCallError::kSuccess) {
      Node tree;
      status = co_await controls->get("", tree, automation::kEveryLevel, &generation);
      if (!still()) {
        co_return;
      }
      if (status == SystemCallError::kSuccess) {
        (void)co_await readRows(controls, tree, size().first);
        if (!still()) {
          co_return;
        }
        view_.show(std::move(tree));
        draw();
        status = co_await controls->changed(generation, generation);
      } else if (status == SystemCallError::kBusy) {
        // It changed through every try, so it is read again shortly.
        status = SystemCallError::kSuccess;
      }
      if (!still()) {
        co_return;
      }
      timer.setAfter(kRereadAfter);
      (void)co_await base::Awaitable(executor_, timer.handle());
      if (!still()) {
        co_return;
      }
    }
    // A window that closes leaves the list of windows too, which says what to show next.
    if (status != SystemCallError::kPeerClosed && status != SystemCallError::kCanceled) {
      view_.say(sentence("the window could not be read: " + why(status)));
      draw();
    }
  }

  // Asks for what the last drawing lacked, pictures and lines that were not read with the window,
  // until it lacks nothing.
  base::Task fetch(uint64_t inspection) {
    while (running_ && inspection == inspection_ && controls_) {
      auto want = view_.want();
      if (!want) {
        break;
      }
      // One that is refused is given empty, which leaves what was drawn.
      auto controls = controls_;
      description::Lines lines;
      description::Pixels pixels;
      if (want->count) {
        (void)co_await controls->lines(want->path, lines, want->first, want->count);
      } else {
        (void)co_await controls->image(want->path, want->width, want->height, pixels);
      }
      if (!running_ || inspection != inspection_) {
        break;
      }
      if (want->count) {
        view_.give(*want, std::move(lines));
      } else {
        view_.give(*want, std::move(pixels));
      }
      draw();
    }
    fetching_ = false;
    if (running_ && inspection != inspection_) {
      draw();
    }
  }

  // Asks the window for what keys asked, one after the other.
  base::Task carry(uint64_t inspection) {
    carrying_ = true;
    while (running_ && inspection == inspection_ && controls_ && !requests_.empty()) {
      auto request = std::move(requests_.front());
      requests_.pop_front();
      auto controls = controls_;
      auto status = SystemCallError::kSuccess;
      switch (request.kind) {
      case tui::Request::Kind::Set:
        status = co_await controls->set(request.path, request.value);
        break;
      case tui::Request::Kind::Sort:
        status = co_await controls->sort(request.path, request.order);
        break;
      case tui::Request::Kind::Dismiss:
        status = co_await controls->dismiss();
        break;
      case tui::Request::Kind::Hide:
      case tui::Request::Kind::Visit:
      case tui::Request::Kind::Close:
        break; // Done by act(), which asks the desktop rather than the window.
      case tui::Request::Kind::Execute:
        if (request.times > kFarther) {
          status = co_await jump(controls, request);
          break;
        }
        for (int time = 0; time < request.times && status == SystemCallError::kSuccess; ++time) {
          status = co_await controls->execute(request.path, request.action);
        }
        break;
      }
      // One that closed the window, as a dialog's button does, did what it asked.
      auto closed = status == SystemCallError::kPeerClosed || status == SystemCallError::kCanceled;
      if (status != SystemCallError::kSuccess && !closed && running_ && inspection == inspection_) {
        view_.say(sentence(why(status)));
        draw();
      }
    }
    carrying_ = false;
    if (running_ && !requests_.empty()) {
      executor_.spawn(carry(inspection_));
    }
  }

  // Moves a table's selection many rows, by the first cell of the row to go to.
  base::Async<SystemCallError> jump(std::shared_ptr<automation::Controls> controls,
                                    tui::Request request) {
    Node table;
    auto status = co_await controls->get(request.path, table, 0);
    if (status != SystemCallError::kSuccess || !table.table || !table.table->count) {
      co_return status;
    }
    auto last = static_cast<int64_t>(table.table->count) - 1;
    auto to = static_cast<int64_t>(table.current) +
              (request.action == Action::Increment ? request.times : -request.times);
    description::Table rows;
    status = co_await controls->rows(request.path, rows,
                                     static_cast<uint64_t>(std::clamp<int64_t>(to, 0, last)), 1);
    if (status != SystemCallError::kSuccess || rows.rows.empty() || rows.rows[0].cells.empty()) {
      co_return status;
    }
    co_return co_await controls->set(request.path, rows.rows[0].cells[0]);
  }

  // Does what keys asked of the list of windows or of applications.
  void list(const tui::Request &request) {
    auto windows = request.path == kWindows;
    using Kind = tui::Request::Kind;
    if (request.kind == Kind::Hide || request.kind == Kind::Visit || request.kind == Kind::Close) {
      executor_.spawn(act(request.kind, windows ? picked_.window : silent_));
      return;
    }
    auto &row = windows ? row_ : application_;
    auto count = windows ? offered_.size() : applications_.size();
    if (row >= count) {
      return;
    }
    auto times = static_cast<size_t>(request.times);
    if (request.action == Action::Increment) {
      row = std::min(count - 1, row + times);
    } else if (request.action == Action::Decrement) {
      row -= std::min(row, times);
    } else if (!windows) {
      executor_.spawn(open(applications_[row]));
    } else if (picked_.window) {
      chosen_ = picked_.window;
    } else if (std::erase(closed_, picked_.workspace) == 0) {
      closed_.push_back(picked_.workspace);
    }
    if (windows) {
      picked_ = offered_[row];
    }
  }

  // Takes keys, on the executor's thread.
  void take(const std::vector<tui::Key> &keys) {
    for (const auto &key : keys) {
      if (key == tui::Key{tui::Key::Kind::Control, "l"}) {
        terminal_.forget();
      }
      auto requests = view_.press(key);
      auto leaving = view_.leaving();
      if (leaving == tui::View::Leaving::Window && back()) {
        look();
        continue;
      }
      if (leaving == tui::View::Leaving::Program ||
          (leaving == tui::View::Leaving::Window && (listing_ || !name_.empty()))) {
        finish();
        return;
      }
      if (leaving == tui::View::Leaving::Window) {
        picked_.window = chosen_;
        chosen_ = 0;
      } else if (listing_) {
        std::ranges::for_each(requests, [this](const auto &request) { list(request); });
      } else {
        // The dialog shown is what closes, and the window under it what is hidden.
        std::erase_if(requests, [this](const tui::Request &request) {
          using Kind = tui::Request::Kind;
          auto close = request.kind == Kind::Close;
          if (!close && request.kind != Kind::Hide && request.kind != Kind::Visit) {
            return false;
          }
          executor_.spawn(act(request.kind, close ? shown_ : chosen_));
          return true;
        });
        std::ranges::move(requests, std::back_inserter(requests_));
        if (!requests_.empty() && !carrying_ && controls_) {
          executor_.spawn(carry(inspection_));
          carrying_ = true;
        }
        continue;
      }
      look();
      if (!running_) {
        return;
      }
    }
    draw();
  }

  void typed(std::string_view bytes) {
    if (!running_) {
      return;
    }
    ++typing_;
    take(keys_.read(bytes));
    if (running_ && keys_.waiting()) {
      executor_.spawn(expire(typing_));
    }
  }
  base::Task expire(uint64_t typing) {
    auto timer = base::Timer::create();
    timer.setAfter(kEscapeAfter);
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (running_ && typing == typing_) {
      take(keys_.expire());
    }
  }

  // Reads the terminal, on a thread of its own, until it closes or the program ends. Signals are
  // taken here too, by the poll they interrupt.
  void readKeys() {
    char buffer[4096];
    for (;;) {
      pollfd waiting[2] = {{STDIN_FILENO, POLLIN, 0}, {stop_[0], POLLIN, 0}};
      auto ready = ::poll(waiting, 2, -1);
      if (resized.exchange(false)) {
        executor_.post([this] {
          if (running_) {
            terminal_.forget();
            draw();
          }
        });
      }
      if (waiting[1].revents && ready > 0) {
        return;
      }
      if (ready < 0 && errno == EINTR && !ended) {
        continue;
      }
      auto count = ready > 0 && !ended ? ::read(STDIN_FILENO, buffer, sizeof buffer) : 0;
      if (count < 0 && errno == EINTR) {
        continue;
      }
      if (count <= 0) {
        executor_.post([this] { finish(); });
        return;
      }
      executor_.post(
          [this, typed = std::string(buffer, static_cast<size_t>(count))] { this->typed(typed); });
    }
  }

  // The terminal's rows and columns.
  static std::pair<int, int> size() {
    winsize window = {};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &window) || !window.ws_row || !window.ws_col) {
      return {25, 80};
    }
    return {window.ws_row, window.ws_col};
  }

  void draw() {
    auto [rows, columns] = size();
    terminal_.draw(view_.draw(columns, rows));
    if (!fetching_ && controls_ && view_.want()) {
      fetching_ = true;
      executor_.spawn(fetch(inspection_));
    }
  }

  std::string name_; // The window asked for, or empty for the list.
  bool here_;        // Whether it may not open itself instead.
  bool interactive_ = false;
  bool running_ = true;
  int result_ = 0;
  std::string said_;

  // Declared first, so what waits on it goes before it.
  base::Executor executor_;
  automation::Desktop desktop_;
  Terminal terminal_;
  tui::KeyReader keys_;
  tui::View view_;

  // The windows and the workspaces, and their generations.
  std::vector<automation::Window> windows_;
  std::vector<automation::Workspace> workspaces_;
  uint32_t listed_ = 0, arranged_ = 0;

  // The list's rows: a window, or the workspace the windows beneath it are in, whose `window` is
  // zero; the selected one, and what it was for, to follow that where it goes; and the workspaces
  // whose windows are not listed.
  struct Row {
    uint32_t workspace = 0, window = 0;
    bool operator==(const Row &) const = default;
  };
  std::vector<Row> offered_;
  size_t row_ = 0;
  Row picked_;
  bool grouped_ = false; // Whether there are rows for workspaces.
  std::vector<uint32_t> closed_;

  bool listing_ = false; // Whether the list is shown.
  uint32_t chosen_ = 0;  // The window chosen, or none.
  uint32_t shown_ = 0;   // That, or what it has open over it.
  uint32_t using_ = 0;   // The one the compositor was last told is used.

  // A window that has just opened in this program's workspace, until it can be shown; and those
  // left for one they opened, to go back to.
  uint32_t arrived_ = 0;
  std::vector<uint32_t> before_;

  uint32_t silent_ = 0; // The window of the application last opened, if it offers no controls.

  // The applications to open, the selected row among them, how many have been opened, and the Open
  // service, once one has.
  applications::Catalog catalog_;
  std::vector<applications::Entry> applications_;
  size_t application_ = 0;
  uint64_t opening_ = 0;
  std::unique_ptr<base::rpc::Client> broker_;

  // The window shown's controls. The inspection counts the windows shown, so a coroutine that was
  // reading one before knows to stop.
  std::shared_ptr<automation::Controls> controls_;
  std::vector<std::shared_ptr<automation::Controls>> retired_;
  uint64_t inspection_ = 0;
  std::deque<tui::Request> requests_;
  bool carrying_ = false;
  bool fetching_ = false;

  std::thread keyboard_;
  int stop_[2] = {-1, -1};
  uint64_t typing_ = 0; // Counts what was typed, so an Escape knows whether anything followed it.
};
} // namespace

int main(int argc, char **argv, char **) {
  std::string name;
  bool here = false;
  for (int index = 1; index < argc; ++index) {
    std::string argument = argv[index];
    if (argument == "-h" || argument == "--help") {
      return usage(0);
    }
    if (argument == "--here" && !here) {
      here = true;
    } else if (argument.empty() || argument.front() == '-' || !name.empty()) {
      return usage(2);
    } else {
      name = std::move(argument);
    }
  }
  struct sigaction action = {};
  action.sa_handler = signaled;
  for (auto signal : {SIGWINCH, SIGTERM, SIGHUP, SIGINT}) {
    sigaction(signal, &action, nullptr);
  }
  return Program(std::move(name), here).run(isatty(STDIN_FILENO) && isatty(STDOUT_FILENO));
}
