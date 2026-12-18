/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recent documents: tests
 **********************************************************/
#include "recents.h"

#include <applications/identity.h>
#include <cstdio>
#include <settings/json.h>
#include <string>

namespace desktop::policy {
namespace {

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "Recent documents: %s.\n", what);
    ++failures;
  }
}

int run() {
  Recents recents;
  recents.add("Notes", "/Home/a.txt", false, 10);
  recents.add("Notes", "/Home/b.txt", false, 20);
  auto listed = recents.of("Notes");
  check((listed.size() == 2) && (listed[0].path == "/Home/b.txt") &&
            (listed[1].path == "/Home/a.txt"),
        "an application's documents were not listed most recent first");

  // The same path again, in another case, moves to the top, and becomes writable if this one is.
  recents.add("Notes", "/home/A.txt", true, 30);
  listed = recents.of("Notes");
  check((recents.all().size() == 2) && (listed[0].path == "/Home/a.txt") && listed[0].write &&
            (listed[0].used == 30),
        "a path given again was not kept once, at the top, writable");

  // Another application's document of the same path is its own.
  recents.add("/User/Apps/Paint/Paint", "/Home/a.txt", false, 40);
  check((recents.all().size() == 3) && (recents.of("/User/Apps/Paint/Paint").size() == 1) &&
            !recents.of("/User/Apps/Paint/Paint")[0].write,
        "another application's document of a path was merged");

  // Past kPerApplication, the one given longest ago is dropped, for that application alone.
  Recents full;
  for (size_t index = 0; index < Recents::kPerApplication; ++index) {
    full.add("Notes", "/Home/" + std::to_string(index), false, static_cast<int64_t>(index + 1));
  }
  full.add("Other", "/Home/other", false, 1);
  full.add("Notes", "/Home/new", false, 1000);
  auto notes = full.of("Notes");
  check((notes.size() == Recents::kPerApplication) && (notes.front().path == "/Home/new") &&
            (notes.back().path == "/Home/1") && (full.of("Other").size() == 1),
        "the document given longest ago was not dropped alone");

  // Saved and loaded again as they were; malformed ones are left out.
  Recents loaded;
  check(loaded.load(recents.save()) && (loaded.all() == recents.all()),
        "saved documents did not load as they were");
  settings::Value value;
  settings::Diagnostic error;
  check(settings::parseJson(R"({"recent": [
          {"application": "Notes", "path": "relative", "write": false, "used": 1},
          {"application": "Notes", "path": "/Home/x", "write": "yes", "used": 1},
          {"application": "", "path": "/Home/x", "write": false, "used": 1},
          {"application": "Notes", "path": "/Home/x", "write": false},
          {"application": "Notes", "path": "/Home/y", "write": false, "used": 1}]})",
                            value, error) &&
            loaded.load(value) && (loaded.all().size() == 1) && (loaded.all()[0].path == "/Home/y"),
        "malformed documents were loaded");
  check(!loaded.load(settings::Value(std::string("recent"))) && loaded.all().empty(),
        "something other than recent documents was loaded");

  // One forgotten, then the rest at once; another application's are left.
  check(recents.forget("Notes", "/HOME/b.txt") && (recents.of("Notes").size() == 1) &&
            !recents.forget("Notes", "/Home/b.txt"),
        "a document was not forgotten alone");
  check(recents.forget("Notes", "") && recents.of("Notes").empty() && (recents.all().size() == 1) &&
            !recents.forget("Notes", ""),
        "an application's documents were not forgotten at once, or another's were");

  // The service waits for no program that may be waiting for it.
  check(Recents::lookedFor("/Home/a.txt") && Recents::lookedFor("/user/Home/a.txt") &&
            !Recents::lookedFor("/Volumes/Linux/a.txt") && !Recents::lookedFor("/Users/a.txt"),
        "a document elsewhere than on the user volume was looked for, or one there was not");

  // Documents are kept only for applications: the system's, named by their catalog names, and what
  // is inside a bundle installed in /User/Apps.
  using applications::keptFor;
  check(keptFor("Notes") && keptFor("/User/Apps/Paint/Paint") &&
            keptFor("/user/apps/Git/libexec/git-core/git-remote-https"),
        "an application's documents were not kept");
  check(!keptFor("") && !keptFor("/Home/Build/Paint/Paint") && !keptFor("/User/Apps/Paint") &&
            !keptFor("/User/Apps/../Home/Paint/Paint") && !keptFor("/Volumes/Stick/Paint/Paint"),
        "documents were kept for a program that is not installed");

  return failures;
}
} // namespace
} // namespace desktop::policy

int main() { return desktop::policy::run(); }
