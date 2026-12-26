/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What windows say they are doing
 *   Desktop Test Suite
 **********************************************************/
#include "../../library/window/status.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <optional>
#include <string>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

// Window.setStatus, and Compositor.statuses and showStatus, which the Shell follows and answers
// them with. See services/status.md.
namespace desktop {
int useStatus();

namespace {

using window::Input;
using window::Status;
using window::StatusState;

struct Listed {
  uint32_t window = 0;
  std::string title;
  uint32_t workspace = 0;
  bool shown = false;
  uint64_t serial = 0;
  Status status;
};

struct Listing {
  std::vector<Listed> statuses;
  uint32_t generation = 0;

  const Listed *titled(const std::string &title) const {
    for (const auto &each : statuses) {
      if (each.title == title) {
        return &each;
      }
    }
    return nullptr;
  }
};

base::Async<std::optional<Listing>> list(rpc::Compositor::Client &compositor, uint32_t since = 0) {
  auto request = compositor.statusesRequest();
  request.setSince(since);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return std::nullopt;
  }
  Listing listing;
  listing.generation = answer.results().getGeneration();
  for (auto each : answer.results().getStatuses()) {
    listing.statuses.push_back({each.getWindow(), each.getTitle().cStr(), each.getWorkspace(),
                                each.getShown(), each.getSerial(), window::read(each.getStatus())});
  }
  co_return listing;
}

base::Async<SystemCallError> show(rpc::Compositor::Client &compositor, uint32_t window,
                                  uint64_t serial, ::StatusAnswer answer, const char *action = "") {
  auto request = compositor.showStatusRequest();
  request.setWindow(window);
  request.setSerial(serial);
  request.setAnswer(answer);
  request.setAction(action);
  co_return (co_await request.send()).status();
}

// Reads input until each of `kinds` has arrived, in that order, giving up after a few batches.
base::Async<bool> hears(window::Window &window, std::vector<Input> kinds) {
  std::vector<window::Event> events;
  size_t heard = 0;
  for (int batch = 0; batch < 8 && heard < kinds.size(); ++batch) {
    if (!co_await window.input(events)) {
      co_return false;
    }
    for (const auto &event : events) {
      if (heard < kinds.size() && event.kind == kinds[heard]) {
        ++heard;
      }
    }
  }
  co_return heard == kinds.size();
}

// Reads input until the program hears what a person did with its time-critical status, giving up
// after a few batches: the button they pressed, or an empty name if they dismissed it.
base::Async<std::optional<std::string>> answered(window::Window &window) {
  std::vector<window::Event> events;
  for (int batch = 0; batch < 8; ++batch) {
    if (!co_await window.input(events)) {
      break;
    }
    for (const auto &event : events) {
      if (event.kind == Input::kStatusAction) {
        co_return event.command;
      }
    }
  }
  co_return std::nullopt;
}

Status said(StatusState state, std::string line) {
  Status status;
  status.state = state;
  status.line = std::move(line);
  return status;
}

// What the desktop has to ask a person for a program waits for them at `window`, which says so in
// place of its own status until they are there or what asks goes.
base::Async<int> asks(base::Executor &executor, rpc::Compositor::Client &compositor,
                      window::Window &window, const std::string &title) {
  int failures = 0;
  auto fail = [&](const char *what) {
    base::logError("Window status: %s.", what);
    ++failures;
  };
  const auto own = said(StatusState::kWorking, "Building");
  const auto asked = said(StatusState::kWaiting, "Change 2 settings?");
  (void)co_await window.setStatus(own);
  for (auto stays : {false, true}) {
    auto opened = co_await base::openService(executor, "windows");
    if (!opened.ok()) {
      fail("the compositor could not be opened again");
      co_return failures;
    }
    base::rpc::Client transport(executor, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client asking(transport);
    transport.start();
    auto request = asking.attendRequest();
    request.setApplication("TestSuite");
    request.setLine(asked.line.c_str());
    auto waiting = request.send();
    auto shows = [&](const Status &wanted) -> base::Async<const Listed *> {
      static Listing seen;
      for (uint32_t since = 0; auto listing = co_await list(compositor, since);
           since = listing->generation) {
        seen = *listing;
        const auto *listed = seen.titled(title);
        if (listed && (listed->status == wanted)) {
          co_return listed;
        }
      }
      co_return nullptr;
    };
    const auto *listed = co_await shows(asked);
    if (!listed) {
      fail("a window the desktop asks something at did not say so");
    } else if (stays) {
      if (co_await show(compositor, listed->window, listed->serial, ::StatusAnswer::SHOW) !=
          SystemCallError::kSuccess) {
        fail("what the desktop asks could not be gone to");
      }
      auto answer = co_await waiting;
      if (!answer.ok() || !answer.results().getWindow()) {
        fail("a person at the window was not told of");
      }
    } else {
      transport.close();
      (void)co_await waiting;
    }
    if (!co_await shows(own)) {
      fail("a window's own status did not come back");
    }
    transport.stop();
  }
  (void)co_await window.setStatus(said(StatusState::kNone, ""));
  co_return failures;
}

base::Task check(base::Executor &executor, window::Window &first, window::Window &second,
                 int &failures) {
  auto fail = [&](const char *what) {
    base::logError("Window status: %s.", what);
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
  const std::string title = "Status window";
  if (!co_await first.open(title.c_str()) || !co_await hears(first, {Input::kFocused})) {
    fail("the window did not open with focus");
    transport.stop();
    executor.stop();
    co_return;
  }

  // The window with the focus is being looked at, so there is nothing new to say there, but it can
  // still wait for a person.
  if (co_await first.setStatus(said(StatusState::kNew, "Built")) != StatusState::kNone) {
    fail("the focused window became new");
  }
  if (co_await first.setStatus(said(StatusState::kWaiting, "Overwrite it?")) !=
      StatusState::kWaiting) {
    fail("the focused window could not wait for a person");
  }
  auto listing = co_await list(compositor);
  const auto *listed = listing ? listing->titled(title) : nullptr;
  if (!listed || listed->status.state != StatusState::kWaiting ||
      listed->status.line != "Overwrite it?" || !listed->shown || !listed->workspace) {
    fail("a waiting window was not listed as it is");
  }
  if (!listed) {
    transport.stop();
    executor.stop();
    co_return;
  }
  auto window = listed->window;

  // Waiting outlasts another window taking the focus and the window getting it back, until its
  // program says otherwise, which answers a call waiting for a change.
  if (!co_await second.open("Another window") || !co_await hears(second, {Input::kFocused})) {
    fail("the second window did not open with focus");
  }
  if (co_await first.setStatus(said(StatusState::kNone, "")) != StatusState::kNone) {
    fail("a status could not be taken away");
  }
  auto cleared = co_await list(compositor, listing->generation);
  if (!cleared || cleared->titled(title)) {
    fail("a status taken away is still listed");
  }

  // Something new is there until a person looks, here by choosing it, which the program hears of
  // before the window comes forward.
  if (co_await first.setStatus(said(StatusState::kNew, "Built")) != StatusState::kNew) {
    fail("a window without the focus did not become new");
  }
  listing = co_await list(compositor);
  listed = listing ? listing->titled(title) : nullptr;
  if (!listed || listed->status.state != StatusState::kNew) {
    fail("a new status was not listed");
  } else if (co_await show(compositor, window, listed->serial, ::StatusAnswer::DISMISS) !=
             SystemCallError::kNotFound) {
    fail("a status that is not time-critical could be dismissed");
  } else if (co_await show(compositor, window, listed->serial, ::StatusAnswer::SHOW) !=
             SystemCallError::kSuccess) {
    fail("a status could not be chosen");
  } else if (!co_await hears(first, {Input::kStatusChosen, Input::kFocused, Input::kStatusSeen})) {
    fail("choosing a status did not tell its program and focus its window");
  }
  listing = co_await list(compositor);
  if (!listing || listing->titled(title)) {
    fail("a status that was looked at is still listed");
  }
  if (co_await show(compositor, window, 0, ::StatusAnswer::SHOW) != SystemCallError::kNotFound) {
    fail("a window with no status could be chosen by it");
  }

  // The suite may interrupt, so a call is time-critical wherever the focus is. A button it does not
  // have is refused, one it has is passed on and leaves the status to the program, and dismissing
  // it ends it.
  auto call = said(StatusState::kCritical, "Dana is calling");
  call.kind = window::StatusKind::kCall;
  call.actions = {{"decline", "Decline"}, {"answer", "Answer"}};
  if (co_await first.setStatus(call) != StatusState::kCritical) {
    fail("a program that may interrupt could not");
  }
  listing = co_await list(compositor);
  listed = listing ? listing->titled(title) : nullptr;
  if (!listed || !(listed->status == call)) {
    fail("a time-critical status was not listed as it is");
  } else {
    auto serial = listed->serial;
    if (co_await show(compositor, window, serial, ::StatusAnswer::ACTION, "hold") !=
        SystemCallError::kNotFound) {
      fail("a button the status does not have was pressed");
    }
    if (co_await show(compositor, window, serial, ::StatusAnswer::ACTION, "answer") !=
            SystemCallError::kSuccess ||
        co_await answered(first) != std::optional<std::string>("answer")) {
      fail("the program did not hear the button that was pressed");
    }
    if (co_await show(compositor, window, serial, ::StatusAnswer::DISMISS) !=
            SystemCallError::kSuccess ||
        co_await answered(first) != std::optional<std::string>("")) {
      fail("the program did not hear that its status was dismissed");
    }
    listing = co_await list(compositor);
    if (!listing || listing->titled(title)) {
      fail("a dismissed status is still listed");
    }
  }
  if (!(co_await compositor.lightRequest().send()).ok()) {
    fail("the screen could not be lit");
  }

  // A dialog has no tab to mark.
  window::Window dialog(executor);
  if (co_await first.openDialog(dialog, "A dialog") &&
      co_await dialog.setStatus(said(StatusState::kWaiting, "Overwrite it?"))) {
    fail("a dialog could give a status");
  }
  dialog.stop();
  dialog.close();

  // A status goes with its window.
  (void)co_await second.setStatus(said(StatusState::kWorking, "Building"));
  listing = co_await list(compositor);
  if (!listing || !listing->titled("Another window")) {
    fail("a working window was not listed");
  } else {
    second.stop();
    second.close();
    auto after = co_await list(compositor, listing->generation);
    if (!after || after->titled("Another window")) {
      fail("a closed window's status is still listed");
    }
  }

  // A Terminal says what the program in it reports, once the program has asked whether it can. It
  // leaves line mode before it asks, since an answer that comes while still in it loses its end.
  const char *arguments[] = {
      "Terminal", "/Desktop/Tools/zsh", "-f", "-c",
      "stty -icanon -echo; print -rn -- $'\\e]7501;?\\e\\\\'; read -rs -t 10 -d '\\' answer; "
      // "Ready?" and "No".
      "[[ $answer == *states=*blocked* ]] && message=UmVhZHk/ || message=Tm8=; "
      "print -rn -- $'\\e]7501;state=blocked:msg='$message$'\\a'; read -t 2; exit 0"};
  base::SpawnRequest request;
  request.name = "Terminal";
  request.arguments = arguments;
  request.argumentCount = 5;
  uint64_t id = 0, ended = 0;
  int code = -1;
  if (base::spawn(request, &id)) {
    fail("a Terminal could not be started");
  } else {
    listing = co_await list(compositor);
    while (listing && std::ranges::none_of(listing->statuses, [](const Listed &each) {
             return each.status.state == StatusState::kWaiting;
           })) {
      listing = co_await list(compositor, listing->generation);
    }
    if (!listing || std::ranges::none_of(listing->statuses, [](const Listed &each) {
          return each.status == said(StatusState::kWaiting, "Ready?");
        })) {
      fail("a Terminal did not answer its program, and say what it reported");
    }
    // The Terminal has the focus, so what the desktop asks for the suite's window waits there.
    failures += co_await asks(executor, compositor, first, title);
    if (base::waitFor(id, true, &ended, &code) || ended != id || code) {
      base::logError("Window status: the program in the Terminal exited with %d.", code);
      ++failures;
    }
  }
  transport.stop();
  executor.stop();
}

} // namespace

int useStatus() {
  base::logInfo("Saying what windows are doing:");
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  int failures = 0;
  window::Window first(executor);
  window::Window second(executor);
  executor.spawn(check(executor, first, second, failures));
  executor.run();
  first.stop();
  second.stop();
  executor.drain();
  first.close();
  second.close();
  return failures;
}

} // namespace desktop
