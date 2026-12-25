/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Proposed settings tests
 *   Desktop Policy Service
 **********************************************************/
#include "proposals.h"

#include <filesystem>
#include <fstream>
#include <settings/store.h>
#include <sstream>
#include <stdio.h>
#include <stdlib.h>

namespace {

using desktop::policy::Change;
using desktop::policy::Proposed;
using desktop::policy::readProposed;
using desktop::settings::Roots;

int failures = 0;

void check(bool condition, const std::string &what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
  }
}

constexpr char kMouse[] = R"({
  "title": "Mouse", "type": "object", "additionalProperties": false, "x-proposable": true,
  "properties": {
    "speed": {"type": "number", "title": "Pointer speed", "minimum": 0.25, "maximum": 4.0,
              "default": 1.0, "x-ui-unit": "x"},
    "natural": {"type": "boolean", "title": "Natural scrolling", "default": false},
    "size": {"type": "integer", "title": "Size", "default": 13, "x-ui-unit": "units"},
    "place": {"type": "string", "enum": ["fill", "fit"], "title": "Placement", "default": "fill",
              "x-ui-enum-titles": ["Fill the screen", "Fit"]},
    "image": {"type": "string", "title": "Image", "default": "/a", "x-proposable": false},
    "fixed": {"type": "boolean", "title": "Fixed", "default": true, "readOnly": true},
    "fonts": {"type": "object", "title": "Fonts", "additionalProperties": false, "properties": {
      "family": {"type": "string", "title": "Family", "default": "Noto Sans"}}},
    "devices": {"type": "object", "title": "Devices", "default": {"Trackball": {}},
      "additionalProperties": {"type": "object", "additionalProperties": false, "properties": {
        "speed": {"type": "number", "title": "Pointer speed", "minimum": 0.25}}}}
  }
})";
// The same, but for its opting in.
constexpr char kSandbox[] = R"({
  "title": "Sandbox", "type": "object", "additionalProperties": false,
  "properties": {"level": {"type": "integer", "title": "Level", "default": 1}}
})";

void write(const std::filesystem::path &path, const std::string &text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream(path) << text;
}

std::string read(const std::filesystem::path &path) {
  std::ostringstream text;
  text << std::ifstream(path).rdbuf();
  return text.str();
}

class Scratch {
public:
  Scratch() {
    char made[] = "/tmp/proposals-XXXXXX";
    root = mkdtemp(made) ? made : "";
    roots.system = root / "system";
    roots.user = root / "user";
    roots.bundles = root / "bundles";
    roots.state = root / "state";
    write(root / "system/System/Mouse.schema.json", kMouse);
    write(root / "system/System/Sandbox.schema.json", kSandbox);
    write(root / "system/Apps/Editor.schema.json", kMouse);
  }
  ~Scratch() { std::filesystem::remove_all(root); }

  std::filesystem::path root;
  Roots roots;
};

// What may be proposed is said in the words of its schema, and the rest is refused.
void testReading() {
  Scratch scratch;
  std::vector<Change> changes;
  std::string problem;
  auto one = [&](const char *key, const char *value) {
    return readProposed(scratch.roots, {{key, value}}, changes, problem);
  };
  auto says = [&](const char *title, const char *from, const char *to) {
    return (changes.size() == 1) && (changes[0].title == title) && (changes[0].from == from) &&
           (changes[0].to == to);
  };
  check(one("system.mouse.speed", "0.7") && says("Mouse > Pointer speed", "1x", "0.7x"),
        "a number is read: " + problem);
  check(one("system.mouse.natural", "true") && says("Mouse > Natural scrolling", "off", "on"),
        "a switch is read");
  check(one("system.mouse.size", "14") && says("Mouse > Size", "13 units", "14 units"),
        "a number has its unit");
  check(one("system.mouse.place", "fit") && says("Mouse > Placement", "Fill the screen", "Fit"),
        "a choice is said as its title");
  check(one("system.mouse.fonts.family", "Noto Serif") &&
            says("Mouse > Fonts > Family", "\u201cNoto Sans\u201d", "\u201cNoto Serif\u201d"),
        "text is read, and where it is said");
  check(one("system.mouse.devices.Trackball.speed", "2") &&
            says("Mouse > Devices > Trackball > Pointer speed", "not set", "2"),
        "one in an entry that is there is read: " +
            (changes.empty() ? problem
                             : changes[0].title + ": " + changes[0].from + " to " + changes[0].to));
  check(one("system.mouse.speed", "1.0") && changes.empty(), "one that has the value is left out");

  for (const auto &[key, value, what] : std::initializer_list<std::array<const char *, 3>>{
           {"system.mouse.speed", "9", "a value out of range"},
           {"system.mouse.speed", "fast", "text for a number"},
           {"system.mouse.place", "tile", "a choice there is not"},
           {"system.mouse.fonts.family", "A\nB", "text of two lines"},
           {"system.mouse.fonts.family", "A\u202eB", "text that reads another way"},
           {"system.mouse.image", "/b", "a setting its schema withholds"},
           {"system.mouse.fixed", "false", "a setting nothing changes"},
           {"system.mouse.fonts", "{}", "several settings at once"},
           {"system.mouse.devices.Mine.speed", "2", "an entry that is not there"},
           {"system.mouse.none", "2", "a setting there is not"},
           {"system.mouse", "{}", "a whole domain"},
           {"system.sandbox.level", "2", "a domain that did not opt in"},
           {"system.none.level", "2", "a domain there is not"},
           {"apps.editor.speed", "2", "an application's setting"},
           {"system..speed", "2", "a key that is none"},
       }) {
    problem.clear();
    check(!one(key, value) && !problem.empty(), std::string(what) + " is refused");
  }
  check(!readProposed(scratch.roots, {}, changes, problem), "nothing is refused");
  check(!readProposed(scratch.roots, {{"system.mouse.speed", "2"}, {"system.mouse.speed", "3"}},
                      changes, problem),
        "a setting named twice is refused");
  check(!readProposed(scratch.roots, std::vector<Proposed>(11, {"system.mouse.speed", "2"}),
                      changes, problem),
        "too many are refused");
}

// Changes are written together, beside what was written while the person was asked.
void testWriting() {
  Scratch scratch;
  std::vector<Change> changes;
  std::string problem;
  check(readProposed(scratch.roots,
                     {{"system.mouse.speed", "0.7"}, {"system.mouse.natural", "true"}}, changes,
                     problem) &&
            (changes.size() == 2),
        "two are read");
  auto file = scratch.root / "user/System/Mouse.json";
  write(file, R"({"size": 20})");
  check(desktop::policy::makeChanges(scratch.roots, changes, problem),
        "they are written: " + problem);
  auto text = read(file);
  check((text.find("0.7") != std::string::npos) && (text.find("true") != std::string::npos) &&
            (text.find("20") != std::string::npos),
        "with what was there: " + text);
}
} // namespace

int main() {
  testReading();
  testWriting();
  if (failures) {
    fprintf(stderr, "%d proposed setting check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
