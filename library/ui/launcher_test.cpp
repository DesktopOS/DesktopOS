/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Launcher model tests
 **********************************************************/
#include <ui/launcher/model.h>

#include <cstdio>

namespace desktop::ui::launcher {
namespace {

int failures = 0;

void check(bool held, const char *what) {
  if (!held) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

Item action(std::string name, std::string identity, std::vector<std::string> keywords = {},
            bool application = false, bool destructive = false) {
  Item item;
  item.name = std::move(name);
  item.identity = std::move(identity);
  item.keywords = std::move(keywords);
  item.application = application;
  item.destructive = destructive;
  return item;
}

Item menu(std::string name, std::string identity, std::vector<Item> children) {
  Item item;
  item.kind = Item::Kind::kMenu;
  item.name = std::move(name);
  item.identity = std::move(identity);
  item.children = std::move(children);
  return item;
}

Item tree() {
  Item root;
  root.kind = Item::Kind::kMenu;
  root.children.push_back(menu("Apps", "apps",
                               {action("Settings", "apps/Settings", {"preferences"}, true),
                                action("Sound Tone", "apps/sound-tone", {}, true),
                                action("Terminal", "apps/Terminal", {"shell"}, true),
                                action("top", "apps/top", {"processes"}, true)}));
  root.children.push_back(menu("Power", "power",
                               {action("Sleep", "power/sleep", {"suspend"}),
                                action("Shut Down", "power/shutdown", {"power off"}, false, true),
                                action("Restart", "power/restart", {"reboot"}, false, true)}));
  return root;
}

std::vector<std::string> names(const Launcher &launcher) {
  std::vector<std::string> found;
  for (const auto &row : launcher.rows()) {
    found.push_back(row.name);
  }
  return found;
}

int run() {
  check(match("Settings", {}, "settings") == Tier::kWhole, "a whole name matches first");
  check(match("Settings", {}, "set") == Tier::kPrefix, "then a prefix");
  check(match("Shut Down", {}, "do") == Tier::kWord, "then a later word's prefix");
  check(match("Restart", {"reboot"}, "reb") == Tier::kKeyword, "then a keyword");
  check(match("Shut Down", {"power off"}, "off") == Tier::kKeyword, "a keyword's later word too");
  check(match("Settings", {}, "sttg") == Tier::kScattered, "then letters in order");
  check(match("Settings", {}, "xyz") == Tier::kNone, "and nothing else");
  check(match("Settings", {}, "") == Tier::kNone, "empty text matches nothing");

  check(splitCommand("ls -l") == std::vector<std::string>{"ls", "-l"}, "words split at spaces");
  check(splitCommand(R"(echo "a b"  c\ d)") == std::vector<std::string>{"echo", "a b", "c d"},
        "quotes and backslashes keep spaces");
  check(splitCommand(R"(say "")") == std::vector<std::string>{"say", ""}, "an empty word is kept");
  check(splitCommand("  ").empty(), "spaces alone are no words");

  Launcher launcher(tree());
  launcher.setCommands(true);
  launcher.setInstalled([](std::string_view name) { return name == "vi" || name == "top"; });

  // Browsing.
  check(names(launcher) == std::vector<std::string>{"Apps", "Power"}, "the top lists the menus");
  auto outcome = launcher.key(Key::kDown, 0);
  check(outcome.changed && launcher.selected() == 1, "Down selects the next row");
  launcher.key(Key::kDown, 0);
  check(launcher.selected() == 0, "and wraps");
  launcher.key(Key::kDown, 0);
  outcome = launcher.key(Key::kEnter, 0);
  check(outcome.changed && launcher.path() == std::vector<std::string>{"Power"} &&
            names(launcher) == std::vector<std::string>{"Sleep", "Shut Down", "Restart"},
        "Enter opens a menu");
  launcher.key(Key::kDown, 0);
  outcome = launcher.key(Key::kEnter, 0);
  check(outcome.close && outcome.action && outcome.action->identity == "power/shutdown",
        "a destructive action browsed to runs at once");
  outcome = launcher.key(Key::kBackspace, 0);
  check(outcome.changed && launcher.path().empty() && launcher.selected() == 1,
        "Backspace with nothing typed goes up, to the menu left");
  outcome = launcher.key(Key::kRight, 0);
  check(outcome.changed && launcher.path() == std::vector<std::string>{"Power"},
        "Right opens a menu with nothing typed");
  outcome = launcher.key(Key::kLeft, 0);
  check(outcome.changed && launcher.path().empty() && launcher.selected() == 1,
        "Left with nothing typed goes up too");
  launcher.key(Key::kRight, 0);
  launcher.type("sl", 0);
  outcome = launcher.key(Key::kLeft, 0);
  check(!outcome.changed && launcher.path() == std::vector<std::string>{"Power"},
        "Left with something typed is the field's");
  outcome = launcher.key(Key::kEscape, 0);
  check(!outcome.close && outcome.changed && outcome.query == "" && launcher.query().empty() &&
            launcher.path() == std::vector<std::string>{"Power"} &&
            names(launcher) == std::vector<std::string>{"Sleep", "Shut Down", "Restart"},
        "Escape with something typed clears it, staying in the menu");
  outcome = launcher.key(Key::kEscape, 0);
  check(outcome.close, "Escape with nothing typed closes from inside a menu");

  // The back button, a pointer's back button or a swipe.
  {
    Launcher fresh(tree());
    outcome = fresh.key(Key::kBack, 0);
    check(!outcome.changed && !outcome.close && !outcome.query, "Back at the top does nothing");
    fresh.key(Key::kDown, 0);
    fresh.key(Key::kEnter, 0); // Power
    fresh.type("re", 0);
    outcome = fresh.key(Key::kBack, 0);
    check(outcome.changed && outcome.query == "" && fresh.query().empty() && fresh.path().empty() &&
              fresh.selected() == 1 && names(fresh) == std::vector<std::string>{"Apps", "Power"},
          "Back goes up whatever is typed, clearing it, to the menu left");
  }

  // Searching from inside a menu searches everything.
  {
    Launcher fresh(tree());
    fresh.setCommands(true);
    fresh.key(Key::kEnter, 0); // Apps
    fresh.type("s", 0);
    auto found = names(fresh);
    check(found.size() >= 4 && found[0] == "Settings" && found[1] == "Sound Tone" &&
              found[2] == "Shut Down" && found[3] == "Sleep",
          "matches from every menu, applications first among equals, then alphabetically");
    check(fresh.rows().back().kind == Row::Kind::kCommand &&
              fresh.rows().back().name == "Run \"s\"",
          "the Run row is last");
    check(fresh.rows()[2].path == "Power", "a result says where it lives");
    fresh.type("to", 0);
    check(names(fresh).front() == "top" && names(fresh)[1] == "Sound Tone",
          "a prefix comes before a later word's prefix");
  }

  // Confirming.
  launcher.type("shut", 0);
  outcome = launcher.key(Key::kEnter, 0);
  check(outcome.changed && !outcome.close && launcher.confirming() == "power/shutdown",
        "a destructive action found by search asks again");
  outcome = launcher.key(Key::kEnter, 0);
  check(outcome.close && outcome.action && outcome.action->identity == "power/shutdown",
        "and runs on the second Enter");
  launcher.type("rest", 0);
  launcher.key(Key::kEnter, 0);
  launcher.key(Key::kDown, 0);
  launcher.key(Key::kUp, 0);
  check(launcher.confirming().empty(), "moving the selection forgets a confirmation");

  // History orders equal matches, before applications and names.
  {
    Launcher fresh(tree());
    fresh.history().record("power/sleep", 1000);
    fresh.history().record("power/sleep", 1000);
    fresh.type("s", 1000);
    auto found = names(fresh);
    check(found[0] == "Sleep" && found[1] == "Settings", "a chosen row comes first among equals");
    for (int use = 0; use < 5; ++use) {
      fresh.history().record("power/restart", 1000);
    }
    fresh.type("", 1000);
    fresh.type("s", 1000);
    found = names(fresh);
    auto restart = std::ranges::find(found, "Restart") - found.begin();
    auto settings = std::ranges::find(found, "Settings") - found.begin();
    check(settings < restart, "history does not lift a row above a better match");
  }
  {
    Launcher equal(tree());
    equal.type("t", 0);
    // Terminal and top are both prefixes and both applications.
    auto rows = names(equal);
    check(rows[0] == "Terminal" && rows[1] == "top", "ties are alphabetical, ignoring case");
    equal.history().record("apps/top", 10);
    equal.type("", 10);
    equal.type("t", 10);
    check(names(equal)[0] == "top", "and history comes before the alphabet");
  }
  check(History::weightOf({2, 0}, History::kHalfLife) == 1.0, "a use halves over the half-life");

  // The Run row.
  launcher.reset(0);
  launcher.type("vi notes.txt", 0);
  check(launcher.rows().front().kind == Row::Kind::kCommand &&
            launcher.rows().front().command == std::vector<std::string>{"vi", "notes.txt"},
        "an installed program's name puts the Run row first");
  outcome = launcher.key(Key::kEnter, 50);
  check(outcome.close && outcome.command == std::vector<std::string>{"vi", "notes.txt"},
        "Enter runs the command");
  launcher.reset(60);
  launcher.type("notes", 60);
  check(std::ranges::any_of(launcher.rows(),
                            [](const Row &row) {
                              return row.kind == Row::Kind::kCommand && row.name == "vi notes.txt";
                            }),
        "a command run before is offered again");
  launcher.type("top", 60);
  check(launcher.rows().front().name == "top" && launcher.rows().back().name == "Run \"top\"",
        "a whole match keeps the Run row last");

  // A menu that runs no commands, such as an application's, offers no Run row and finds none run
  // before, and its rows carry the keys that choose them.
  {
    auto root = tree();
    root.children[1].children[0].shortcut = "Super+S";
    Launcher plain(std::move(root));
    plain.history().record(std::string(kCommandPrefix) + "sleep", 0);
    plain.type("sl", 0);
    check(names(plain) == std::vector<std::string>{"Sleep"},
          "without commands, only the tree's rows match");
    check(plain.rows().front().shortcut == "Super+S", "a row has its item's shortcut");
  }

  // A disabled action is shown and found, after those that match as well and can run, and choosing
  // it does nothing; a checked one says so.
  {
    auto root = tree();
    root.children[0].children[0].enabled = false; // Settings
    root.children[1].children[0].checked = true;  // Sleep
    Launcher disabled(std::move(root));
    disabled.type("s", 0);
    auto found = names(disabled);
    check(found.size() >= 4 && found[0] == "Sound Tone" && found[3] == "Settings",
          "a disabled row is found, after those that match as well and can run");
    check(!disabled.rows()[3].enabled && disabled.rows()[2].checked == true &&
              !disabled.rows()[0].checked,
          "a row has its item's state");
    auto chosen = disabled.choose(3, 0);
    check(!chosen.close && !chosen.action && disabled.history().uses().empty(),
          "choosing a disabled row does nothing");
  }

  // Separators divide a menu's rows but are never selected or found, and a menu shows none at its
  // ends or two together.
  {
    Item root;
    root.kind = Item::Kind::kMenu;
    root.children = {Item::separator(), action("New", "new"),   Item::separator(),
                     Item::separator(), action("Open", "open"), action("Save", "save"),
                     Item::separator()};
    Launcher divided(std::move(root));
    const auto &rows = divided.rows();
    check(rows.size() == 4 && rows[1].kind == Row::Kind::kSeparator && !rows[1].item,
          "separators only between rows, and one at a time");
    divided.key(Key::kDown, 0);
    check(divided.selected() == 2, "Down steps over a separator");
    divided.key(Key::kUp, 0);
    check(divided.selected() == 0, "Up steps over a separator");
    divided.key(Key::kUp, 0);
    check(divided.selected() == 3, "Up wraps to the last row");
    check(!divided.selectIndex(1).changed && divided.selected() == 3,
          "a separator cannot be selected");
    auto chosen = divided.choose(1, 0);
    check(!chosen.close && !chosen.action, "choosing a separator does nothing");
    divided.type("e", 0);
    check(std::ranges::none_of(divided.rows(),
                               [](const Row &row) { return row.kind == Row::Kind::kSeparator; }),
          "a search shows no separators");
  }

  // A flat list with menu names becomes a tree: each menu where its first entry goes, a separated
  // first entry's separator before its menu's row, and a later one's in the menu.
  {
    Item root;
    root.kind = Item::Kind::kMenu;
    place(root, action("New", "new"), {}, false);
    place(root, action("Wrap", "wrap"), {}, true);
    auto standard = action("Standard", "keys-standard");
    standard.checked = true;
    standard.radio = true;
    place(root, std::move(standard), "Keys", true, "window/editor/");
    place(root, action("Settings", "settings"), {}, false);
    place(root, action("vi", "keys-vi"), "Keys", false, "window/editor/");
    place(root, action("Custom", "keys-custom"), "Keys", true, "window/editor/");
    check(root.children.size() == 6 && root.children[3].kind == Item::Kind::kSeparator &&
              root.children[4].kind == Item::Kind::kMenu && root.children[4].name == "Keys" &&
              root.children[4].identity == "window/editor/menu/Keys" &&
              root.children[5].name == "Settings",
          "a menu stands where its first entry goes, its separator before it");
    const auto &keys = root.children[4].children;
    check(keys.size() == 4 && keys[0].name == "Standard" && keys[1].name == "vi" &&
              keys[2].kind == Item::Kind::kSeparator && keys[3].name == "Custom",
          "a menu's entries are in it, in order, separated as declared");
    Launcher placed(std::move(root));
    placed.type("vi", 0);
    check(!placed.rows().empty() && placed.rows().front().name == "vi" &&
              placed.rows().front().path == "Keys",
          "a search finds what a submenu holds");
    placed.type("standard", 0);
    check(placed.rows().front().radio && placed.rows().front().checked == true,
          "a row says it is one of a set");
  }

  // A new tree keeps the open menu.
  launcher.reset(0);
  launcher.key(Key::kDown, 0);
  launcher.key(Key::kEnter, 0); // Power
  auto replaced = tree();
  replaced.children[0].children.push_back(action("Doom", "apps/Doom", {}, true));
  launcher.setRoot(std::move(replaced));
  check(launcher.path() == std::vector<std::string>{"Power"}, "a new tree keeps the open menu");

  // Once the selected row is gone, as one Shift+Delete forgot, the one that took its place is
  // selected, or the last, past a separator, and one still shown wherever it went.
  {
    auto rows = [](std::vector<std::string> names) {
      std::vector<Item> items;
      for (auto &name : names) {
        items.push_back(name.empty() ? Item::separator() : action(name, "row/" + name));
      }
      return menu("Top", "", std::move(items));
    };
    auto selected = [](const Launcher &list) { return list.rows()[list.selected()].name; };
    Launcher list(rows({"a", "b", "c", "", "d"}));
    list.key(Key::kDown, 0);
    list.setRoot(rows({"a", "c", "", "d"}));
    check(selected(list) == "c", "a row gone leaves the one after it selected");
    list.setRoot(rows({"a", "", "d"}));
    check(selected(list) == "a", "and never a separator");
    list.key(Key::kEnd, 0);
    list.setRoot(rows({"a", "b"}));
    check(selected(list) == "b", "and the last row the one before it");
    list.setRoot(rows({"b", "a"}));
    check(selected(list) == "b" && list.selected() == 0, "a row that moved stays selected");
    list.setRoot(rows({}));
    check(list.rows().empty() && list.selected() == 0, "an empty tree selects nothing");
  }

  // A menu kept out of search from elsewhere, as the clipboard's history: found by its own name,
  // searched alone while open, in its own order, choosing in it remembering nothing, and its rows'
  // Ctrl+Shift+P and Shift+Delete.
  {
    auto root = tree();
    int pinned = 0, forgotten = 0;
    auto copies = menu("Clipboard", "clipboard",
                       {action("zebra notes", "clipboard/1"), action("apple notes", "clipboard/2"),
                        action("apple pie", "clipboard/3")});
    copies.searched = false;
    for (auto &copy : copies.children) {
      copy.recorded = false;
    }
    copies.children[0].pin = [&] { ++pinned; };
    copies.children[0].forget = [&] { ++forgotten; };
    root.children.push_back(std::move(copies));
    Launcher history(std::move(root));
    history.type("notes", 0);
    check(names(history).empty(), "a menu kept out of search is not searched from elsewhere");
    history.type("clip", 0);
    check(names(history) == std::vector<std::string>{"Clipboard"}, "and is found by its name");
    check(history.openMenu("clipboard", 0) &&
              history.path() == std::vector<std::string>{"Clipboard"},
          "the launcher opens at a menu by its identity");
    history.type("notes", 0);
    check(names(history) == std::vector<std::string>{"zebra notes", "apple notes"},
          "a search within it finds its rows alone, in its own order");
    history.type("", 0);
    auto outcome = history.key(Key::kPin, 0);
    check(outcome.then && !outcome.close, "Ctrl+Shift+P on a row that pins asks to pin it");
    outcome.then();
    outcome = history.key(Key::kForget, 0);
    outcome.then();
    check(pinned == 1 && forgotten == 1, "and Shift+Delete to forget it");
    history.key(Key::kDown, 0);
    check(!history.key(Key::kPin, 0).then, "a row that does not pin takes no Ctrl+Shift+P");
    history.key(Key::kEnter, 0);
    check(history.history().weight("clipboard/2", 0) == 0,
          "choosing a row of a menu that keeps no history records nothing");
    check(!history.openMenu("missing", 0) && history.path().empty(),
          "opening a menu that is not there stays at the top");
  }

  if (failures) {
    std::fprintf(stderr, "%d launcher checks failed.\n", failures);
  }
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::ui::launcher

int main() { return desktop::ui::launcher::run(); }
