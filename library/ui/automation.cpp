/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A window's controls served to programs outside it
 *   Desktop UI Library
 **********************************************************/
#include "automating.h"

#include <algorithm>
#include <automation.capnp.h>
#include <automation.rpc.h>
#include <automation/automation.h>
#include <base/rpc/server.h>
#include <optional>
#include <string_view>
#include <ui/control.h>
#include <utility>

namespace desktop::ui {
namespace {

// How much of one answer's 64 KB the nodes a read gives may take, by the estimate below, leaving
// the rest for what the estimate misses.
constexpr size_t kBudget = 40 * 1024;

// The first `limit` bytes of `value`, cut back to a character's end.
std::string_view cut(std::string_view value, size_t limit) {
  if (value.size() <= limit) {
    return value;
  }
  while (limit > 0 && (static_cast<unsigned char>(value[limit]) & 0xc0) == 0x80) {
    --limit;
  }
  return value.substr(0, limit);
}

// Text in a message: its bytes, a terminator and padding to a word, and a pointer.
size_t textCost(std::string_view text) { return (text.size() + 1 + 7) / 8 * 8 + 8; }

// A node's place in an answer: its semantics, and which of its children fit.
struct Planned {
  const Node *node = nullptr;
  Semantics semantics;
  std::vector<Planned> children;
};

// Plans the nodes an answer gives, in declaration order, until the budget runs out; from then on
// nothing more is given, so each node's children in the answer are the first of its own.
struct Planner {
  const Tree &tree;
  size_t spent = 0;
  bool exhausted = false;

  std::optional<Planned> plan(const Node &node, uint32_t depth, bool first) {
    Planned planned{&node, {}, {}};
    if (node.element.control) {
      planned.semantics = node.element.control->semantics(tree, node);
    }
    const auto &s = planned.semantics;
    // The node's struct, its two areas and its lists' headers, then its text.
    size_t cost = 256 + textCost(node.id) + textCost(s.name) + textCost(s.description) +
                  textCost(cut(s.value, automation::kMaximumValue)) + 8 * s.actions.size();
    for (const auto &option : s.options) {
      cost += textCost(option);
    }
    if (!first && (exhausted || spent + cost > kBudget)) {
      exhausted = true;
      return std::nullopt;
    }
    spent += cost;
    if (depth > 0) {
      for (const auto &child : node.children) {
        auto made = plan(child, depth - 1, false);
        if (!made) {
          break;
        }
        planned.children.push_back(std::move(*made));
      }
    }
    return planned;
  }
};

// The enumerations are declared in the same order on both sides.
template <typename To, typename From> To as(From value) {
  return static_cast<To>(static_cast<uint16_t>(value));
}

void write(::Automation::Area::Builder into, Rect area) {
  if (area.width <= 0 || area.height <= 0) {
    area = {};
  }
  into.setX(area.x);
  into.setY(area.y);
  into.setWidth(area.width);
  into.setHeight(area.height);
}

void write(const Planned &planned, ::Automation::Node::Builder into) {
  const auto &node = *planned.node;
  const auto &s = planned.semantics;
  into.setPath(node.id);
  into.setRole(as<::Automation::Role>(s.role));
  into.setName(s.name);
  into.setDescription(s.description);
  auto value = cut(s.value, automation::kMaximumValue);
  into.setValue(capnp::Text::Reader(value.data(), value.size()));
  into.setValueCut(value.size() < s.value.size());
  auto options = into.initOptions(static_cast<unsigned>(s.options.size()));
  for (unsigned index = 0; index < options.size(); ++index) {
    options.set(index, s.options[index]);
  }
  into.setMinimum(s.minimum);
  into.setMaximum(s.maximum);
  into.setCurrent(s.current);
  into.setChecked(s.checked
                      ? static_cast<::Automation::Checked>(static_cast<uint16_t>(*s.checked) + 1)
                      : ::Automation::Checked::NONE);
  into.setEnabled(s.enabled);
  into.setFocusable(s.focusable);
  into.setFocused(s.focused);
  into.setPressed(s.pressed);
  into.setExpanded(s.expanded);
  into.setSecret(s.secret);
  into.setIsDefault(s.isDefault);
  into.setSettable(s.settable);
  auto actions = into.initActions(static_cast<unsigned>(s.actions.size()));
  for (unsigned index = 0; index < actions.size(); ++index) {
    actions.set(index, as<::Automation::Action>(s.actions[index]));
  }
  write(into.initBounds(), node.bounds);
  write(into.initShown(), node.clip);
  into.setChildCount(static_cast<uint32_t>(node.children.size()));
  auto children = into.initChildren(static_cast<unsigned>(planned.children.size()));
  for (unsigned index = 0; index < children.size(); ++index) {
    write(planned.children[index], children[index]);
  }
}

} // namespace

// One program's channel to the controls.
struct WindowHost::Automating::Connection : public rpc::Automation::Service {
  explicit Connection(Automating &automating) : automating(automating) {}

  // Counts a call as the host's work, so draining the host waits for every call to end, those
  // waiting for a change included, which stop wakes.
  struct Call {
    WindowHost &host;
    explicit Call(WindowHost &host) : host(host) { ++host.work_; }
    ~Call() {
      --host.work_;
      host.checkIdle();
    }
  };

  // The node a call names: the root for an empty path. Fails the call and returns null if there is
  // none, or the host has stopped.
  template <typename Context> const Node *find(Context &context, std::string_view path) {
    auto &host = automating.host;
    if (!host.running_) {
      context.fail(SystemCallError::kCanceled);
      return nullptr;
    }
    const auto *node = path.empty() ? &host.tree_.root() : host.tree_.find(path);
    if (!node || !node->element.control) {
      context.fail(SystemCallError::kNotFound);
      return nullptr;
    }
    return node;
  }

  base::rpc::Handled get(GetContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    // A declaration applied since the last frame has not been laid out, so what it added has no
    // place yet; laying it out at the last size gives it one, which the next frame keeps.
    if (host.running_ && host.dirty_ && host.frames_ > 0) {
      host.tree_.relayout();
    }
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    Planner planner{host.tree_};
    auto planned = planner.plan(*node, context.params().getDepth(), true);
    write(*planned, context.results().initNode());
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled set(SetContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    auto semantics = node->element.control->semantics(host.tree_, *node);
    if (!semantics.enabled) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (!semantics.settable) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto value = context.params().getValue();
    // The node is found again by its own path, which names it whatever the call named.
    Id id = node->id;
    if (!host.tree_.set(id, {value.cStr(), value.size()})) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    host.automated();
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled execute(ExecuteContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto path = context.params().getPath();
    const auto *node = find(context, {path.cStr(), path.size()});
    if (!node) {
      co_return;
    }
    auto semantics = node->element.control->semantics(host.tree_, *node);
    auto act = as<Act>(context.params().getAction());
    if (!semantics.enabled) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (std::ranges::find(semantics.actions, act) == semantics.actions.end()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    // Whether it did anything, as a slider at its end does not, the call did what it asked. The
    // node is found again by its own path, which names it whatever the call named.
    Id id = node->id;
    (void)host.tree_.act(id, act);
    host.automated();
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled changed(ChangedContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    auto since = context.params().getSince();
    while (host.running_ && !ended && host.generation_ == since) {
      co_await automating.changes;
    }
    if (!host.running_ || ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  base::rpc::Handled settle(SettleContext context) override {
    Call call(automating.host);
    auto &host = automating.host;
    while (host.running_ && !ended && host.performing_ > 0) {
      co_await automating.settles;
    }
    if (!host.running_ || ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setGeneration(host.generation_);
    context.reply();
  }

  // The program closed its end: its waiting calls end.
  static void disconnected(void *state) {
    auto &connection = *static_cast<Connection *>(state);
    connection.ended = true;
    connection.automating.changes.notify();
    connection.automating.settles.notify();
  }

  Automating &automating;
  bool ended = false;

  // Destroyed before the service it calls into.
  std::unique_ptr<rpc::Automation::Server> server;
};

WindowHost::Automating::Automating(WindowHost &host)
    : host(host), changes(host.executor_), settles(host.executor_) {}

WindowHost::Automating::~Automating() = default;

void WindowHost::Automating::connect(base::Channel channel) {
  std::erase_if(connections, [](const std::unique_ptr<Connection> &connection) {
    return connection->server->finished() && connection->server->idle();
  });
  auto connection = std::make_unique<Connection>(*this);
  connection->server =
      std::make_unique<rpc::Automation::Server>(host.executor_, std::move(channel), *connection);
  connection->server->onEnded(Connection::disconnected, connection.get());
  connection->server->start();
  connections.push_back(std::move(connection));
}

void WindowHost::Automating::stop() {
  for (auto &connection : connections) {
    connection->ended = true;
    connection->server->close();
  }
  changes.notify();
  settles.notify();
}

base::Task WindowHost::offerAutomation() {
  struct Held {
    WindowHost &host;
    ~Held() {
      --host.work_;
      host.checkIdle();
    }
  } held{*this};
  while (running_) {
    auto channel = co_await window_.automation();
    // Refused, as the trusted window is, or stopped.
    if (!running_ || !channel.valid()) {
      break;
    }
    automating_->connect(std::move(channel));
  }
}

// What a program's call did to the tree is carried out as input's is: an edit it asked for, an
// overlay it opened or closed, text sent with Super+Shift+O, and the declaration rebuilt.
void WindowHost::automated() {
  if (!running_) {
    return;
  }
  edited();
  syncOverlay();
  plumbIfAsked();
  invalidate();
}
} // namespace desktop::ui
