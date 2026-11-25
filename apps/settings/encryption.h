/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Encryption page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <cstdint>
#include <string>
#include <ui/controls.h>
#include <ui/settings/form.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
} // namespace desktop::ui

// The Settings window's Encryption page: whether the user volume is encrypted, how far a conversion
// has got, and buttons that have the Lock service set the password, encrypt, decrypt or give the
// volume a new key, each of which it asks about on the trusted path; and how the other volumes are
// encrypted. See README.md#encryption.
namespace desktop::settings {

class EncryptionPage {
public:
  explicit EncryptionPage(base::Executor &executor) : executor_(executor) {}

  // The page, for FormWindow's options. It acts through `host`, which attach gives it once the
  // window is made.
  Form::Page page();
  void attach(ui::WindowHost &host) { host_ = &host; }

  // Stops asking how far a conversion has got, before the host stops.
  void stop();

private:
  // What the page asks of the Lock service before it reads the volumes again.
  enum class Action { kNone, kPassword, kEncrypt, kDecrypt, kRekey };

  // A volume the namespace has mounted that can be encrypted, as Vfs.encryption answers.
  struct Volume {
    std::string target, label;
    bool user = false;
    bool locked = false;
    uint16_t key = 0;
    bool converting = false;
    uint16_t from = 0;
    uint64_t done = 0, total = 0;
    std::string stopped;
  };

  std::vector<ui::Element> view();
  // How a volume is, in words.
  static std::string state(const Volume &volume);
  void perform(Action action);
  base::Async<bool> run(Action action);
  // Reads the volumes again every two seconds while one converts.
  base::Task follow();

  base::Executor &executor_;
  ui::WindowHost *host_ = nullptr;
  ui::Lifetime lifetime_;
  std::vector<Volume> volumes_;
  std::string status_;
  bool loaded_ = false, busy_ = false, following_ = false, stopped_ = false, timed_ = false;
  base::Timer timer_;
};
} // namespace desktop::settings
