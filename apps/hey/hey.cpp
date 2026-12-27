/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   hey
 *   Desktop Automation Utility
 **********************************************************/
#include <algorithm>
#include <automation/automation.h>
#include <base/executor.h>
#include <base/process.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <description/description.h>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Lists the windows, and reads, sets and activates a window's controls from the command line. See
// apps/hey/README.md.
namespace {

using namespace desktop;
using description::Action;
using description::Checked;
using description::Column;
using description::Node;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output,
          "usage: hey                                   list the windows\n"
          "       hey <window> [get] [<path> [<property>]]\n"
          "       hey <window> rows <path>\n"
          "       hey <window> lines <path>\n"
          "       hey <window> set <path> <value>\n"
          "       hey <window> execute <path> [<action>]\n"
          "       hey <window> sort <path> <column> [descending]\n"
          "       hey <window> dismiss\n"
          "       hey <window> wait [<path> <property> <value>]\n"
          "       hey <window> settle\n"
          "  A window is its number, its application or its title. A path names a control by its\n"
          "  keys, or by the last of them. Actions: focus, activate (the default), increment,\n"
          "  decrement, expand, collapse.\n");
  return status;
}

// What a refusal means, said of the control or window it was about.
void complain(SystemCallError status, std::string_view about, std::string_view value = {}) {
  auto subject = static_cast<int>(about.size());
  switch (status) {
  case SystemCallError::kAccessDenied:
    fprintf(stderr, "hey: permission denied; run it from the launcher's Run row\n");
    break;
  case SystemCallError::kNotFound:
    fprintf(stderr, "hey: nothing is named %.*s\n", subject, about.data());
    break;
  case SystemCallError::kNoCall:
    fprintf(stderr, "hey: %.*s does not do that\n", subject, about.data());
    break;
  case SystemCallError::kNotReady:
    fprintf(stderr, "hey: %.*s is disabled\n", subject, about.data());
    break;
  case SystemCallError::kInvalid:
    fprintf(stderr, "hey: %.*s does not take \"%.*s\"\n", subject, about.data(),
            static_cast<int>(value.size()), value.data());
    break;
  case SystemCallError::kPeerClosed:
  case SystemCallError::kCanceled:
    fprintf(stderr, "hey: the window has gone\n");
    break;
  default:
    fprintf(stderr, "hey: %.*s: failed with %ld\n", subject, about.data(),
            static_cast<long>(status));
    break;
  }
}

std::string number(float value) {
  char text[32];
  snprintf(text, sizeof text, "%g", static_cast<double>(value));
  return text;
}

std::string area(const description::Area &area) {
  return number(area.x) + " " + number(area.y) + " " + number(area.width) + " " +
         number(area.height);
}

// A node on one line: its path, role, name and value, the state it is in and what it does.
void show(const Node &node, int depth) {
  std::string line(static_cast<size_t>(depth) * 2, ' ');
  line += node.path;
  line += "  ";
  line += description::nameOf(node.role);
  if (!node.name.empty()) {
    line += " \"" + node.name + "\"";
  }
  if (node.image) {
    line += " " + std::to_string(node.image->width) + "x" + std::to_string(node.image->height);
  }
  if (node.lines) {
    // Its value is the first of them.
    line += " " + std::to_string(node.lines->count) + (node.lines->count == 1 ? " line" : " lines");
  } else if (!node.value.empty() || node.settable) {
    line += " = \"" + node.value + (node.valueCut ? "..." : "") + "\"";
  }
  if (node.maximum > node.minimum) {
    line +=
        " " + number(node.current) + " of " + number(node.minimum) + ".." + number(node.maximum);
  }
  std::vector<std::string_view> states;
  if (node.checked != Checked::None) {
    states.push_back(description::nameOf(node.checked));
  }
  if (!node.enabled) {
    states.push_back("disabled");
  }
  if (node.focused) {
    states.push_back("focused");
  }
  if (node.pressed) {
    states.push_back("pressed");
  }
  if (node.expanded) {
    states.push_back("expanded");
  }
  if (node.secret) {
    states.push_back("secret");
  }
  if (node.isDefault) {
    states.push_back("default");
  }
  if (node.heading) {
    states.push_back("heading");
  }
  if (node.shown.empty() && !node.bounds.empty()) {
    states.push_back("out of view");
  }
  if (!states.empty()) {
    line += " [";
    for (size_t index = 0; index < states.size(); ++index) {
      line += (index ? " " : "") + std::string(states[index]);
    }
    line += "]";
  }
  if (!node.actions.empty() || node.settable) {
    line += " {";
    bool first = true;
    if (node.settable) {
      line += "set";
      first = false;
    }
    for (auto action : node.actions) {
      line += (first ? "" : " ") + std::string(description::nameOf(action));
      first = false;
    }
    line += "}";
  }
  printf("%s\n", line.c_str());
  for (const auto &child : node.children) {
    show(child, depth + 1);
  }
}

// One property of a node, as text, or nothing for a property it has no such name for.
std::optional<std::string> property(const Node &node, std::string_view name) {
  auto yes = [](bool value) { return std::string(value ? "true" : "false"); };
  if (name == "path") {
    return node.path;
  }
  if (name == "role") {
    return std::string(description::nameOf(node.role));
  }
  if (name == "name") {
    return node.name;
  }
  if (name == "description") {
    return node.description;
  }
  if (name == "value") {
    return node.value;
  }
  if (name == "options") {
    std::string joined;
    for (const auto &option : node.options) {
      joined += (joined.empty() ? "" : "\n") + option;
    }
    return joined;
  }
  if (name == "minimum") {
    return number(node.minimum);
  }
  if (name == "maximum") {
    return number(node.maximum);
  }
  if (name == "current") {
    return number(node.current);
  }
  if (name == "checked") {
    return std::string(description::nameOf(node.checked));
  }
  if (name == "enabled") {
    return yes(node.enabled);
  }
  if (name == "focusable") {
    return yes(node.focusable);
  }
  if (name == "focused") {
    return yes(node.focused);
  }
  if (name == "pressed") {
    return yes(node.pressed);
  }
  if (name == "expanded") {
    return yes(node.expanded);
  }
  if (name == "secret") {
    return yes(node.secret);
  }
  if (name == "default") {
    return yes(node.isDefault);
  }
  if (name == "settable") {
    return yes(node.settable);
  }
  if (name == "heading") {
    return yes(node.heading);
  }
  if (name == "actions") {
    std::string joined;
    for (auto action : node.actions) {
      joined += (joined.empty() ? "" : " ") + std::string(description::nameOf(action));
    }
    return joined;
  }
  if (name == "columns") {
    std::string joined;
    for (const auto &column : node.table ? node.table->columns : std::vector<Column>()) {
      joined += (joined.empty() ? "" : "\n") + column.title;
    }
    return joined;
  }
  if (name == "order") {
    return !node.table || node.table->order.column.empty()
               ? std::string()
               : node.table->order.column + (node.table->order.descending ? " descending" : "");
  }
  if (name == "lines") {
    return std::to_string(node.lines ? node.lines->count : 0);
  }
  if (name == "bounds") {
    return area(node.bounds);
  }
  if (name == "shown") {
    return area(node.shown);
  }
  if (name == "children") {
    return std::to_string(node.childCount);
  }
  return std::nullopt;
}

void list(const std::vector<automation::Window> &windows) {
  for (const auto &window : windows) {
    std::string flags;
    auto flag = [&](bool on, const char *name) {
      if (on) {
        flags += flags.empty() ? " [" : " ";
        flags += name;
      }
    };
    flag(window.current, "current");
    flag(window.focused, "focused");
    flag(!window.shown, "hidden");
    flag(!window.automatable, "no controls");
    if (!flags.empty()) {
      flags += "]";
    }
    std::string owner = window.owner ? " of " + std::to_string(window.owner) : "";
    printf("%5u  %-7s  %-16s  \"%s\"%s%s\n", window.identifier,
           std::string(automation::nameOf(window.kind)).c_str(), window.application.c_str(),
           window.title.c_str(), owner.c_str(), flags.c_str());
  }
}

// The connections, which outlive the executor's run, as a client must until its reader ends.
struct Session {
  base::Executor executor;
  automation::Desktop desktop{executor};
  std::unique_ptr<automation::Controls> controls;
};

base::Task run(Session &session, std::vector<std::string> arguments, int &result) {
  struct Stop {
    base::Executor &executor;
    ~Stop() { executor.stop(); }
  } stop{session.executor};
  result = 1;

  auto &desktop = session.desktop;
  auto status = co_await desktop.open();
  if (status != SystemCallError::kSuccess) {
    complain(status, "the desktop");
    co_return;
  }
  std::vector<automation::Window> windows;
  status = co_await desktop.windows(windows);
  if (status != SystemCallError::kSuccess) {
    complain(status, "the windows");
    co_return;
  }
  if (arguments.empty()) {
    list(windows);
    result = 0;
    co_return;
  }

  const auto *window = automation::findWindow(windows, arguments[0]);
  if (!window) {
    fprintf(stderr, "hey: no window is named %s\n", arguments[0].c_str());
    co_return;
  }
  base::Channel channel;
  status = co_await desktop.automate(window->identifier, channel);
  if (status != SystemCallError::kSuccess) {
    if (status == SystemCallError::kNoCall) {
      fprintf(stderr, "hey: %s does not offer its controls\n", arguments[0].c_str());
    } else {
      complain(status, arguments[0]);
    }
    co_return;
  }
  session.controls = std::make_unique<automation::Controls>(session.executor, std::move(channel));
  auto &controls = *session.controls;

  std::string verb = arguments.size() > 1 ? arguments[1] : "get";
  std::vector<std::string> rest;
  if (arguments.size() > 1) {
    rest.assign(arguments.begin() + 2, arguments.end());
  }
  // "hey Settings apply" reads apply, as "hey Settings get apply" does.
  static constexpr std::string_view kVerbs[] = {"get",  "rows", "lines",   "set",   "execute",
                                                "sort", "wait", "dismiss", "settle"};
  if (std::ranges::find(kVerbs, verb) == std::end(kVerbs)) {
    rest.insert(rest.begin(), verb);
    verb = "get";
  }

  if (verb == "get") {
    if (rest.size() > 2) {
      result = usage(2);
      co_return;
    }
    std::string path = rest.empty() ? std::string() : rest[0];
    Node node;
    status = co_await controls.get(path, node, rest.size() == 2 ? 0 : automation::kEveryLevel);
    if (status != SystemCallError::kSuccess) {
      complain(status, path);
      co_return;
    }
    if (rest.size() == 2) {
      auto value = property(node, rest[1]);
      if (!value) {
        fprintf(stderr, "hey: a control has no property %s\n", rest[1].c_str());
        co_return;
      }
      printf("%s\n", value->c_str());
    } else {
      show(node, 0);
    }
    result = 0;
  } else if (verb == "rows") {
    if (rest.size() != 1) {
      result = usage(2);
      co_return;
    }
    description::Table table;
    status = co_await controls.rows(rest[0], table);
    if (status != SystemCallError::kSuccess) {
      complain(status, rest[0]);
      co_return;
    }
    printf("%s", description::textOf(table).c_str());
    result = 0;
  } else if (verb == "lines") {
    if (rest.size() != 1) {
      result = usage(2);
      co_return;
    }
    description::Lines lines;
    status = co_await controls.lines(rest[0], lines);
    if (status != SystemCallError::kSuccess) {
      complain(status, rest[0]);
      co_return;
    }
    for (const auto &line : lines.lines) {
      printf("%s\n", line.c_str());
    }
    result = 0;
  } else if (verb == "sort") {
    if (rest.size() < 2 || rest.size() > 3 || (rest.size() == 3 && rest[2] != "descending")) {
      result = usage(2);
      co_return;
    }
    // A column is named by its title, as the header shows it, or by its key.
    Node node;
    status = co_await controls.get(rest[0], node, 0);
    description::Order order{rest[1], rest.size() == 3};
    if (status == SystemCallError::kSuccess && node.table) {
      for (const auto &column : node.table->columns) {
        if (column.title == rest[1]) {
          order.column = column.key;
          break;
        }
      }
    }
    if (status == SystemCallError::kSuccess) {
      status = co_await controls.sort(rest[0], order);
    }
    if (status != SystemCallError::kSuccess) {
      complain(status, rest[0], rest[1]);
      co_return;
    }
    result = 0;
  } else if (verb == "dismiss") {
    if (!rest.empty()) {
      result = usage(2);
      co_return;
    }
    status = co_await controls.dismiss();
    if (status != SystemCallError::kSuccess) {
      complain(status, arguments[0]);
      co_return;
    }
    result = 0;
  } else if (verb == "set") {
    if (rest.size() != 2) {
      result = usage(2);
      co_return;
    }
    status = co_await controls.set(rest[0], rest[1]);
    if (status != SystemCallError::kSuccess) {
      complain(status, rest[0], rest[1]);
      co_return;
    }
    result = 0;
  } else if (verb == "execute") {
    if (rest.empty() || rest.size() > 2) {
      result = usage(2);
      co_return;
    }
    auto action = rest.size() == 2 ? description::actionNamed(rest[1]) : Action::Activate;
    if (!action) {
      fprintf(stderr, "hey: %s is not an action\n", rest[1].c_str());
      result = usage(2);
      co_return;
    }
    status = co_await controls.execute(rest[0], *action);
    if (status != SystemCallError::kSuccess) {
      complain(status, rest[0]);
      co_return;
    }
    result = 0;
  } else if (verb == "wait") {
    // The next change; or until a property reads as given, which may be at once.
    if (!rest.empty() && rest.size() != 3) {
      result = usage(2);
      co_return;
    }
    uint64_t generation = 0;
    Node node;
    status = co_await controls.get(rest.empty() ? std::string() : rest[0], node, 0, &generation);
    while (status == SystemCallError::kSuccess || status == SystemCallError::kNotFound) {
      if (!rest.empty() && status == SystemCallError::kSuccess) {
        auto value = property(node, rest[1]);
        if (!value) {
          fprintf(stderr, "hey: a control has no property %s\n", rest[1].c_str());
          co_return;
        }
        if (*value == rest[2]) {
          result = 0;
          co_return;
        }
      }
      status = co_await controls.changed(generation, generation);
      if (status != SystemCallError::kSuccess) {
        break;
      }
      if (rest.empty()) {
        result = 0;
        co_return;
      }
      status = co_await controls.get(rest[0], node, 0, &generation);
    }
    complain(status, rest.empty() ? arguments[0] : rest[0]);
  } else if (verb == "settle") {
    if (!rest.empty()) {
      result = usage(2);
      co_return;
    }
    status = co_await controls.settle();
    if (status != SystemCallError::kSuccess) {
      complain(status, arguments[0]);
      co_return;
    }
    result = 0;
  }
}

} // namespace

int main(int argc, char **argv, char **) {
  std::vector<std::string> arguments(argv + 1, argv + argc);
  if (!arguments.empty() && (arguments[0] == "-h" || arguments[0] == "--help")) {
    return usage(0);
  }
  Session session;
  int result = 1;
  session.executor.spawn(run(session, std::move(arguments), result));
  session.executor.run();
  session.desktop.stop();
  if (session.controls) {
    session.controls->stop();
  }
  session.executor.drain();
  return result;
}
