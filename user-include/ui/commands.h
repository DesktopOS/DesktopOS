#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/keys.h>
#include <utility>
#include <vector>

// What a window can be asked to do. Each command is declared once, with its id, its title and the
// words it is found by, the keys that run it, whether it can run now and whether it is on, and what
// it does; the window's menu, its keys and the help that lists them all read that one declaration.
// Pure policy, like the launcher's model, so it is tested on the build machine (`commands`). See
// library/ui/commands.md.
namespace desktop::settings {
class Store;
} // namespace desktop::settings

namespace desktop::ui {

// The keys that run a command: one key with the modifiers held. A key that does not type is named
// (Key::F5); one that does is the character it types (Key::Character with "s"), a letter in lower
// case, since Shift is a modifier of its own for a letter and part of the character for anything
// else ("?" rather than Shift+/).
//
// With Super, alone or with Shift, only the characters the compositor has no use for reach a
// window, and those it sends as standard requests: Super+C, X, V and A, Super+, and Super+O
// (services/windows.md#input). An empty chord has no keys.
struct Chord {
  Key key = Key::Character;
  std::string character;
  bool control = false, alt = false, shift = false, super = false;

  bool empty() const { return key == Key::Character && character.empty(); }
  bool operator==(const Chord &) const = default;

  // A key press as the chord it makes, for matching: a letter lowered, and Shift dropped from any
  // other character, which already says it.
  static Chord of(const KeyPress &press) {
    Chord chord{.key = press.key, .control = press.control, .alt = press.alt, .shift = press.shift};
    if (press.key == Key::Character) {
      chord.character = press.text;
      if (chord.character.size() == 1 && isLetter(chord.character[0])) {
        chord.character[0] = lower(chord.character[0]);
      } else {
        chord.shift = false;
      }
    }
    return chord;
  }

  // The chord of a standard request, `letter` being the key Super is pressed with: 'c', 'x', 'v',
  // 'a', ',' or 'o'.
  static Chord request(char letter) {
    return {.key = Key::Character, .character = std::string(1, letter), .super = true};
  }

  // How a menu shows it and settings write it: the modifiers, Super, Ctrl, Alt and Shift in that
  // order, then the key, joined by "+": "Ctrl+Shift+S", "Alt+Left", "F5", "Super+,". Empty for
  // none.
  std::string text() const {
    if (empty()) {
      return {};
    }
    std::string text;
    auto add = [&](std::string_view part) {
      if (!text.empty()) {
        text += '+';
      }
      text += part;
    };
    if (super) {
      add("Super");
    }
    if (control) {
      add("Ctrl");
    }
    if (alt) {
      add("Alt");
    }
    if (shift) {
      add("Shift");
    }
    if (key != Key::Character) {
      add(nameOf(key));
    } else if (character.size() == 1 && isLetter(character[0])) {
      add(std::string(1, upper(character[0])));
    } else {
      add(character);
    }
    return text;
  }

  // Reads what text() writes, ignoring case and accepting "Control" for Ctrl and the other
  // spellings keyFor() knows. Refused, with the reason in `why`: no key or two, a modifier
  // repeated, Shift with a character other than a letter, and Super with a named key, with Ctrl or
  // Alt, or with a character the compositor keeps. A character alone, or with Shift, runs its
  // command only where no control types it.
  static std::optional<Chord> parse(std::string_view text, std::string *why = nullptr) {
    auto refuse = [&](const char *reason) -> std::optional<Chord> {
      if (why) {
        *why = reason;
      }
      return std::nullopt;
    };
    Chord chord;
    bool keyed = false;
    while (!text.empty()) {
      // A "+" ends a part, except as the key itself: "Ctrl++".
      auto end = text.find('+', 1);
      auto part = text.substr(0, end);
      text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
      if (end != std::string_view::npos && text.empty()) {
        return refuse("it ends with a +");
      }
      part = trim(part);
      if (part.empty()) {
        return refuse("a part of it is empty");
      }
      bool *modifier = equalFolded(part, "ctrl") || equalFolded(part, "control") ? &chord.control
                       : equalFolded(part, "alt")                                ? &chord.alt
                       : equalFolded(part, "shift")                              ? &chord.shift
                       : equalFolded(part, "super")                              ? &chord.super
                                                                                 : nullptr;
      if (modifier) {
        if (*modifier) {
          return refuse("a modifier is named twice");
        }
        if (keyed) {
          return refuse("a modifier follows the key");
        }
        *modifier = true;
        continue;
      }
      if (keyed) {
        return refuse("it names two keys");
      }
      keyed = true;
      if (auto named = keyFor(part)) {
        chord.key = *named;
      } else if (part.size() == 1 && part[0] > ' ' && part[0] < 0x7f) {
        chord.character = std::string(1, isLetter(part[0]) ? lower(part[0]) : part[0]);
      } else {
        return refuse("its key is not one a chord can name");
      }
    }
    if (!keyed) {
      return refuse("it names no key");
    }
    if (chord.super) {
      // The compositor's own: services/compositor/compositor.cpp, makeShortcuts. The digits are
      // there with Shift too, as a US keyboard types them.
      static constexpr std::string_view kKept = "qwmjl.123456789!@#$%^&*(";
      if (chord.control || chord.alt || chord.key != Key::Character) {
        return refuse("Super goes only with a character, or with Shift and a letter");
      }
      if (chord.shift ? chord.character == "v" : kKept.contains(chord.character[0])) {
        return refuse("the compositor keeps that key with Super");
      }
    }
    if (chord.key == Key::Character && chord.shift && !isLetter(chord.character[0])) {
      return refuse("Shift goes only with a letter or a named key; write what Shift types");
    }
    return chord;
  }

  // The name text() gives a key that does not type.
  static const char *nameOf(Key key) {
    for (const auto &each : kNames) {
      if (each.key == key) {
        return each.name;
      }
    }
    return "";
  }

  // The key a name names, ignoring case: its name as nameOf gives it, or "PageUp", "PgUp",
  // "PageDown", "PgDn", "Esc", "Del", "Ins" and "Return".
  static std::optional<Key> keyFor(std::string_view name) {
    for (const auto &each : kNames) {
      if (equalFolded(name, each.name)) {
        return each.key;
      }
    }
    static constexpr struct {
      const char *name;
      Key key;
    } kOthers[] = {{"PageUp", Key::PageUp}, {"PgUp", Key::PageUp}, {"PageDown", Key::PageDown},
                   {"PgDn", Key::PageDown}, {"Esc", Key::Escape},  {"Del", Key::Delete},
                   {"Ins", Key::Insert},    {"Return", Key::Enter}};
    for (const auto &each : kOthers) {
      if (equalFolded(name, each.name)) {
        return each.key;
      }
    }
    return std::nullopt;
  }

private:
  struct Name {
    Key key;
    const char *name;
  };
  static constexpr Name kNames[] = {{Key::Tab, "Tab"},        {Key::Enter, "Enter"},
                                    {Key::Space, "Space"},    {Key::Backspace, "Backspace"},
                                    {Key::Delete, "Delete"},  {Key::Insert, "Insert"},
                                    {Key::Left, "Left"},      {Key::Right, "Right"},
                                    {Key::Home, "Home"},      {Key::End, "End"},
                                    {Key::Up, "Up"},          {Key::Down, "Down"},
                                    {Key::PageUp, "Page Up"}, {Key::PageDown, "Page Down"},
                                    {Key::Escape, "Escape"},  {Key::F1, "F1"},
                                    {Key::F2, "F2"},          {Key::F3, "F3"},
                                    {Key::F4, "F4"},          {Key::F5, "F5"},
                                    {Key::F6, "F6"},          {Key::F7, "F7"},
                                    {Key::F8, "F8"},          {Key::F9, "F9"},
                                    {Key::F10, "F10"},        {Key::F11, "F11"},
                                    {Key::F12, "F12"}};

  static bool isLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
  static char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
  static char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
  static bool equalFolded(std::string_view text, std::string_view other) {
    return text.size() == other.size() &&
           std::ranges::equal(text, other, [](char a, char b) { return lower(a) == lower(b); });
  }
  static std::string_view trim(std::string_view text) {
    while (!text.empty() && text.front() == ' ') {
      text.remove_prefix(1);
    }
    while (!text.empty() && text.back() == ' ') {
      text.remove_suffix(1);
    }
    return text;
  }
};

// A chord as a window hears it: pressed, or repeated while it is held.
struct ChordPress {
  Chord chord;
  bool repeat = false;
};

// One thing a window can be asked to do.
struct Command {
  // What names it to settings, which rebind it by this, and to whatever remembers or runs it from
  // outside the window: stable across runs and unique among the window's commands. Lower-case
  // letters, digits and hyphens, as "save-as".
  std::string id;

  // As a menu shows it: "Save As…".
  std::string title;

  // The submenu of the window's menu it is in, such as "View", or empty for the menu itself. A
  // submenu stands where its first command is declared. See library/ui/commands.md#menus.
  std::string menu;

  // Whether a separator comes before it in its menu, and before its submenu's row when it is the
  // first command of a submenu.
  bool separated = false;

  // Other words it is found by, as "reload" for Revert.
  std::vector<std::string> keywords;

  // The keys that run it unless settings give it others. Empty for none.
  Chord chord;

  // Whether it can run now. A disabled command is shown, but neither its keys nor a menu run it.
  bool enabled = true;

  // For a command that turns something on and off: whether it is on, which a menu shows with a
  // check. Empty for any other command.
  std::optional<bool> checked;

  // With `checked`, it is one of a set of which one is on, as one of the Editor's keys is, which a
  // menu shows with a radio button rather than a box.
  bool radio = false;

  // Asks for a second Enter when a launcher's search found it (library/ui/launcher.md).
  bool destructive = false;

  // Runs again with each repeat of its chord while the keys are held; otherwise a repeat does
  // nothing.
  bool repeats = false;

  // What it does.
  std::function<void()> run;

  // Whether everything a menu, the launcher or the keys see is the same: all but `run`.
  bool sameAs(const Command &other) const {
    return id == other.id && title == other.title && keywords == other.keywords &&
           chord == other.chord && enabled == other.enabled && checked == other.checked &&
           radio == other.radio && destructive == other.destructive && menu == other.menu &&
           separated == other.separated && repeats == other.repeats;
  }
};

// A window's commands, built from their declaration, a function the owner gives that returns them
// as its state now has them, as a window host builds its view. The owner refreshes them after
// anything they depend on changes; a window host does with every rebuild of its view.
//
// The keys that run each are the ones it declares, unless rebind gives its id others. A chord given
// by rebind is taken from any command that declares it, and when two commands would have the same
// chord the first declared keeps it, so a chord never runs two.
//
// Belongs to the thread of the window it is for, and outlives what watches it.
class Commands {
public:
  using Declare = std::function<std::vector<Command>()>;

  Commands() = default;
  explicit Commands(Declare declare) : declare_(std::move(declare)) { refresh(); }
  Commands(const Commands &) = delete;
  Commands &operator=(const Commands &) = delete;

  // Replaces the declaration and builds from it.
  void declare(Declare declare) {
    declare_ = std::move(declare);
    refresh();
  }

  // Builds the commands again. Whether anything but their actions changed, which the watchers hear.
  bool refresh() {
    auto built = declare_ ? declare_() : std::vector<Command>();
    bool same = built.size() == commands_.size() &&
                std::ranges::equal(built, commands_,
                                   [](const Command &a, const Command &b) { return a.sameAs(b); });
    commands_ = std::move(built);
    if (same) {
      return false;
    }
    bind();
    changed();
    return true;
  }

  const std::vector<Command> &all() const { return commands_; }

  const Command *find(std::string_view id) const {
    auto found = std::ranges::find(commands_, id, &Command::id);
    return found == commands_.end() ? nullptr : &*found;
  }

  // The keys that run a command now, which may be what rebind gave it, or none where another took
  // them. One of all()'s commands.
  const Chord &chord(const Command &command) const {
    static const Chord kNone;
    std::less<const Command *> before;
    if (commands_.empty() || before(&command, commands_.data()) ||
        !before(&command, commands_.data() + commands_.size())) {
      return kNone;
    }
    return chords_[static_cast<size_t>(&command - commands_.data())];
  }

  // The command a chord runs, enabled or not, or null.
  const Command *bound(const Chord &chord) const {
    if (chord.empty()) {
      return nullptr;
    }
    auto found = std::ranges::find(chords_, chord);
    return found == chords_.end() ? nullptr : &commands_[found - chords_.begin()];
  }

  // Gives commands keys other than those they declare, by id, replacing what was given before; an
  // empty chord leaves one with none. An id no command has is kept for one declared later.
  void rebind(std::map<std::string, Chord, std::less<>> chords) {
    if (chords == rebound_) {
      return;
    }
    rebound_ = std::move(chords);
    bind();
    changed();
  }
  const std::map<std::string, Chord, std::less<>> &rebound() const { return rebound_; }

  // Rebinds from chords written as text, by id, as an application's settings name them, an empty
  // string for no keys. One that cannot be read is left out, so its command keeps the keys it
  // declares, and `refused` hears its id and why.
  void rebind(const std::map<std::string, std::string, std::less<>> &written,
              const std::function<void(std::string_view, std::string_view)> &refused = {}) {
    std::map<std::string, Chord, std::less<>> chords;
    for (const auto &[id, text] : written) {
      if (text.empty()) {
        chords.emplace(id, Chord());
        continue;
      }
      std::string why;
      if (auto chord = Chord::parse(text, &why)) {
        chords.emplace(id, std::move(*chord));
      } else if (refused) {
        refused(id, why);
      }
    }
    rebind(std::move(chords));
  }

  // Runs the command a chord runs, if it is enabled. Whether the chord was a command's, which the
  // caller then keeps from anything else: a disabled command's, and a repeat of one that does not
  // repeat, are taken without running it.
  bool press(const ChordPress &pressed) {
    const auto *command = bound(pressed.chord);
    if (!command) {
      return false;
    }
    if (command->enabled && (!pressed.repeat || command->repeats)) {
      execute(*command);
    }
    return true;
  }

  // Runs a command by id if it is enabled, as a menu or the launcher asks. Whether it ran.
  bool run(std::string_view id) {
    const auto *command = find(id);
    if (!command || !command->enabled) {
      return false;
    }
    execute(*command);
    return true;
  }

  // What a watcher hears: the commands changed, as refresh and rebind find, or one ran, after
  // which what it changed has to be shown and the commands refreshed.
  enum class Heard : uint8_t { kChanged, kRan };

  // Calls `heard` for as long as `owner` (a ui::Lifetime's token) is alive. It may refresh the
  // commands, run none, and must not watch or stop watching.
  void watch(std::weak_ptr<bool> owner, std::function<void(Heard)> heard) {
    std::erase_if(watchers_, [](const Watcher &each) { return !alive(each.owner); });
    watchers_.push_back({std::move(owner), std::move(heard)});
  }

  // Counts changes, so a watcher that only looks now and then knows whether to look again.
  uint64_t generation() const { return generation_; }

private:
  struct Watcher {
    std::weak_ptr<bool> owner;
    std::function<void(Heard)> heard;
  };

  static bool alive(const std::weak_ptr<bool> &owner) {
    auto held = owner.lock();
    return held && *held;
  }

  // Works out which keys run each command.
  void bind() {
    chords_.assign(commands_.size(), Chord());
    auto given = [&](const Command &command) -> const Chord * {
      auto found = rebound_.find(command.id);
      return found == rebound_.end() ? nullptr : &found->second;
    };
    // Keys rebind gave first, so that they are taken from whatever declares them.
    for (size_t index = 0; index < commands_.size(); ++index) {
      if (const auto *chord = given(commands_[index]);
          chord && !chord->empty() && std::ranges::find(chords_, *chord) == chords_.end()) {
        chords_[index] = *chord;
      }
    }
    for (size_t index = 0; index < commands_.size(); ++index) {
      const auto &chord = commands_[index].chord;
      if (!given(commands_[index]) && !chord.empty() &&
          std::ranges::find(chords_, chord) == chords_.end()) {
        chords_[index] = chord;
      }
    }
  }

  void execute(const Command &command) {
    // Copied first: what it does may build the commands again.
    auto run = command.run;
    if (run) {
      run();
    }
    tell(Heard::kRan);
  }

  void changed() {
    ++generation_;
    tell(Heard::kChanged);
  }

  void tell(Heard heard) {
    // Copied, so a watcher that refreshes cannot disturb the list being walked.
    auto watchers = watchers_;
    for (const auto &each : watchers) {
      if (alive(each.owner) && each.heard) {
        each.heard(heard);
      }
    }
  }

  Declare declare_;
  std::vector<Command> commands_;
  std::vector<Chord> chords_;
  std::map<std::string, Chord, std::less<>> rebound_;
  std::vector<Watcher> watchers_;
  uint64_t generation_ = 0;
};

// Gives `commands` the keys the `shortcuts` map of an application's settings domain names, by
// command id (library/ui/commands.md#rebinding), or takes them back when `store` is null or the map
// is empty. A value that is not a chord is logged as `program`'s and its command keeps its keys.
// Called again whenever the domain changes.
Export void rebind(Commands &commands, const settings::Store *store, std::string_view program);

} // namespace desktop::ui
