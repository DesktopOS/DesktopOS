/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Launch entries applications keep for themselves: tests
 **********************************************************/
#include "entries.h"

#include <cstdio>
#include <string>

namespace desktop::policy {
namespace {

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "Entries: %s.\n", what);
    ++failures;
  }
}

const std::string kBrowser = "/User/Apps/Browser/Browser";

loader::KeptEntry entry(std::string application, std::string id, std::string name,
                        std::string icon = {}) {
  loader::KeptEntry made;
  made.application = std::move(application);
  made.id = std::move(id);
  made.launch.name = std::move(name);
  made.launch.arguments = {"--app-id=" + made.id};
  made.launch.icon = std::move(icon);
  return made;
}

int run() {
  Entries entries;
  std::string replaced;
  check(entries.add(entry(kBrowser, "Default/mail", "Mail", "aa"), replaced) ==
                Entries::Added::kAdded &&
            replaced.empty(),
        "an entry was not kept");

  // The same id again replaces it, saying which icon it had; another id is another entry.
  check(entries.add(entry(kBrowser, "Default/mail", "Mail Again", "bb"), replaced) ==
                Entries::Added::kReplaced &&
            (replaced == "aa") && (entries.all().size() == 1) &&
            (entries.all().front().launch.name == "Mail Again"),
        "an entry kept again by its id did not replace the one before");
  (void)entries.add(entry(kBrowser, "Default/maps", "Maps", "bb"), replaced);
  check(entries.of(kBrowser).size() == 2, "a second id was not a second entry");

  // Another application's entry of the same id is its own.
  (void)entries.add(entry("Terminal", "Default/mail", "Agent"), replaced);
  check((entries.of(kBrowser).size() == 2) && (entries.of("Terminal").size() == 1),
        "one application's entries were another's");

  // Icons are shared by entries with the same picture, and named by none once all are forgotten.
  std::string icon;
  check(entries.uses("bb") && !entries.uses("aa") && !entries.uses(""),
        "the icons in use were not known");
  check(entries.forget(kBrowser, "Default/mail", icon) && (icon == "bb") && entries.uses("bb"),
        "forgetting an entry did not say its icon, or forgot the other's");
  check(!entries.forget(kBrowser, "Default/mail", icon), "an entry was forgotten twice");
  check(entries.forget(kBrowser, "Default/maps", icon) && !entries.uses("bb"),
        "an icon no entry names was still in use");

  // An application keeps at most kPerApplication, and replaces one past it.
  Entries many;
  for (size_t index = 0; index < Entries::kPerApplication; ++index) {
    (void)many.add(entry(kBrowser, std::to_string(index), "Entry"), replaced);
  }
  check(many.add(entry(kBrowser, "more", "More"), replaced) == Entries::Added::kFull &&
            (many.of(kBrowser).size() == Entries::kPerApplication) &&
            many.add(entry(kBrowser, "0", "Again"), replaced) == Entries::Added::kReplaced &&
            many.add(entry("Other", "more", "More"), replaced) == Entries::Added::kAdded,
        "the most an application keeps was not kept to, or was kept to for another");

  // Saved and loaded again as they were, in order.
  (void)entries.add(entry(kBrowser, "Default/photos", "Photos", "cc"), replaced);
  Entries loaded;
  check(loaded.load(entries.save()) && (loaded.all() == entries.all()),
        "entries did not load as they were saved");

  // A malformed entry is left out, and what is not the file's shape at all is refused.
  check(loaded.load(R"({"entries": [
          {"application": "/User/Apps/Browser/Browser", "id": "a", "launch": {"name": "A"}},
          {"application": "/User/Apps/Browser/Browser", "id": "", "launch": {"name": "B"}},
          {"application": "", "id": "c", "launch": {"name": "C"}},
          {"application": "/User/Apps/Browser/Browser", "id": "d", "launch": {"name": ""}},
          {"application": "/User/Apps/Browser/Browser", "id": "e", "launch": {"name": "E",
           "icon": "Not An Icon"}},
          {"application": "/User/Apps/Browser/Browser", "id": "f", "launch": {"name": "F",
           "colour": "red"}},
          "g"
        ]})") &&
            (loaded.all().size() == 1) && (loaded.all().front().id == "a"),
        "malformed entries were loaded");
  check(!loaded.load("[]") && !loaded.load("{}") && !loaded.load("not JSON") &&
            loaded.all().empty(),
        "a file that is not entries was loaded");
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::policy

int main() {
  auto result = desktop::policy::run();
  if (result == 0) {
    std::printf("All entry checks passed.\n");
  }
  return result;
}
