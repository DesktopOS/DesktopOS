/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sheets that ask to allow one thing
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include "sheet.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <memory>
#include <optional>
#include <string>
#include <ui/host.h>
#include <vector>

// A sheet in the compositor's trusted window asking a person to allow one thing, and perhaps more
// with check boxes, with Don't Allow and Allow: whether an application may change a file on a boot
// partition (services/policy.md#boot-files), whether Linux may use a folder and the network
// (services/policy.md#linux), and whether settings change (services/policy.md#proposed-settings).
namespace desktop::policy {

// What the sheet says.
struct Request {
  // The window's title, and its name in the log.
  std::string window;
  std::string name;

  // The question, what it means, and the path it is about, any but the title empty for none.
  std::string title;
  std::string introduction;
  std::string path;

  // What allowing it does, a paragraph for each.
  std::vector<std::string> changes = {};

  // What else it asks, each a check box that starts checked, after a line that leads into them.
  std::string lead;
  std::vector<Meaning> choices;

  // A line under the rest, or empty for none.
  std::string footnote;

  // The button that allows it.
  std::string allow = "Allow";
};

class AllowSheet {
public:
  AllowSheet(base::Executor &executor, Look &look, Request request);
  AllowSheet(const AllowSheet &) = delete;
  AllowSheet &operator=(const AllowSheet &) = delete;

  // Shows the sheet and waits for the person: true for Allow, false for Don't Allow, or nothing for
  // Escape, the window closing or the sheet not showing at all, which `shown` then says. Once only.
  base::Async<std::optional<bool>> run(bool &shown);

  // Closes the sheet, or has it not show, as what asked has gone.
  void end() { finish(std::nullopt); }

  // Whether each of the request's choices was left checked.
  std::vector<bool> checked() const;

private:
  ui::Element view();
  ui::WindowHost::Options hostOptions();
  void finish(std::optional<bool> answer);
  uint32_t height() const;

  Look &look_;
  Request request_;
  std::vector<std::unique_ptr<ui::State<bool>>> checked_;
  ui::Lifetime lifetime_;
  base::Waiters waiters_;
  bool done_ = false;
  std::optional<bool> answer_;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::policy
