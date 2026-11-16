/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Folders chosen for applications: tests
 **********************************************************/
#include "folders.h"

#include <cstdio>
#include <settings/json.h>
#include <string>

namespace desktop::policy {
namespace {

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "Folders: %s.\n", what);
    ++failures;
  }
}

int run() {
  Folders folders;
  check(folders.add("Player", "/Home/Movies", false), "a folder was not kept");

  // The same folder again, in another case, is kept once, writable if either says so.
  check(folders.add("Player", "/home/movies", true) && (folders.all().size() == 1) &&
            folders.all().front().write && (folders.all().front().path == "/Home/Movies"),
        "a folder chosen again was not kept once, writable");

  // Another application's folder of the same path is its own.
  folders.add("/User/Apps/Paint/Paint", "/Home/Movies", false);
  check((folders.of("Player").size() == 1) && (folders.of("/User/Apps/Paint/Paint").size() == 1) &&
            !folders.of("/User/Apps/Paint/Paint").front().write,
        "one application's folders were another's");

  // An application keeps at most kPerApplication, and keeps nothing more past it.
  Folders many;
  for (size_t index = 0; index < Folders::kPerApplication; ++index) {
    many.add("Player", "/Home/" + std::to_string(index), false);
  }
  check(!many.add("Player", "/Home/more", false) &&
            (many.of("Player").size() == Folders::kPerApplication) &&
            many.add("Player", "/Home/0", true) && many.add("Other", "/Home/more", false),
        "the most an application keeps was not kept to, or was kept to for another");

  // Saved and loaded again as they were; a malformed entry is left out.
  Folders loaded;
  check(loaded.load(folders.save()) && (loaded.all() == folders.all()),
        "folders did not load as they were saved");
  settings::Value value;
  settings::Diagnostic error;
  check(settings::parseJson(R"({"folders": [
          {"application": "Player", "path": "Home", "write": false},
          {"application": "", "path": "/Home", "write": false},
          {"application": "Player", "path": "/Music", "write": "yes"},
          {"application": "Player", "path": "/Music", "write": true}]})",
                            value, error) &&
            loaded.load(value) && (loaded.all().size() == 1) &&
            (loaded.all().front() == Folder{"Player", "/Music", true}),
        "a malformed folder was loaded");
  check(!loaded.load(settings::Value(settings::Value::Object{})) && loaded.all().empty(),
        "a file of another shape was loaded");

  // Forgetting one leaves the rest.
  check(folders.forget("Player", "/HOME/movies") && folders.of("Player").empty() &&
            (folders.all().size() == 1) && !folders.forget("Player", "/Home/Movies"),
        "a folder was not forgotten alone");
  return failures;
}
} // namespace
} // namespace desktop::policy

int main() { return desktop::policy::run(); }
