/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <automation/automation.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/timer.h>
#include <chrono>
#include <csignal>
#include <description/description.h>
#include <drawing/raster.h>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <open.capnp.h>
#include <open.rpc.h>
#include <pty.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <ui/editor/editor.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/image.h>
#include <unistd.h>
#include <vector>
#include <window/window.h>

// Automation (library/automation/README.md): a window of the suite's own, shown by a window host,
// reached through the compositor as another program reaches one: listed, its controls read, given
// values and activated, a change and the work an action started waited for, and the same through
// hey and tui; and the trusted window and the powerbox's dialog, which nothing outside reaches.
// Who may list the windows at all is checked by useDeclaredUse.
namespace desktop::automation_test {
namespace {

constexpr const char *kTitle = "Automation test";

struct Test {
  base::Executor executor;
  int failures = 0;

  void check(bool held, const char *what) {
    if (!held) {
      base::logError("Automation: %s", what);
      ++failures;
    }
  }

  // Waits up to five seconds for `done`, looking every 10 ms.
  base::Async<bool> until(std::function<bool()> done) {
    auto timer = base::Timer::create();
    for (int tries = 0; tries < 500 && !done(); ++tries) {
      timer.setAfter(std::chrono::microseconds(10000));
      (void)co_await base::Awaitable(executor, timer.handle());
    }
    co_return done();
  }

  base::Async<bool> sleep(std::chrono::microseconds time) {
    auto timer = base::Timer::create();
    timer.setAfter(time);
    co_return co_await base::Awaitable(executor, timer.handle()) == SystemCallError::kSuccess;
  }

  // The windows as listed now, or none after logging why.
  base::Async<std::vector<automation::Window>> windows(automation::Desktop &desktop) {
    std::vector<automation::Window> listed;
    auto status = co_await desktop.windows(listed);
    if (status != SystemCallError::kSuccess) {
      base::logError("Automation: listing the windows failed with %ld.", static_cast<long>(status));
      listed.clear();
    }
    co_return listed;
  }

  // Runs hey with `arguments` and returns its exit code, or -1 if it could not be started, with
  // what it printed in `output`. The executor serves the window hey reaches meanwhile.
  base::Async<int> hey(std::vector<std::string> arguments, std::string *output = nullptr) {
    return program("hey", std::move(arguments), output);
  }

  // Runs `name` with `arguments`, as hey.
  base::Async<int> program(const char *name, std::vector<std::string> arguments,
                           std::string *output = nullptr) {
    int pipe[2];
    if (::pipe(pipe)) {
      co_return -1;
    }
    std::vector<const char *> argv{name};
    for (const auto &argument : arguments) {
      argv.push_back(argument.c_str());
    }
    base::SpawnRequest request;
    request.name = name;
    request.arguments = argv.data();
    request.argumentCount = argv.size();
    request.output = pipe[1];
    uint64_t id = 0;
    auto started = base::spawn(request, &id);
    close(pipe[1]);
    ProcessHandle child;
    if (started || base::childProcess(id, &child)) {
      close(pipe[0]);
      co_return -1;
    }
    (void)co_await base::Awaitable(executor, child);
    (void)base::handleClose(child);
    uint64_t ended = 0;
    int status = -1;
    if (base::waitFor(id, true, &ended, &status) || ended != id) {
      close(pipe[0]);
      co_return -1;
    }
    std::string printed;
    char buffer[512];
    for (ssize_t read; (read = ::read(pipe[0], buffer, sizeof buffer)) > 0;) {
      printed.append(buffer, static_cast<size_t>(read));
    }
    close(pipe[0]);
    if (output) {
      *output = std::move(printed);
    }
    co_return (status >> 8) & 0xff;
  }
};

// What the window shows, and what its controls write.
struct Model {
  ui::State<std::string> name{"Start"}, flavor{"Vanilla"}, count{"3"}, choice{"a"},
      color{"#336699"}, search{""};
  ui::State<bool> agree{false};
  ui::State<float> volume{0.25f};
  ui::State<std::optional<size_t>> file{std::nullopt};
  ui::State<ui::TableSort> sort{{"size", true}};
  // Whether the window also shows more controls in one column than an answer holds.
  bool crowded = false;
  // An outline of two rows, the second beneath the first; a dialog over the window; an editor's
  // text; and a picture whose left half is red and right half blue.
  ui::State<std::optional<size_t>> branch{0};
  bool opened = false, asking = false, dismissed = false;
  std::shared_ptr<ui::editor::Document> document = std::make_shared<ui::editor::Document>();
  sk_sp<SkImage> picture;
  int applied = 0, searched = 0;
  bool agreed = false;
  bool worked = false;
  // What a wait for a change heard, which outlives the check that waits for it.
  bool heard = false;
  uint64_t after = 0;
  ui::Lifetime lifetime;
};

// A table with more rows than one answer holds, whose first is a folder.
constexpr size_t kFiles = 1500;
ui::TableRow fileRow(size_t index) {
  auto name = (index == 0 ? "folder " : "file ") + std::to_string(index);
  return {.icon = index == 0 ? ui::Icon::Folder : ui::Icon::File,
          .cells = {name, std::to_string(kFiles - index) + " KB"},
          .identity = "/files/" + name};
}

// Enough lines that reading them takes several answers, one of them longer than is sent.
constexpr size_t kLines = 5000, kLongLine = 7;
std::string lineOf(size_t index) {
  return index == kLongLine ? std::string(3 * description::kMaximumValue, 'x')
                            : "line " + std::to_string(index);
}
std::string manyLines() {
  std::string text;
  for (size_t index = 0; index < kLines; ++index) {
    text += (index ? "\n" : "") + lineOf(index);
  }
  return text;
}

constexpr uint32_t kPictureWidth = 600, kPictureHeight = 300;
sk_sp<SkImage> twoColors() {
  std::vector<uint32_t> pixels(size_t{kPictureWidth} * kPictureHeight);
  for (size_t index = 0; index < pixels.size(); ++index) {
    pixels[index] = index % kPictureWidth < kPictureWidth / 2 ? 0xffff0000 : 0xff0000ff;
  }
  const SkPixmap from(SkImageInfo::Make(kPictureWidth, kPictureHeight, kBGRA_8888_SkColorType,
                                        kOpaque_SkAlphaType, SkColorSpace::MakeSRGB()),
                      pixels.data(), kPictureWidth * 4);
  return SkImages::RasterFromPixmapCopy(from);
}

// Enough labels that reading them takes several answers.
constexpr size_t kCrowd = 1000;
ui::Element crowd() {
  std::vector<ui::Element> labels;
  for (size_t index = 0; index < kCrowd; ++index) {
    labels.push_back(ui::label("label-" + std::to_string(index), std::to_string(index)));
  }
  return ui::scroll("crowd", std::move(labels));
}

// What the checks reach and the executor's coroutines use, which are kept until it has drained.
struct Reached {
  explicit Reached(base::Executor &executor)
      : desktop(executor), borrower(std::make_unique<automation::Desktop>(executor)),
        trusted(executor) {}
  automation::Desktop desktop;
  std::unique_ptr<automation::Desktop> borrower;
  std::unique_ptr<automation::Controls> controls, dialog;
  std::unique_ptr<base::rpc::Client> chooser;
  window::Window trusted;
};

// tui running on a pseudoterminal.
class OnTerminal {
public:
  explicit OnTerminal(Test &test) : test_(test) {}
  ~OnTerminal() { close(master_); }

  bool start(std::vector<const char *> arguments) {
    int slave = -1;
    winsize size = {.ws_row = 70, .ws_col = 100, .ws_xpixel = 0, .ws_ypixel = 0};
    if (openpty(&master_, &slave, nullptr, nullptr, &size)) {
      return false;
    }
    (void)fcntl(master_, F_SETFL, O_NONBLOCK);
    arguments.insert(arguments.begin(), "tui");
    base::SpawnRequest request;
    request.name = "tui";
    request.arguments = arguments.data();
    request.argumentCount = arguments.size();
    request.input = request.output = request.error = slave;
    auto started = !base::spawn(request, &id_) && !base::childProcess(id_, &child_);
    close(slave);
    return started;
  }

  // Whether it has drawn `text`, in whatever styles, since keys were last typed.
  bool draws(std::string_view text) {
    char buffer[4096];
    for (ssize_t count; (count = read(master_, buffer, sizeof buffer)) > 0;) {
      drawn_.append(buffer, static_cast<size_t>(count));
    }
    std::string plain;
    for (size_t at = 0; at < drawn_.size();) {
      if (drawn_.compare(at, 2, "\033[") == 0) {
        auto end = drawn_.find_first_not_of("0123456789;", at + 2);
        if (end != drawn_.npos && drawn_[end] == 'm') {
          at = end + 1;
          continue;
        }
      }
      plain += drawn_[at++];
    }
    return plain.contains(text);
  }
  bool type(std::string_view keys) {
    drawn_.clear();
    return write(master_, keys.data(), keys.size()) == static_cast<ssize_t>(keys.size());
  }

  // Whether `keys` have it end as it should, having given the terminal back.
  base::Async<bool> ends(std::string_view keys) {
    auto left = type(keys) && co_await test_.until([this] { return draws("\033[?1049l"); });
    (void)co_await base::Awaitable(test_.executor, child_);
    (void)base::handleClose(child_);
    uint64_t ended = 0;
    int status = -1;
    co_return !base::waitFor(id_, true, &ended, &status) && ended == id_ && status == 0 && left;
  }

private:
  Test &test_;
  int master_ = -1;
  uint64_t id_ = 0;
  ProcessHandle child_;
  std::string drawn_;
};

// Shows the window in tui, with the keyboard in its first field.
base::Async<bool> tuiOnTerminal(Test &test, Model &model, ui::WindowHost &host,
                                std::string window) {
  OnTerminal tui(test);
  if (!tui.start({window.c_str()})) {
    test.check(false, "tui could not be started");
    co_return false;
  }
  test.check(co_await test.until([&] { return tui.draws("From hey"); }), "tui draws the window");
  test.check(tui.type("\r!\r") &&
                 co_await test.until([&] { return model.name.get() == "From hey!"; }),
             "a field typed in on a terminal is set");
  test.check(tui.type("\t\t ") && co_await test.until([&] { return !model.agree.get(); }),
             "a check box is reached with Tab and cleared with Space");
  test.check(co_await test.until([&] { return tui.draws("[ ] Agree"); }), "tui draws what changed");
  // The text is the last control, and before it are the outline and the table.
  test.check(tui.type("\033[F\f") &&
                 co_await test.until([&] { return tui.draws("line 1") && tui.draws("\u2580"); }),
             "tui draws a text and a picture");
  test.check(tui.type("\033[Z\033[C") && co_await test.until([&] { return model.opened; }) &&
                 co_await test.until([&] { return tui.draws("leaf"); }),
             "Right opens an outline's row");
  test.check(tui.type("\033[Zs\r") && co_await test.until([&] {
    return model.sort.get() == ui::TableSort{"size", false};
  }),
             "a table is sorted from its header");
  model.asking = true;
  model.dismissed = false;
  host.invalidate();
  test.check(co_await test.until([&] { return tui.draws("[Agree]") && tui.draws("Esc Cancel"); }),
             "tui shows a dialog the window opens");
  test.check(tui.type("\033") && co_await test.until([&] { return model.dismissed; }) &&
                 !model.agreed && co_await test.until([&] { return tui.draws("Order"); }),
             "Escape closes the dialog");
  test.check(co_await tui.ends("\003"), "Ctrl+C ends tui and gives the terminal back");
  co_return true;
}

// Waits for Settings' window to be, or not to be, as `held` wants it.
base::Async<bool> settingsBecomes(Test &test, automation::Desktop &desktop,
                                  std::function<bool(const automation::Window *)> held) {
  for (int tries = 0; tries < 500; ++tries) {
    auto listed = co_await test.windows(desktop);
    if (held(automation::findWindow(listed, "Settings"))) {
      co_return true;
    }
    (void)co_await test.sleep(std::chrono::microseconds(10000));
  }
  co_return false;
}

// Has the compositor keep Settings' window off screen, for the connection `held`, which this
// closes, and for tui.
base::Async<bool> hides(Test &test, automation::Desktop &desktop,
                        std::unique_ptr<automation::Desktop> &held, uint32_t own) {
  auto &borrower = *held;
  auto listed = co_await test.windows(desktop);
  const auto *found = automation::findWindow(listed, "Settings");
  if (!found || co_await borrower.open() != SystemCallError::kSuccess) {
    test.check(false, "Settings' window and the compositor could not be reached");
    co_return false;
  }
  const auto settings = *found;
  auto hidden = [&](const automation::Window *window) {
    return window && window->workspace != settings.workspace && !window->shown;
  };
  auto back = [&](const automation::Window *window) {
    return window && window->workspace == settings.workspace && window->shown == settings.shown;
  };
  test.check(co_await borrower.setAside(settings.identifier, true) == SystemCallError::kNotReady,
             "a window goes aside only for a program lent a workspace");
  test.check(co_await borrower.lendWorkspace("") == SystemCallError::kInvalid &&
                 co_await borrower.lendWorkspace("Aside") == SystemCallError::kSuccess,
             "a workspace is lent, with a name");
  test.check(co_await borrower.setAside(own, true) == SystemCallError::kInvalid,
             "a program's own window does not go aside");
  test.check(co_await borrower.setAside(UINT32_MAX, true) == SystemCallError::kNotFound,
             "nor one no one has");
  test.check(co_await borrower.setAside(settings.identifier, true) == SystemCallError::kSuccess &&
                 co_await settingsBecomes(test, desktop, hidden),
             "another program's window goes to a workspace not shown");
  std::vector<automation::Workspace> workspaces;
  test.check(co_await borrower.workspaces(workspaces) == SystemCallError::kSuccess &&
                 std::ranges::contains(workspaces, "Aside", &automation::Workspace::name),
             "which has the name it was lent with");
  listed = co_await test.windows(borrower);
  auto theirs = automation::findWindow(listed, "Settings");
  auto aside = theirs && theirs->aside;
  listed = co_await test.windows(desktop);
  theirs = automation::findWindow(listed, "Settings");
  test.check(aside && theirs && !theirs->aside, "and is that connection's alone");
  test.check(co_await borrower.use(settings.identifier) == SystemCallError::kSuccess,
             "a window aside can be said to be used");
  held->stop();
  if (co_await test.until([&] { return held->finished(); })) {
    held.reset();
  }
  test.check(co_await settingsBecomes(test, desktop, back),
             "the connection closing puts the window back");
  test.check(co_await desktop.workspaces(workspaces) == SystemCallError::kSuccess &&
                 !std::ranges::contains(workspaces, "Aside", &automation::Workspace::name),
             "and the workspace goes");

  OnTerminal tui(test);
  if (!tui.start({"Settings"})) {
    test.check(false, "tui could not be started");
    co_return false;
  }
  test.check(co_await test.until([&] { return tui.draws("h Hide"); }) && tui.type("h") &&
                 co_await settingsBecomes(test, desktop, hidden) &&
                 co_await test.until([&] { return tui.draws("h Unhide"); }),
             "tui hides the window it shows");
  test.check(tui.type("h") && co_await settingsBecomes(test, desktop, back) &&
                 co_await test.until([&] { return tui.draws("h Hide"); }),
             "and brings it back");
  test.check(tui.type("h") && co_await settingsBecomes(test, desktop, hidden) &&
                 co_await tui.ends("\003") && co_await settingsBecomes(test, desktop, back),
             "as ending it does");
  co_return true;
}

// Opens Settings from tui's list, running already or not.
base::Async<bool> choosesSettings(Test &test, OnTerminal &tui) {
  test.check(co_await test.until([&] { return tui.draws("Window") && tui.draws("Application"); }),
             "tui lists the windows and the applications");
  // To the first application, and down to Settings. What tui draws can be read in parts, so each
  // step is waited for by the row its last line gives, which it draws after the rows.
  auto chosen =
      tui.type("\t\033[H\f") && co_await test.until([&] { return tui.draws("Row 1 of "); });
  for (int row = 2; chosen && !tui.draws("\u203a Settings"); ++row) {
    auto position = "Row " + std::to_string(row) + " of ";
    chosen = tui.type("\033[B") && co_await test.until([&] { return tui.draws(position); });
  }
  co_return chosen &&tui.type("\r") && co_await test.until([&] { return tui.draws("q Back"); });
}

// Uses tui with Settings: running already, as the suite starts it, and then opened from the list.
base::Async<bool> tuiOpens(Test &test, automation::Desktop &desktop,
                           std::unique_ptr<automation::Desktop> &borrower, uint32_t own) {
  const char *arguments[] = {"Settings"};
  base::SpawnRequest request;
  request.name = "Settings";
  request.arguments = arguments;
  request.argumentCount = 1;
  uint64_t settings = 0;
  auto running = !base::spawn(request, &settings);
  auto automatable = [](const automation::Window *window) { return window && window->automatable; };
  OnTerminal tui(test);
  if (!running || !co_await settingsBecomes(test, desktop, automatable) ||
      !co_await hides(test, desktop, borrower, own) || !tui.start({})) {
    test.check(false, "Settings and tui could not be started");
    co_return false;
  }
  test.check(co_await choosesSettings(test, tui), "an application running already is shown in tui");
  test.check(tui.type("q") && co_await test.until([&] { return tui.draws("q Quit"); }),
             "q goes back to the lists");
  test.check(co_await tui.ends("q"), "and from them ends tui");
  (void)kill(static_cast<pid_t>(settings), SIGKILL);
  uint64_t ended = 0;
  int status = 0;
  (void)base::waitFor(settings, true, &ended, &status);
  auto gone = [](const automation::Window *window) { return !window; };
  if (!co_await settingsBecomes(test, desktop, gone)) {
    test.check(false, "Settings' window did not close");
    co_return false;
  }

  // Not running, so its window opens in tui's workspace, and joins the one shown as tui ends.
  uint32_t here = 0;
  for (const auto &window : co_await test.windows(desktop)) {
    here = window.identifier == own ? window.workspace : here;
  }
  for (auto closes : {false, true}) {
    OnTerminal again(test);
    if (!again.start({})) {
      test.check(false, "tui could not be started again");
      co_return false;
    }
    test.check(co_await choosesSettings(test, again), "an application opened from tui is shown");
    if (!closes) {
      test.check(co_await settingsBecomes(test, desktop,
                                          [&](const automation::Window *window) {
                                            return window && window->workspace != here &&
                                                   !window->shown && !window->focused;
                                          }),
                 "it opens off screen");
      test.check(co_await again.ends("\003") &&
                     co_await settingsBecomes(test, desktop,
                                              [&](const automation::Window *window) {
                                                return window && window->workspace == here &&
                                                       !window->focused;
                                              }),
                 "and joins the workspace shown as tui ends");
      continue;
    }
    test.check(again.type("x") && co_await settingsBecomes(test, desktop, gone),
               "x closes the window");
    test.check(co_await test.until([&] { return again.draws("q Quit"); }) &&
                   co_await again.ends("q"),
               "which leaves the lists");
  }
  co_return true;
}

base::Task run(Test &test, Model &model, ui::WindowHost &host, Reached &reached) {
  struct Stop {
    base::Executor &executor;
    ~Stop() { executor.stop(); }
  } stop{test.executor};
  auto check = [&](bool held, const char *what) { test.check(held, what); };
  using description::Action;
  using description::Checked;
  using description::Role;

  if (!co_await host.window().open(kTitle) || !host.start()) {
    check(false, "the window did not open");
    co_return;
  }
  check(co_await test.until([&] { return host.frames() > 0; }), "the window presents a frame");
  auto &desktop = reached.desktop;
  if (co_await desktop.open() != SystemCallError::kSuccess) {
    check(false, "the compositor could not be reached");
    co_return;
  }

  // Listed once its host has offered its controls.
  const automation::Window *mine = nullptr;
  std::vector<automation::Window> listed;
  for (int tries = 0; tries < 500; ++tries) {
    listed = co_await test.windows(desktop);
    mine = automation::findWindow(listed, kTitle);
    if (mine && mine->automatable) {
      break;
    }
    (void)co_await test.sleep(std::chrono::microseconds(10000));
  }
  if (!mine || !mine->automatable) {
    check(false, "the window is listed as offering its controls");
    co_return;
  }
  auto window = *mine;
  check(window.kind == automation::Kind::Window && window.application == "TestSuite" &&
            window.shown && window.owner == 0,
        "it is listed as the suite's window, on screen");
  base::Channel channel;
  check(co_await desktop.automate(UINT32_MAX, channel) == SystemCallError::kNotFound,
        "a window no one has is not found");
  if (co_await desktop.automate(window.identifier, channel) != SystemCallError::kSuccess) {
    check(false, "its controls could not be reached");
    co_return;
  }
  reached.controls = std::make_unique<automation::Controls>(test.executor, std::move(channel));
  auto &controls = *reached.controls;

  // Reading.
  description::Node root;
  uint64_t generation = 0;
  check(co_await controls.get("", root, automation::kEveryLevel, &generation) ==
                SystemCallError::kSuccess &&
            root.role == Role::Column && root.childCount == root.children.size(),
        "the whole tree is read");
  const auto *name = description::find(root, "name");
  check(name && name->role == Role::TextField && name->name == "Name" && name->value == "Start" &&
            name->settable && name->takes(Action::Focus) && !name->bounds.empty() &&
            name->shown == name->bounds,
        "a field reports its value, what it takes and where it is");
  const auto *heading = description::find(root, "heading");
  check(heading && heading->heading && name && !name->heading, "a heading says that it is one");
  const auto *volume = description::find(root, "volume");
  check(volume && volume->role == Role::Slider && volume->minimum == 0 && volume->maximum == 1 &&
            volume->current == 0.25f && volume->takes(Action::Increment),
        "a slider reports its range and value");
  const auto *flavor = description::find(root, "flavor");
  check(flavor && flavor->options.size() == 3 && flavor->value == "Vanilla",
        "a combo box reports its choices");
  const auto *never = description::find(root, "never");
  check(never && never->role == Role::Button && !never->enabled, "a disabled button reports so");
  description::Node one;
  check(co_await controls.get("apply", one, 0) == SystemCallError::kSuccess &&
            one.path == root.path + "/apply" && one.isDefault && one.takes(Action::Activate),
        "a node is found by the end of its path");
  check(co_await controls.get("missing", one, 0) == SystemCallError::kNotFound,
        "a path naming nothing is not found");

  // One node's children, more than an answer holds, are read whole and in order.
  model.crowded = true;
  host.invalidate();
  description::Node crowded;
  check(co_await test.until([&] { return host.tree().find("crowd") != nullptr; }) &&
            co_await controls.get("crowd", crowded) == SystemCallError::kSuccess &&
            crowded.children.size() == kCrowd && crowded.childCount == kCrowd,
        "a node with more children than an answer holds is read whole");
  bool inOrder = crowded.children.size() == kCrowd;
  for (size_t index = 0; inOrder && index < kCrowd; ++index) {
    inOrder = crowded.children[index].name == std::to_string(index);
  }
  check(inOrder, "its children are in order");
  model.crowded = false;
  host.invalidate();
  check(co_await test.until([&] { return host.tree().find("crowd") == nullptr; }),
        "the window shows them no longer");

  // A table is read with its columns and order, and its rows apart from it, over as many answers as
  // they take.
  check(co_await controls.get("files", one, 0) == SystemCallError::kSuccess && one.table &&
            one.table->columns.size() == 2 && one.table->columns[1].title == "Size" &&
            one.table->columns[1].numeric && one.table->order == description::Order{"size", true} &&
            one.table->count == kFiles && one.table->rows.empty(),
        "a table reports its columns, its order and how many rows it has");
  description::Table files;
  check(co_await controls.rows("files", files) == SystemCallError::kSuccess &&
            files.rows.size() == kFiles && description::sound(files),
        "every row of a table is read");
  bool right = files.rows.size() == kFiles;
  for (size_t index = 0; right && index < kFiles; ++index) {
    auto expected = fileRow(index);
    const auto &row = files.rows[index];
    right = row.cells == expected.cells && row.identity == expected.identity && !row.selected &&
            row.picture == (index == 0 ? description::Picture::Folder : description::Picture::File);
  }
  check(right, "the rows are the table's, in its order");
  check(co_await controls.rows("files", files, kFiles - 2, 10) == SystemCallError::kSuccess &&
            files.rows.size() == 2 && files.first == kFiles - 2 && files.count == kFiles,
        "some of a table's rows are read");
  check(co_await controls.rows("name", files) == SystemCallError::kNoCall, "a field has no rows");

  // Setting, as a person typing or choosing would.
  check(co_await controls.set("name", "Hello") == SystemCallError::kSuccess &&
            model.name.get() == "Hello",
        "a field takes text");
  check(co_await controls.get("name", one, 0) == SystemCallError::kSuccess && one.value == "Hello",
        "the field reads back what it was given");
  check(co_await controls.set("name", "two\nlines") == SystemCallError::kInvalid &&
            model.name.get() == "Hello",
        "a field refuses a newline");
  check(co_await controls.set("agree", "on") == SystemCallError::kSuccess && model.agree.get(),
        "a check box is checked");
  check(co_await controls.set("agree", "mixed") == SystemCallError::kInvalid,
        "a check box cannot be made mixed");
  check(co_await controls.set("flavor", "Mint") == SystemCallError::kSuccess &&
            model.flavor.get() == "Mint",
        "a combo box takes one of its choices");
  check(co_await controls.set("flavor", "Durian") == SystemCallError::kInvalid,
        "a combo box refuses what it does not offer");
  check(co_await controls.set("volume", "0.5") == SystemCallError::kSuccess &&
            model.volume.get() == 0.5f,
        "a slider takes a number");
  check(co_await controls.set("volume", "2") == SystemCallError::kInvalid,
        "a slider refuses a number beyond its range");
  check(co_await controls.set("count", "7") == SystemCallError::kSuccess &&
            model.count.get() == "7",
        "a spin box takes a number");
  check(co_await controls.set("count", "11") == SystemCallError::kInvalid,
        "a spin box refuses a number beyond its range");
  check(co_await controls.set("b", "on") == SystemCallError::kSuccess && model.choice.get() == "b",
        "a radio button is selected");
  check(co_await controls.set("a", "off") == SystemCallError::kInvalid,
        "a radio button cannot be turned off");
  check(co_await controls.set("color/swatch", "#ff0000") == SystemCallError::kSuccess &&
            model.color.get() == "#FF0000",
        "a color picker takes a color");
  check(co_await controls.set("files", "file 3") == SystemCallError::kSuccess &&
            model.file.get() == 3,
        "a table selects the row it is given");
  check(co_await controls.rows("files", files, 2, 2) == SystemCallError::kSuccess &&
            files.rows.size() == 2 && !files.rows[0].selected && files.rows[1].selected,
        "a selected row says so");
  check(co_await controls.set("apply", "x") == SystemCallError::kNoCall, "a button takes no value");
  check(co_await controls.get("agree", one, 0) == SystemCallError::kSuccess &&
            one.checked == Checked::On,
        "the check box reads back checked");

  // Executing.
  check(co_await controls.execute("name", Action::Focus) == SystemCallError::kSuccess &&
            ui::names(host.tree().focus(), "name"),
        "a field is focused");
  check(co_await controls.execute("name", Action::Activate) == SystemCallError::kNoCall,
        "a field without an action is not activated");
  check(co_await controls.execute("search", Action::Activate) == SystemCallError::kSuccess &&
            model.searched == 1,
        "a field's action runs as Enter in it would");
  check(co_await controls.execute("never", Action::Activate) == SystemCallError::kNotReady,
        "a disabled button is not activated");
  check(co_await controls.execute("volume", Action::Increment) == SystemCallError::kSuccess &&
            model.volume.get() == 0.75f,
        "a slider steps up");
  check(co_await controls.execute("apply", Action::Activate) == SystemCallError::kSuccess &&
            model.applied == 1 && !model.worked,
        "a button is activated, starting its work");
  check(co_await controls.settle() == SystemCallError::kSuccess && model.worked,
        "settling waits for the work the button started");

  // Sorting and opening a row of an outline, as the header and Right and Left do.
  check(co_await controls.sort("files", {"name", false}) == SystemCallError::kSuccess &&
            model.sort.get() == ui::TableSort{"name", false},
        "a table is sorted by a column");
  check(co_await controls.sort("files", {"missing", false}) == SystemCallError::kInvalid,
        "a table is not sorted by a column it does not have");
  check(co_await controls.sort("tree", {"name", false}) == SystemCallError::kNoCall &&
            co_await controls.sort("name", {"name", false}) == SystemCallError::kNoCall,
        "what does not sort is not sorted");
  check(co_await controls.get("tree", one, 0) == SystemCallError::kSuccess &&
            one.takes(Action::Expand) && one.table && one.table->count == 1 && !one.table->sorts,
        "an outline takes opening and closing a row");
  check(co_await controls.execute("tree", Action::Expand) == SystemCallError::kSuccess &&
            model.opened && co_await controls.rows("tree", files) == SystemCallError::kSuccess &&
            files.rows.size() == 2 && files.rows[1].depth == 1,
        "expanding shows the rows beneath the selected one");
  check(co_await controls.execute("tree", Action::Expand) == SystemCallError::kSuccess &&
            model.opened && model.branch.get() == 0 &&
            co_await controls.execute("tree", Action::Collapse) == SystemCallError::kSuccess &&
            !model.opened,
        "expanding again changes nothing, and collapsing hides them");
  check(co_await controls.execute("files", Action::Expand) == SystemCallError::kNoCall,
        "a table that is no outline has no rows to open");

  // An editor's lines.
  check(co_await controls.get("text", one, 0) == SystemCallError::kSuccess && one.lines &&
            one.lines->count == kLines && one.lines->lines.empty() && one.current == 0,
        "an editor says how many lines it has");
  description::Lines lines;
  check(co_await controls.lines("text", lines) == SystemCallError::kSuccess &&
            lines.lines.size() == kLines,
        "every line of an editor is read");
  bool same = lines.lines.size() == kLines;
  for (size_t index = 0; same && index < kLines; ++index) {
    same = lines.lines[index] == lineOf(index).substr(0, description::kMaximumValue);
  }
  check(same, "the lines are the editor's, a long one cut");
  check(co_await controls.lines("text", lines, kLines - 2, 10) == SystemCallError::kSuccess &&
            lines.lines == std::vector{lineOf(kLines - 2), lineOf(kLines - 1)} &&
            lines.first == kLines - 2 && lines.count == kLines,
        "some of an editor's lines are read");
  check(co_await controls.lines("name", lines) == SystemCallError::kNoCall, "a field has no lines");

  // A picture, at a size that takes several answers.
  check(co_await controls.get("picture", one, 0) == SystemCallError::kSuccess && one.image &&
            one.image->width == kPictureWidth && one.image->height == kPictureHeight,
        "a picture says how large it is");
  description::Pixels pixels;
  check(co_await controls.image("picture", 300, 300, pixels) == SystemCallError::kSuccess &&
            pixels.image.width == 300 && pixels.image.height == 150 &&
            pixels.bytes.size() == size_t{300} * 150 * 3,
        "a picture is made to fit, keeping its proportions");
  auto pixel = [&](size_t x, size_t y) {
    auto at = (y * pixels.image.width + x) * 3;
    return at + 3 <= pixels.bytes.size()
               ? uint32_t{pixels.bytes[at]} << 16 | uint32_t{pixels.bytes[at + 1]} << 8 |
                     pixels.bytes[at + 2]
               : 0;
  };
  check(pixel(10, 0) == 0xff0000 && pixel(290, 149) == 0x0000ff, "its pixels are the picture's");
  check(co_await controls.image("picture", 5000, 5000, pixels) == SystemCallError::kSuccess &&
            pixels.image.width == kPictureWidth,
        "a picture is not made larger than it is");
  check(co_await controls.image("picture", 0, 10, pixels) == SystemCallError::kInvalid &&
            co_await controls.image("apply", 10, 10, pixels) == SystemCallError::kNoCall,
        "a picture of no size, or of a button, is refused");

  // Closing what is open without choosing: a field's context menu, and a dialog of the window's.
  check(co_await controls.dismiss() == SystemCallError::kNoCall,
        "a window with nothing open is not dismissed");
  const auto *place = host.tree().find("name");
  if (place) {
    (void)host.tree().context(place->bounds.x + 4, place->bounds.y + place->bounds.height - 4);
    host.invalidate();
  }
  check(!host.tree().overlay().empty() &&
            co_await controls.dismiss() == SystemCallError::kSuccess &&
            host.tree().overlay().empty() && model.name.get() == "Hello",
        "a context menu is closed");
  model.asking = true;
  host.invalidate();
  uint32_t dialog = 0;
  for (int tries = 0; tries < 500 && !dialog; ++tries) {
    listed = co_await test.windows(desktop);
    for (const auto &each : listed) {
      dialog = each.owner == window.identifier && each.kind == automation::Kind::Dialog &&
                       each.automatable
                   ? each.identifier
                   : dialog;
    }
    (void)co_await test.sleep(std::chrono::microseconds(10000));
  }
  check(dialog && co_await desktop.automate(dialog, channel) == SystemCallError::kSuccess,
        "a dialog's controls are reached");
  if (channel.valid()) {
    reached.dialog = std::make_unique<automation::Controls>(test.executor, std::move(channel));
    check(co_await reached.dialog->get("agree-to", one, 0) == SystemCallError::kSuccess &&
              !one.bounds.empty(),
          "what a dialog holds has a place as soon as it is read");
    check(co_await reached.dialog->dismiss() == SystemCallError::kSuccess &&
              co_await test.until([&] { return model.dismissed; }) && !model.agreed,
          "a dialog is closed without choosing anything");
  }

  // Waiting for a change: one already made is answered at once, and one made later when it is.
  // The dialog's closing may still be being drawn, which is a change too, so that is let finish.
  check(co_await controls.get("", root, 0, &generation) == SystemCallError::kSuccess,
        "the generation is read");
  bool settled = false;
  for (int tries = 0; tries < 50 && !settled; ++tries) {
    auto before = generation;
    (void)co_await test.sleep(std::chrono::microseconds(100000));
    settled = co_await controls.get("", root, 0, &generation) == SystemCallError::kSuccess &&
              generation == before;
  }
  check(settled, "a window nothing changes keeps its generation");
  test.executor.spawn(
      [](automation::Controls &controls, uint64_t since, Model &model) -> base::Task {
        model.heard = co_await controls.changed(since, model.after) == SystemCallError::kSuccess;
      }(controls, generation, model));
  (void)co_await test.sleep(std::chrono::microseconds(50000));
  check(!model.heard, "a wait for a change waits");
  model.name.set("Changed");
  host.invalidate();
  check(co_await test.until([&] { return model.heard; }) && model.after != generation,
        "a change ends the wait");

  // The same through hey.
  std::string output;
  auto identifier = std::to_string(window.identifier);
  check(co_await test.hey({kTitle, "set", "name", "From hey"}) == 0 &&
            model.name.get() == "From hey",
        "hey sets a field");
  check(co_await test.hey({identifier, "get", "name", "value"}, &output) == 0 &&
            output == "From hey\n",
        "hey reads a field's value");
  check(co_await test.hey({identifier, "execute", "apply"}) == 0 && model.applied == 2,
        "hey activates a button");
  check(co_await test.hey({identifier, "settle"}) == 0 && model.worked, "hey settles");
  check(co_await test.hey({identifier, "execute", "never"}) == 1, "hey reports a refusal");
  check(co_await test.hey({identifier, "rows", "files"}, &output) == 0 &&
            output.starts_with("NAME") && output.contains("\nfile 3 "),
        "hey prints a table's rows");
  check(co_await test.hey({identifier, "sort", "files", "Size", "descending"}) == 0 &&
            model.sort.get() == ui::TableSort{"size", true},
        "hey sorts a table");
  check(co_await test.hey({identifier, "lines", "text"}, &output) == 0 &&
            output.starts_with("line 0\nline 1\n"),
        "hey prints an editor's lines");
  check(co_await test.hey({identifier, "dismiss"}) == 1, "hey reports nothing to dismiss");
  check(co_await test.hey({}, &output) == 0 && output.find(kTitle) != std::string::npos,
        "hey lists the windows");

  // And as text: printed, and then on a terminal, whose keys act on the controls.
  check(co_await test.program("tui", {identifier}, &output) == 0 && output.contains("Order") &&
            output.contains("From hey") && output.contains("[x] Agree") &&
            output.contains("[Apply]") && output.contains("file 3"),
        "tui prints the window");
  check(co_await test.program("tui", {"no such window"}) == 1, "tui reports a refusal");
  (void)co_await tuiOnTerminal(test, model, host, identifier);
  (void)co_await tuiOpens(test, desktop, reached.borrower, window.identifier);

  // The highlight an inspector shows, which the compositor draws; how it looks is checked by eye.
  check(co_await desktop.highlight(window.identifier, {4, 4, 40, 20}) == SystemCallError::kSuccess,
        "a control is highlighted");
  check(co_await desktop.highlight(UINT32_MAX, {4, 4, 40, 20}) == SystemCallError::kNotFound,
        "a window no one has is not highlighted");
  check(co_await desktop.highlight(window.identifier, {}) == SystemCallError::kSuccess,
        "the highlight is taken away");
  check(co_await test.program("Inspector", {"--smoke"}) == 0, "the Inspector draws its window");

  // The trusted window offers nothing and is not listed.
  {
    auto &trusted = reached.trusted;
    if (co_await trusted.open("Automation trusted", window::Role::kTrusted)) {
      auto offered = co_await trusted.automation();
      check(!offered.valid(), "the trusted window cannot offer its controls");
      listed = co_await test.windows(desktop);
      check(!automation::findWindow(listed, "Automation trusted"),
            "the trusted window is not listed");
      trusted.close();
    } else {
      check(false, "the suite could not open a trusted window");
    }
  }

  // Neither does the powerbox's dialog, which the Open service draws in a dialog of this window.
  // Its host would have offered its controls as soon as it started; nothing marks that it has, so
  // it is watched for two seconds.
  {
    auto dialog = co_await host.window().makeDialog("Automation choose");
    auto opened = co_await base::openService(test.executor, "open");
    if (!dialog.valid() || !opened.ok()) {
      check(false, "a file dialog could not be asked for");
    } else {
      reached.chooser = std::make_unique<base::rpc::Client>(
          test.executor, opened.handles.service.take(), rpc::Open::kInterfaceId);
      auto &chooser = reached.chooser;
      chooser->start();
      test.executor.spawn([](base::rpc::Client &transport, base::Channel dialog) -> base::Task {
        rpc::Open::Client broker(transport);
        auto request = broker.chooseRequest();
        request.handles.dialog = std::move(dialog);
        (void)co_await request.send();
      }(*chooser, std::move(dialog)));
      bool seen = false, offered = false;
      uint32_t shown = 0;
      for (int tries = 0; tries < 200; ++tries) {
        listed = co_await test.windows(desktop);
        for (const auto &each : listed) {
          if (each.kind == automation::Kind::Dialog && each.owner == window.identifier) {
            seen = true;
            shown = each.identifier;
            offered = offered || each.automatable;
          }
        }
        (void)co_await test.sleep(std::chrono::microseconds(10000));
      }
      check(seen, "the powerbox's dialog is listed");
      check(!offered, "the powerbox's dialog does not offer its controls");
      check(!seen || co_await desktop.automate(shown, channel) == SystemCallError::kNoCall,
            "the powerbox's dialog cannot be reached");
      // Closing the connection that asked closes the dialog.
      chooser->close();
      bool gone = false;
      for (int tries = 0; tries < 500 && !gone; ++tries) {
        listed = co_await test.windows(desktop);
        gone = std::ranges::none_of(
            listed, [&](const automation::Window &each) { return each.identifier == shown; });
        if (!gone) {
          (void)co_await test.sleep(std::chrono::microseconds(10000));
        }
      }
      check(gone, "the powerbox's dialog closes with the connection that asked for it");
    }
  }
}

} // namespace
} // namespace desktop::automation_test

namespace desktop::automation_test {
namespace {
// A field whose action Enter runs, as an address bar's does.
ui::Element searchField(Model &model) {
  auto field = ui::field("search", "Search", model.search.bind(), {.compact = true});
  field.action = {model.lifetime.token(), [&model] { ++model.searched; }};
  return field;
}
} // namespace
} // namespace desktop::automation_test

int useAutomation() {
  using namespace desktop;
  using namespace desktop::automation_test;
  Test test;
  Model model;
  ui::Appearance appearance;
  ui::Fonts fonts;
  ui::Pictures pictures;
  if (!fonts.open(appearance)) {
    base::logError("Automation: the UI font could not be opened.");
    return 1;
  }
  model.document->reset(manyLines());
  model.picture = twoColors();
  ui::WindowHost *shown = nullptr;
  auto view = [&] {
    auto token = model.lifetime.token();
    auto text = ui::editor::view("text", model.document);
    text.height = ui::fixed(80);
    auto root = ui::column(
        "root",
        {ui::label("heading", "Order", ui::LabelStyle::Heading),
         ui::field("name", "Name", model.name.bind()), searchField(model),
         ui::checkbox("agree", "Agree", model.agree.bind()),
         ui::comboBox("flavor", {"Vanilla", "Mint", "Lemon"}, model.flavor.bind()),
         ui::slider("volume", "Volume", model.volume.bind(), 0, 1, 0.25f, 0.5f),
         ui::spinBox("count", "Count", model.count.bind(), {.minimum = 0, .maximum = 10}),
         ui::radioButton("a", "A", "a", model.choice.bind()),
         ui::radioButton("b", "B", "b", model.choice.bind()),
         ui::colorPicker("color", "Color", model.color.bind()),
         ui::defaultButton("apply", "Apply",
                           {token,
                            [&] {
                              ++model.applied;
                              model.worked = false;
                              shown->perform([&]() -> base::Async<bool> {
                                (void)co_await test.sleep(std::chrono::microseconds(200000));
                                model.worked = true;
                                co_return true;
                              });
                            }}),
         ui::button("never", "Never", {token, [] {}}, false),
         ui::table("files", {.columns = {{.key = "name", .title = "Name"},
                                         {.key = "size",
                                          .title = "Size",
                                          .width = ui::fixed(80),
                                          .alignEnd = true,
                                          .numeric = true}},
                             .count = kFiles,
                             .row = fileRow,
                             .selected = model.file.bind(),
                             .sort = model.sort.bind()}),
         ui::table("tree", {.columns = {{.key = "name", .title = "Name"}},
                            .count = model.opened ? size_t{2} : size_t{1},
                            .row =
                                [&model](size_t index) {
                                  auto closed =
                                      model.opened ? ui::Disclosure::Open : ui::Disclosure::Closed;
                                  return ui::TableRow{.cells = {index ? "leaf" : "branch"},
                                                      .depth = index ? 1u : 0u,
                                                      .disclosure =
                                                          index ? ui::Disclosure::None : closed};
                                },
                            .selected = model.branch.bind(),
                            .outline = true,
                            .disclose = [&model](size_t, bool open) { model.opened = open; }}),
         std::move(text), ui::image("picture", model.picture, "Two colors")});
    if (model.asking && !model.dismissed) {
      ui::Popup popup;
      popup.id = "ask";
      popup.kind = ui::PopupKind::Dialog;
      popup.title = "Automation ask";
      popup.width = 240;
      popup.height = 80;
      popup.content = ui::column(
          "ask", {ui::button("agree-to", "Agree", {token, [&model] { model.agreed = true; }})});
      popup.dismissed = {token, [&model] { model.dismissed = true; }};
      root.popups.push_back(std::move(popup));
    }
    if (model.crowded) {
      root.children.push_back(crowd());
    }
    return root;
  };
  ui::WindowHost::Options options;
  options.name = "automation test";
  ui::WindowHost host(test.executor, view, fonts, pictures, appearance.colors, options);
  shown = &host;
  Reached reached(test.executor);
  test.executor.spawn(run(test, model, host, reached));
  test.executor.run();
  model.lifetime.cancel();
  host.stop();
  if (reached.controls) {
    reached.controls->stop();
  }
  if (reached.dialog) {
    reached.dialog->stop();
  }
  reached.desktop.stop();
  if (reached.borrower) {
    reached.borrower->stop();
  }
  if (reached.chooser) {
    reached.chooser->stop();
  }
  reached.trusted.stop();
  test.executor.drain();
  host.close();
  reached.trusted.close();
  base::logInfo("Automation tests: %d failures.", test.failures);
  return test.failures;
}
