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

std::string quitText(size_t programs) {
  return std::to_string(programs) + " programs quit unexpectedly";
}

constexpr const char *kGpuText = "The GPU is not working";

// What failed, in a line: the GPU, or how many programs did, the newest of them `newest`.
std::string failedText(size_t programs, const std::string &newest, bool gpu) {
  auto quit = programs == 1 ? quitText(newest) : quitText(programs);
  if (!gpu) {
    return quit;
  }
  return programs ? std::string(kGpuText) + ", and " + quit : kGpuText;
}

void note(bar::Form &form, std::string text) {
  bar::Field field;
  field.identifier = "note-" + std::to_string(form.fields.size());
  field.label = std::move(text);
  form.fields.push_back(std::move(field));
}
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

bar::State itemState(const std::vector<Listed> &crashes, const std::optional<GpuFailure> &gpu) {
  bar::State state;
  if (crashes.empty() && !gpu) {
    return state;
  }

  state.shown = true;
  state.name = "Crashes";
  state.icon.set = "Controls.icons";
  state.icon.name = "warning";
  state.popup = bar::Popup::Menus;

  auto newest = crashes.empty() ? std::string() : crashes.back().program;
  state.tooltip = failedText(crashes.size(), newest, gpu.has_value());

  bar::Menu list{"crashes", {}, 0, 0};
  std::vector<bar::Menu> each;
  if (gpu) {
    list.entries.push_back(bar::Entry::opening("gpu", "GPU", "gpu"));
    each.push_back(
        {"gpu",
         {bar::Entry::action(kGpuDetails, "Details…"), bar::Entry::separator("gpu-separator"),
          bar::Entry::action(kGpuDismiss, "Dismiss")},
         0,
         0});
  }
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

  // The newest one not seen is the last to have crashed, since opening the menu shows them all.
  auto unseen = static_cast<size_t>(std::ranges::count(crashes, false, &Listed::seen));
  auto unseenGpu = gpu && !gpu->seen;
  if (unseen || unseenGpu) {
    state.status.state = window::StatusState::kFailed;
    state.status.line = window::statusText(failedText(unseen, newest, unseenGpu));
  }
  return state;
}

bar::Form detailsForm(const Crash &crash) {
  bar::Form form;
  form.identifier = named("details", crash.identifier);
  form.title = quitText(displayName(crash.program));

  note(form, "It crashed with " + describe(crash.report) + ".");
  for (const auto &thread : crash.threads) {
    if (thread.id != crash.report.threadId) {
      continue;
    }
    for (size_t index = 0; (index < thread.frames.size()) && (index < kDetailedFrames); ++index) {
      const auto &frame = thread.frames[index];
      note(form, frame.function.empty()
                     ? describe(frame, index)
                     : "#" + std::to_string(index) + " " + frame.function + " in " + frame.module);
    }
  }
  // The directory and the name on lines of their own, since together they are wider than a
  // dialog.
  if (auto slash = crash.text.rfind('/'); slash != std::string::npos) {
    note(form, "Its report is in " + crash.text.substr(0, slash) + ":");
    note(form, crash.text.substr(slash + 1));
  }
  return form;
}

bar::Form gpuDetailsForm() {
  bar::Form form;
  form.identifier = kGpuDetails;
  form.title = kGpuText;
  note(form, "The desktop is drawn on the CPU.");
  note(form, "It is slower, and HDR is unavailable.");
  note(form, "Restart the computer to try the GPU again.");
  note(form, "The system log (logview) says what failed.");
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
  note(form, "lldb-server is waiting for a debugger on port " + std::to_string(port) + ".");
  note(form, "From the build machine:");
  note(form, "tools/lldb.py " + std::string(architecture) + " " + program +
                 " --connect <address>:" + std::to_string(port));
  note(form, "Ending the debugger ends " + program + ".");
  return form;
}
} // namespace desktop::crashreporter
