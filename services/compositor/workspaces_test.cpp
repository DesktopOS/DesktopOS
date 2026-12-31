/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Workspace tests
 *   Desktop Core Program
 **********************************************************/
#include "workspaces.h"

#include <algorithm>
#include <optional>
#include <settings/json.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace {

using desktop::compositor::Rectangle;
namespace arrangement = desktop::compositor::arrangement;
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

std::string text(const Workspaces &workspaces) {
  std::string text;
  desktop::settings::Diagnostic error;
  check("what is saved is JSON", desktop::settings::formatJson(workspaces.save(), text, error));
  return text;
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
    workspaces.resize(0, 1000, 800);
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

    workspaces.resize(0, 800, 600);
    check("including the one hidden",
          workspaces.all()[0].layout.areaOf(2) == Rectangle{0, 0, 800, 600});
  }

  // Fullscreen belongs to a window and leaves its normal placement available for restoration.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    here.layout.add(1);
    here.layout.add(2, 1);
    here.layout.split(2, desktop::compositor::Side::kRight);
    here.layout.add(3, 2);
    here.floating.add(4, {70, 90, 300, 200});
    auto tiled = here.areaOf(2);
    auto floating = here.areaOf(4);
    check("a tiled tab can enter fullscreen", here.fullScreen(2));
    check("fullscreen selects the individual tab", here.layout.selected(3) == 2);
    check("it keeps its original tile", here.areaOf(2) == tiled);
    check("it keeps neighboring tiles", here.areaOf(1) == Rectangle{0, 0, 500, 800});
    check("an unknown target is refused without leaving",
          !here.fullScreen(99) && here.fullScreen() == 2);
    here.fullScreen(0);
    check("leaving restores normal placement", !here.fullScreen() && here.areaOf(2) == tiled);
    check("a floating window can enter fullscreen", here.fullScreen(4));
    check("with its original floating rectangle preserved", here.areaOf(4) == floating);
    here.fullScreen(0);
    check("leaving keeps that rectangle", here.areaOf(4) == floating);
    here.fullScreen(2);
    workspaces.forget(2);
    check("closing the target exits fullscreen instead of inheriting it",
          !here.fullScreen() && here.layout.shown(3));
    here.fullScreen(4);
    workspaces.forget(1);
    check("closing another window leaves fullscreen active", here.fullScreen() == 4);
    workspaces.create();
    workspaces.show(1);
    check("another workspace has its own fullscreen state", !workspaces.shown().fullScreen());
    workspaces.show(0);
    check("returning restores fullscreen", workspaces.shown().fullScreen() == 4);
    uint32_t successor = 0;
    workspaces.send(4, 1, successor);
    check("sending the target exits fullscreen", !workspaces.at(0).fullScreen());
    check("and preserves its floating placement", workspaces.at(1).areaOf(4) == floating);
    check("fullscreen is not carried to the destination", !workspaces.at(1).fullScreen());
  }

  // Sending a window moves it, a tiled one beside the only stack there or as a tab of the one
  // focused.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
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

    workspaces.send(1, 1, successor);
    check("a window sent where one stack is shown goes beside it",
          workspaces.all()[1].layout.areaOf(1) == Rectangle{500, 0, 500, 800} &&
              workspaces.all()[1].layout.areaOf(2) == Rectangle{0, 0, 500, 800});
    check("the stack it left went with it", successor == 0);

    workspaces.at(0).layout.add(5);
    workspaces.send(5, 1, successor);
    check("with two shown, a window sent joins the stack focused there",
          workspaces.all()[1].layout.tabs(1) == std::vector<uint32_t>{1, 5});
    workspaces.at(1).focus = 3;
    workspaces.at(0).layout.add(6);
    workspaces.send(6, 1, successor);
    check("and beside a floating focus, the largest stack, the newest of equals",
          workspaces.all()[1].layout.tabs(1) == std::vector<uint32_t>{1, 5, 6});

    check("forgetting a window removes it", workspaces.forget(3) == 0 && !workspaces.holding(3));
  }

  // A window dragged onto the panel goes to the workspace whose target is under the pointer, but
  // not to its own, nor to one that has gone.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.shown().layout.add(1);
    workspaces.create();
    workspaces.create();
    auto own = workspaces.all()[0].identifier;
    auto second = workspaces.all()[1].identifier;
    auto third = workspaces.all()[2].identifier;
    std::vector<desktop::compositor::WorkspaceTarget> targets{
        {own, {0, 0, 50, 29}}, {second, {50, 0, 60, 29}}, {third, {110, 0, 40, 29}}};

    check("a target is found under the pointer",
          workspaces.targetAt(targets, 1, 80, 10) == &targets[1]);
    check("along its edges too", workspaces.targetAt(targets, 1, 50, 0) == &targets[1] &&
                                     workspaces.targetAt(targets, 1, 109, 28) == &targets[1]);
    check("and the next beside it", workspaces.targetAt(targets, 1, 110, 10) == &targets[2]);
    check("the workspace holding the window is no target",
          !workspaces.targetAt(targets, 1, 10, 10));
    check("nor is anywhere past the targets", !workspaces.targetAt(targets, 1, 150, 10) &&
                                                  !workspaces.targetAt(targets, 1, 80, 29) &&
                                                  !workspaces.targetAt(targets, 1, -1, 10));
    check("a window no workspace holds goes nowhere", !workspaces.targetAt(targets, 9, 80, 10));

    workspaces.erase(1);
    check("a deleted workspace's target is passed over", !workspaces.targetAt(targets, 1, 80, 10));
    targets.insert(targets.begin(), {second, {0, 0, 200, 29}});
    check("as is any naming it, for the next holding the point",
          workspaces.targetAt(targets, 1, 120, 10) == &targets[3]);
  }

  // A target held for the delay shows its workspace, once; moving off it or to another starts
  // again.
  {
    using desktop::compositor::Spring;
    Spring spring;
    uint32_t window = 0;
    check("nothing held has no deadline", spring.hold(1, 0, 100) == 0 && spring.deadline() == 0);
    check("holding a target starts the delay", spring.hold(1, 7, 1000) == 1000 + Spring::kDelay);
    check("holding it still does not start it again", spring.hold(1, 7, 2000) == 0);
    check("which is not over before its time",
          spring.due(1000 + Spring::kDelay - 1, window) == 0 && window == 0);
    check("and then names the workspace", spring.due(1000 + Spring::kDelay, window) == 7);
    check("with the window held", window == 1);
    check("only once", spring.due(1000 + 2 * Spring::kDelay, window) == 0);

    spring.hold(1, 7, 5000);
    check("another target starts again", spring.hold(1, 8, 5000 + Spring::kDelay / 2) ==
                                             5000 + Spring::kDelay / 2 + Spring::kDelay);
    check("so the first one's time passes unnoticed",
          spring.due(5000 + Spring::kDelay, window) == 0);
    spring.hold(1, 0, 6000);
    check("moving off the targets forgets them",
          spring.deadline() == 0 && spring.due(1'000'000'000, window) == 0);
    check("as moving back on starts again", spring.hold(1, 8, 7000) == 7000 + Spring::kDelay);
    spring.release();
    check("and the drag ending forgets it", spring.due(1'000'000'000, window) == 0);
  }

  // Deleting a workspace gives its windows to the one before, and shows that one if it was shown.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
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

  // An application's window goes back to the stack its last one closed in, which collapsed
  // meanwhile and takes back its space. With its places all taken by its windows open, the next
  // goes where any new window goes.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    check("an unknown application is tiled",
          workspaces.open(1, "Editor", 0, middle) == Workspaces::Opened::kTiled);
    check("filling the screen", here.layout.areaOf(1) == Rectangle{0, 0, 1000, 800});
    workspaces.open(2, "Terminal", 1, middle);
    auto right = here.layout.stack(2);
    check("the next goes beside it", here.layout.areaOf(2) == Rectangle{500, 0, 500, 800});
    check("a window knows its application", workspaces.applicationOf(2) == "Terminal");

    workspaces.forget(2);
    check("its stack collapses rather than going", here.layout.collapsed(right));
    check("leaving the screen to the other", here.layout.areaOf(1) == Rectangle{0, 0, 1000, 800});
    check("its application is forgotten with it", workspaces.applicationOf(2).empty());

    workspaces.open(3, "Terminal", 1, middle);
    check("the application goes back", here.layout.stack(3) == right);
    check("taking back its half", here.layout.areaOf(3) == Rectangle{500, 0, 500, 800});
    workspaces.open(4, "Terminal", 1, middle);
    check("a second window of it, with two stacks shown, joins the one beside it",
          here.layout.stack(4) == here.layout.stack(1));

    workspaces.forget(4);
    check("which it adds a place for",
          here.remembered["Terminal"].size() == 2 &&
              here.remembered["Terminal"].front().stack == here.layout.stack(1));
    check("the stack the other window holds stays", here.layout.stacks().size() == 2);
    workspaces.forget(3);
    check("the other's place moves to the front as it closes",
          here.remembered["Terminal"].size() == 2 &&
              here.remembered["Terminal"].front().stack == right);
    check("so its stack is kept again", here.layout.collapsed(right));

    // Windows with no application are placed as any new window is and remember nothing.
    workspaces.open(5, "", 1, middle);
    check("a window without an application takes the collapsed stack beside the only one shown",
          here.layout.stack(5) == right);
    workspaces.forget(5);
    check("and is remembered nowhere",
          here.remembered.size() == 1 && !here.remembered.contains(""));
  }

  // Each of an application's windows goes back to its own place: beside one another, or as tabs.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Files", 0, middle);
    workspaces.open(2, "Files", 1, middle);
    workspaces.open(3, "Files", 2, middle);
    check("a third window, with two stacks shown, is a tab of the focused",
          here.layout.tabs(2) == std::vector<uint32_t>{2, 3});
    workspaces.forget(3);
    workspaces.forget(2);
    workspaces.forget(1);
    check("each window closed has a place", here.remembered["Files"].size() == 3);
    check("and the screen is empty", here.layout.order().empty());

    workspaces.open(4, "Files", 0, middle);
    check("the first goes back to the place closed last, alone on screen",
          here.layout.areaOf(4) == Rectangle{0, 0, 1000, 800});
    workspaces.open(5, "Files", 4, middle);
    check("the second to the next", here.layout.areaOf(5) == Rectangle{500, 0, 500, 800} &&
                                        here.layout.areaOf(4) == Rectangle{0, 0, 500, 800});
    workspaces.open(6, "Files", 4, middle);
    check("and the third into the same stack, as a tab",
          here.layout.tabs(5) == std::vector<uint32_t>{5, 6});
    workspaces.open(7, "Files", 4, middle);
    check("with every place taken, the next goes as a new window does",
          here.layout.tabs(4) == std::vector<uint32_t>{4, 7});

    // Put together as tabs, they go back as tabs.
    here.layout.remove(5);
    here.layout.add(5, 4);
    here.layout.remove(6);
    here.layout.add(6, 4);
    for (uint32_t window : {7, 6, 5, 4}) {
      workspaces.forget(window);
    }
    check("the stack none goes back to any longer goes", here.layout.stacks().size() == 1);
    workspaces.open(8, "Files", 0, middle);
    workspaces.open(9, "Files", 8, middle);
    check("windows closed as tabs of one stack go back as tabs",
          here.layout.tabs(8) == std::vector<uint32_t>{8, 9} &&
              here.layout.areaOf(9) == Rectangle{0, 0, 1000, 800});

    // A place follows its window wherever a person moves it.
    here.layout.split(9, desktop::compositor::Side::kBottom);
    workspaces.forget(9);
    workspaces.forget(8);
    workspaces.open(10, "Files", 0, middle);
    workspaces.open(11, "Files", 10, middle);
    check("a window moved goes back where it was moved to",
          here.layout.areaOf(11) == Rectangle{0, 400, 1000, 400} &&
              here.layout.areaOf(10) == Rectangle{0, 0, 1000, 400});

    // Places are bounded, the stalest going first.
    for (uint32_t window = 12; window < 12 + Workspaces::kMaximumPlaces + 2; ++window) {
      workspaces.open(window, "Files", 10, middle);
    }
    for (uint32_t window = 10; window < 12 + Workspaces::kMaximumPlaces + 2; ++window) {
      workspaces.forget(window);
    }
    check("an application has at most kMaximumPlaces",
          here.remembered["Files"].size() == Workspaces::kMaximumPlaces);
  }

  // A window opening without the focus takes no room from the one being used.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Chat", 1, middle, Workspaces::Request::kNormal, true);
    check("a window opening behind joins the stack focused rather than dividing the screen",
          workspaces.shown().layout.tabs(1) == std::vector<uint32_t>{1, 2});
  }

  // A window opened as a tab joins the stack of the window it names, whatever its application has
  // here, and opens as any other where that window is not in the tree.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    using Request = Workspaces::Request;
    workspaces.open(1, "Files", 0, middle);
    workspaces.open(2, "Files", 1, middle);
    workspaces.forget(2);
    workspaces.open(3, "Files", 1, middle, Request::kTab);
    check("a window opened as a tab goes in the stack it names, not where one was before",
          here.layout.tabs(1) == std::vector<uint32_t>{1, 3} && here.layout.shown(3));
    workspaces.open(4, "Files", 1, middle);
    check("and leaves the place remembered to the next", here.layout.tabs(4).size() == 1);
    workspaces.open(5, "Notes", 9, middle, Request::kTab);
    check("one naming a window not in the tree opens as any other", here.layout.holds(5));
  }

  // Floating: a floating window's application goes back to floating where it was, and a person's
  // choice to float or tile an application's windows overrides what is remembered.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Clock", 1, middle);
    here.layout.remove(2);
    here.floating.add(2, {10, 20, 300, 200});
    workspaces.floated(2, true);
    workspaces.forget(2);
    check("a floating window's application goes back to floating where it was",
          workspaces.open(3, "Clock", 1, middle) == Workspaces::Opened::kReturned &&
              here.floating.areaOf(3) == Rectangle{10, 20, 300, 200});
    check("and a second window of it floats as it was chosen to",
          workspaces.open(4, "Clock", 1, middle) == Workspaces::Opened::kFloating &&
              here.floating.areaOf(4) == middle);

    here.floating.remove(4);
    here.layout.add(4, 1);
    workspaces.floated(4, false);
    workspaces.forget(4);
    workspaces.forget(3);
    check("tiling it overrides where it floated",
          workspaces.open(5, "Clock", 1, middle) == Workspaces::Opened::kTiled);

    workspaces.floated(1, true);
    workspaces.forget(1);
    check("floating it overrides the stack it was in",
          workspaces.open(6, "Editor", 5, middle) == Workspaces::Opened::kFloating);

    workspaces.create();
    workspaces.show(1);
    workspaces.open(7, "Clock", 0, middle);
    check("a choice made in one workspace does not apply in another",
          workspaces.open(8, "Editor", 7, middle) == Workspaces::Opened::kTiled);
    workspaces.at(1).layout.remove(7);
    workspaces.at(1).floating.add(7, {10, 20, 300, 200});
    workspaces.floated(7, true);
    workspaces.show(0);
    check("nor does one made there apply back in the first",
          workspaces.open(9, "Clock", 5, middle) == Workspaces::Opened::kTiled);
    check("which keeps its own",
          workspaces.open(10, "Editor", 5, middle) == Workspaces::Opened::kFloating);

    workspaces.reset(0);
    check("a reset forgets the workspace's float choices",
          workspaces.all()[0].floats.empty() && workspaces.all()[1].floats.size() == 1);
  }

  // A window that asks to float, such as an application's settings window, floats whatever is
  // remembered or chosen for its application, and leaves both as they were.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Terminal", 1, middle);
    workspaces.floated(2, false);
    workspaces.forget(2);
    auto stack = here.remembered["Terminal"].front().stack;
    check("a window asking to float floats though its application tiles",
          workspaces.open(3, "Terminal", 1, middle, Workspaces::Request::kFloating) ==
                  Workspaces::Opened::kFloating &&
              here.floating.areaOf(3) == middle);
    check("and belongs to no application", workspaces.applicationOf(3).empty());

    workspaces.floated(3, true);
    here.floating.add(3, {10, 20, 300, 200});
    workspaces.forget(3);
    check("closing it forgets nothing about its application",
          here.remembered["Terminal"].size() == 1 &&
              here.remembered["Terminal"].front().stack == stack);
    check("nor does floating it make its application float",
          workspaces.open(4, "Terminal", 1, middle) == Workspaces::Opened::kTiled &&
              here.layout.stack(4) == stack);
  }

  // Application names and paths match as filesystem names do, including while windows are open
  // and when saving the focused window's place.
  for (const auto &[name, variant] : std::vector<std::pair<std::string, std::string>>{
           {"Terminal", "terminal"}, {"/User/Tools/Terminal", "/user/tools/terminal"}}) {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, name, 1, middle);
    auto right = here.layout.stack(2);
    workspaces.forget(2);
    workspaces.open(3, variant, 1, middle);
    check("another spelling returns to the remembered stack", here.layout.stack(3) == right);
    check("the Loader's spelling is preserved", workspaces.applicationOf(3) == variant);
    workspaces.open(4, name, 1, middle);
    auto left = here.layout.stack(1);
    check("another spelling of an open application has no place free",
          here.layout.stack(4) == left);

    here.focus = 3;
    auto saved = workspaces.save();
    const auto &places = *saved.find("workspaces")->asArray()[0].find("remembered");
    check("saving open case variants gives each window a place, the focused one first",
          places.asObject().size() == 2 && places.find(name)->asArray().size() == 2 &&
              places.find(name)->asArray()[0].find("stack")->asInteger() == right &&
              places.find(name)->asArray()[1].find("stack")->asInteger() == left);
    workspaces.forget(4);
    workspaces.forget(3);
    check("closed case variants share one list of places",
          here.remembered.size() == 1 &&
              here.remembered.find(variant)->second.front().stack == right);

    workspaces.open(5, name, 1, middle);
    here.layout.remove(5);
    Rectangle floating{10, 20, 300, 200};
    here.floating.add(5, floating);
    workspaces.floated(5, true);
    workspaces.forget(5);
    check("another spelling shares the floating area",
          workspaces.open(6, variant, 1, middle) == Workspaces::Opened::kReturned &&
              here.floating.areaOf(6) == floating);
    check("another spelling shares the float choice while one is open",
          workspaces.open(7, variant, 1, middle) == Workspaces::Opened::kFloating);
    here.floating.remove(7);
    here.layout.add(7, 1);
    workspaces.floated(7, false);
    saved = workspaces.save();
    const auto &choices = *saved.find("workspaces")->asArray()[0].find("floats");
    check("a newer choice replaces the choice made under another spelling",
          choices.asObject().size() == 1 && !choices.asObject()[0].second.asBoolean());
    check("tiling through another spelling overrides floating",
          workspaces.open(8, name, 1, middle) == Workspaces::Opened::kTiled);
  }

  // Saved case variants merge on restore, using the last entry and dropping unused stacks.
  {
    using desktop::settings::Value;
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Terminal", 0, middle);
    workspaces.open(2, "Editor", 1, middle);
    auto left = workspaces.shown().layout.stack(1);
    auto right = workspaces.shown().layout.stack(2);
    auto saved = workspaces.save();
    saved.find("workspaces")
        ->asArray()[0]
        .set("remembered",
             Value(Value::Object{
                 {"Terminal", Value(Value::Array{Value(Value::Object{{"stack", Value(left)}})})},
                 {"terminal", Value(Value::Object{{"stack", Value(right)}})}}));
    saved.find("workspaces")
        ->asArray()[0]
        .set("floats", Value(Value::Object{{"Terminal", Value(true)}, {"terminal", Value(false)}}));

    std::string text;
    desktop::settings::Diagnostic error;
    Value parsed;
    check("case variants can be read from JSON",
          desktop::settings::formatJson(saved, text, error) &&
              desktop::settings::parseJson(text, parsed, error));
    Workspaces restored;
    restored.resize(0, 1000, 800);
    std::string why;
    check("a file with case variants restores", restored.restore(parsed, why));
    check("the last placement, a place on its own, replaces the earlier one",
          restored.shown().remembered.size() == 1 &&
              restored.shown().remembered.find("TERMINAL")->second.front().stack == right);
    check("the stack only the earlier variant kept is released",
          restored.shown().layout.stacks() == std::vector<uint32_t>{right});
    check("the last float choice applies to any spelling",
          restored.open(3, "TERMINAL", 0, middle) == Workspaces::Opened::kTiled &&
              restored.shown().layout.stack(3) == right);
    auto merged = restored.save();
    check("the next save contains one placement and one float choice",
          merged.find("workspaces")->asArray()[0].find("remembered")->asObject().size() == 1 &&
              merged.find("workspaces")->asArray()[0].find("floats")->asObject().size() == 1);

    Workspaces again;
    again.resize(0, 1000, 800);
    check("the merged document restores", again.restore(merged, why));
    check("and still matches another spelling",
          again.open(4, "tErMiNaL", 0, middle) == Workspaces::Opened::kTiled &&
              again.shown().layout.stack(4) == right);
  }

  // Case beyond ASCII is ignored too, following the filesystem's matching, while a character that
  // is not a case variant stays distinct.
  {
    Workspaces workspaces;
    workspaces.open(1, "Äpp", 0, {});
    workspaces.open(2, "äpp", 1, {});
    workspaces.open(3, "Āpp", 2, {});
    workspaces.forget(1);
    workspaces.forget(2);
    workspaces.forget(3);
    check("non-ASCII case variants share one entry", workspaces.shown().remembered.size() == 2);
  }

  // What is remembered is bounded, the stalest going first along with the stack it kept.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Base", 0, middle);
    for (uint32_t window = 2; window < 2 + Workspaces::kMaximumRemembered + 1; ++window) {
      workspaces.open(window, "Application " + std::to_string(window), 1, middle);
      workspaces.forget(window);
    }
    check("no more places than the bound",
          here.remembered.size() == Workspaces::kMaximumRemembered);
    check("the stalest went", !here.remembered.contains("Application 2"));

    workspaces.reset(0);
    check("a reset forgets them all", here.remembered.empty());
    check("the windows open stay", here.layout.holds(1));
  }

  // What is saved restores the same arrangement, every stack collapsed until its application opens
  // a window, in the workspace that was shown, through JSON.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    Rectangle middle{250, 200, 500, 400};
    workspaces.rename(0, "Code");
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Terminal", 1, middle);
    workspaces.open(3, "Browser", 1, middle);
    workspaces.shown().layout.divide(2, desktop::compositor::Part::kLeft, 600, 0);
    workspaces.shown().floating.add(4, {10, 20, 300, 200});
    workspaces.create("Mail");
    workspaces.show(1);
    workspaces.open(5, "Mail", 0, middle);
    workspaces.floated(5, true);
    auto editor = workspaces.all()[0].layout.areaOf(1);
    auto terminal = workspaces.all()[0].layout.areaOf(2);

    std::string text;
    desktop::settings::Diagnostic error;
    check("the saved form is JSON", desktop::settings::formatJson(workspaces.save(), text, error));
    desktop::settings::Value parsed;
    check("which reads back", desktop::settings::parseJson(text, parsed, error));

    Workspaces restored;
    restored.resize(0, 1000, 800);
    std::string why;
    check("a saved arrangement restores", restored.restore(parsed, why));
    check("with its workspaces", names(restored) == std::vector<std::string>{"Code", "Mail"});
    check("and the one shown", restored.position() == 1);
    check("each with nothing on screen", restored.all()[0].layout.order().empty());
    check("but its stacks", restored.all()[0].layout.stacks().size() == 2);

    restored.show(0);
    restored.open(11, "Terminal", 0, middle);
    check("an application goes back to its stack, alone on screen",
          restored.shown().layout.areaOf(11) == Rectangle{0, 0, 1000, 800});
    restored.open(12, "Editor", 0, middle);
    check("and another to its own, which takes back its share",
          restored.shown().layout.areaOf(12) == editor &&
              restored.shown().layout.areaOf(11) == terminal);
    restored.open(13, "Browser", 11, middle);
    check("into the same stack as a window that was a tab beside it",
          restored.shown().layout.stack(13) == restored.shown().layout.stack(12));
    restored.show(1);
    check("a float choice is kept",
          restored.open(14, "Mail", 0, middle) == Workspaces::Opened::kFloating);

    check("a document that is not one is refused",
          !restored.restore(desktop::settings::Value("nonsense"), why) && !why.empty());
    auto changed = parsed;
    changed.find("workspaces")
        ->asArray()[0]
        .find("remembered")
        ->set("Ghost", desktop::settings::Value(desktop::settings::Value::Object{
                           {"stack", desktop::settings::Value(999)}}));
    check("so is a place naming a stack that does not exist", !restored.restore(changed, why));
    check("leaving the workspaces as they were", restored.count() == 2 &&
                                                     restored.shown().layout.holds(14) == false &&
                                                     restored.shown().floating.holds(14));
  }

  // Windows already open when an arrangement is restored are placed again in it.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Terminal", 1, middle);
    auto saved = workspaces.save();

    Workspaces later;
    later.resize(0, 1000, 800);
    later.open(7, "Terminal", 0, middle);
    later.shown().floating.add(8, {5, 5, 300, 200});
    std::string why;
    check("restoring with windows open succeeds", later.restore(saved, why));
    check("an open window goes back where its application was",
          later.shown().layout.areaOf(7) == Rectangle{0, 0, 1000, 800} &&
              later.shown().layout.stack(7) == workspaces.shown().layout.stack(2));
    check("and a floating one stays where it is",
          later.shown().floating.areaOf(8) == Rectangle{5, 5, 300, 200});
  }

  // A client's request for fullscreen applies until a person's arrangement of its application is
  // remembered, which then decides instead.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &here = workspaces.shown();
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Game", 1, middle, Workspaces::Request::kFullscreen);
    check("a requested fullscreen window opens fullscreen", here.fullScreen() == 2);
    check("in the tree, where it goes when it leaves", here.layout.holds(2));
    here.fullScreen(0);
    check("and it can leave", !here.fullScreen() && here.layout.shown(2));
    here.fullScreen(2);
    workspaces.forget(2);
    check("closing it fullscreen remembers that",
          here.remembered.find("Game")->second.front().fullscreen);
    workspaces.open(3, "Game", 1, middle, Workspaces::Request::kFullscreen);
    check("so the next goes back fullscreen", here.fullScreen() == 3);

    here.fullScreen(0);
    workspaces.forget(3);
    check("closing it after leaving remembers that too",
          !here.remembered.find("Game")->second.front().fullscreen);
    workspaces.open(4, "Game", 1, middle, Workspaces::Request::kFullscreen);
    check("which outweighs the request", !here.fullScreen() && here.layout.holds(4));
    workspaces.open(5, "Game", 1, middle, Workspaces::Request::kFullscreen);
    check("a second window, going back nowhere, has its request", here.fullScreen() == 5);
    workspaces.forget(5);
    workspaces.forget(4);

    workspaces.open(6, "Viewer", 1, middle);
    here.fullScreen(6);
    workspaces.forget(6);
    workspaces.open(7, "Viewer", 1, middle);
    check("an application that never asked goes back fullscreen too", here.fullScreen() == 7);

    here.fullScreen(0);
    here.layout.remove(7);
    Rectangle floating{10, 20, 300, 200};
    here.floating.add(7, floating);
    workspaces.floated(7, true);
    workspaces.forget(7);
    workspaces.open(8, "Viewer", 1, middle, Workspaces::Request::kFullscreen);
    check("a remembered floating place outweighs the request",
          !here.fullScreen() && here.floating.areaOf(8) == floating);
    here.fullScreen(8);
    workspaces.forget(8);
    workspaces.open(9, "Viewer", 1, middle);
    check("and fullscreen over a floating place is remembered",
          here.fullScreen() == 9 && here.floating.areaOf(9) == floating);

    auto saved = workspaces.save();
    const auto &places = *saved.find("workspaces")->asArray()[0].find("remembered");
    check("an open fullscreen window is saved as fullscreen",
          places.find("Viewer")->asArray()[0].find("fullscreen")->asBoolean());
    check("and one that is not saves no flag",
          places.find("Editor")->asArray()[0].find("fullscreen") == nullptr);
    Workspaces restored;
    restored.resize(0, 1000, 800);
    std::string why;
    check("a fullscreen place restores", restored.restore(saved, why));
    restored.open(11, "Viewer", 0, middle);
    check("and its application goes back fullscreen", restored.shown().fullScreen() == 11);

    auto changed = saved;
    changed.find("workspaces")
        ->asArray()[0]
        .find("remembered")
        ->find("Viewer")
        ->asArray()[0]
        .set("fullscreen", desktop::settings::Value(1));
    check("a fullscreen that is not true or false is refused", !restored.restore(changed, why));

    workspaces.open(10, "", 1, middle, Workspaces::Request::kFullscreen);
    check("a window with no application has its request", here.fullScreen() == 10);
  }

  // A window fullscreen when an arrangement is restored asks to be again.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    Rectangle middle{250, 200, 500, 400};
    workspaces.open(1, "Editor", 0, middle);
    auto saved = workspaces.save();

    Workspaces later;
    later.resize(0, 1000, 800);
    later.open(7, "Game", 0, middle, Workspaces::Request::kFullscreen);
    std::string why;
    check("restoring with a fullscreen window open succeeds", later.restore(saved, why));
    check("and it stays fullscreen", later.shown().fullScreen() == 7);
  }

  // Windows saved with an arrangement come back where they were, holding their applications'
  // places.
  {
    using desktop::compositor::Sleeper;
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    Rectangle middle{250, 200, 500, 400};
    auto &here = workspaces.shown();
    workspaces.open(1, "Editor", 0, middle);
    workspaces.open(2, "Terminal", 1, middle);
    workspaces.open(3, "Editor", 1, middle);
    here.layout.select(1);
    workspaces.open(4, "Settings", 1, middle, Workspaces::Request::kFloating);
    workspaces.open(5, "Shop//cart", 2, middle);
    workspaces.open(6, "Tool", 2, middle);
    here.layout.select(5);
    here.focus = 3;
    workspaces.create("Mail");
    workspaces.show(1);
    workspaces.open(7, "Mail", 0, middle, Workspaces::Request::kFullscreen);
    workspaces.show(0);
    const auto &before = workspaces.at(0);

    auto describe = [](uint32_t window) -> std::optional<Sleeper> {
      switch (window) {
      case 1:
        return Sleeper{"Editor", "one.txt", "a"};
      case 2:
        return Sleeper{"Terminal", "Terminal", "b"};
      case 3:
        return Sleeper{"Editor", "three.txt", "c", true};
      case 4:
        return Sleeper{"Settings", "Settings", "settings"};
      case 5:
        return Sleeper{"Shop", "Cart", ""};
      case 7:
        return Sleeper{"Mail", "Inbox", "d"};
      default:
        return std::nullopt;
      }
    };
    auto saved = workspaces.save(describe);
    check("windows are saved only when they are described",
          workspaces.save().find("workspaces")->asArray()[0].find("windows") == nullptr &&
              saved.find("workspaces")->asArray()[0].find("windows")->asArray().size() == 5);

    Workspaces restored;
    restored.resize(0, 1000, 800);
    std::vector<Sleeper> seen;
    std::string why;
    check("an arrangement restores with its windows",
          restored.restore(saved, why, [&](const Sleeper &window) {
            seen.push_back(window);
            return static_cast<uint32_t>(100 + seen.size());
          }));
    auto identifierOf = [&](std::string_view title) {
      auto found = std::ranges::find(seen, title, &Sleeper::title);
      return found == seen.end() ? 0 : static_cast<uint32_t>(101 + (found - seen.begin()));
    };
    auto one = identifierOf("one.txt"), two = identifierOf("Terminal"),
         three = identifierOf("three.txt"), four = identifierOf("Settings"),
         five = identifierOf("Cart"), seven = identifierOf("Inbox");
    check("as they were described",
          seen.size() == 6 && seen[one - 101] == describe(1) && seen[three - 101] == describe(3));
    auto &first = restored.at(0);
    check("each where it was", first.areaOf(one) == before.areaOf(1) &&
                                   first.areaOf(two) == before.areaOf(2) &&
                                   first.areaOf(four) == before.areaOf(4));
    check("in the order of its tabs", first.layout.tabs(one) == std::vector<uint32_t>{one, three} &&
                                          first.layout.shown(one) && !first.layout.shown(three));
    check("focused last as it was", first.focus == three);
    check("in its own workspace, fullscreen if it was",
          restored.at(1).fullScreen() == seven && restored.at(1).layout.holds(seven));
    check("each holds the place remembered for its application",
          restored.applicationOf(five) == "Shop//cart" && restored.applicationOf(four).empty());

    auto again = restored.save([&](uint32_t window) -> std::optional<Sleeper> {
      return window > 100 ? std::optional(seen[window - 101]) : std::nullopt;
    });
    check("and is saved again as it was", again == saved);

    restored.open(9, "Mail", 0, middle);
    check("a new window of an application whose place is held opens elsewhere",
          first.layout.holds(9));
    restored.show(1);
    restored.open(10, "Mail", seven, middle);
    check("beside it",
          restored.shown().layout.stack(10) != 0 && restored.shown().fullScreen() == seven);

    // One not taken leaves no stack behind, but where its application's windows go back to.
    Workspaces without;
    without.resize(0, 1000, 800);
    check("windows may be left out", without.restore(saved, why));
    check("with the stacks they were in kept for their applications",
          without.at(0).layout.order().empty() && !without.at(0).layout.stacks().empty());

    auto changed = saved;
    changed.find("workspaces")
        ->asArray()[0]
        .find("windows")
        ->asArray()[0]
        .set("stack", desktop::settings::Value(999));
    check("a window in a stack that does not exist is refused", !restored.restore(changed, why));
  }

  // Each output shows one of its own workspaces, and showing one on an output leaves the others.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto generation = workspaces.generation();
    check("a new output is added", workspaces.add(7, "Display 7", 600, 400));
    check("which counts as a change", workspaces.generation() != generation);
    check("in order", workspaces.outputs() == std::vector<uint32_t>{0, 7});
    check("showing a new workspace", workspaces.count() == 2 && workspaces.all()[1].output == 7 &&
                                         workspaces.shownOn(7) == &workspaces.all()[1]);
    check("laid out for it", workspaces.all()[1].layout.areaOf(0).empty());
    check("the first output stays current",
          workspaces.current() == 0 && workspaces.position() == 0);
    check("an unknown output shows nothing", workspaces.shownOn(3) == nullptr);

    workspaces.at(0).layout.add(1);
    workspaces.at(1).layout.add(2);
    check("both outputs' windows are visible", workspaces.visible(1) && workspaces.visible(2));
    check("each laid out for its own output",
          workspaces.at(0).layout.areaOf(1) == Rectangle{0, 0, 1000, 800} &&
              workspaces.at(1).layout.areaOf(2) == Rectangle{0, 0, 600, 400});

    check("a new workspace goes on the current output",
          workspaces.create() == 2 && workspaces.all()[2].output == 0);
    check("showing a workspace makes its output current",
          workspaces.show(1) && workspaces.current() == 7 && workspaces.position() == 1);
    check("making one current shows nothing new", workspaces.focus(0) &&
                                                      workspaces.position() == 0 &&
                                                      workspaces.shownOn(7) == &workspaces.at(1));
    check("an unknown output cannot be current", !workspaces.focus(3) && workspaces.current() == 0);
    workspaces.show(2);
    check("showing another on the first output", workspaces.position() == 2);
    check("hides only that output's", !workspaces.visible(1) && workspaces.visible(2));

    workspaces.focus(7);
    check("new workspaces follow the current output",
          workspaces.create() == 3 && workspaces.all()[3].output == 7);
    check("the only workspace on an output cannot be deleted",
          workspaces.erase(0) && !workspaces.erase(1));
    check("deleting one gives its windows to one on its own output",
          workspaces.at(0).output == 7 && workspaces.at(1).output == 0 &&
              workspaces.at(1).holds(1));
  }

  // A workspace moves to another output whole, and its own output keeps one to show.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.add(1, "Display 1", 600, 400);
    workspaces.at(0).layout.add(1);
    workspaces.at(0).floating.add(2, {700, 500, 200, 200});
    workspaces.create();
    check("an unknown output is refused", !workspaces.move(0, 9));
    check("as is the output it is on", !workspaces.move(0, 0));
    check("a shown workspace moves", workspaces.move(0, 1));
    check("shown there", workspaces.shownOn(1) == &workspaces.at(0) && workspaces.current() == 1);
    check("its output shows another of its own", workspaces.shownOn(0) == &workspaces.at(2));
    check("the other output's workspace is hidden",
          !workspaces.visible(3) && workspaces.at(1).output == 1);
    check("its windows are laid out for the new output",
          workspaces.at(0).layout.areaOf(1) == Rectangle{0, 0, 600, 400} &&
              workspaces.at(0).floating.areaOf(2) == Rectangle{400, 200, 200, 200});

    check("a workspace alone on its output changes places",
          workspaces.move(2, 1) && workspaces.at(2).output == 1 && workspaces.at(0).output == 0 &&
              workspaces.shownOn(0) == &workspaces.at(0) &&
              workspaces.shownOn(1) == &workspaces.at(2));
    check("a hidden one moves hidden", workspaces.move(1, 0) && workspaces.at(1).output == 0 &&
                                           workspaces.shownOn(0) == &workspaces.at(0) &&
                                           workspaces.current() == 1);
  }

  // An output taken away gives its workspaces to the first, deleting the empty unnamed ones.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.add(1, "Display 1", 600, 400);
    workspaces.add(2, "Display 2", 800, 600);
    workspaces.focus(1);
    workspaces.create("Mail");
    workspaces.create();
    workspaces.at(1).layout.add(5);
    check("an unknown output is not removed", !workspaces.remove(9, true));
    check("an output is removed", workspaces.remove(1, true));
    check("its workspaces kept their places",
          names(workspaces) ==
              std::vector<std::string>{"Workspace 1", "Workspace 2", "Workspace 3", "Mail"});
    check("and went to the first output",
          workspaces.at(1).output == 0 && workspaces.at(3).output == 0);
    check("one with windows laid out for it",
          workspaces.at(1).layout.areaOf(5) == Rectangle{0, 0, 1000, 800});
    check("followed, the one shown is shown there", workspaces.shownOn(0) == &workspaces.at(1));
    check("and that output is current", workspaces.current() == 0);
    check("the outputs left", workspaces.outputs() == std::vector<uint32_t>{0, 2});

    check("unfollowed, the first output's own stays shown",
          workspaces.remove(2, false) && workspaces.shownOn(0) == &workspaces.at(1) &&
              workspaces.count() == 3);
    check("the only output stays", !workspaces.remove(0, true));
    check("a removed output can come back",
          workspaces.add(2, "Display 2", 800, 600) && workspaces.shownOn(2)->output == 2);
  }

  // An output past kMaximumCount workspaces takes a hidden one, and with none is not added.
  {
    Workspaces workspaces;
    while (workspaces.create() != workspaces.count()) {
    }
    check("an output takes the last hidden workspace",
          workspaces.add(1, "Display 1", 600, 400) &&
              workspaces.shownOn(1) == &workspaces.at(Workspaces::kMaximumCount - 1));
  }

  // Restoring puts every workspace on the first output, and gives each other a new one.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.create("Mail");
    workspaces.show(1);
    auto saved = workspaces.save();

    Workspaces restored;
    restored.resize(0, 1000, 800);
    restored.add(4, "Display 4", 600, 400);
    restored.focus(4);
    std::string why;
    check("a saved arrangement restores with two outputs", restored.restore(saved, why));
    check("onto the first", restored.at(0).output == 0 && restored.at(1).output == 0);
    check("which shows what was shown, and is current",
          restored.shownOn(0) == &restored.at(1) && restored.current() == 0);
    check("the other showing a new one", restored.count() == 3 && restored.at(2).output == 4 &&
                                             restored.shownOn(4) == &restored.at(2));
  }

  // A set of displays connected again gets back the workspaces each display held, and shows what
  // each showed.
  {
    Workspaces workspaces;
    workspaces.identify(0, "Panel");
    workspaces.resize(0, 1000, 800);
    workspaces.add(1, "Monitor", 800, 600);
    workspaces.focus(1);
    workspaces.create("Mail");
    workspaces.rename(1, "Code");
    workspaces.show(2);
    workspaces.at(1).layout.add(5);
    auto code = workspaces.at(1).identifier;
    auto mail = workspaces.at(2).identifier;
    check("two sets are recorded", workspaces.sets() == 2);
    check("nothing is placed until it is", !workspaces.placed(1));
    check("each display is placed",
          workspaces.place(0, {0, 100}) && workspaces.place(1, {1000, 0}) &&
              !workspaces.place(9, {0, 0}) && workspaces.placed(1) == arrangement::Spot{1000, 0});

    workspaces.remove(1, false);
    check("taken away, its workspaces go to the first",
          workspaces.at(1).output == 0 && workspaces.at(2).output == 0);
    check("which keeps showing its own", workspaces.shownOn(0) == &workspaces.at(0));

    auto count = workspaces.count();
    check("connected again", workspaces.add(1, "Monitor", 800, 600));
    check("it gets them back", workspaces.at(1).output == 1 && workspaces.at(2).output == 1);
    check("and shows what it showed", workspaces.shownOn(1)->identifier == mail);
    check("with no new workspace", workspaces.count() == count);
    check("laid out for it again", workspaces.at(1).layout.areaOf(5) == Rectangle{0, 0, 800, 600});
    check("the first keeps showing its own", workspaces.shownOn(0) == &workspaces.at(0));
    check("each sits where it was placed with these",
          workspaces.placed(0) == arrangement::Spot{0, 100} &&
              workspaces.placed(1) == arrangement::Spot{1000, 0});

    // A set not seen before keeps the workspaces where they are and gives the new display one.
    workspaces.add(2, "Projector", 640, 480);
    check("a display not seen with these shows a new workspace",
          workspaces.count() == count + 1 && workspaces.shownOn(2)->output == 2 &&
              workspaces.at(1).output == 1);

    // The set left behind when one goes is put back as it was.
    workspaces.move(workspaces.find(mail), 2);
    check("moved while the projector is there", workspaces.at(workspaces.find(mail)).output == 2);
    workspaces.remove(2, false);
    check("its going puts back what the set left held",
          workspaces.at(workspaces.find(mail)).output == 1 &&
              workspaces.at(workspaces.find(code)).output == 1);

    // What persists keeps identifiers and records.
    auto saved = workspaces.save();
    Workspaces restored;
    restored.identify(0, "Panel");
    restored.resize(0, 1000, 800);
    std::string why;
    check("records restore", restored.restore(saved, why));
    check("with the workspaces' identifiers", restored.find(code) == 1 && restored.find(mail) == 2);
    check("each on the first while it is alone",
          restored.at(1).output == 0 && restored.at(2).output == 0);
    restored.add(1, "Monitor", 800, 600);
    // It showed Code once Mail went to the projector, and kept it when Mail came back.
    check("and the monitor gets them back", restored.at(1).output == 1 &&
                                                restored.at(2).output == 1 &&
                                                restored.shownOn(1)->identifier == code);
    check("and where each sat", restored.placed(0) == arrangement::Spot{0, 100} &&
                                    restored.placed(1) == arrangement::Spot{1000, 0});
    check("with every set remembered", restored.sets() == workspaces.sets());

    // Another display on the same output is another set.
    count = restored.count();
    restored.identify(1, "Other");
    check("another display keeps the workspaces where they are",
          restored.at(1).output == 1 && restored.count() == count);
    restored.identify(1, "Monitor");
    check("and the first coming back changes nothing", restored.at(1).output == 1);
  }

  // The built-in panel leaving and coming back first: its workspaces go to the monitor, and come
  // back to it with the panel the first output again.
  {
    Workspaces workspaces;
    workspaces.identify(0, "Panel");
    workspaces.resize(0, 1000, 800);
    workspaces.add(1, "Monitor", 800, 600);
    workspaces.rename(0, "Panel's");
    workspaces.remove(0, true);
    check("the panel's workspace goes to the monitor, followed",
          workspaces.outputs() == std::vector<uint32_t>{1} && workspaces.at(0).output == 1 &&
              workspaces.shownOn(1) == &workspaces.at(0) && workspaces.current() == 1);
    workspaces.add(0, "Panel", 1000, 800, true);
    check("coming back first, the panel is the first output again",
          workspaces.outputs() == std::vector<uint32_t>{0, 1});
    check("and gets its workspace back, shown", workspaces.at(0).output == 0 &&
                                                    workspaces.shownOn(0) == &workspaces.at(0) &&
                                                    workspaces.shownOn(1) == &workspaces.at(1));
  }

  // At most kMaximumSets are remembered, the one connected longest ago going first.
  {
    Workspaces workspaces;
    workspaces.identify(0, "Panel");
    for (uint32_t display = 0; display < Workspaces::kMaximumSets + 4; ++display) {
      workspaces.add(1, "Display " + std::to_string(display), 800, 600);
      workspaces.remove(1, false);
    }
    check("the sets remembered are bounded", workspaces.sets() == Workspaces::kMaximumSets);
    check("an identity too long is refused",
          !workspaces.identify(0, std::string(Workspaces::kMaximumIdentity + 1, 'a')));
  }

  // A lent workspace takes a window aside and gives it back where it was.
  {
    using desktop::compositor::Side;
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    auto &home = workspaces.at(0);
    home.layout.add(1);
    home.layout.add(2, 1);
    home.layout.add(3, 1);
    home.layout.add(4, 1);
    home.layout.split(4, Side::kRight);
    home.layout.select(2);
    home.floating.add(5, {70, 90, 300, 200});
    auto tile = home.areaOf(4);
    uint32_t successor = 0;
    check("a workspace not lent takes nothing aside",
          workspaces.create() == 1 && !workspaces.setAside(2, 1, successor));
    workspaces.erase(1);
    auto lent = workspaces.lend("Text UI");
    check("a lent workspace goes last, named, and is not shown",
          lent == 1 && workspaces.at(1).name == "Text UI" && workspaces.position() == 0);
    check("a window goes aside", workspaces.setAside(2, lent, successor));
    check("and its stack shows another", successor == 3 && workspaces.at(0).layout.shown(3));
    check("a window alone in its stack does too", workspaces.setAside(4, lent, successor));
    check("whose area its neighbor takes meanwhile",
          workspaces.at(0).areaOf(3) == Rectangle{0, 0, 1000, 800});
    check("a tab not shown and a floating one do too",
          workspaces.setAside(1, lent, successor) && workspaces.setAside(5, lent, successor));
    check("one already there does not", !workspaces.setAside(1, lent, successor));

    check("the tab goes back in its place, still not shown",
          workspaces.bringBack(1, successor) &&
              workspaces.at(0).layout.tabs(3) == std::vector<uint32_t>{1, 3} &&
              workspaces.at(0).layout.shown(3));
    check("the one shown goes back shown",
          workspaces.bringBack(2, successor) &&
              workspaces.at(0).layout.tabs(3) == std::vector<uint32_t>{1, 2, 3} &&
              workspaces.at(0).layout.shown(2));
    check("the one alone gets its area back",
          workspaces.bringBack(4, successor) && workspaces.at(0).areaOf(4) == tile);
    check("and the floating one floats where it was",
          workspaces.bringBack(5, successor) &&
              workspaces.at(0).floating.areaOf(5) == Rectangle{70, 90, 300, 200});
    check("a window not in a lent workspace is not brought back",
          !workspaces.bringBack(5, successor));

    workspaces.at(0).layout.remove(4);
    check("a stack kept only for a window aside goes once it has been back",
          workspaces.at(0).layout.stacks().size() == 1);
  }

  // Ending a lent workspace brings back all of it, and what opened there joins the workspace shown.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.create();
    workspaces.at(0).layout.add(1);
    workspaces.at(0).focus = 1;
    workspaces.at(1).layout.add(2);
    workspaces.at(1).layout.add(3, 2);
    workspaces.at(1).fullScreen(3);
    auto lent = workspaces.lend("Text UI");
    uint32_t successor = 0;
    workspaces.setAside(3, lent, successor);
    workspaces.setAside(2, lent, successor);
    using Request = Workspaces::Request;
    check("a window opens there as a tab, though it asks to float",
          workspaces.openAside(4, "Settings", lent, Request::kFloating) &&
              workspaces.at(lent).layout.holds(4) &&
              workspaces.at(lent).layout.stacks().size() == 1);
    check("and only in a lent one", !workspaces.openAside(5, "Files", 0));
    workspaces.openAside(5, "Files", lent);
    workspaces.at(lent).floating.add(6, {10, 10, 300, 200});
    check("its application's place there is not remembered",
          workspaces.at(lent).remembered.empty());

    check("it ends", workspaces.reclaim(lent) && workspaces.count() == 2);
    check("only once", !workspaces.reclaim(1));
    check("what was set aside is back in its order, the tab shown as before",
          workspaces.at(1).layout.windows() == std::vector<uint32_t>{2, 3} &&
              workspaces.at(1).layout.shown(3));
    check("fullscreen again in a workspace not shown", workspaces.at(1).fullScreen() == 3);
    check("what opened there is tabs behind what is shown",
          workspaces.at(0).layout.windows() == std::vector<uint32_t>{1, 4, 5} &&
              workspaces.at(0).layout.shown(1));
    check("and what floated there floats", workspaces.at(0).floating.holds(6));
  }

  // Where a window was can go while it is aside.
  {
    using desktop::compositor::Side;
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.create();
    workspaces.create();
    workspaces.at(0).layout.add(1);
    workspaces.at(1).layout.add(2);
    workspaces.at(2).layout.add(3);
    auto lent = workspaces.lend("Text UI");
    uint32_t successor = 0;
    workspaces.setAside(2, lent, successor);
    workspaces.setAside(3, lent, successor);
    workspaces.erase(1);
    lent = 2;
    check("one whose workspace was deleted joins the one shown",
          workspaces.bringBack(2, successor) && workspaces.at(0).layout.holds(2) &&
              workspaces.at(0).layout.shown(1));
    check("resetting an arrangement keeps the stack of one aside",
          workspaces.reset(1) && workspaces.at(1).layout.stacks().size() == 1);
    workspaces.send(3, 0, successor);
    check("until a person sends it elsewhere", workspaces.at(1).layout.stacks().empty());
    check("which is then its place", !workspaces.bringBack(3, successor));

    // With only lent workspaces there is nowhere to go, so the last becomes an ordinary one.
    workspaces.show(lent);
    workspaces.erase(0);
    workspaces.erase(0);
    check("a lent workspace left alone holds everything",
          workspaces.count() == 1 && workspaces.at(0).lent && workspaces.at(0).holds(1));
    check("and stays as any other when it ends",
          workspaces.reclaim(0) && workspaces.count() == 1 && !workspaces.at(0).lent &&
              workspaces.at(0).name == "Workspace 1" && workspaces.at(0).holds(3));
  }

  // Shown when it ends, it gives its place to the one before it, where its windows go. Of two, each
  // gives back what was first taken from an ordinary workspace.
  {
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.create();
    workspaces.at(0).layout.add(1);
    workspaces.at(1).layout.add(2);
    auto first = workspaces.lend("Text UI"), second = workspaces.lend("Text UI");
    uint32_t successor = 0;
    workspaces.setAside(1, first, successor);
    workspaces.setAside(1, second, successor);
    workspaces.openAside(3, "Files", second);
    workspaces.show(second);
    check("a workspace shown that is lent is not where windows land", workspaces.landing() == 1);
    check("deleting it ends it", workspaces.erase(second) && workspaces.position() == first);
    check("its windows landing in the nearest that is not", workspaces.at(1).layout.holds(3));
    check("and one taken twice where it was first", workspaces.at(0).layout.holds(1));
  }

  // A window that closes aside is remembered where it was, and saving keeps what ending would.
  {
    using desktop::compositor::Sleeper;
    Workspaces workspaces;
    workspaces.resize(0, 1000, 800);
    workspaces.create();
    using Opened = Workspaces::Opened;
    workspaces.open(1, "Terminal", 0, {});
    workspaces.shown().focus = 1;
    workspaces.open(2, "Files", 1, {});
    auto tile = workspaces.at(0).areaOf(2);
    auto lent = workspaces.lend("Text UI");
    uint32_t successor = 0;
    auto before = text(workspaces);
    workspaces.setAside(2, lent, successor);
    workspaces.show(lent);
    workspaces.openAside(3, "Settings", lent, Workspaces::Request::kFloating);
    std::vector<uint32_t> described;
    auto saved = workspaces.save([&](uint32_t window) {
      described.push_back(window);
      return std::optional(Sleeper{"Application", "Title", std::to_string(window)});
    });
    check("every window is saved, what opened there as a tab where it lands",
          described == std::vector<uint32_t>{1, 2, 3});
    check("saving leaves the lent workspace", workspaces.count() == 3 && workspaces.at(lent).lent);
    Workspaces again;
    again.resize(0, 1000, 800);
    std::string why;
    check("what is saved restores", again.restore(saved, why));
    check("without the lent workspace",
          names(again) == std::vector<std::string>{"Workspace 1", "Workspace 2"});

    workspaces.show(0);
    workspaces.forget(3);
    workspaces.forget(2);
    check("nothing is remembered where a window was only aside",
          workspaces.at(lent).remembered.empty());
    check("its application goes back where it was taken from",
          workspaces.open(4, "Files", 1, {}) == Opened::kTiled &&
              workspaces.at(0).areaOf(4) == tile);
    workspaces.reclaim(lent);
    check("and what is saved reads as it did before any of it", text(workspaces) == before);
  }

  // Whatever is done in whatever order, no window is lost, each is in one workspace, and what is
  // saved restores.
  {
    uint32_t seed = 1;
    auto random = [&seed](uint32_t below) {
      seed = seed * 1103515245 + 12345;
      return (seed >> 16) % below;
    };
    auto lost = 0, refused = 0;
    for (int round = 0; round < 300; ++round) {
      Workspaces workspaces;
      workspaces.resize(0, 1000, 800);
      std::vector<uint32_t> open;
      uint32_t next = 1, successor = 0;
      const char *programs[] = {"Files", "Terminal", "Settings"};
      for (int step = 0; step < 60; ++step) {
        auto position = random(static_cast<uint32_t>(workspaces.count()));
        auto window = open.empty() ? 0 : open[random(static_cast<uint32_t>(open.size()))];
        switch (random(13)) {
        case 0:
          workspaces.create();
          break;
        case 1:
          workspaces.lend("Text UI");
          break;
        case 2:
          workspaces.show(position);
          break;
        case 3:
          workspaces.erase(position);
          break;
        case 4:
          workspaces.reclaim(position);
          break;
        case 5:
          workspaces.send(window, position, successor);
          break;
        case 6:
        case 7:
          workspaces.setAside(window, position, successor);
          break;
        case 8:
          workspaces.bringBack(window, successor);
          break;
        case 9:
          workspaces.reset(position);
          break;
        case 10:
          workspaces.forget(window);
          std::erase(open, window);
          break;
        case 11:
          if (workspaces.openAside(next, programs[random(3)], position)) {
            open.push_back(next++);
            break;
          }
          [[fallthrough]];
        default:
          workspaces.open(next, programs[random(3)], window, {100, 100, 300, 300},
                          random(4) ? Workspaces::Request::kNormal
                                    : Workspaces::Request::kFloating);
          open.push_back(next++);
        }
      }
      size_t held = 0;
      for (const auto &workspace : workspaces.all()) {
        held += workspace.layout.windows().size() + workspace.floating.order().size();
      }
      lost += held != open.size() ||
              std::ranges::any_of(open, [&](auto each) { return !workspaces.holding(each); });
      Workspaces again;
      std::string why;
      refused += !again.restore(workspaces.save(), why);
    }
    check("random changes lose no window", lost == 0);
    check("and leave what can be restored", refused == 0);
  }

  if (failures) {
    printf("%d workspace check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
