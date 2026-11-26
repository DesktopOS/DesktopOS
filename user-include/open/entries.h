/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Launch entries an application keeps for itself
 *   Desktop Open Library
 **********************************************************/
#pragma once
#include <base/error.h>
#include <cstdint>
#include <desktop/export.h>
#include <string>
#include <string_view>
#include <vector>

// Launch entries this application keeps for itself, beside those its manifest declares, as a
// browser keeps one for each web application installed in it: the launcher lists each, and
// choosing one opens this application with its arguments. Keeping them needs `open:entries`, and
// only an application opened as itself or started by the Loader keeps any. See
// services/open.md#kept-entries.
//
// Each call blocks until the Open service answers and throws nothing, so a program built without
// exceptions can make it from any thread.
namespace desktop::open {

// An icon at one size: premultiplied BGRA, four bytes a pixel, row after row with nothing between.
struct EntryPicture {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> pixels;

  bool operator==(const EntryPicture &) const = default;
};

struct KeptEntry {
  // This application's own name for it, which it is replaced and forgotten by.
  std::string id;

  // The row the launcher shows: its name, the arguments this application is opened with and other
  // words it is found by, within a manifest's launch entry's bounds.
  std::string name;
  std::vector<std::string> arguments;
  std::vector<std::string> keywords;

  // Its icon, drawn 16 units square: at most kMaximumEntryPictures pictures (<open/intent.h>), each
  // square, a different size and at most kMaximumEntryPicture pixels a side. Empty for the generic
  // one, and in what keptEntries answers.
  std::vector<EntryPicture> icon;

  // What it opens: media types, extensions of files, without the dot, whose types it opens too,
  // and URL schemes. Files and URLs of these are opened with this application, given the entry's
  // arguments and the intent, where a person chooses the entry for them or no application
  // declares them. The service keeps only the registry's types and schemes written as a
  // manifest's are; keptEntries answers with those types and no extensions.
  std::vector<std::string> types;
  std::vector<std::string> extensions;
  std::vector<std::string> schemes;

  bool operator==(const KeptEntry &) const = default;
};

// Keeps `entry`, replacing one kept with its id; what Open.keepEntry answers.
Export SystemCallError keepEntry(const KeptEntry &entry);

// Forgets the entry kept as `id`; kNotFound when none is.
Export SystemCallError forgetEntry(std::string_view id);

// The entries this application keeps, in the order each was first kept.
Export SystemCallError keptEntries(std::vector<KeptEntry> &entries);
} // namespace desktop::open
