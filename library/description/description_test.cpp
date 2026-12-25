/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Naming, finding, ordering and printing descriptions, checked
 *   Desktop Description Library
 **********************************************************/
#include <cstdio>
#include <description/description.h>
#include <string>

// What can be done with a description without a message or a machine to boot.
namespace {

using namespace desktop::description;

int failures = 0;

void check(bool held, const char *what) {
  if (!held) {
    printf("failed: %s\n", what);
    ++failures;
  }
}

Table volumes() {
  Table table;
  table.columns = {{.key = "volume", .title = "Volume"},
                   {.key = "size", .title = "Size", .alignEnd = true, .numeric = true},
                   {.key = "used", .title = "Used", .numeric = true, .meter = true}};
  table.rows = {{.cells = {"/User", "20 GB", "35%"}, .values = {{}, 20.0, 0.35}},
                {.cells = {"/boot", "512 MB", "7%"}, .values = {{}, 0.5, 0.07}},
                {.cells = {"/Désk", "3 GB", "-"}, .values = {{}, 3.0, {}}}};
  table.count = table.rows.size();
  return table;
}

void names() {
  check(nameOf(Role::TextField) == "textField" && nameOf(Role::Splitter) == "splitter", "roles");
  check(nameOf(static_cast<Role>(200)) == "unknown", "a role this build does not know");
  check(actionNamed("Activate") == Action::Activate && !actionNamed("activat"), "actions");
}

void paths() {
  Node root;
  root.path = "window";
  root.children.resize(2);
  root.children[0].path = "window/footer";
  root.children[0].children.resize(1);
  root.children[0].children[0].path = "window/footer/apply";
  root.children[1].path = "window/reapply";
  check(find(root, "") == &root, "an empty path is the root");
  check(find(root, "apply") == &root.children[0].children[0], "a path is found by its end");
  check(find(root, "window/reapply") == &root.children[1], "a whole path is found");
  check(!find(root, "ply"), "part of a key names nothing");
}

void orders() {
  auto table = volumes();
  using Rows = std::vector<size_t>;
  check(ordered(table, {}) == Rows{0, 1, 2}, "no order leaves the rows as they are");
  check(ordered(table, {"size", false}) == Rows{1, 2, 0}, "numbers sort by what they come to");
  check(ordered(table, {"size", true}) == Rows{0, 2, 1}, "and the other way");
  check(ordered(table, {"used", false}) == Rows{1, 0, 2} &&
            ordered(table, {"used", true}) == Rows{0, 1, 2},
        "a row without a value is last either way");
  check(ordered(table, {"volume", false}) == Rows{1, 2, 0}, "text sorts ignoring case");
}

void texts() {
  check(textOf(volumes()) == "VOLUME    SIZE  USED\n"
                             "/User    20 GB  35%\n"
                             "/boot   512 MB  7%\n"
                             "/Désk     3 GB  -\n",
        "a table as text");
  Table list;
  list.columns = {{.key = "item"}};
  list.rows = {{.cells = {"One"}}, {.cells = {"Two"}}};
  check(textOf(list) == "One\nTwo\n", "a list without titles");
}

void soundness() {
  auto table = volumes();
  check(sound(table), "a table is sound");
  check(!sound({}), "one without columns is not");
  auto wrong = table;
  wrong.count = 4;
  check(!sound(wrong), "nor one missing rows");
  wrong = table;
  wrong.rows[1].cells.pop_back();
  check(!sound(wrong), "nor one with a cell missing");
  wrong = table;
  wrong.rows[1].values.pop_back();
  check(!sound(wrong), "nor one with a value missing");
  wrong = table;
  wrong.columns[1].key = "volume";
  check(!sound(wrong), "nor one with two columns alike");
  wrong = table;
  wrong.commands = {{.title = "End", .command = "kill\n"}};
  check(!sound(wrong), "nor one whose command would run itself");
  wrong = table;
  wrong.rows[0].identity = "a\rb";
  check(!sound(wrong), "nor one whose identity would");
}

} // namespace

int main() {
  names();
  paths();
  orders();
  texts();
  soundness();
  if (failures) {
    printf("%d description checks failed\n", failures);
    return 1;
  }
  printf("descriptions hold\n");
  return 0;
}
