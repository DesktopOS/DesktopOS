/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How programs come back to their windows
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <window/restore.h>

// What each window's program said brings it back (Window.setRestore), which the compositor has kept
// here, where no other program writes, and the Open service opens the program with. Kept apart from
// reading and writing the file they are saved in, so the rules are tested on the build machine. See
// services/restore.md.
namespace desktop::policy {

class Restores {
public:
  // The most one application keeps; past it, the one kept longest ago is dropped.
  static constexpr size_t kPerApplication = 64;

  // One window's: the application, as the Loader names it to its services, and what it said.
  struct Kept {
    std::string application;
    window::Restore restore;

    bool operator==(const Kept &) const = default;
  };

  // Replaces what is held with the records in `value`, as save() writes them, leaving out any that
  // is malformed. False if `value` is not that shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  // Keeps a record, which acceptable() has accepted, in place of the one its application keeps with
  // its id. False if it is what was kept already.
  bool keep(std::string application, window::Restore restore);

  // Forgets what `application` keeps as `id`. False if it keeps no such record.
  bool forget(std::string_view application, std::string_view id);

  // Forgets every record but those named, each an application and an id. False if that is all there
  // were.
  bool retain(const std::vector<std::pair<std::string, std::string>> &named);

  // What `application` keeps as `id`, or null.
  const window::Restore *find(std::string_view application, std::string_view id) const;

  // The ids of what `application` keeps, the one kept longest ago first.
  std::vector<std::string> ids(std::string_view application) const;

  const std::vector<Kept> &all() const { return kept_; }

private:
  // The one kept longest ago first.
  std::vector<Kept> kept_;
};
} // namespace desktop::policy
