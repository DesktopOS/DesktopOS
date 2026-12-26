/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Inspector
 *   Desktop Inspector Application
 **********************************************************/
#include <automation/automation.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/timer.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <description/description.h>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <ui/appearance.h>
#include <ui/host.h>
#include <vector>

// The Inspector: the windows, the controls of the one chosen as an outline, what the control chosen
// is and holds, a highlight over it in its window, and its actions. See apps/inspector/README.md.
namespace desktop {
namespace {

// How long after reading a window's controls it waits before reading them again after a change,
// so a window rebuilding as the pointer crosses it is read a few times a second rather than on
// every motion.
constexpr std::chrono::microseconds kRereadAfter{150000};

std::string number(float value) {
  char text[32];
  std::snprintf(text, sizeof text, "%g", static_cast<double>(value));
  return text;
}

std::string area(const description::Area &area) {
  return number(area.x) + ", " + number(area.y) + "  " + number(area.width) + " x " +
         number(area.height);
}

// The last key of a path.
std::string keyOf(const std::string &path) {
  auto slash = path.rfind('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string why(SystemCallError status) {
  switch (status) {
  case SystemCallError::kAccessDenied:
    return "the Inspector was not given windows:automate";
  case SystemCallError::kNotFound:
    return "it is no longer there";
  case SystemCallError::kNoCall:
    return "it does not do that";
  case SystemCallError::kNotReady:
    return "it is disabled";
  case SystemCallError::kInvalid:
    return "it does not take that value";
  case SystemCallError::kPeerClosed:
  case SystemCallError::kCanceled:
    return "the window has gone";
  default:
    return "it failed with " + std::to_string(static_cast<long>(status));
  }
}

std::string titleOf(description::Action action) {
  switch (action) {
  case description::Action::Focus:
    return "Focus";
  case description::Action::Activate:
    return "Activate";
  case description::Action::Increment:
    return "Increment";
  case description::Action::Decrement:
    return "Decrement";
  case description::Action::Expand:
    return "Expand";
  case description::Action::Collapse:
    return "Collapse";
  }
  return {};
}

class Inspector {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Inspector &owner;
    explicit Work(Inspector &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

  // A node of the inspected window's tree as the outline shows it.
  struct Row {
    std::string path;
    unsigned depth = 0;
    ui::Disclosure disclosure = ui::Disclosure::None;
  };

public:
  Inspector(base::Executor &executor, bool smoke)
      : executor_(executor), smoke_(smoke), desktop_(executor),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()) {}

  int result = 0;

  base::Task start() {
    Work held(*this);
    auto opened = co_await host.window().open("Inspector");
    if (!running_) {
      co_return;
    }
    if (!opened) {
      fail("Could not open a window.");
      co_return;
    }
    if (!fonts_.open(appearance_.current())) {
      fail("Could not load the window's font.");
      co_return;
    }
    // Room for both panes and what is below them while it floats, as beside the window inspected.
    (void)co_await host.window().setSize(600, 340);
    if (!running_) {
      co_return;
    }
    appearance_.follow(executor_, [this] {
      if (running_) {
        fonts_.restyle(appearance_.current());
        host.invalidate();
      }
    });
    if (!host.start()) {
      co_return;
    }
    auto reached = co_await desktop_.open();
    if (!running_) {
      co_return;
    }
    if (reached != SystemCallError::kSuccess) {
      say("The windows could not be listed: " + why(reached) + ".");
      co_return;
    }
    executor_.spawn(followWindows());
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    ++inspection_;
    if (controls_) {
      controls_->stop();
    }
    desktop_.stop();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Inspector";
    options.padding = 0;
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    options.presented = [this] {
      if (smoke_) {
        stop();
      }
    };
    return options;
  }

  // Follows the compositor's list of windows, keeping the inspected one selected while it is
  // there.
  base::Task followWindows() {
    Work held(*this);
    uint32_t generation = 0;
    while (running_) {
      std::vector<automation::Window> listed;
      auto status = co_await desktop_.windows(listed, generation, &generation);
      if (!running_) {
        break;
      }
      if (status != SystemCallError::kSuccess) {
        say("The windows could not be listed: " + why(status) + ".");
        break;
      }
      windows_ = std::move(listed);
      std::optional<size_t> shown;
      for (size_t index = 0; index < windows_.size(); ++index) {
        if (windows_[index].identifier == inspected_) {
          shown = index;
        }
      }
      if (inspected_ && !shown) {
        forget();
        say("The window has closed.");
      }
      windowSelected_.set(shown);
      host.invalidate();
    }
  }

  // Starts reading the window the list's selection names, and stops reading the one before.
  void choose() {
    auto selected = windowSelected_.get();
    if (!selected || *selected >= windows_.size()) {
      return;
    }
    const auto &chosen = windows_[*selected];
    if (chosen.identifier == inspected_) {
      return;
    }
    forget();
    inspected_ = chosen.identifier;
    if (!chosen.automatable) {
      say(chosen.application + "'s window offers no controls.");
      return;
    }
    say("Reading " + chosen.application + "'s window.");
    executor_.spawn(follow(chosen.identifier, ++inspection_));
  }

  void forget() {
    ++inspection_;
    if (controls_) {
      controls_->stop();
      retired_.push_back(std::move(controls_));
    }
    // Each goes once its reader has ended and no coroutine holds it.
    std::erase_if(retired_, [](const std::shared_ptr<automation::Controls> &each) {
      return each.use_count() == 1 && each->finished();
    });
    if (inspected_ && highlighted_ && !highlighted_->empty()) {
      executor_.spawn(sendHighlight(inspected_, {}));
    }
    highlighted_.reset();
    inspected_ = 0;
    tree_ = {};
    rows_.clear();
    selectedPath_.clear();
    controlSelected_.set(std::nullopt);
  }

  // Reads a window's controls, and again after each change, until another is chosen.
  base::Task follow(uint32_t window, uint64_t inspection) {
    Work held(*this);
    base::Channel channel;
    auto status = co_await desktop_.automate(window, channel);
    if (!running_ || inspection != inspection_) {
      co_return;
    }
    if (status != SystemCallError::kSuccess) {
      say("The window's controls could not be reached: " + why(status) + ".");
      co_return;
    }
    // Shared with this coroutine, so a call it is waiting on outlives forget, which stops it.
    auto controls = std::make_shared<automation::Controls>(executor_, std::move(channel));
    controls_ = controls;
    auto timer = base::Timer::create();
    uint64_t generation = 0;
    bool first = true;
    while (running_ && inspection == inspection_) {
      description::Node tree;
      status = co_await controls->get("", tree, automation::kEveryLevel, &generation);
      if (!running_ || inspection != inspection_) {
        break;
      }
      if (status != SystemCallError::kSuccess) {
        say("The window's controls could not be read: " + why(status) + ".");
        break;
      }
      // Drawn only when something shown changed, so inspecting this window settles.
      if (first || !(tree == tree_)) {
        tree_ = std::move(tree);
        rebuild();
        if (first) {
          say(std::to_string(count(tree_)) + " controls.");
        }
        first = false;
        host.invalidate();
      }
      status = co_await controls->changed(generation, generation);
      if (status != SystemCallError::kSuccess || !running_ || inspection != inspection_) {
        break;
      }
      timer.setAfter(kRereadAfter);
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
  }

  static size_t count(const description::Node &node) {
    size_t total = 1;
    for (const auto &child : node.children) {
      total += count(child);
    }
    return total;
  }

  // The outline's rows from the tree, every node shown but those under a node closed, keeping the
  // selection on the same path, and the highlight on it.
  void rebuild() {
    rows_.clear();
    auto add = [&](auto &&self, const description::Node &node, unsigned depth) -> void {
      auto closed = closed_.contains(node.path);
      rows_.push_back({node.path, depth,
                       node.children.empty() ? ui::Disclosure::None
                       : closed              ? ui::Disclosure::Closed
                                             : ui::Disclosure::Open});
      if (!closed) {
        for (const auto &child : node.children) {
          self(self, child, depth + 1);
        }
      }
    };
    if (!tree_.path.empty()) {
      add(add, tree_, 0);
    }
    std::optional<size_t> selected;
    for (size_t index = 0; index < rows_.size(); ++index) {
      if (rows_[index].path == selectedPath_) {
        selected = index;
      }
    }
    if (!selected) {
      selectedPath_.clear();
    }
    controlSelected_.set(selected);
    highlightSelected();
  }

  const description::Node *selected() const {
    return selectedPath_.empty() ? nullptr : description::find(tree_, selectedPath_);
  }

  void selectControl() {
    auto index = controlSelected_.get();
    selectedPath_ = index && *index < rows_.size() ? rows_[*index].path : std::string();
    if (const auto *node = selected()) {
      value_.set(node->secret ? std::string() : node->value);
    }
    highlightSelected();
  }

  // Shows where the selected control is, over the inspected window, or nothing.
  void highlightSelected() {
    const auto *node = selected();
    highlight(node ? node->shown : description::Area{});
  }
  void highlight(description::Area area) {
    if (!inspected_ || (highlighted_ && *highlighted_ == area)) {
      return;
    }
    highlighted_ = area;
    executor_.spawn(sendHighlight(inspected_, area));
  }
  base::Task sendHighlight(uint32_t window, description::Area area) {
    Work held(*this);
    if (running_) {
      (void)co_await desktop_.highlight(window, area);
    }
  }

  // Asks the selected control for an action, or gives it the value field's text.
  void act(std::optional<description::Action> action) {
    const auto *node = selected();
    if (!node || !controls_) {
      return;
    }
    executor_.spawn(acting(controls_, node->path, action, value_.get()));
  }
  base::Task acting(std::shared_ptr<automation::Controls> controls, std::string path,
                    std::optional<description::Action> action, std::string value) {
    Work held(*this);
    auto status =
        action ? co_await controls->execute(path, *action) : co_await controls->set(path, value);
    if (!running_) {
      co_return;
    }
    auto what = action ? titleOf(*action) : "Set";
    say(status == SystemCallError::kSuccess ? what + " " + keyOf(path) + "."
                                            : what + " " + keyOf(path) + ": " + why(status) + ".");
  }

  ui::Element windowsTable() {
    ui::Table table;
    table.columns = {
        {"program", "Program"}, {"title", "Title"}, {"identifier", "#", ui::fixed(28), true}};
    table.count = windows_.size();
    table.row = [this](size_t index) {
      if (index >= windows_.size()) {
        return ui::TableRow{};
      }
      // A window's program alone, and anything else's with what it is, as "Shell (panel)".
      const auto &shown = windows_[index];
      auto program = shown.application.substr(shown.application.rfind('/') + 1);
      if (shown.kind != automation::Kind::Window) {
        program += " (" + std::string(automation::nameOf(shown.kind)) + ")";
      }
      return ui::TableRow{ui::Icon::None,
                          {program, shown.title, std::to_string(shown.identifier)},
                          0,
                          ui::Disclosure::None,
                          !shown.automatable};
    };
    table.selected = windowSelected_.bind();
    table.selectionChanged = {lifetime_.token(), [this] { choose(); }};
    auto result = ui::table("windows", std::move(table));
    result.label = "Windows";
    result.width = ui::fill(2);
    result.height = ui::fill();
    return result;
  }

  ui::Element controlsTable() {
    ui::Table table;
    table.columns = {{"control", "Control", ui::fill(2)},
                     {"role", "Role", ui::fixed(72)},
                     {"name", "Name"},
                     {"value", "Value"}};
    table.count = rows_.size();
    table.row = [this](size_t index) {
      if (index >= rows_.size()) {
        return ui::TableRow{};
      }
      const auto &row = rows_[index];
      const auto *node = description::find(tree_, row.path);
      if (!node) {
        return ui::TableRow{};
      }
      return ui::TableRow{
          ui::Icon::None,
          {keyOf(row.path), std::string(description::nameOf(node->role)), node->name, node->value},
          row.depth,
          row.disclosure,
          !node->enabled,
          row.path};
    };
    table.selected = controlSelected_.bind();
    table.outline = true;
    table.disclose = [this](size_t index, bool open) {
      if (index < rows_.size()) {
        if (open) {
          closed_.erase(rows_[index].path);
        } else {
          closed_.insert(rows_[index].path);
        }
        rebuild();
        host.invalidate();
      }
    };
    table.selectionChanged = {lifetime_.token(), [this] { selectControl(); }};
    table.contents = std::to_string(inspected_);
    auto result = ui::table("controls", std::move(table),
                            {lifetime_.token(), [this] { act(description::Action::Activate); }});
    result.label = "Controls";
    result.width = ui::fill(3);
    result.height = ui::fill();
    return result;
  }

  // What the selected control is, holds and takes, on three lines: its path and where it is, its
  // role, name, description and state, and its value with its range and options.
  std::vector<ui::Element> properties() {
    const auto *node = selected();
    std::vector<ui::Element> rows;
    auto line = [&](const char *key, const char *caption, std::string text) {
      rows.push_back(ui::labelled(key, ui::label(std::string(key) + "-caption", caption),
                                  {ui::label(std::string(key) + "-text", std::move(text))}));
    };
    if (!node) {
      line("path", "Path:", "");
      line("is", "Control:", "");
      line("holds", "Value:", "");
      return rows;
    }
    line("path", "Path:",
         node->path + "   " + (node->shown.empty() ? "out of view" : "at " + area(node->shown)));
    auto is = std::string(description::nameOf(node->role));
    if (!node->name.empty()) {
      is += " \"" + node->name + "\"";
    }
    if (!node->description.empty()) {
      is += " - " + node->description;
    }
    std::string state;
    auto add = [&](bool on, std::string_view word) {
      if (on) {
        state += (state.empty() ? "" : ", ") + std::string(word);
      }
    };
    add(node->checked != description::Checked::None,
        std::string("checked ") + std::string(description::nameOf(node->checked)));
    add(!node->enabled, "disabled");
    add(node->focused, "focused");
    add(node->pressed, "pressed");
    add(node->expanded, "expanded");
    add(node->secret, "secret");
    add(node->isDefault, "default");
    line("is", "Control:", state.empty() ? is : is + "   (" + state + ")");
    auto holds = node->value + (node->valueCut ? "..." : "");
    if (node->maximum > node->minimum) {
      holds += (holds.empty() ? "" : "  ") + number(node->current) + " of " +
               number(node->minimum) + " to " + number(node->maximum);
    }
    if (!node->options.empty()) {
      holds += "  (";
      for (size_t index = 0; index < node->options.size(); ++index) {
        holds += (index ? ", " : "") + node->options[index];
      }
      holds += ")";
    }
    line("holds", "Value:", holds);
    return rows;
  }

  ui::Element view() {
    auto token = lifetime_.token();
    auto panes = ui::row("panes", {windowsTable(), controlsTable()});
    panes.height = ui::fill();

    // The value field and Set, for a control that takes a value, and a button for each action.
    const auto *node = selected();
    auto field = ui::field("value", "Value", value_.bind(), {.compact = true});
    field.enabled = node && node->settable && node->enabled;
    field.action = {token, [this] { act(std::nullopt); }};
    std::vector<ui::Element> acting{std::move(field),
                                    ui::button("set", "Set", {token, [this] { act(std::nullopt); }},
                                               node && node->settable && node->enabled)};
    if (node) {
      for (auto action : node->actions) {
        acting.push_back(ui::button(std::string(description::nameOf(action)), titleOf(action),
                                    {token, [this, action] { act(action); }}, node->enabled));
      }
    }

    auto body = ui::column(
        "body",
        {std::move(panes), ui::grid("properties", properties()), ui::row("act", std::move(acting))},
        {.inset = 8});
    body.height = ui::fill();
    auto root = ui::column(
        "window", {std::move(body), ui::statusBar("status", {ui::label("message", message_)})},
        {.gap = 0});
    root.width = ui::fill();
    root.height = ui::fill();
    return root;
  }

  void say(std::string message) {
    message_ = std::move(message);
    host.invalidate();
  }

  void stopIfIdle() {
    if (!running_ && drained()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }

  base::Executor &executor_;
  bool smoke_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();

  automation::Desktop desktop_;
  std::vector<automation::Window> windows_;
  ui::State<std::optional<size_t>> windowSelected_{std::nullopt};

  // The window inspected, which inspection reads it, and its channel and controls.
  uint32_t inspected_ = 0;
  uint64_t inspection_ = 0;
  std::shared_ptr<automation::Controls> controls_;
  // Channels to windows no longer inspected, kept until their readers end.
  std::vector<std::shared_ptr<automation::Controls>> retired_;
  description::Node tree_;
  std::vector<Row> rows_;
  std::set<std::string> closed_;
  ui::State<std::optional<size_t>> controlSelected_{std::nullopt};
  std::string selectedPath_;
  std::optional<description::Area> highlighted_;
  ui::State<std::string> value_{""};
  std::string message_;

public:
  ui::WindowHost host;
};
} // namespace

// Inspector [--smoke]
int run(int argc, char **argv) {
  bool smoke = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      std::fprintf(stderr, "Usage: Inspector [--smoke]\n");
      return 1;
    }
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Inspector application(executor, smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Inspector did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop

int main(int argc, char **argv, char **) { return desktop::run(argc, argv); }
