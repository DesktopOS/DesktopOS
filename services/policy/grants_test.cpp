/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Files given to programs: tests
 **********************************************************/
#include "grants.h"

#include <applications/identity.h>
#include <cstdio>
#include <settings/json.h>
#include <string>

namespace desktop::policy {
namespace {

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "Grants: %s.\n", what);
    ++failures;
  }
}

int run() {
  Grants grants;
  const auto &first = grants.add("Notes", "/Home/a.txt", false, "token-a", 10);
  check(first.token == "token-a", "a new grant did not keep its token");

  // The same path again keeps its token, and becomes writable if this one is.
  const auto &again = grants.add("Notes", "/home/A.txt", true, "token-b", 20);
  check((again.token == "token-a") && again.write && (again.used == 20) &&
            (grants.all().size() == 1),
        "a path given again was not kept under its token");

  // Another program's grant of the same path is its own.
  grants.add("/User/Apps/Paint/Paint", "/Home/a.txt", false, "token-c", 30);
  check(grants.all().size() == 2, "another program's grant of a path was merged");

  // A token gives only to the program it was given to.
  check(grants.use("Notes", "token-a", 40) && (grants.use("Notes", "token-a", 40)->used == 40),
        "a program's own token was not honored");
  check(!grants.use("Notes", "token-c", 40), "another program's token was honored");
  check(!grants.use("Notes", "token-x", 40), "an unknown token was honored");

  check(!grants.forget("Notes", "token-c") && grants.forget("Notes", "token-a") &&
            !grants.use("Notes", "token-a", 50),
        "forgetting did not forget only the program's own");

  // Past the bound, what was given longest ago goes.
  Grants many;
  for (size_t index = 0; index < Grants::kPerApplication; ++index) {
    many.add("Notes", "/Home/" + std::to_string(index), false, "t" + std::to_string(index),
             static_cast<int64_t>(index == 7 ? 0 : 100 + index));
  }
  many.add("Paint", "/Home/picture", false, "paint", 1);
  many.add("Notes", "/Home/new", false, "new", 1000);
  check((many.all().size() == Grants::kPerApplication + 1) && !many.use("Notes", "t7", 2000) &&
            many.use("Notes", "t8", 2000) && many.use("Paint", "paint", 2000),
        "the bound did not drop the program's grant given longest ago");

  // What is saved loads again, without the malformed.
  Grants saved;
  saved.add("Notes", "/Home/a.txt", true, "token-a", 10);
  saved.add("Paint", "/Home/b.png", false, "token-b", 20);
  std::string text;
  settings::Diagnostic error;
  check(settings::formatJson(saved.save(), text, error), "the grants could not be written");
  Grants loaded;
  settings::Value value;
  check(settings::parseJson(text, value, error) && loaded.load(value) &&
            (loaded.all() == saved.all()),
        "saved grants did not load as they were");

  check(settings::parseJson(R"({"grants": [
          {"application": "Notes", "path": "relative", "write": false, "token": "a", "used": 1},
          {"application": "Notes", "path": "/Home/x", "write": "yes", "token": "b", "used": 1},
          {"application": "", "path": "/Home/x", "write": false, "token": "c", "used": 1},
          {"application": "Notes", "path": "/Home/x", "write": false, "token": "d", "used": 1}]})",
                            value, error) &&
            loaded.load(value) && (loaded.all().size() == 1) && (loaded.all()[0].token == "d"),
        "malformed grants were loaded");
  check(!loaded.load(settings::Value(std::string("grants"))) && loaded.all().empty(),
        "something other than grants was loaded");

  // Files are kept only for applications: the system's, named by their catalog names, and what is
  // inside a bundle installed in /User/Apps.
  using applications::keptFor;
  check(keptFor("Notes") && keptFor("/User/Apps/Paint/Paint") &&
            keptFor("/user/apps/Git/libexec/git-core/git-remote-https"),
        "an application's files were not kept");
  check(!keptFor("") && !keptFor("/Home/Build/Paint/Paint") && !keptFor("/User/Apps/Paint") &&
            !keptFor("/User/Apps/../Home/Paint/Paint") && !keptFor("/Volumes/Stick/Paint/Paint"),
        "files were kept for a program that is not installed");

  return failures;
}
} // namespace
} // namespace desktop::policy

int main() { return desktop::policy::run(); }
