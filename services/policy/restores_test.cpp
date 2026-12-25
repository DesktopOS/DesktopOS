/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How programs come back to their windows: tests
 **********************************************************/
#include "restores.h"

#include <cstdio>
#include <settings/json.h>
#include <string>

namespace desktop::policy {
namespace {

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "Restore records: %s.\n", what);
    ++failures;
  }
}

// The rules a record is held to before it is kept.
void rules() {
  check(window::acceptable({.id = "a-1"}), "a record of an id alone was refused");
  check(!window::acceptable({}) && !window::acceptable({.id = "../a"}) &&
            !window::acceptable({.id = "a.b"}) &&
            !window::acceptable({.id = std::string(window::kMaximumRestoreId + 1, 'a')}),
        "an id that cannot name a file was accepted");
  check(window::acceptable({.id = "a", .files = {{"/Home/a.txt", 3, 1}}}) &&
            window::acceptable({.id = "a", .url = "settings:sound"}),
        "a record of a file or a URL was refused");
  check(!window::acceptable({.id = "a", .files = {{"/Home/a"}}, .url = "settings:sound"}),
        "a record of both files and a URL was accepted");
  check(!window::acceptable({.id = "a", .files = {{"notes.txt"}}}) &&
            !window::acceptable({.id = "a", .files = {{"/Home/../User"}}}),
        "a path that is not absolute or plain was accepted");
  check(!window::acceptable({.id = "a", .url = "settings:sound\n"}) &&
            !window::acceptable({.id = "a", .arguments = {std::string("a\0b", 3)}}),
        "a control character or an argument cut short was accepted");
  check(!window::acceptable(
            {.id = "a", .arguments = {std::string(window::kMaximumRestoreBytes + 1, 'a')}}),
        "a record past the size limit was accepted");
}

int run() {
  rules();

  Restores restores;
  window::Restore notes{.id = "one", .files = {{"/Home/a.txt", 12, 3}}};
  check(restores.keep("Editor", notes) && !restores.keep("Editor", notes),
        "keeping the same record again was taken for a change");
  notes.files[0].line = 14;
  check(restores.keep("Editor", notes) && (restores.all().size() == 1) &&
            (*restores.find("Editor", "one") == notes),
        "a window's record was not replaced by its next");
  check(restores.keep("Files", {.id = "one", .arguments = {"/Home"}}) &&
            restores.keep("Settings", {.id = "settings", .url = "settings:sound"}) &&
            (restores.all().size() == 3) && (restores.find("Files", "one")->files.empty()),
        "another application's record of the same id was merged");
  check(!restores.find("Editor", "two") && !restores.find("editor2", "one"),
        "a record no one kept was found");

  Restores read;
  settings::Diagnostic error;
  std::string text;
  settings::Value value;
  check(settings::formatJson(restores.save(), text, error) &&
            settings::parseJson(text, value, error) && read.load(value) &&
            (read.all() == restores.all()),
        "saved records did not read back");
  check(!read.load(settings::Value(settings::Value::Array{})) && read.all().empty(),
        "a file of another shape was loaded");

  // One malformed record is left out, and the rest kept.
  check(settings::parseJson(R"({"windows": [{"application": "A", "id": "../x"},
                                {"application": "A", "id": "y", "files": [{"path": "/a",
                                "line": -1}]}, {"application": "A", "id": "z"}]})",
                            value, error) &&
            read.load(value) && (read.all().size() == 1) && read.find("A", "z"),
        "malformed records were not left out alone");

  check(restores.forget("Files", "one") && !restores.forget("Files", "one"),
        "a record was not forgotten once");
  check(restores.retain({{"Editor", "one"}, {"Files", "gone"}}) && (restores.all().size() == 1) &&
            restores.find("Editor", "one") && !restores.retain({{"Editor", "one"}}),
        "records of windows that are gone were not forgotten alone");

  // Past kPerApplication, the one kept longest ago goes, for that application alone.
  for (size_t index = 0; index < Restores::kPerApplication; ++index) {
    restores.keep("Files", {.id = std::to_string(index)});
  }
  restores.keep("Files", {.id = "last"});
  check(!restores.find("Files", "0") && restores.find("Files", "1") &&
            restores.find("Files", "last") && restores.find("Editor", "one"),
        "the record kept longest ago was not dropped alone");
  check((restores.ids("Editor") == std::vector<std::string>{"one"}) &&
            (restores.ids("Files").front() == "1") && restores.ids("Viewer").empty(),
        "an application's ids are not those it keeps");
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::policy

int main() { return desktop::policy::run(); }
