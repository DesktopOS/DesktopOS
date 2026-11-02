/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The crash reporter's bar item
 *   Desktop Crash Reporter
 **********************************************************/
#include "item.h"
#include <cstdlib>

namespace desktop::crashreporter {
namespace {

// How many of the raising thread's frames Details shows. The text report has them all.
constexpr size_t kDetailedFrames = 8;

std::string named(const char *action, uint64_t identifier) {
  return std::string(action) + "-" + std::to_string(identifier);
}

std::string quitText(const std::string &program) { return program + " quit unexpectedly"; }
} // namespace

bool parse(const std::string &identifier, Named &named) {
  auto dash = identifier.rfind('-');
  if ((dash == std::string::npos) || (dash + 1 == identifier.size())) {
    return false;
  }
  char *end = nullptr;
  auto number = strtoull(identifier.c_str() + dash + 1, &end, 10);
  if (*end || !number) {
    return false;
  }
  named = {identifier.substr(0, dash), number};
  return true;
}

std::string displayName(const std::string &program) {
  return program.substr(program.rfind('/') + 1);
}

bar::State itemState(const std::vector<Listed> &crashes) {
  bar::State state;
  if (crashes.empty()) {
    return state;
  }

  state.shown = true;
  state.name = "Crashes";
  state.icon.set = "Controls.icons";
  state.icon.name = "warning";
  state.popup = bar::Popup::Menus;

  const auto &newest = crashes.back();
  state.tooltip = (crashes.size() == 1)
                      ? quitText(newest.program)
                      : std::to_string(crashes.size()) + " programs quit unexpectedly";

  bar::Menu list{"crashes", {}, 0, 0};
  std::vector<bar::Menu> each;
  size_t listed = 0;
  for (auto crash = crashes.rbegin(); (crash != crashes.rend()) && (listed < kListedCrashes);
       ++crash, ++listed) {
    auto menu = named("crash", crash->identifier);
    auto entry = bar::Entry::opening(menu, crash->program, menu);
    entry.detail = crash->when;
    list.entries.push_back(std::move(entry));

    each.push_back(
        {menu,
         {bar::Entry::action(named("details", crash->identifier), "Details…"),
          bar::Entry::action(named("restart", crash->identifier), "Restart", crash->restartable),
          bar::Entry::action(named("debug", crash->identifier), "Debug", crash->debuggable),
          bar::Entry::separator(named("separator", crash->identifier)),
          bar::Entry::action(named("dismiss", crash->identifier), "Dismiss")},
         0,
         0});
  }
  list.entries.push_back(bar::Entry::separator("separator"));
  list.entries.push_back(bar::Entry::action("dismiss-all", "Dismiss All"));
  state.menus.push_back(std::move(list));
  for (auto &menu : each) {
    state.menus.push_back(std::move(menu));
  }

  state.notice.text = quitText(newest.program) + ".";
  state.notice.actions.push_back(
      bar::Entry::action(named("details", newest.identifier), "Details…"));
  if (newest.restartable) {
    state.notice.actions.push_back(
        bar::Entry::action(named("restart", newest.identifier), "Restart"));
  }
  if (newest.debuggable) {
    state.notice.actions.push_back(bar::Entry::action(named("debug", newest.identifier), "Debug"));
  }
  return state;
}

bar::Form detailsForm(const Crash &crash, bool restartable) {
  bar::Form form;
  form.identifier = named("details", crash.identifier);
  form.title = quitText(displayName(crash.program));
  form.submit = restartable ? "Restart" : "";

  auto note = [&form](std::string text) {
    bar::Field field;
    field.identifier = "note-" + std::to_string(form.fields.size());
    field.label = std::move(text);
    form.fields.push_back(std::move(field));
  };
  note("It crashed with " + describe(crash.report) + ".");
  for (const auto &thread : crash.threads) {
    if (thread.id != crash.report.threadId) {
      continue;
    }
    for (size_t index = 0; (index < thread.frames.size()) && (index < kDetailedFrames); ++index) {
      const auto &frame = thread.frames[index];
      note(frame.function.empty()
               ? describe(frame, index)
               : "#" + std::to_string(index) + " " + frame.function + " in " + frame.module);
    }
  }
  // The directory and the name on lines of their own, since together they are wider than a
  // dialog.
  if (auto slash = crash.text.rfind('/'); slash != std::string::npos) {
    note("Its report is in " + crash.text.substr(0, slash) + ":");
    note(crash.text.substr(slash + 1));
  }
  return form;
}

bar::Form debuggingForm(const Crash &crash, uint16_t port) {
#if defined(__x86_64__)
  const char *architecture = "x86_64";
#elif defined(__aarch64__)
  const char *architecture = "aarch64";
#endif
  auto program = displayName(crash.program);

  bar::Form form;
  form.identifier = named("debugging", crash.identifier);
  form.title = "Debugging " + program;
  auto note = [&form](std::string text) {
    bar::Field field;
    field.identifier = "note-" + std::to_string(form.fields.size());
    field.label = std::move(text);
    form.fields.push_back(std::move(field));
  };
  note("lldb-server is waiting for a debugger on port " + std::to_string(port) + ".");
  note("From the build machine:");
  note("tools/lldb.py " + std::string(architecture) + " " + program +
       " --connect <address>:" + std::to_string(port));
  note("Ending the debugger ends " + program + ".");
  return form;
}
} // namespace desktop::crashreporter
