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
// what they say. AccessProbe checks that a program without the scope is refused (declared.cpp).
namespace desktop {
int useApplicationItems();

namespace {

class Recorder : public bar::Actions {
public:
  base::Async<bar::Form> activate(std::string entry) override {
    activated.push_back(std::move(entry));
    co_return bar::Form{};
  }

  std::vector<std::string> activated;
};

bar::State published() {
  bar::State state;
  state.shown = true;
  state.name = "Suite";
  state.tooltip = "The suite's item";
  state.icon.name = "suite";
  state.popup = bar::Popup::Menus;
  state.menus = {{"main",
                  {bar::Entry::action("refresh", "Refresh"),
                   bar::Entry::copying("address", "100.64.0.1", "100.64.0.1", "address"),
                   bar::Entry::linking("admin", "Admin Console", "https://example.com/admin")}}};
  return state;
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
    fail("the item handed over did not read as it was published, its copy and link entries "
         "included");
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
