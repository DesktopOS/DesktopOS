/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot file sheets
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include "sheet.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <optional>
#include <string>
#include <ui/host.h>

// The boot file sheet: whether an application may change a file a person chose for it to save on a
// boot partition, which decides what the machine starts. Asked each time, in the compositor's
// trusted window, and nothing is kept. See services/policy.md#boot-files.
namespace desktop::policy {

// A file on a boot partition an application asks to save, as the Open service described it.
struct BootFile {
  // The program asking, as the Loader names it.
  std::string application;

  // The file, as the person chose it, and the label of the volume it is on.
  std::string path;
  std::string volume;
};

class BootSheet {
public:
  BootSheet(base::Executor &executor, Look &look, BootFile file);
  BootSheet(const BootSheet &) = delete;
  BootSheet &operator=(const BootSheet &) = delete;

  // Shows the sheet and waits for the person: true for Allow, false for Don't Allow, or nothing for
  // Escape, the window closing or the sheet not showing at all, which `shown` then says. Once only.
  base::Async<std::optional<bool>> run(bool &shown);

private:
  ui::Element view();
  ui::WindowHost::Options hostOptions();
  void finish(std::optional<bool> answer);
  std::string asker() const;
  std::string leaf() const;
  std::string title() const;
  std::string introduction() const;
  uint32_t height() const;

  Look &look_;
  BootFile file_;
  ui::Lifetime lifetime_;
  base::Waiters waiters_;
  bool done_ = false;
  std::optional<bool> answer_;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::policy
