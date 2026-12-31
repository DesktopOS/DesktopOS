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
#include <cstdint>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/commands.h>
#include <ui/files/dialog.h>
#include <ui/files/listing.h>
#include <ui/files/organizer.h>
#include <ui/files/preview.h>
#include <ui/files/search.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/paint.h>
#include <window/media.h>

// The powerbox's dialog: a FileDialog the Open service draws in a dialog of a program's window,
// listing folders as the service sees them, so the program learns only what the person chooses.
// See services/open.md#the-powerbox.
namespace desktop::open {

// What file dialogs remember from one to the next, whichever program shows it: the size a person
// last gave one by its frame, none until one does, and the widths its columns were last dragged
// to. Kept in the service's state, /User/State/Opener/FileDialog.json, read as the first dialog
// opens and written as a dialog that changed them closes.
struct Remembered {
  static constexpr const char *kFile = "FileDialog.json";
  uint32_t width = 0, height = 0;
  ui::TableWidths columns;
  bool read = false;

  void recall();
  void keep() const;
};

// What every dialog draws with, shared by the service's dialogs and opened at the first, and what
// they remember.
struct Look {
  ui::AppearanceSettings appearance;
  ui::Fonts fonts;
  ui::Pictures pictures = ui::Pictures::installed();
  bool opened = false;
  Remembered remembered;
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
  // Keeps the size a person gave the dialog and the widths they gave its columns, for the next.
  void remember();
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
  // The browser's commands, the preview's and the organizer's, which have no menu here, only
  // their keys and the table's context menu.
  ui::Commands commands_;
  // Cuts, copies, pastes and deletes what the dialog shows, as the person browsing asks.
  ui::files::Organizer organizer_;
  // Finds what the person seeks below the folder the dialog shows.
  ui::files::Search search_;
  base::Waiters waiters_;
  bool done_ = false;
  bool resized_ = false; // a column's width was dragged
  std::optional<std::string> chosen_;
  // The media keys, for a recording or film the preview window plays.
  window::MediaSession media_;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};
} // namespace desktop::open
