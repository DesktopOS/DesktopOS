/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Folders chosen for applications
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

// The folders a person has chosen for applications in a Choose Folder dialog, each of which the
// application sees whenever it is opened, until the person revokes it. Kept apart from reading and
// writing the file they are saved in, so the rules are tested on the build machine. See
// services/open.md#chosen-folders.
namespace desktop::policy {

struct Folder {
  // The application it was chosen for, as the Loader names it to its services: its name for a
  // system program, its program's path for an installed bundle.
  std::string application;

  std::string path;
  bool write = false;

  bool operator==(const Folder &) const = default;
};

class Folders {
public:
  // The most one application keeps.
  static constexpr size_t kPerApplication = 64;

  // Replaces what is held with the folders in `value`, as save() writes them, leaving out any that
  // is malformed. False if `value` is not that shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  // Keeps `path` for `application`, to change as well as read where `write` says. A folder already
  // kept for it is kept once, writable if either says so. False, keeping nothing, when the
  // application already keeps kPerApplication others.
  bool add(std::string application, std::string path, bool write);

  // Forgets `path` for `application`. False if it keeps no such folder.
  bool forget(std::string_view application, std::string_view path);

  // What `application` keeps, in the order it was chosen.
  std::vector<Folder> of(std::string_view application) const;

  const std::vector<Folder> &all() const { return folders_; }

private:
  std::vector<Folder> folders_;
};
} // namespace desktop::policy
