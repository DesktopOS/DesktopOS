/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reaching windows' controls from outside them
 *   Desktop Automation Library
 **********************************************************/
#include <algorithm>
#include <automation.capnp.h>
#include <automation.rpc.h>
#include <automation/automation.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <charconv>
#include <cmath>
#include <window.capnp.h>
#include <window.rpc.h>

namespace desktop::automation {
namespace {

// The enumerations are declared in the same order on both sides.
template <typename To, typename From> To as(From value) {
  return static_cast<To>(static_cast<uint16_t>(value));
}

constexpr std::string_view kRoles[] = {
    "row",       "column",      "grid",   "scroll",   "list",        "table",
    "label",     "textField",   "button", "checkbox", "radioButton", "icon",
    "comboBox",  "colorPicker", "slider", "spinBox",  "menu",        "menuItem",
    "separator", "statusBar",   "tabs",   "graph",    "meter",       "splitter"};
constexpr std::string_view kActions[] = {"focus",     "activate", "increment",
                                         "decrement", "expand",   "collapse"};
constexpr std::string_view kChecked[] = {"none", "off", "on", "mixed"};
constexpr std::string_view kKinds[] = {"window", "dialog", "panel",  "popup",
                                       "menu",   "hud",    "overlay"};

template <size_t count> std::string_view named(const std::string_view (&names)[count], size_t at) {
  return at < count ? names[at] : std::string_view("unknown");
}

Area readArea(::Automation::Area::Reader from) {
  return {from.getX(), from.getY(), from.getWidth(), from.getHeight()};
}

void readNode(::Automation::Node::Reader from, Node &into) {
  into.path = from.getPath().cStr();
  into.role = as<Role>(from.getRole());
  into.name = from.getName().cStr();
  into.description = from.getDescription().cStr();
  into.value = from.getValue().cStr();
  into.valueCut = from.getValueCut();
  into.options.clear();
  for (auto option : from.getOptions()) {
    into.options.emplace_back(option.cStr());
  }
  into.minimum = from.getMinimum();
  into.maximum = from.getMaximum();
  into.current = from.getCurrent();
  into.checked = as<Checked>(from.getChecked());
  into.enabled = from.getEnabled();
  into.focusable = from.getFocusable();
  into.focused = from.getFocused();
  into.pressed = from.getPressed();
  into.expanded = from.getExpanded();
  into.secret = from.getSecret();
  into.isDefault = from.getIsDefault();
  into.settable = from.getSettable();
  into.actions.clear();
  for (auto action : from.getActions()) {
    into.actions.push_back(as<Action>(action));
  }
  into.bounds = readArea(from.getBounds());
  into.shown = readArea(from.getShown());
  into.childCount = from.getChildCount();
  auto children = from.getChildren();
  into.children.resize(children.size());
  for (unsigned index = 0; index < children.size(); ++index) {
    readNode(children[index], into.children[index]);
  }
}

bool same(char a, char b) {
  auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  return lower(a) == lower(b);
}
bool sameText(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same);
}

} // namespace

std::string_view nameOf(Role role) { return named(kRoles, static_cast<size_t>(role)); }
std::string_view nameOf(Action action) { return named(kActions, static_cast<size_t>(action)); }
std::string_view nameOf(Checked checked) { return named(kChecked, static_cast<size_t>(checked)); }
std::string_view nameOf(Kind kind) { return named(kKinds, static_cast<size_t>(kind)); }

std::optional<Action> actionNamed(std::string_view name) {
  for (size_t index = 0; index < std::size(kActions); ++index) {
    if (sameText(kActions[index], name)) {
      return static_cast<Action>(index);
    }
  }
  return std::nullopt;
}

const Node *find(const Node &root, std::string_view path) {
  if (path.empty()) {
    return &root;
  }
  const Node *ending = nullptr;
  auto search = [&](auto &&self, const Node &node) -> const Node * {
    if (node.path == path) {
      return &node;
    }
    if (!ending && node.path.size() > path.size() && node.path.ends_with(path) &&
        node.path[node.path.size() - path.size() - 1] == '/') {
      ending = &node;
    }
    for (const auto &child : node.children) {
      if (const auto *found = self(self, child)) {
        return found;
      }
    }
    return nullptr;
  };
  const auto *exact = search(search, root);
  return exact ? exact : ending;
}

const Window *findWindow(const std::vector<Window> &windows, std::string_view name) {
  uint32_t identifier = 0;
  auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), identifier);
  if (error == std::errc() && end == name.data() + name.size()) {
    auto found = std::ranges::find(windows, identifier, &Window::identifier);
    return found == windows.end() ? nullptr : &*found;
  }
  const Window *best = nullptr;
  auto rank = [](const Window &window) {
    return (window.current ? 8 : 0) + (window.focused ? 4 : 0) + (window.automatable ? 2 : 0) +
           (window.kind == Kind::Window ? 1 : 0);
  };
  for (const auto &window : windows) {
    if (!sameText(window.application, name) && !sameText(window.title, name)) {
      continue;
    }
    if (!best || rank(window) > rank(*best)) {
      best = &window;
    }
  }
  return best;
}

struct Desktop::State {
  explicit State(base::Executor &executor, base::Channel channel)
      : transport(executor, std::move(channel), rpc::Compositor::kInterfaceId),
        compositor(transport) {
    transport.start();
  }
  base::rpc::Client transport;
  rpc::Compositor::Client compositor;
};

Desktop::Desktop(base::Executor &executor) : executor_(executor) {}
Desktop::~Desktop() = default;

base::Async<bool> Desktop::open() {
  if (state_) {
    co_return true;
  }
  auto opened = co_await base::openService(executor_, "windows");
  if (!opened.ok()) {
    co_return false;
  }
  state_ = std::make_unique<State>(executor_, opened.handles.service.take());
  co_return true;
}

base::Async<SystemCallError> Desktop::windows(std::vector<Window> &into, uint32_t since,
                                              uint32_t *generation) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.windowsRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  into.clear();
  for (auto listed : answered.results().getWindows()) {
    into.push_back({listed.getIdentifier(), as<Kind>(listed.getKind()), listed.getOwner(),
                    listed.getApplication().cStr(), listed.getTitle().cStr(),
                    listed.getAutomatable(), listed.getFocused(), listed.getCurrent(),
                    listed.getShown()});
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Desktop::automate(uint32_t window, base::Channel &into) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.automateRequest();
  request.setWindow(window);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  into = answered.handles.automation.take();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Desktop::highlight(uint32_t window, Area area) {
  if (!state_) {
    co_return SystemCallError::kNotReady;
  }
  auto request = state_->compositor.highlightRequest();
  request.setWindow(window);
  if (!area.empty()) {
    auto left = std::max(0.0f, std::floor(area.x));
    auto top = std::max(0.0f, std::floor(area.y));
    request.setX(static_cast<uint32_t>(left));
    request.setY(static_cast<uint32_t>(top));
    request.setWidth(static_cast<uint32_t>(std::ceil(area.x + area.width) - left));
    request.setHeight(static_cast<uint32_t>(std::ceil(area.y + area.height) - top));
  }
  auto answered = co_await request.send();
  co_return answered.ok() ? SystemCallError::kSuccess : answered.status();
}

void Desktop::stop() {
  if (state_) {
    state_->transport.stop();
  }
}

bool Desktop::finished() const { return !state_ || state_->transport.finished(); }

struct Controls::State {
  State(base::Executor &executor, base::Channel channel)
      : transport(executor, std::move(channel), rpc::Automation::kInterfaceId),
        controls(transport) {
    transport.start();
  }
  base::rpc::Client transport;
  rpc::Automation::Client controls;
};

Controls::Controls(base::Executor &executor, base::Channel channel)
    : state_(std::make_unique<State>(executor, std::move(channel))) {}
Controls::~Controls() = default;

base::Async<SystemCallError> Controls::fetch(std::string path, Node &into, uint32_t depth,
                                             uint64_t &generation) {
  auto request = state_->controls.getRequest();
  request.setPath(path);
  request.setDepth(depth);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  readNode(answered.results().getNode(), into);
  generation = answered.results().getGeneration();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::get(std::string_view path, Node &into, uint32_t depth,
                                           uint64_t *generation) {
  constexpr int kAttempts = 4;
  std::string asked(path);
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    uint64_t first = 0;
    auto status = co_await fetch(asked, into, depth, first);
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    // Each node an answer gave fewer children than it has is read again, to the depth left at it.
    struct Short {
      Node *node;
      uint32_t depth;
    };
    std::vector<Short> pending;
    auto collect = [&](auto &&self, Node &node, uint32_t left) -> void {
      if (left == 0) {
        return;
      }
      if (node.children.size() < node.childCount) {
        pending.push_back({&node, left});
        return;
      }
      for (auto &child : node.children) {
        self(self, child, left == kEveryLevel ? left : left - 1);
      }
    };
    collect(collect, into, depth);
    bool changed = false;
    while (!pending.empty() && !changed) {
      auto next = pending.back();
      pending.pop_back();
      uint64_t again = 0;
      Node whole;
      status = co_await fetch(next.node->path, whole, next.depth, again);
      if (status != SystemCallError::kSuccess && status != SystemCallError::kNotFound) {
        co_return status;
      }
      if (status == SystemCallError::kNotFound || again != first) {
        changed = true;
        break;
      }
      *next.node = std::move(whole);
      collect(collect, *next.node, next.depth);
    }
    if (!changed) {
      if (generation) {
        *generation = first;
      }
      co_return SystemCallError::kSuccess;
    }
  }
  co_return SystemCallError::kBusy;
}

base::Async<SystemCallError> Controls::set(std::string_view path, std::string_view value,
                                           uint64_t *generation) {
  auto request = state_->controls.setRequest();
  request.setPath(capnp::Text::Reader(path.data(), path.size()));
  request.setValue(capnp::Text::Reader(value.data(), value.size()));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::execute(std::string_view path, Action action,
                                               uint64_t *generation) {
  auto request = state_->controls.executeRequest();
  request.setPath(capnp::Text::Reader(path.data(), path.size()));
  request.setAction(as<::Automation::Action>(action));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::changed(uint64_t since, uint64_t &generation) {
  auto request = state_->controls.changedRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  generation = answered.results().getGeneration();
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Controls::settle(uint64_t *generation) {
  auto answered = co_await state_->controls.settleRequest().send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  if (generation) {
    *generation = answered.results().getGeneration();
  }
  co_return SystemCallError::kSuccess;
}

void Controls::stop() { state_->transport.stop(); }

bool Controls::finished() const { return state_->transport.finished(); }
} // namespace desktop::automation
