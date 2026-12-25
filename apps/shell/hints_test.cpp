/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keyboard hints tests
 **********************************************************/
#include "hints.h"

#include <cstdio>

namespace desktop::shell::hints {
namespace {

int failures = 0;

void check(bool held, const char *what) {
  if (!held) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

description::Node node(std::string path, description::Role role, description::Area shown,
                       std::vector<description::Action> actions, bool enabled = true) {
  description::Node made;
  made.path = std::move(path);
  made.role = role;
  made.enabled = enabled;
  made.actions = std::move(actions);
  made.bounds = made.shown = shown;
  return made;
}

void choosing() {
  using description::Action;
  using description::Role;
  auto root = node("window", Role::Column, {0, 0, 400, 300}, {});
  root.children = {
      node("window/name", Role::TextField, {8, 40, 200, 22}, {Action::Focus}),
      node("window/ok", Role::Button, {300, 260, 72, 22}, {Action::Focus, Action::Activate}),
      node("window/cancel", Role::Button, {220, 260, 72, 22}, {Action::Focus, Action::Activate}),
      node("window/never", Role::Button, {140, 260, 72, 22}, {}, false),
      node("window/hidden", Role::Button, {}, {Action::Focus, Action::Activate}),
      node("window/title", Role::Label, {8, 8, 200, 18}, {}),
      node("window/files", Role::Table, {8, 70, 380, 180},
           {Action::Focus, Action::Activate, Action::Increment}),
      node("window/agree", Role::Checkbox, {214, 42, 100, 18}, {Action::Focus, Action::Activate}),
  };
  auto found = hintsFor(root);
  check(found.size() == 5, "enabled controls in view that act or take focus are labeled");
  check(found.size() == 5 && found[0].path == "window/name" && found[1].path == "window/agree" &&
            found[2].path == "window/files" && found[3].path == "window/cancel" &&
            found[4].path == "window/ok",
        "they are in reading order, left to right along a line");
  check(found.size() == 5 && found[0].action == Action::Focus &&
            found[1].action == Action::Activate && found[2].action == Action::Focus,
        "a field and a table are focused, a check box activated");
  check(found.size() == 5 && found[0].label == "a" && found[4].label == "g",
        "labels start on the home row");
}

void labelling() {
  auto few = labels(3);
  check(few.size() == 3 && few[0] == "a" && few[2] == "d", "a few controls have one letter each");
  auto many = labels(30);
  check(many.size() == 30 && many[0] == "aa" && many[1] == "as" && many[26] == "sa",
        "more than the letters have two each");
  check(labels(1000).size() == kLetters.size() * kLetters.size(),
        "two letters label at most their combinations");
}

void narrowing() {
  std::vector<Hint> hints{{"a", {}, {}, "aa"}, {"b", {}, {}, "as"}, {"c", {}, {}, "sa"}};
  check(narrow(hints, "").matching == 3 && !narrow(hints, "").chosen, "nothing typed matches all");
  check(narrow(hints, "a").matching == 2 && !narrow(hints, "a").chosen, "a letter narrows them");
  check(narrow(hints, "as").chosen && narrow(hints, "as").chosen->path == "b",
        "a whole label chooses its control");
  check(narrow(hints, "z").matching == 0, "a letter no label begins with matches none");
}

} // namespace
} // namespace desktop::shell::hints

int main() {
  using namespace desktop::shell::hints;
  choosing();
  labelling();
  narrowing();
  return failures ? 1 : 0;
}
