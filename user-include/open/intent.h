/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intents
 *   Desktop Open Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <optional>
#include <string>
#include <vector>

// What a program opened as itself is given to act on: a URL, files, or the kind of document they
// are, never arguments. The Open service passes one to the program it opens as a startup handle
// (base::kIntentStartupHandle), and the program takes it once. See services/open.md#intents.
namespace desktop::open {

struct IntentFile {
  // An absolute path, which the program sees since it was given it.
  std::string path;

  // Whether the program may change what is there.
  bool write = false;

  // Where in the file to start, counted from 1, or 0 for nowhere in particular.
  uint32_t line = 0;
  uint32_t column = 0;

  bool operator==(const IntentFile &) const = default;
};

struct Intent {
  // Bounds on what one carries, so it fits in one message.
  static constexpr size_t kMaximumUrl = 4096;
  static constexpr size_t kMaximumFiles = 16;

  std::string url;
  std::vector<IntentFile> files;

  // A media type, empty when the opener did not know.
  std::string type;

  bool empty() const { return url.empty() && files.empty() && type.empty(); }
  bool operator==(const Intent &) const = default;
};

// The intent this program was opened with, the first time it is asked; nothing for a program
// opened without one, started some other way, or asking again. For a single-instance application
// the channel it came on is kept, for the openings after (<open/instance.h>).
Export std::optional<Intent> takeIntent();

// A channel end holding `intent` as an opening (open::Opening, written by open::writeOpening), to
// give a program as kIntentStartupHandle, or an invalid channel if it could not be written.
Export base::Channel sendIntent(const Intent &intent);

// The most text Open.plumb takes, which is a word, a path or a URL a person selected.
inline constexpr size_t kMaximumPlumb = 1024;

// The most pictures an entry an application keeps for itself has for its icon, each square and at
// most kMaximumEntryPicture pixels a side, so an entry fits in one message (Open.keepEntry).
inline constexpr size_t kMaximumEntryPictures = 4;
inline constexpr uint32_t kMaximumEntryPicture = 64;

// The URL scheme the Settings application is opened with to show a domain: settings:<domain>.
inline constexpr const char *kSettingsScheme = "settings:";
} // namespace desktop::open
