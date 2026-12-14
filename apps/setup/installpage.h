/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup's Install page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "../../library/setup/prepare.h"
#include "page.h"
#include "worker.h"

#include <functional>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <vector>

namespace desktop::setup::app {

// Installs a build on a disk, says what is in the way when it cannot be, and prepares a disk for
// one. See apps/setup/README.md#installing.
class InstallPage {
public:
  explicit InstallPage(Frame &frame) : frame_(frame) {}

  void surveyed(Found found);
  ui::Element view();
  void dialogs(ui::Element &root);
  void addCommands(std::vector<ui::Command> &commands);

private:
  enum class Asking {
    kNothing,
    kPrepare,

    // An install has finished, and the machine can be restarted to start it.
    kRestart,
  };

  const Disk *disk() const;
  const Prospect *prospect() const;
  bool fetching() const;

  // Where the build on the disk chosen came from, if nothing else has been typed.
  void suggestSource();

  // What is in the way, from this page's own choices and from the disk.
  std::vector<Obstacle> inTheWay() const;

  bool canInstall() const;
  bool canPrepare() const;
  bool canConfirm() const;
  void install();
  void askPrepare();
  void prepare();
  void confirm();
  void restart();
  void dismiss();
  ui::Action act(std::function<void()> run);

  Frame &frame_;
  Found found_;

  // The disks that can be chosen, as they are shown, in the order of their names here.
  std::vector<std::string> titles_;
  std::vector<std::string> names_;
  ui::State<std::string> chosen_{std::string()};
  ui::State<std::string> from_{std::string()};
  ui::State<std::string> source_{std::string()};
  ui::State<bool> bootEntry_{true};
  ui::State<bool> removable_{false};

  Asking asking_ = Asking::kNothing;
  std::string subject_;
  std::string wrong_;
  std::string installed_;
  ui::State<bool> erase_{false};
  ui::State<bool> user_{true};
  VolumeForm volume_;
};
} // namespace desktop::setup::app
