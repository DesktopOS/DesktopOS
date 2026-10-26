/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Files given to programs
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

// The files a person has chosen for programs in a file dialog, each under a token the program keeps
// to be given the file again in a later run. Kept apart from reading and writing the file they are
// saved in, so the rules are tested on the build machine. See services/open.md#saved-grants.
namespace desktop::policy {

struct Grant {
  // The program it was given to, as the Loader names it to its services: its name for one under
  // /Desktop, its path for any other.
  std::string application;

  std::string path;
  bool write = false;
  std::string token;

  // When it was last given, in seconds since the epoch, which decides what is dropped first.
  int64_t used = 0;

  bool operator==(const Grant &) const = default;
};

// Whether files are kept for `application`, as the Loader names it: a program in the system, which
// it names by its catalog name, or one inside a bundle installed in /User/Apps (see
// library/loader.md#installed-bundles). A program anywhere else is whatever was last written at its
// path, so a grant kept for it would go to whatever replaced it.
bool keptFor(std::string_view application);

class Grants {
public:
  // The most one program keeps; past it, its grant given longest ago is dropped.
  static constexpr size_t kPerApplication = 256;

  // Replaces what is held with the grants in `value`, as save() writes them, leaving out any that
  // is malformed. False if `value` is not that shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  // Records `path` given to `application`, under `token` unless that program already holds the
  // path, whose grant is kept under its own token, made writable if this one is. The grant held.
  const Grant &add(std::string application, std::string path, bool write, std::string token,
                   int64_t now);

  // The grant `token` names for `application`, marked as given at `now`, or null: a token is only
  // ever another program's or nothing to any other.
  const Grant *use(std::string_view application, std::string_view token, int64_t now);

  // Forgets the grant `token` names for `application`. False if it holds none.
  bool forget(std::string_view application, std::string_view token);

  const std::vector<Grant> &all() const { return grants_; }

private:
  std::vector<Grant> grants_;
};
} // namespace desktop::policy
