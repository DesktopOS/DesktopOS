/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The crash reporter's bar item
 *   Desktop Crash Reporter
 **********************************************************/
#pragma once
#include "record.h"
#include <bar/item.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What the bar shows of the crashes a person has not dismissed, as plain values the build machine
// can test. See services/crashreporter.md#on-the-desktop.
namespace desktop::crashreporter {

// How many crashes the item's menu lists, the newest.
inline constexpr size_t kListedCrashes = 8;

// One crash as the item shows it.
struct Listed {
  uint64_t identifier = 0;

  // The program's name, without a directory.
  std::string program;

  // When it crashed, as the menu writes it: "17:07".
  std::string when;

  // Its process is still held stopped, so Debug can give it to a debugger.
  bool debuggable = false;

  // The item's menu has been open since it crashed.
  bool seen = false;
};

// What an entry's or a form's identifier names: an action and the crash it is for, as
// "debug-12" names Debug for crash 12. The Shell names Details and Dismiss so too, for a window
// whose program crashed. False for an identifier that is not one of these.
struct Named {
  std::string action;
  uint64_t identifier = 0;
};
bool parse(const std::string &identifier, Named &named);

// The program's name as a person sees it: a path's last component.
std::string displayName(const std::string &program);

// The GPU's failure as the item shows it, until it is dismissed or the GPU works again.
struct GpuFailure {
  // The item's menu has been open since it failed.
  bool seen = false;
};

// The entries of the GPU's own menu.
inline constexpr const char *kGpuDetails = "gpu-details";
inline constexpr const char *kGpuDismiss = "gpu-dismiss";

// The item: absent with nothing to show; otherwise a warning on the bar, a menu of the GPU's
// failure and then the crashes, newest first, each opening its own menu of Details, Debug for a
// crash, and Dismiss, and a status saying what failed until the menu has been open. `crashes` is
// oldest first.
bar::State itemState(const std::vector<Listed> &crashes,
                     const std::optional<GpuFailure> &gpu = std::nullopt);

// The dialog Details shows: what happened and where the raising thread was, and where the reports
// are. It has only Close.
bar::Form detailsForm(const Crash &crash);

// The dialog Details shows for the GPU: what its failure means and what to do. It has only Close.
bar::Form gpuDetailsForm();

// What Debug answers: where lldb-server waits for a debugger, and how to reach it from the Mac.
bar::Form debuggingForm(const Crash &crash, uint16_t port);
} // namespace desktop::crashreporter
