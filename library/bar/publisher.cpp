/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Publishing a bar item
 *   Desktop Bar Library
 **********************************************************/
#include <algorithm>
#include <bar/publisher.h>
#include <bar/wire.h>
#include <baritem.rpc.h>
#include <cmath>

namespace desktop::bar {

Actions::~Actions() = default;

void Actions::opened(std::string) {}

void Actions::dismissed() {}

base::Async<Form> Actions::activate(std::string) { co_return Form{}; }

void Actions::setLevel(double) {}

void Actions::setToggle(std::string, bool) {}

void Actions::choose(std::string) {}

base::Async<Form> Actions::submit(std::string, std::vector<Value>) { co_return Form{}; }

namespace {

// Whether the state offers `entry` to activate: an enabled action among its menus' entries, a
// button of a time-critical status, or with an empty entry, an icon that acts when pressed.
bool offers(const State &state, const std::string &entry) {
  if (entry.empty()) {
    return state.popup == Popup::Action;
  }
  if (state.status.state == window::StatusState::kCritical &&
      std::ranges::contains(state.status.actions, entry, &window::StatusAction::id)) {
    return true;
  }
  auto offered = [&](const Entry &each) {
    return each.kind == Entry::Kind::Action && each.enabled && each.identifier == entry;
  };
  if (state.popup != Popup::Menus) {
    return false;
  }
  return std::ranges::any_of(
      state.menus, [&](const Menu &menu) { return std::ranges::any_of(menu.entries, offered); });
}

} // namespace

// One caller's connection, which is normally the Shell's.
struct Publisher::Connection : public rpc::BarItem::Service {
  explicit Connection(Publisher &publisher) : publisher(publisher) {}

  base::rpc::Handled state(StateContext context) override {
    auto since = context.params().getSince();
    if (since == publisher.generation_ && !ended) {
      if (waiting) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waiting = true;
      while (!ended && since == publisher.generation_) {
        co_await publisher.changes_;
      }
      waiting = false;
    }
    if (ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    write(publisher.state_, context.results().initState());
    context.results().setGeneration(publisher.generation_);
    context.reply();
  }

  base::rpc::Handled opened(OpenedContext context) override {
    publisher.seen();
    publisher.actions_.opened(context.params().getMenu().cStr());
    context.reply();
    co_return;
  }

  base::rpc::Handled activate(ActivateContext context) override {
    std::string entry = context.params().getEntry().cStr();
    if (!offers(publisher.state_, entry)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (entry.empty()) {
      publisher.seen();
    }
    auto form = co_await publisher.actions_.activate(std::move(entry));
    write(form, context.results().initForm());
    context.reply();
  }

  base::rpc::Handled setLevel(SetLevelContext context) override {
    const auto &state = publisher.state_;
    auto value = context.params().getValue();
    if (state.popup != Popup::Level) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!std::isfinite(value)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    publisher.actions_.setLevel(std::clamp(value, state.level.minimum, state.level.maximum));
    context.reply();
  }

  base::rpc::Handled setToggle(SetToggleContext context) override {
    const auto &state = publisher.state_;
    std::string toggle = context.params().getToggle().cStr();
    auto offered = state.popup == Popup::Level &&
                   std::ranges::any_of(state.level.toggles, [&](const Toggle &each) {
                     return each.enabled && each.identifier == toggle;
                   });
    if (!offered) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    publisher.actions_.setToggle(std::move(toggle), context.params().getOn());
    context.reply();
  }

  base::rpc::Handled choose(ChooseContext context) override {
    const auto &state = publisher.state_;
    std::string choice = context.params().getChoice().cStr();
    auto offered = state.popup == Popup::Level &&
                   std::ranges::any_of(state.level.choices, [&](const Choice &each) {
                     return each.enabled && each.identifier == choice;
                   });
    if (!offered) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    publisher.actions_.choose(std::move(choice));
    context.reply();
  }

  base::rpc::Handled submit(SubmitContext context) override {
    auto form = co_await publisher.actions_.submit(context.params().getForm().cStr(),
                                                   read(context.params().getValues()));
    write(form, context.results().initForm());
    context.reply();
  }

  base::rpc::Handled dismissed(DismissedContext context) override {
    const auto &status = publisher.state_.status;
    if (status.state != window::StatusState::kCritical ||
        status.line != context.params().getLine().cStr()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    publisher.settle();
    publisher.actions_.dismissed();
    context.reply();
  }

  // Posted, so that what `ended` does, such as connecting again, runs after the server's callback.
  static void disconnected(void *state) {
    auto &connection = *static_cast<Connection *>(state);
    connection.ended = true;
    connection.publisher.changes_.notify();
    if (connection.closed) {
      connection.publisher.executor_.post(std::move(connection.closed));
    }
  }

  Publisher &publisher;
  std::function<void()> closed;
  bool ended = false;
  bool waiting = false;

  // Destroyed before the service it calls into.
  std::unique_ptr<rpc::BarItem::Server> server;
};

Publisher::Publisher(base::Executor &executor, Actions &actions)
    : executor_(executor), actions_(actions), changes_(executor) {}

Publisher::~Publisher() = default;

void Publisher::connect(base::Channel client, std::function<void()> ended) {
  reap();
  auto connection = std::make_unique<Connection>(*this);
  connection->closed = std::move(ended);
  connection->server =
      std::make_unique<rpc::BarItem::Server>(executor_, std::move(client), *connection);
  connection->server->onEnded(Connection::disconnected, connection.get());
  connection->server->start();
  connections_.push_back(std::move(connection));
}

void Publisher::disconnect() {
  for (auto &connection : connections_) {
    connection->ended = true;
    connection->closed = {};
    connection->server->close();
  }
  changes_.notify();
}

bool Publisher::idle() {
  reap();
  return connections_.empty();
}

void Publisher::publish(State state) {
  state.announced = state_.announced;
  if (state.status == settled_) {
    state.status = {};
  } else {
    settled_ = {};
  }
  if (state == state_) {
    return;
  }
  state_ = std::move(state);
  changed();
}

void Publisher::announce() {
  ++state_.announced;
  changed();
}

void Publisher::seen() {
  if (window::endsOnceSeen(state_.status.state)) {
    settle();
  }
}

void Publisher::settle() {
  settled_ = std::exchange(state_.status, {});
  changed();
}

void Publisher::changed() {
  // Zero reads the current state, so the generation never takes it.
  if (++generation_ == 0) {
    generation_ = 1;
  }
  changes_.notify();
}

bool Publisher::watched() const {
  return std::ranges::any_of(connections_,
                             [](const std::unique_ptr<Connection> &each) { return !each->ended; });
}

// Connections that have gone, with no call still being answered.
void Publisher::reap() {
  std::erase_if(connections_, [](const std::unique_ptr<Connection> &connection) {
    return connection->server->finished() && connection->server->idle();
  });
}

} // namespace desktop::bar
