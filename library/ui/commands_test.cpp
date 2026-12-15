/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Command registry tests
 **********************************************************/
#include <ui/commands.h>

#include <cstdio>

namespace desktop::ui {
namespace {

int failures = 0;

void check(bool held, const char *what) {
  if (!held) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

Chord parsed(std::string_view text) { return Chord::parse(text).value_or(Chord()); }

KeyPress character(std::string text, bool control, bool shift = false, bool alt = false) {
  KeyPress press;
  press.key = Key::Character;
  press.text = std::move(text);
  press.control = control;
  press.shift = shift;
  press.alt = alt;
  return press;
}

void chords() {
  check(parsed("Ctrl+Shift+S").text() == "Ctrl+Shift+S", "a chord is written as it is read");
  check(parsed("control+shift+s") == parsed("Ctrl+Shift+S"), "case is ignored and Control is Ctrl");
  check(parsed("Shift+Ctrl+S").text() == "Ctrl+Shift+S", "modifiers are written in one order");
  check(parsed("Alt+Left").key == Key::Left && parsed("Alt+Left").alt, "a named key");
  check(parsed("Page Up").key == Key::PageUp && parsed("PgUp").key == Key::PageUp &&
            parsed("pageup").key == Key::PageUp,
        "a key's other names");
  check(parsed("F5").text() == "F5" && parsed("Delete").text() == "Delete" &&
            parsed("Esc").text() == "Escape",
        "a named key alone");
  check(parsed("Super+,").text() == "Super+," && parsed("super+c").text() == "Super+C",
        "the standard requests");
  check(parsed("Ctrl++").character == "+" && parsed("Ctrl++").text() == "Ctrl++",
        "plus as the key");
  check(parsed("Ctrl + S") == parsed("Ctrl+S"), "spaces around the parts");

  std::string why;
  check(!Chord::parse("", &why) && !why.empty(), "no key");
  check(!Chord::parse("Ctrl", &why), "only a modifier");
  check(!Chord::parse("Ctrl+S+T", &why), "two keys");
  check(!Chord::parse("Ctrl+Ctrl+S", &why), "a modifier twice");
  check(!Chord::parse("S+Ctrl", &why), "a modifier after the key");
  check(!Chord::parse("Ctrl+", &why), "a trailing plus");
  check(parsed(",").character == "," && parsed(",").text() == "," && parsed("s").text() == "S" &&
            parsed("Shift+S").text() == "Shift+S",
        "a character alone, which runs where nothing types it");
  check(Chord::of(character("'", false)) == parsed("'"), "a character typed alone");
  check(!Chord::parse("Shift+;", &why), "Shift with a character alone other than a letter");
  check(!Chord::parse("Ctrl+Shift+/", &why), "Shift with a character other than a letter");
  check(Chord::parse("Ctrl+?").has_value(), "the character Shift types");
  check(parsed("Super+F").text() == "Super+F" &&
            parsed("Super+Shift+Z").text() == "Super+Shift+Z" &&
            parsed("Super+[").text() == "Super+[" && parsed("Super+W").text() == "Super+W" &&
            parsed("Super+Shift+O").text() == "Super+Shift+O",
        "keys with Super the compositor has no use for");
  check(!Chord::parse("Super+L", &why) && !Chord::parse("Super+Q", &why) &&
            !Chord::parse("Super+.", &why) && !Chord::parse("Super+1", &why) &&
            !Chord::parse("Super+!", &why) && !Chord::parse("Super+Shift+V", &why),
        "keys with Super the compositor keeps");
  check(!Chord::parse("Super+F5", &why) && !Chord::parse("Super+Ctrl+K", &why) &&
            !Chord::parse("Super+Alt+K", &why) && !Chord::parse("Super+Shift+/", &why),
        "keys with Super no window is sent");
  check(!Chord::parse("Ctrl+Hyper", &why), "a key nothing names");
  check(Chord().empty() && Chord().text().empty(), "no chord");

  // Key presses as chords.
  check(Chord::of(character("s", true)) == parsed("Ctrl+S"), "a letter");
  check(Chord::of(character("S", true, true)) == parsed("Ctrl+Shift+S"), "a shifted letter");
  check(Chord::of(character("?", true, true)) == parsed("Ctrl+?"),
        "Shift is part of any other character");
  KeyPress left;
  left.key = Key::Left;
  left.alt = true;
  check(Chord::of(left) == parsed("Alt+Left"), "a named key with a modifier");
  left.shift = true;
  check(Chord::of(left) != parsed("Alt+Left"), "Shift counts with a named key");
  check(Chord::request(',') == parsed("Super+,"), "a request's chord");
}

std::vector<Command> declared(int &saved, int &found, bool &wrapped, bool canSave = true) {
  std::vector<Command> commands;
  commands.push_back({.id = "save",
                      .title = "Save",
                      .chord = parsed("Ctrl+S"),
                      .enabled = canSave,
                      .run = [&saved] { ++saved; }});
  commands.push_back({.id = "find",
                      .title = "Find",
                      .keywords = {"search"},
                      .chord = parsed("Ctrl+F"),
                      .repeats = true,
                      .run = [&found] { ++found; }});
  commands.push_back(
      {.id = "wrap", .title = "Wrap Long Lines", .checked = wrapped, .run = [&wrapped] {
         wrapped = !wrapped;
       }});
  return commands;
}

void registry() {
  int saved = 0, found = 0;
  bool wrapped = false, canSave = true;
  Commands commands([&] { return declared(saved, found, wrapped, canSave); });
  check(commands.all().size() == 3 && commands.find("find") && !commands.find("missing"),
        "commands are built from the declaration");

  check(commands.press({parsed("Ctrl+S")}) && saved == 1, "a chord runs its command");
  check(!commands.press({parsed("Ctrl+Q")}), "a chord no command has is not taken");
  check(commands.press({parsed("Ctrl+S"), true}) && saved == 1,
        "a repeat is taken but does not run a command that does not repeat");
  check(commands.press({parsed("Ctrl+F"), true}) && found == 1, "one that repeats runs again");

  canSave = false;
  check(commands.refresh(), "a change to what is shown is found");
  check(!commands.refresh(), "and nothing when nothing changed");
  check(commands.press({parsed("Ctrl+S")}) && saved == 1,
        "a disabled command's chord is taken without running it");
  check(!commands.run("save") && saved == 1, "nor does running it by id");
  canSave = true;
  commands.refresh();

  check(commands.run("wrap") && wrapped, "running by id");
  check(commands.refresh() && commands.find("wrap")->checked == true,
        "checked follows the declaration");

  // Watchers hear changes and runs while their owner lives.
  std::vector<Commands::Heard> heard;
  {
    auto alive = std::make_shared<bool>(true);
    commands.watch(alive, [&](Commands::Heard what) { heard.push_back(what); });
    commands.run("wrap");
    commands.refresh();
    check(heard == std::vector<Commands::Heard>{Commands::Heard::kRan, Commands::Heard::kChanged},
          "a watcher hears a run and the change it made");
  }
  heard.clear();
  commands.run("wrap");
  check(heard.empty(), "a watcher whose owner has gone hears nothing");

  // Keys given by settings.
  auto generation = commands.generation();
  commands.rebind({{"find", parsed("Ctrl+S")}});
  check(commands.generation() != generation, "rebinding is a change");
  check(commands.chord(*commands.find("find")) == parsed("Ctrl+S") &&
            commands.chord(*commands.find("save")).empty(),
        "a chord given is taken from the command declaring it");
  found = 0;
  commands.press({parsed("Ctrl+S")});
  check(found == 1 && commands.bound(parsed("Ctrl+F")) == nullptr,
        "and runs only the command given it");
  commands.rebind({{"save", Chord()}});
  check(commands.chord(*commands.find("save")).empty() &&
            commands.chord(*commands.find("find")) == parsed("Ctrl+F"),
        "an empty chord leaves a command without keys");
  commands.rebind({{"wrap", parsed("Alt+Z")}, {"later", parsed("Ctrl+L")}});
  check(commands.chord(*commands.find("wrap")) == parsed("Alt+Z") &&
            commands.chord(*commands.find("save")) == parsed("Ctrl+S"),
        "rebinding replaces what was given before, keeping ids nothing has");
  commands.rebind({{"wrap", parsed("Ctrl+F")}, {"find", parsed("Ctrl+F")}});
  check(commands.chord(*commands.find("find")) == parsed("Ctrl+F") &&
            commands.chord(*commands.find("wrap")).empty(),
        "of two given one chord, the first declared keeps it");
  Command stranger;
  check(commands.chord(stranger).empty(), "a command not among them has no keys");

  // Keys written as settings write them.
  std::vector<std::string> refused;
  commands.rebind(std::map<std::string, std::string, std::less<>>{{"find", "Alt+F"},
                                                                  {"save", ""},
                                                                  {"wrap", "Ctrl+Shift+/"}},
                  [&](std::string_view id, std::string_view why) {
                    refused.push_back(std::string(id) + ": " + std::string(why));
                  });
  check(commands.chord(*commands.find("find")) == parsed("Alt+F") &&
            commands.chord(*commands.find("save")).empty(),
        "chords written as text rebind, an empty one to no keys");
  check(refused.size() == 1 && refused[0].starts_with("wrap: ") &&
            commands.chord(*commands.find("wrap")).empty() && !commands.rebound().contains("wrap"),
        "one that cannot be read is refused and its command keeps its own keys");
  commands.rebind(std::map<std::string, std::string, std::less<>>{});
  check(commands.rebound().empty() && commands.chord(*commands.find("save")) == parsed("Ctrl+S"),
        "no keys written gives every command its own back");

  // Two declared with one chord.
  Commands twice([&] {
    auto commands = declared(saved, found, wrapped);
    commands[1].chord = parsed("Ctrl+S");
    return commands;
  });
  check(twice.bound(parsed("Ctrl+S")) == twice.find("save") &&
            twice.chord(*twice.find("find")).empty(),
        "of two declaring one chord, the first keeps it");

  // A declaration that builds the commands again while one runs.
  Commands *self = nullptr;
  int ran = 0;
  Commands rebuilding([&] {
    std::vector<Command> list;
    list.push_back({.id = "again", .title = "Again " + std::to_string(ran), .run = [&] {
                      ++ran;
                      self->refresh();
                    }});
    return list;
  });
  self = &rebuilding;
  check(rebuilding.run("again") && ran == 1 && rebuilding.find("again")->title == "Again 1",
        "a command may build the commands again as it runs");
}

} // namespace
} // namespace desktop::ui

int main() {
  desktop::ui::chords();
  desktop::ui::registry();
  if (desktop::ui::failures) {
    std::fprintf(stderr, "%d command check(s) failed\n", desktop::ui::failures);
    return 1;
  }
  std::printf("commands: all checks passed\n");
  return 0;
}
