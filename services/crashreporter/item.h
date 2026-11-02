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

  // An application, which Restart opens again; a service is started again by the Loader.
  bool restartable = false;

  // Its process is still held stopped, so Debug can give it to a debugger.
  bool debuggable = false;
};

// What an entry's or a form's identifier names: an action and the crash it is for, as
// "restart-12" names Restart for crash 12. False for an identifier that is not one of these.
struct Named {
  std::string action;
  uint64_t identifier = 0;
};
bool parse(const std::string &identifier, Named &named);

// The program's name as a person sees it: a path's last component.
std::string displayName(const std::string &program);

// The item: absent without crashes; otherwise a warning on the bar, a menu of the crashes, newest
// first, each opening its own menu of Details, Restart, Debug and Dismiss, and a notice for the
// newest, with Details, Restart and Debug as its buttons where they can be used. `crashes` is
// oldest first.
bar::State itemState(const std::vector<Listed> &crashes);

// The dialog Details shows: what happened and where the raising thread was, and where the reports
// are. Its button restarts a restartable program; a service's has only Close.
bar::Form detailsForm(const Crash &crash, bool restartable);

// What Debug answers: where lldb-server waits for a debugger, and how to reach it from the Mac.
bar::Form debuggingForm(const Crash &crash, uint16_t port);
} // namespace desktop::crashreporter
