/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Launch entries applications keep for themselves
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include "../loader/manifest.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// The launch entries applications keep for themselves through the Open service, such as a browser's
// for each web application installed in it, which the application catalog lists beside the entries
// manifests declare. Kept apart from reading and writing the file they are saved in, so the rules
// are tested on the build machine. See services/open.md#kept-entries.
namespace desktop::policy {

class Entries {
public:
  // The most one application keeps.
  static constexpr size_t kPerApplication = loader::KeptEntry::kPerApplication;

  // Replaces what is held with the entries in `text`, as save() writes them, leaving out any that
  // is malformed or past its application's kPerApplication. False if `text` is not that shape at
  // all.
  bool load(std::string_view text);
  std::string save() const;

  enum class Added {
    kAdded,
    // It replaced the entry its application kept with its id.
    kReplaced,
    // Its application keeps kPerApplication others, so it was not kept.
    kFull,
  };

  // Keeps `entry`, which checkKeptEntry has accepted, replacing the one its application keeps with
  // its id, whose icon goes in `replaced`; one of a new id goes after the application's others.
  Added add(loader::KeptEntry entry, std::string &replaced);

  // Forgets the entry `application` keeps as `id`, putting the icon it named in `icon`. False if
  // it keeps no such entry.
  bool forget(std::string_view application, std::string_view id, std::string &icon);

  // What `application` keeps, in the order it first kept each.
  std::vector<loader::KeptEntry> of(std::string_view application) const;

  const std::vector<loader::KeptEntry> &all() const { return entries_; }

  // Whether any entry's icon is the set `icon`, which entries with the same picture share.
  bool uses(std::string_view icon) const;

private:
  std::vector<loader::KeptEntry> entries_;
};
} // namespace desktop::policy
