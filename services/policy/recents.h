/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recent documents
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem/view.h>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

// The files and folders each application was given by a file dialog, a drop or an opening, which
// it may be given again in a later run: its recent documents. Being on the list is what gives a
// file again, so forgetting one takes that away. Kept apart from reading and writing the file they
// are saved in, so the rules are tested on the build machine. See
// services/open.md#recent-documents.
namespace desktop::policy {

struct Recent {
  // The application it was given to, as the Loader names it to its services: its name for one
  // under /Desktop, its path for any other.
  std::string application;

  std::string path;
  bool write = false;

  // When it was last given, in seconds since the epoch, which orders the list and decides what is
  // dropped first.
  int64_t used = 0;

  bool operator==(const Recent &) const = default;
};

class Recents {
public:
  // The most one application keeps; past it, the one given longest ago is dropped.
  static constexpr size_t kPerApplication = 32;

  // Replaces what is held with the documents in `value`, as save() writes them, leaving out any
  // that is malformed. False if `value` is not that shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  // Records `path` given to `application` at `now`. One already on its list moves to the top, and
  // becomes writable if this one is.
  void add(std::string application, std::string path, bool write, int64_t now);

  // Forgets `path` for `application`, or every one of its documents when `path` is empty. False if
  // nothing was forgotten.
  bool forget(std::string_view application, std::string_view path);

  // What `application` keeps, most recently given first.
  std::vector<Recent> of(std::string_view application) const;

  const std::vector<Recent> &all() const { return recents_; }

  // Whether the service may look for the document at `path`, to forget one no longer there: one of
  // the user's home or user volume. Another's volume may be gone for now, or be one whose files
  // come from a program that this service must answer first, as Linux's do from a virtual machine
  // it is asked about as that starts.
  static bool lookedFor(std::string_view path) {
    return filesystem::view::holds(filesystem::view::kUserVolume, path) ||
           filesystem::view::holds("/Home", path);
  }

private:
  std::vector<Recent> recents_;
};
} // namespace desktop::policy
