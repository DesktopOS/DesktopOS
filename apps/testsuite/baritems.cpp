/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Items applications put on the bar
 *   Desktop Test Suite
 **********************************************************/
#include <bar/publisher.h>
#include <bar/wire.h>
#include <baritem.rpc.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <string>
#include <vector>
#include <window.rpc.h>

// Items applications put on the bar (library/bar/README.md#items-of-applications): the suite, which
// declares windows:bar, hands the compositor an item it publishes, takes it back with
// Compositor.nextBarItem as the Shell does, and follows it. Its entries that copy and open a link
// arrive as they were published, and the publisher refuses to activate them, since the Shell does
// what they say. Its statuses end as they are seen and dismissed (services/status.md). AccessProbe
// checks that a program without the scope is refused (declared.cpp).
namespace desktop {
int useApplicationItems();

namespace {

class Recorder : public bar::Actions {
public:
  base::Async<bar::Form> activate(std::string entry) override {
    activated.push_back(std::move(entry));
    co_return bar::Form{};
  }
  void dismissed() override { ++dismissals; }

  std::vector<std::string> activated;
  unsigned dismissals = 0;
};

bar::State published() {
  bar::State state;
  state.shown = true;
  state.name = "Suite";
  state.tooltip = "The suite's item";
  state.icon.name = "suite";
  state.icon.side = bar::kMaximumPicture;
  state.icon.pixels.assign(size_t{bar::kMaximumPicture} * bar::kMaximumPicture * 4, 0x80);
  state.popup = bar::Popup::Menus;
  state.menus = {{"main",
                  {bar::Entry::action("refresh", "Refresh"),
                   bar::Entry::copying("address", "100.64.0.1", "100.64.0.1", "address"),
                   bar::Entry::linking("admin", "Admin Console", "https://example.com/admin")}}};
  return state;
}

// What the item says it is doing, as the Shell reads it.
base::Async<window::Status> status(rpc::BarItem::Client &item) {
  auto answered = co_await item.stateRequest().send();
  co_return answered.ok() ? bar::read(answered.results().getState()).status : window::Status{};
}

base::Async<SystemCallError> dismiss(rpc::BarItem::Client &item, const char *line) {
  auto request = item.dismissedRequest();
  request.setLine(line);
  auto dismissed = co_await request.send();
  co_return dismissed.status();
}

base::Async<SystemCallError> activate(rpc::BarItem::Client &item, const char *entry) {
  auto request = item.activateRequest();
  request.setEntry(entry);
  auto activated = co_await request.send();
  co_return activated.status();
}

base::Task check(base::Executor &executor, bar::Publisher &publisher, Recorder &recorder,
                 int &failures) {
  auto fail = [&](const char *what) {
    base::logError("Application items: %s.", what);
    ++failures;
  };
  auto opened = co_await base::openService(executor, "windows");
  if (!opened.ok()) {
    fail("the compositor could not be opened");
    executor.stop();
    co_return;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  transport.start();

  auto pair = base::Channel::create();
  publisher.connect(std::move(pair.first));
  auto add = compositor.addBarItemRequest();
  add.handles.item = std::move(pair.second);
  // The suite keeps no such entry, so the item is for the suite.
  add.setEntry("none");
  auto added = co_await add.send();
  if (!added.ok()) {
    base::logError("Application items: putting an item on the bar failed with %ld.",
                   static_cast<long>(added.status()));
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  // Taken as the Shell takes it. One a probe put there earlier, which has ended, comes first.
  base::Channel taken;
  for (int tries = 0; tries < 17 && !taken.valid(); ++tries) {
    auto next = co_await compositor.nextBarItemRequest().send();
    if (!next.ok()) {
      base::logError("Application items: taking an item failed with %ld.",
                     static_cast<long>(next.status()));
      break;
    }
    auto channel = next.handles.item.take();
    if (std::string(next.results().getApplication().cStr()) == "TestSuite") {
      taken = std::move(channel);
      if (!next.results().getSession()) {
        fail("the suite's item did not name the suite's session");
      }
      if (!next.results().getInterrupts()) {
        fail("the suite's item may not interrupt, though the suite may");
      }
    }
  }
  if (!taken.valid()) {
    fail("the compositor did not hand over the suite's item as the suite's");
    transport.stop();
    executor.stop();
    co_return;
  }

  base::rpc::Client itemTransport(executor, std::move(taken), rpc::BarItem::kInterfaceId);
  rpc::BarItem::Client item(itemTransport);
  itemTransport.start();
  auto request = item.stateRequest();
  request.setSince(0);
  auto answered = co_await request.send();
  if (!answered.ok() || !(bar::read(answered.results().getState()) == publisher.state())) {
    fail("the item handed over did not read as it was published, its picture and its copy and "
         "link entries included");
  }

  if ((co_await activate(item, "refresh")) != SystemCallError::kSuccess ||
      recorder.activated != std::vector<std::string>{"refresh"}) {
    fail("an action of the item handed over did not reach it");
  }
  if ((co_await activate(item, "address")) != SystemCallError::kNotFound ||
      (co_await activate(item, "admin")) != SystemCallError::kNotFound ||
      recorder.activated.size() != 1) {
    fail("an entry that copies or opens a link was activated");
  }

  // A status that waits to be seen ends once the item's menu has been open, and is not shown again
  // until the item has said something else.
  using window::StatusState;
  auto state = published();
  state.status = {StatusState::kFailed, "It failed", std::nullopt};
  publisher.publish(state);
  if ((co_await status(item)) != state.status) {
    fail("the item's status did not read as it was published");
  }
  auto opening = item.openedRequest();
  opening.setMenu("main");
  if (!(co_await opening.send()).ok() || (co_await status(item)).state != StatusState::kNone) {
    fail("opening the item's menu left its status");
  }
  publisher.publish(state);
  if ((co_await status(item)).state != StatusState::kNone) {
    fail("a status that was seen came back when it was published again");
  }
  publisher.publish(published());
  publisher.publish(state);
  if ((co_await status(item)).state != StatusState::kFailed) {
    fail("a status said anew was not shown");
  }

  // The buttons of a time-critical one reach the item, and it stays until it is dismissed.
  state.status = {StatusState::kCritical, "Sign in again", std::nullopt};
  state.status.actions = {{"sign-in", "Sign In"}};
  publisher.publish(state);
  if ((co_await activate(item, "sign-in")) != SystemCallError::kSuccess ||
      recorder.activated.back() != "sign-in" ||
      (co_await status(item)).state != StatusState::kCritical) {
    fail("a button of the item's status did not reach it");
  }
  if ((co_await dismiss(item, "It failed")) != SystemCallError::kNotFound) {
    fail("a status the item no longer has was dismissed");
  }
  if ((co_await dismiss(item, "Sign in again")) != SystemCallError::kSuccess ||
      recorder.dismissals != 1 || (co_await status(item)).state != StatusState::kNone ||
      (co_await activate(item, "sign-in")) != SystemCallError::kNotFound) {
    fail("dismissing the item's status did not end it");
  }

  itemTransport.stop();
  transport.stop();
  executor.stop();
}

} // namespace

int useApplicationItems() {
  base::Executor executor;
  Recorder recorder;
  bar::Publisher publisher(executor, recorder);
  publisher.publish(published());
  int failures = 0;
  executor.spawn(check(executor, publisher, recorder, failures));
  executor.run();
  return failures;
}

} // namespace desktop
