/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Workspace tests
 *   Desktop Core Program
 **********************************************************/
#include "workspaces.h"

#include <stdio.h>
#include <string>
#include <vector>

namespace {

using desktop::compositor::Rectangle;
using desktop::compositor::Workspaces;

int failures = 0;

void check(const char *what, bool got) {
  if (!got) {
    printf("%s\n", what);
    ++failures;
  }
}

std::vector<std::string> names(const Workspaces &workspaces) {
  std::vector<std::string> names;
  for (const auto &workspace : workspaces.all()) {
    names.push_back(workspace.name);
  }
  return names;
}
} // namespace

int main() {
  // One workspace to start with, and new ones named for the lowest number free.
  {
    Workspaces workspaces;
    check("there is one workspace to start with", workspaces.count() == 1);
    check("named with a number", workspaces.shown().name == "Workspace 1");
    auto generation = workspaces.generation();
    check("a new one goes last", workspaces.create() == 1);
    check("and counts as a change", workspaces.generation() != generation);
    check("without being shown", workspaces.position() == 0);
    check("a named one keeps its name", workspaces.create("Mail") == 2);
    check("renaming the first frees its number", workspaces.rename(0, "Code"));
    check("which the next takes", workspaces.create() == 3);
    check("in order", names(workspaces) ==
                          std::vector<std::string>{"Code", "Workspace 2", "Mail", "Workspace 1"});

    check("an empty name is refused", !workspaces.rename(1, ""));
    check("so is an overlong one", !workspaces.rename(1, std::string(65, 'a')));
    check("and an unknown position", !workspaces.rename(9, "Nine"));
    check("an overlong name makes nothing",
          workspaces.create(std::string(65, 'a')) == workspaces.count());

    auto identifier = workspaces.all()[2].identifier;
    check("an identifier finds its workspace", workspaces.find(identifier) == 2);
    workspaces.erase(1);
    check("and still does once others move", workspaces.find(identifier) == 1);
    check("a deleted one is not found", workspaces.find(999) == workspaces.count());

    while (workspaces.create() != workspaces.count()) {
    }
    check("there are at most kMaximumCount", workspaces.count() == Workspaces::kMaximumCount);
  }

  // Each workspace has its own windows, and only the one shown is visible.
  {
    Workspaces workspaces;
    workspaces.resize(1000, 800);
    workspaces.shown().layout.add(1);
    workspaces.shown().layout.add(2, 1);
    workspaces.create();
    check("showing an unknown workspace is refused", !workspaces.show(5));
    check("showing another is allowed", workspaces.show(1));
    check("which is shown", workspaces.position() == 1);
    check("the first's windows are not visible", !workspaces.visible(2));
    workspaces.shown().layout.add(3);
    workspaces.shown().floating.add(4, {10, 10, 300, 200});
    check("the second's are", workspaces.visible(3) && workspaces.visible(4));
    check("each is held by its own", workspaces.holding(1) == &workspaces.all()[0] &&
                                         workspaces.holding(4) == &workspaces.all()[1]);
    check("a window none holds has no workspace", workspaces.holding(9) == nullptr);
    check("each is laid out for the screen",
          workspaces.all()[0].layout.areaOf(1) == Rectangle{0, 0, 1000, 800} &&
              workspaces.all()[1].layout.areaOf(3) == Rectangle{0, 0, 1000, 800});

    workspaces.resize(800, 600);
    check("including the one hidden",
          workspaces.all()[0].layout.areaOf(2) == Rectangle{0, 0, 800, 600});
  }

  // Sending a window moves it, a tiled one as a tab of the stack focused there.
  {
    Workspaces workspaces;
    workspaces.resize(1000, 800);
    auto &first = workspaces.shown();
    first.layout.add(1);
    first.layout.add(2, 1);
    first.floating.add(3, {100, 100, 300, 200});
    workspaces.create();

    uint32_t successor = 0;
    check("a window is sent", workspaces.send(2, 1, successor));
    check("its old stack shows the tab before it", successor == 1);
    check("and it is in the other", workspaces.all()[1].layout.holds(2));
    check("as that workspace's focus", workspaces.all()[1].focus == 2);
    check("and nowhere else", !workspaces.all()[0].holds(2));

    check("sending to where it is does nothing", !workspaces.send(2, 1, successor));
    check("as does sending what none holds", !workspaces.send(9, 0, successor));
    check("or sending nowhere", !workspaces.send(1, 7, successor));

    check("a floating window is sent", workspaces.send(3, 1, successor));
    check("and floats where it was",
          workspaces.all()[1].floating.areaOf(3) == Rectangle{100, 100, 300, 200});

    // The next tiled window joins the stack of the focus, which is floating, so the largest.
    workspaces.send(1, 1, successor);
    check("a window sent beside a floating focus joins the largest stack",
          workspaces.all()[1].layout.tabs(2) == std::vector<uint32_t>{2, 1});
    check("the stack it left went with it", successor == 0);

    check("forgetting a window removes it", workspaces.forget(3) == 0 && !workspaces.holding(3));
  }

  // Deleting a workspace gives its windows to the one before, and shows that one if it was shown.
  {
    Workspaces workspaces;
    workspaces.resize(1000, 800);
    workspaces.shown().layout.add(1);
    workspaces.create();
    workspaces.create();
    workspaces.show(1);
    workspaces.shown().layout.add(2);
    workspaces.shown().layout.add(3, 2);
    workspaces.shown().layout.split(3, desktop::compositor::Side::kRight);
    workspaces.shown().floating.add(4, {0, 0, 300, 200});
    workspaces.shown().floating.add(5, {50, 50, 300, 200});

    check("the only workspace cannot be deleted", Workspaces().erase(0) == false);
    check("an unknown one cannot", !workspaces.erase(7));
    check("the one shown can", workspaces.erase(1));
    check("which shows the one before", workspaces.position() == 0);
    check("whose stack takes the tiled windows as tabs",
          workspaces.shown().layout.tabs(1) == std::vector<uint32_t>{1, 2, 3});
    check("and which floats the floating ones in their order",
          workspaces.shown().floating.order() == std::vector<uint32_t>{4, 5});

    workspaces.show(1);
    workspaces.shown().layout.add(6);
    workspaces.show(0);
    check("deleting the first gives its windows to the next", workspaces.erase(0));
    check("which is shown in its place", workspaces.position() == 0);
    check("with them", workspaces.shown().layout.tabs(6).size() == 4);

    workspaces.create();
    workspaces.create();
    workspaces.show(2);
    workspaces.erase(0);
    check("deleting one before the shown one keeps that shown", workspaces.position() == 1);
  }

  if (failures) {
    printf("%d workspace check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
