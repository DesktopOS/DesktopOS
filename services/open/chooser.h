/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File dialogs shown for programs
 *   Desktop Open Service
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/commands.h>
#include <ui/files/dialog.h>
#include <ui/files/listing.h>
#include <ui/files/preview.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/paint.h>

// The powerbox's dialog: a FileDialog the Open service draws in a dialog of a program's window,
// listing folders as the service sees them, so the program learns only what the person chooses.
// See services/open.md#the-powerbox.
namespace desktop::open {

// What every dialog draws with, shared by the service's dialogs and opened at the first.
struct Look {
  ui::AppearanceSettings appearance;
  ui::Fonts fonts;
  ui::Pictures pictures = ui::Pictures::installed();
  bool opened = false;
};

class Chooser {
public:
  Chooser(base::Executor &executor, Look &look, ui::files::FileDialog::Request request);
  Chooser(const Chooser &) = delete;
  Chooser &operator=(const Chooser &) = delete;

  // Shows the dialog in `window`, a dialog channel the program made, and waits for the person: the
  // path chosen, or nothing for one closed, canceled or stopped. Once only.
  base::Async<std::optional<std::string>> run(base::Channel window);

  // Ends the wait as if the dialog were canceled, as when the program that asked has gone.
  void stop();

private:
  void finish(std::optional<std::string> chosen);
  ui::WindowHost::Options hostOptions();

  base::Executor &executor_;
  Look &look_;
  ui::files::FileDialog::Request request_;
  ui::Lifetime lifetime_;
  ui::files::FileSettings settings_;
  ui::files::Shortcuts shortcuts_;
  ui::files::FolderWatch folders_;
  // Decodes the pictures the dialog's preview window shows, in a helper, never in this service.
  ui::files::Previewer previewer_;
  ui::files::FileDialog dialog_;
  // The browser's commands and the preview's, which have no menu here, only their keys.
  ui::Commands commands_;
  base::Waiters waiters_;
  bool done_ = false;
  std::optional<std::string> chosen_;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::open
