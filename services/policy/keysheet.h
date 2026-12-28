/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Key sheets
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

// The key sheet: whether a confined program may use one of the person's keys, asked the first time
// it does, in the compositor's trusted window. See services/policy.md#keys.
namespace desktop::policy {

// One use of a key a sheet asks about, as the key agent described it.
struct KeyUse {
  // The sandbox the program runs in, as its private /tmp is named, or empty for a program in none.
  std::string sandbox;

  // The program asking, as the Loader names it.
  std::string application;

  // The key, as the key agent identifies it (ssh: and a fingerprint), and its name.
  std::string key;
  std::string name;

  // Whether the key asks at every use (ssh-add -c), so that nothing is kept.
  bool every = false;

  // Whether the program belongs to a remote session, which nobody at the computer answers for.
  bool remote = false;
};

// Who a person would say is asking: an opened application, by its name, a sandbox, by its
// profile's name, or a program in no sandbox, by its own.
std::string askerOf(std::string_view sandbox, std::string_view application);

// What the key is, in a person's words, such as your SSH key “github”.
std::string keyText(std::string_view key, std::string_view name);

class KeySheet {
public:
  KeySheet(base::Executor &executor, Look &look, KeyUse use);
  KeySheet(const KeySheet &) = delete;
  KeySheet &operator=(const KeySheet &) = delete;

  // Shows the sheet and waits for the person: true for Allow, false for Don't Allow, or nothing for
  // Escape, the window closing or the sheet not showing at all, which `shown` then says. Once only.
  base::Async<std::optional<bool>> run(bool &shown);

private:
  ui::Element view();
  ui::WindowHost::Options hostOptions();
  void finish(std::optional<bool> answer);
  std::string title() const;
  std::string introduction() const;
  uint32_t height() const;

  Look &look_;
  KeyUse use_;
  ui::Lifetime lifetime_;
  base::Waiters waiters_;
  bool done_ = false;
  std::optional<bool> answer_;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::policy
