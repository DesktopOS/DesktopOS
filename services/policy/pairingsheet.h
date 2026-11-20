/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pairing sheets
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include "sheet.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <cstdint>
#include <string>
#include <ui/host.h>

// The pairing sheet: the passkey of a Bluetooth pairing the person asked for, shown in the
// compositor's trusted window, where no other program can read it, draw over it or answer it. See
// services/policy.md#bluetooth-pairing.
namespace desktop::policy {

// What a pairing sheet shows, as the bluetooth service asked.
struct PairingPrompt {
  // The device's name, as it advertised it, or its address.
  std::string device;

  // Six digits, shown with their leading zeros.
  uint32_t passkey = 0;

  // Whether the device shows the passkey too, for the person to compare, rather than taking it
  // typed on its keys.
  bool compare = false;
};

// The passkey as a person reads it: six digits in two groups of three.
std::string passkeyText(uint32_t passkey);

class PairingSheet {
public:
  PairingSheet(base::Executor &executor, Look &look, PairingPrompt prompt);
  PairingSheet(const PairingSheet &) = delete;
  PairingSheet &operator=(const PairingSheet &) = delete;

  // Shows the sheet and waits: true for Pair, or for the pairing ending, which end() says; false
  // for Cancel, Escape, the window closing or the sheet not showing at all, which `shown` then
  // says. A sheet ended before it runs is not shown. Once only.
  base::Async<bool> run(bool &shown);

  // Closes the sheet, as the pairing it shows ended, whether or not it is shown yet.
  void end();
  bool ended() const { return ended_; }

private:
  ui::Element view();
  ui::WindowHost::Options hostOptions();
  void finish(bool answer);
  std::string title() const;
  std::string introduction() const;
  std::string footnote() const;
  uint32_t height() const;

  Look &look_;
  PairingPrompt prompt_;
  ui::Lifetime lifetime_;
  base::Waiters waiters_;
  bool done_ = false;
  bool ended_ = false;
  bool answer_ = false;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::policy
