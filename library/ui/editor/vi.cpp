#include "session.h"
#include <algorithm>
#include <charconv>
#include <text/utf8.h>

// The editor's vi keys: modes, counts, registers, operators with motions and text objects, visual
// modes, repeating with ., macros, marks, searches and an ex command line. See
// library/ui/editor.md#vi.
namespace desktop::ui::editor {
namespace {
constexpr size_t kMostCount = 100000;

enum class Mode { Normal, Insert, Replace, Visual, VisualLine, VisualBlock };

// A key as vi's documentation names it: a character types itself, and the rest are <Esc>, <CR>,
// <C-r> and so on. Typed text is kept whole, for inserting.
struct Input {
  std::string text; // typed text, when this is not a key
  KeyPress key;
};

std::string named(const Input &input) {
  if (!input.text.empty()) {
    return input.text;
  }
  const auto &press = input.key;
  std::string prefix;
  if (press.control) {
    prefix += "C-";
  }
  if (press.alt) {
    prefix += "M-";
  }
  if (press.key == Key::Character) {
    auto text = press.text;
    if (press.control && text.size() == 1 && text[0] >= 'A' && text[0] <= 'Z') {
      text[0] = static_cast<char>(text[0] + 32);
    }
    return "<" + prefix + text + ">";
  }
  if (press.shift) {
    prefix += "S-";
  }
  static const char *const kNames[] = {
      "Tab", "CR",   "Space",  "BS",       "Del", "Insert", "Left", "Right",    "Home", "End",
      "Up",  "Down", "PageUp", "PageDown", "Esc", "F1",     "F2",   "F3",       "F4",   "F5",
      "F6",  "F7",   "F8",     "F9",       "F10", "F11",    "F12",  "Character"};
  return "<" + prefix + kNames[static_cast<size_t>(press.key)] + ">";
}

// Characters as vi's word motions class them: white space, punctuation and word characters, or for
// the WORD motions only white space and the rest.
int classOf(char32_t character, bool big) {
  if (character == ' ' || character == '\t' || character == '\n' || character == 0xa0) {
    return 0;
  }
  if (big) {
    return 2;
  }
  return wordCharacter(character) ? 2 : 1;
}

bool isDigits(std::string_view text) {
  return !text.empty() &&
         std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// A pattern written as vi writes one, in its "magic" style, as an ECMAScript regular expression:
// \( \) \| \{ \} \+ \? \= \< \> are the operators and the bare characters are literal, \c and \C
// ask for case to be ignored or kept.
std::string fromVim(std::string_view pattern, std::optional<bool> &ignoreCase) {
  std::string result;
  for (size_t at = 0; at < pattern.size(); ++at) {
    char c = pattern[at];
    if (c == '\\' && at + 1 < pattern.size()) {
      char e = pattern[++at];
      switch (e) {
      case '(':
      case ')':
      case '|':
      case '{':
      case '}':
      case '+':
      case '?':
        result += e;
        break;
      case '=':
        result += '?';
        break;
      case '<':
      case '>':
        result += "\\b";
        break;
      case 'c':
        ignoreCase = true;
        break;
      case 'C':
        ignoreCase = false;
        break;
      case 'a':
        result += "[A-Za-z]";
        break;
      case 'l':
        result += "[a-z]";
        break;
      case 'u':
        result += "[A-Z]";
        break;
      case 'x':
        result += "[0-9A-Fa-f]";
        break;
      case 's':
      case 'S':
      case 'd':
      case 'D':
      case 'w':
      case 'W':
      case 't':
      case '.':
      case '*':
      case '[':
      case ']':
      case '^':
      case '$':
      case '\\':
        result += '\\';
        result += e;
        break;
      case '/':
        result += '/';
        break;
      default:
        result += e;
        break;
      }
      continue;
    }
    switch (c) {
    case '(':
    case ')':
    case '|':
    case '{':
    case '}':
    case '+':
    case '?':
      result += '\\';
      result += c;
      break;
    default:
      result += c;
      break;
    }
  }
  return result;
}

// A replacement written as vi writes one, as ECMAScript's: & and \0 are the match, \1 to \9 its
// groups, \r and \n a new line and \t a tab.
std::string replacementFromVim(std::string_view replacement) {
  std::string result;
  for (size_t at = 0; at < replacement.size(); ++at) {
    char c = replacement[at];
    if (c == '\\' && at + 1 < replacement.size()) {
      char e = replacement[++at];
      if (e >= '1' && e <= '9') {
        result += '$';
        result += e;
      } else if (e == '0') {
        result += "$&";
      } else if (e == 'r' || e == 'n') {
        result += '\n';
      } else if (e == 't') {
        result += '\t';
      } else {
        result += e == '$' ? "$$" : std::string(1, e);
      }
      continue;
    }
    if (c == '&') {
      result += "$&";
    } else if (c == '$') {
      result += "$$";
    } else {
      result += c;
    }
  }
  return result;
}

// Where a motion goes, and how an operator takes the text up to it: whole lines, or characters
// including the one it lands on or not.
struct Target {
  size_t offset = 0;
  bool linewise = false;
  bool inclusive = false;
  bool jump = false;     // Sets the mark '' goes back to.
  bool vertical = false; // Moved by lines, keeping the goal column.
  size_t first = 0;      // A text object's start, which replaces where the operator began.
  bool object = false;
};

// One command of normal or visual mode as typed: a register, counts, an operator and what it
// applies to, or an action.
struct Command {
  char32_t reg = 0;
  size_t count = 0, count2 = 0;
  std::string op, motion, action, arg;
  size_t total() const {
    auto first = count ? count : 1;
    auto second = count2 ? count2 : 1;
    return std::min(kMostCount, first * second);
  }
  bool counted() const { return count || count2; }
};

enum class Parsed { Incomplete, Invalid, Complete };

bool simpleMotion(std::string_view name) {
  static const char *const kMotions[] = {
      "h",      "j",         "k",        "l",         "<Left>",   "<Right>",  "<Up>",
      "<Down>", "<BS>",      "<Space>",  "w",         "W",        "b",        "B",
      "e",      "E",         "ge",       "gE",        "0",        "^",        "$",
      "g_",     "<Home>",    "<End>",    "gg",        "G",        "H",        "M",
      "L",      "+",         "-",        "_",         "<CR>",     "|",        "%",
      "{",      "}",         "n",        "N",         "*",        "#",        "gj",
      "gk",     "g0",        "g$",       ";",         ",",        "<C-n>",    "<C-p>",
      "<C-h>",  "<S-Right>", "<S-Left>", "<C-Right>", "<C-Left>", "<PageUp>", "<PageDown>",
      "g*",     "g#"};
  return std::find(std::begin(kMotions), std::end(kMotions), name) != std::end(kMotions);
}
bool argMotion(std::string_view name) {
  return name == "f" || name == "F" || name == "t" || name == "T" || name == "'" || name == "`";
}
bool operatorName(std::string_view name) {
  return name == "d" || name == "c" || name == "y" || name == "<" || name == ">" || name == "g~" ||
         name == "gu" || name == "gU";
}
bool action(std::string_view name) {
  static const char *const kActions[] = {
      "x",  "X",     "s",     "S",     "D",        "C",     "Y",     "p",     "P",     "J",
      "gJ", "u",     "U",     "<C-r>", ".",        "~",     "i",     "a",     "I",     "A",
      "o",  "O",     "R",     "v",     "V",        "<C-v>", "gv",    "gi",    "/",     "?",
      ":",  "ZZ",    "ZQ",    "<C-a>", "<C-x>",    "zz",    "zt",    "zb",    "z<CR>", "z.",
      "z-", "<C-e>", "<C-y>", "<C-d>", "<C-u>",    "<C-f>", "<C-b>", "<C-g>", "&",     "gp",
      "gP", "<Esc>", "<C-l>", "<Del>", "<Insert>", "<C-[>", "<C-c>", "gI",    "o",     "O"};
  return std::find(std::begin(kActions), std::end(kActions), name) != std::end(kActions);
}
bool argAction(std::string_view name) {
  return name == "r" || name == "m" || name == "@" || name == "q";
}

Parsed parse(const std::vector<std::string> &keys, bool visual, Command &command) {
  command = {};
  size_t at = 0, count = keys.size();
  auto more = [&](size_t want) { return at + want <= count; };
  if (more(1) && keys[at] == "\"") {
    if (!more(2)) {
      return Parsed::Incomplete;
    }
    size_t offset = 0;
    command.reg = text::next(keys[at + 1], offset);
    at += 2;
  }
  auto digits = [&](size_t &into) {
    while (more(1) && isDigits(keys[at]) && keys[at].size() == 1 && (into || keys[at] != "0")) {
      into = std::min(kMostCount, into * 10 + static_cast<size_t>(keys[at][0] - '0'));
      ++at;
    }
  };
  digits(command.count);
  if (!more(1)) {
    return Parsed::Incomplete;
  }
  auto key = keys[at];
  // Two-key names: g, z and Z start them.
  auto joined = [&](std::string &name) -> bool {
    if (name == "g" || name == "z" || name == "Z") {
      if (!more(2)) {
        return false;
      }
      name += keys[at + 1];
      ++at;
    }
    return true;
  };
  if (!joined(key)) {
    return Parsed::Incomplete;
  }
  ++at;
  // In visual mode an operator applies to the selection at once.
  if (operatorName(key) && !visual) {
    command.op = key;
    digits(command.count2);
    if (!more(1)) {
      return Parsed::Incomplete;
    }
    auto motion = keys[at];
    // The operator doubled is its line: dd, >>, g~~, g~g~, guu, gugu.
    auto last = std::string(1, key.back());
    if (motion == key || motion == last) {
      command.motion = "line";
      return Parsed::Complete;
    }
    if (motion == "i" || motion == "a") {
      if (!more(2)) {
        return Parsed::Incomplete;
      }
      command.motion = motion + keys[at + 1];
      return Parsed::Complete;
    }
    if (motion == "/" || motion == "?") {
      command.motion = motion;
      return Parsed::Complete;
    }
    if (!joined(motion)) {
      return Parsed::Incomplete;
    }
    if (motion == key) {
      command.motion = "line";
      return Parsed::Complete;
    }
    if (argMotion(motion)) {
      if (!more(2)) {
        return Parsed::Incomplete;
      }
      command.motion = motion;
      command.arg = keys[at + 1];
      return Parsed::Complete;
    }
    if (simpleMotion(motion)) {
      command.motion = motion;
      return Parsed::Complete;
    }
    return Parsed::Invalid;
  }
  if (visual && (operatorName(key) || key == "u" || key == "U" || key == "o" || key == "O" ||
                 key == "<" || key == ">" || key == "r")) {
    if (key == "r") {
      if (!more(1)) {
        return Parsed::Incomplete;
      }
      command.action = key;
      command.arg = keys[at];
      return Parsed::Complete;
    }
    command.op = key;
    return Parsed::Complete;
  }
  if (visual && (key == "i" || key == "a")) {
    if (!more(1)) {
      return Parsed::Incomplete;
    }
    command.motion = key + keys[at];
    return Parsed::Complete;
  }
  if (argMotion(key)) {
    if (!more(1)) {
      return Parsed::Incomplete;
    }
    command.motion = key;
    command.arg = keys[at];
    return Parsed::Complete;
  }
  if (argAction(key)) {
    if (!more(1)) {
      return Parsed::Incomplete;
    }
    command.action = key;
    command.arg = keys[at];
    return Parsed::Complete;
  }
  if (simpleMotion(key)) {
    command.motion = key;
    return Parsed::Complete;
  }
  if (action(key)) {
    command.action = key;
    return Parsed::Complete;
  }
  return Parsed::Invalid;
}

struct Register {
  std::string text;
  Span span = Span::Characters;
};

class Vi : public Keymap {
public:
  bool key(Session &s, const KeyPress &press) override {
    if (s.prompt) {
      return s.promptKey(press);
    }
    // Alt+Left and Alt+Right move by a word, and Alt+Backspace deletes one as <C-w> does, as in
    // every other text, rather than leaving insert mode as Alt with another key does.
    if (press.byWord() && press.alt) {
      if (press.key == Key::Left || press.key == Key::Right) {
        return feed(s, {{}, {.key = press.key, .shift = true, .repeat = press.repeat}});
      }
      if (press.key == Key::Backspace && (mode_ == Mode::Insert || mode_ == Mode::Replace)) {
        return feed(s, {{}, {.control = true, .repeat = press.repeat, .text = "w"}});
      }
    }
    return feed(s, {{}, press});
  }
  bool text(Session &s, std::string_view text) override {
    if (s.prompt) {
      return s.promptText(text);
    }
    if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
      return feed(s, {std::string(text), {}});
    }
    // Each character of typed text is a key of its own outside insert mode.
    bool changed = false;
    for (size_t at = 0; at < text.size();) {
      auto start = at;
      text::next(text, at);
      changed = feed(s, {std::string(text.substr(start, at - start)), {}}) || changed;
    }
    return changed;
  }

  std::string mode(const Session &) const override {
    std::string shown;
    switch (mode_) {
    case Mode::Insert:
      shown = oneCommand_ ? "-- (insert) --" : "-- INSERT --";
      break;
    case Mode::Replace:
      shown = "-- REPLACE --";
      break;
    case Mode::Visual:
      shown = "-- VISUAL --";
      break;
    case Mode::VisualLine:
      shown = "-- VISUAL LINE --";
      break;
    case Mode::VisualBlock:
      shown = "-- VISUAL BLOCK --";
      break;
    default:
      shown = oneCommand_ ? "-- (insert) --" : "";
      break;
    }
    if (recording_) {
      shown += (shown.empty() ? "" : " ");
      shown += "recording @";
      text::append(shown, recording_);
    }
    if (!pending_.empty()) {
      shown += (shown.empty() ? "" : "  ");
      for (const auto &key : pending_) {
        shown += key;
      }
    }
    return shown;
  }
  Shape shape(const Session &) const override {
    if (mode_ == Mode::Insert) {
      return Shape::Bar;
    }
    if (mode_ == Mode::Replace || (mode_ == Mode::Normal && !pending_.empty())) {
      return Shape::Underline;
    }
    return Shape::Block;
  }

  // A put asked for, served from the clipboard, or Super+V's text.
  bool pasted(Session &s, std::optional<std::string> text) override {
    auto waiting = std::exchange(put_, std::nullopt);
    if (waiting) {
      Register taken = unnamed_;
      if (text && !ahead_) {
        taken.text = *text;
        taken.span = *text == unnamed_.text  ? unnamed_.span
                     : text->ends_with('\n') ? Span::Lines
                                             : Span::Characters;
      }
      if (waiting->inserting) {
        insertText(s, taken.text);
        return true;
      }
      put(s, taken, waiting->before, waiting->count, waiting->after, waiting->visual);
      return true;
    }
    if (!text || !s.editable()) {
      return false;
    }
    if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
      insertText(s, *text);
      return true;
    }
    Register given{*text, text->ends_with('\n') ? Span::Lines : Span::Characters};
    put(s, given, true, 1, false, visual());
    return true;
  }
  bool cut(Session &s) override {
    if (!visual() || !s.editable()) {
      return Keymap::cut(s);
    }
    Command command;
    command.op = "d";
    command.reg = '_';
    applyVisual(s, command);
    return true;
  }
  void pointed(Session &s, bool selecting) override {
    pending_.clear();
    pendingInputs_.clear();
    if (selecting) {
      if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
        endChange(s);
        mode_ = Mode::Normal;
        s.overwrite = false;
      }
      if (!visual()) {
        enterVisual(s, Mode::Visual, false);
      }
      // The pointer's selection runs up to the caret; visual mode's includes the character there.
      if (s.selection.caret > s.selection.anchor) {
        s.selection.caret = s.previous(s.selection.caret);
      }
      s.span = mode_ == Mode::VisualLine ? Span::Lines : Span::Inclusive;
      return;
    }
    if (visual()) {
      leaveVisual(s);
    }
    if (mode_ == Mode::Normal) {
      clampNormal(s);
    }
  }
  void scrolled(Session &s) override {
    // The cursor stays on a row shown, as vi keeps it.
    auto place = s.placeOf(s.selection.caret);
    auto last = s.down(s.top, s.shownRows() - 1);
    if (place < s.top) {
      moveKeeping(s, s.atAcross(s.top, s.goal.value_or(s.across(s.selection.caret))));
    } else if (last < place) {
      moveKeeping(s, s.atAcross(last, s.goal.value_or(s.across(s.selection.caret))));
    }
  }
  void interrupted(Session &) override {}

  // As / does in normal mode, which an insertion or an unfinished command is left for.
  bool find(Session &s) override {
    abandon(s);
    return text(s, "/");
  }
  // As n and N do.
  bool findAgain(Session &s, bool backward) override {
    if (s.prompt) {
      return false;
    }
    if (search_.empty()) {
      return find(s);
    }
    abandon(s);
    return text(s, backward ? "N" : "n");
  }
  // As :%s does, or :s over visual mode's lines, with the pattern left to type.
  bool replace(Session &s) override {
    abandon(s);
    text(s, ":");
    if (!s.prompt) {
      return false;
    }
    s.prompt->text += s.prompt->text.empty() ? "%s/" : "s/";
    s.prompt->caret = s.prompt->text.size();
    s.prompt->fresh = false;
    return true;
  }

private:
  // Leaves an insertion or an unfinished command, for a command to follow.
  void abandon(Session &s) {
    if (mode_ == Mode::Insert || mode_ == Mode::Replace || !pending_.empty()) {
      key(s, {.key = Key::Escape});
    }
  }

  // The keys of a command, or of a change and the insert it led to, kept to do again.
  struct Change {
    std::vector<Input> keys;
    size_t count = 0;
  };
  struct Put {
    bool before = false, after = false, visual = false, inserting = false;
    size_t count = 1;
  };

  bool visual() const {
    return mode_ == Mode::Visual || mode_ == Mode::VisualLine || mode_ == Mode::VisualBlock;
  }

  bool feed(Session &s, const Input &input) {
    if (recording_ && !replaying_) {
      // The q that stops recording is not part of the macro.
      macro_.push_back(input);
    }
    if (recordingChange_ && !replaying_) {
      change_.keys.push_back(input);
    }
    if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
      return insertKey(s, input);
    }
    return normalKey(s, input);
  }

  // Normal and visual mode: keys gather into a command until it is complete.
  bool normalKey(Session &s, const Input &input) {
    auto name = named(input);
    if (name == "<C-[>" || name == "<C-c>") {
      name = "<Esc>";
    }
    // q alone ends a recording; it is not part of the macro.
    if (recording_ && pending_.empty() && name == "q") {
      if (!macro_.empty()) {
        macro_.pop_back();
      }
      macros_[recording_] = macro_;
      registers_[recording_] = {keysText(macro_), Span::Characters};
      recording_ = 0;
      macro_.clear();
      return true;
    }
    pending_.push_back(name);
    pendingInputs_.push_back(input);
    Command command;
    auto parsed = parse(pending_, visual(), command);
    if (parsed == Parsed::Incomplete) {
      return true;
    }
    pending_.clear();
    // The keys of the command, which . repeats when it changes the text.
    replayable_ = std::move(pendingInputs_);
    pendingInputs_.clear();
    if (parsed == Parsed::Invalid) {
      if (name != "<Esc>") {
        s.say("");
      }
      if (visual() && name == "<Esc>") {
        leaveVisual(s);
      }
      return true;
    }
    execute(s, command);
    if (mode_ == Mode::Normal && !oneCommand_) {
      clampNormal(s);
    }
    // One command from insert mode's <C-o> returns to it.
    if (oneCommand_ && mode_ == Mode::Normal) {
      oneCommand_ = false;
      mode_ = Mode::Insert;
      s.span = Span::Characters;
    }
    return true;
  }

  void execute(Session &s, Command &command) {
    if (visual() && (!command.op.empty() || command.action == "r")) {
      // What a visual command changed is not repeated: . would have no selection to act on.
      s.close();
      applyVisual(s, command);
      return;
    }
    if (!command.motion.empty() && command.op.empty()) {
      if (visual() && (command.motion.starts_with("i") || command.motion.starts_with("a")) &&
          command.motion.size() == 2) {
        selectObject(s, command);
        return;
      }
      if (command.motion == "line") {
        return;
      }
      move(s, command);
      return;
    }
    if (!command.op.empty()) {
      startChange(s, command);
      operate(s, command);
      return;
    }
    act(s, command);
  }

  // A change is one undo step, and what . repeats.
  void startChange(Session &s, const Command &command) {
    s.close();
    if (!replayingDot_ && !visual()) {
      change_ = {replayable_, command.count};
      recordingChange_ = false;
    }
  }
  void endChange(Session &s) {
    s.close();
    recordingChange_ = false;
  }

  // ---- Motions ----

  char32_t characterAt(Session &s, size_t offset) {
    if (offset >= s.size()) {
      return '\n';
    }
    auto line = s.lineOf(offset);
    if (offset == s.lineEnd(line)) {
      return '\n';
    }
    auto text = s.text(offset, s.next(offset));
    size_t at = 0;
    return text::next(text, at);
  }
  bool emptyLine(Session &s, size_t offset) {
    auto line = s.lineOf(offset);
    return s.lineStart(line) == s.lineEnd(line) && offset == s.lineStart(line);
  }

  size_t wordForward(Session &s, size_t offset, bool big, bool stopAtEnd) {
    auto size = s.size();
    if (offset >= size) {
      return size;
    }
    auto kind = classOf(characterAt(s, offset), big);
    if (kind) {
      while (offset < size && classOf(characterAt(s, offset), big) == kind) {
        if (s.at(offset) == '\n') {
          break;
        }
        offset = s.next(offset);
      }
    }
    // Past white space and newlines, stopping at an empty line, or at the end of the line for an
    // operator.
    while (offset < size && classOf(characterAt(s, offset), big) == 0) {
      if (s.at(offset) == '\n') {
        if (stopAtEnd) {
          return offset;
        }
        offset = s.next(offset);
        if (emptyLine(s, offset)) {
          return offset;
        }
        continue;
      }
      offset = s.next(offset);
    }
    return offset;
  }
  size_t wordBackward(Session &s, size_t offset, bool big) {
    if (!offset) {
      return 0;
    }
    offset = s.previous(offset);
    while (offset > 0 && classOf(characterAt(s, offset), big) == 0 && !emptyLine(s, offset)) {
      offset = s.previous(offset);
    }
    auto kind = classOf(characterAt(s, offset), big);
    if (!kind) {
      return offset;
    }
    while (offset > 0) {
      auto before = s.previous(offset);
      if (s.at(before) == '\n' || classOf(characterAt(s, before), big) != kind) {
        break;
      }
      offset = before;
    }
    return offset;
  }
  size_t wordEnd(Session &s, size_t offset, bool big) {
    auto size = s.size();
    offset = s.next(offset);
    while (offset < size && classOf(characterAt(s, offset), big) == 0) {
      offset = s.next(offset);
    }
    if (offset >= size) {
      return size ? s.previous(size) : 0;
    }
    auto kind = classOf(characterAt(s, offset), big);
    while (true) {
      auto after = s.next(offset);
      if (after >= size || s.at(after) == '\n' || classOf(characterAt(s, after), big) != kind) {
        break;
      }
      offset = after;
    }
    return offset;
  }
  size_t wordEndBackward(Session &s, size_t offset, bool big) {
    auto kind = classOf(characterAt(s, offset), big);
    // Back past the word the cursor is in, then past white space, to the end of the one before.
    while (offset > 0 && kind && classOf(characterAt(s, offset), big) == kind) {
      offset = s.previous(offset);
    }
    while (offset > 0 && classOf(characterAt(s, offset), big) == 0 && !emptyLine(s, offset)) {
      offset = s.previous(offset);
    }
    return offset;
  }

  // The last character of a line, where normal mode's cursor stops, or its start when empty.
  size_t lastCharacter(Session &s, size_t line) {
    auto start = s.lineStart(line), end = s.lineEnd(line);
    return end > start ? s.previous(end) : start;
  }

  std::optional<Target> motion(Session &s, const std::string &name, const std::string &arg,
                               size_t count, bool counted, bool forOperator) {
    auto caret = s.selection.caret;
    auto line = s.lineOf(caret);
    Target target{caret};
    auto lineTarget = [&](size_t index) {
      target.offset = s.firstNonBlank(std::min(index, s.lines() - 1));
      target.linewise = true;
    };
    if (name == "h" || name == "<Left>" || name == "<BS>" || name == "<C-h>") {
      bool wraps = name == "<BS>" || name == "<C-h>";
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        if (!wraps && offset == s.lineStart(s.lineOf(offset))) {
          break;
        }
        offset = s.previous(offset);
        if (wraps && offset > 0 && s.at(offset) == '\n' && !emptyLine(s, offset)) {
          // Onto the last character of the line before.
          offset = lastCharacter(s, s.lineOf(offset));
        }
      }
      if (offset == caret) {
        return std::nullopt;
      }
      target.offset = offset;
    } else if (name == "l" || name == "<Right>") {
      auto offset = caret;
      auto end = s.lineEnd(line);
      for (size_t step = 0; step < count && offset < end; ++step) {
        auto next = s.next(offset);
        // Normal mode stops on the last character; an operator and visual mode reach the end.
        if (next >= end && !forOperator && !visual()) {
          break;
        }
        offset = next;
      }
      if (offset == caret) {
        return std::nullopt;
      }
      target.offset = offset;
    } else if (name == "<Space>") {
      auto offset = caret;
      for (size_t step = 0; step < count && offset < s.size(); ++step) {
        auto next = s.next(offset);
        // From a line's last character onto the next line's first.
        if (!forOperator && next == s.lineEnd(s.lineOf(offset)) && next < s.size()) {
          next = next + 1;
        }
        offset = next;
      }
      if (offset == caret) {
        return std::nullopt;
      }
      target.offset = std::min(offset, s.size());
    } else if (name == "j" || name == "<Down>" || name == "<C-n>" || name == "+" ||
               name == "<CR>" || name == "_") {
      auto by = name == "_" ? count - 1 : count;
      if (line + by >= s.lines() && !(name == "_")) {
        if (line + 1 >= s.lines()) {
          return std::nullopt;
        }
        by = s.lines() - 1 - line;
      }
      auto to = std::min(s.lines() - 1, line + by);
      if (name == "+" || name == "<CR>" || name == "_") {
        lineTarget(to);
      } else {
        target.vertical = true;
        target.linewise = true;
        target.offset = to;
      }
    } else if (name == "k" || name == "<Up>" || name == "<C-p>" || name == "-") {
      if (line == 0) {
        return std::nullopt;
      }
      auto to = line - std::min(line, count);
      if (name == "-") {
        lineTarget(to);
      } else {
        target.vertical = true;
        target.linewise = true;
        target.offset = to;
      }
    } else if ((name == "gj" || name == "gk") && (forOperator || !s.view.wrap)) {
      return motion(s, name == "gj" ? "j" : "k", arg, count, counted, forOperator);
    } else if (name == "gj" || name == "gk") {
      // Rows rather than lines; the offset is a signed count of them.
      target.vertical = true;
      target.offset = name == "gj" ? count : static_cast<size_t>(-static_cast<long>(count));
      target.object = true;
    } else if (name == "w" || name == "W" || name == "<S-Right>" || name == "<C-Right>") {
      bool big = name == "W" || name == "<C-Right>";
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        // An operator's last word stops at the end of its line, as dw on a line's last word leaves
        // the newline.
        offset = wordForward(s, offset, big, forOperator && step + 1 == count);
      }
      target.offset = offset;
    } else if (name == "b" || name == "B" || name == "<S-Left>" || name == "<C-Left>") {
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        offset = wordBackward(s, offset, name == "B" || name == "<C-Left>");
      }
      target.offset = offset;
    } else if (name == "e" || name == "E") {
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        offset = wordEnd(s, offset, name == "E");
      }
      target.offset = offset;
      target.inclusive = true;
    } else if (name == "ge" || name == "gE") {
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        offset = wordEndBackward(s, offset, name == "gE");
      }
      target.offset = offset;
      target.inclusive = true;
    } else if (name == "0" || name == "<Home>" || name == "g0") {
      target.offset = name == "g0" ? s.atAcross(s.placeOf(caret), 0) : s.lineStart(line);
    } else if (name == "^") {
      target.offset = s.firstNonBlank(line);
    } else if (name == "$" || name == "<End>" || name == "g$") {
      // An operator takes the line up to its newline; visual mode can stand on the newline.
      auto to = std::min(s.lines() - 1, line + count - 1);
      target.offset = forOperator || visual() ? s.lineEnd(to) : lastCharacter(s, to);
      target.inclusive = !forOperator;
    } else if (name == "g_") {
      auto to = std::min(s.lines() - 1, line + count - 1);
      auto end = s.lineEnd(to);
      auto start = s.lineStart(to);
      while (end > start && (s.at(end - 1) == ' ' || s.at(end - 1) == '\t')) {
        --end;
      }
      target.offset = end > start ? s.previous(end) : start;
      target.inclusive = true;
    } else if (name == "|") {
      target.offset = s.atColumn(line, static_cast<uint32_t>(count - 1));
    } else if (name == "gg" || name == "G" || name == "<C-End>") {
      auto to = counted ? count - 1 : (name == "gg" ? 0 : s.lines() - 1);
      lineTarget(to);
      target.jump = true;
    } else if (name == "H" || name == "M" || name == "L") {
      auto shown = s.shownRows();
      auto bottom = s.down(s.top, shown - 1);
      auto rows = s.distance(s.top, bottom);
      Place place;
      if (name == "H") {
        place = s.down(s.top, count - 1);
      } else if (name == "L") {
        place = s.up(bottom, count - 1);
      } else {
        place = s.down(s.top, rows / 2);
      }
      lineTarget(place.line);
      target.jump = true;
    } else if (name == "%") {
      if (counted) {
        lineTarget((count * s.lines() + 99) / 100 - 1);
        target.jump = true;
      } else {
        auto found = matchBracket(s, caret);
        if (!found) {
          return std::nullopt;
        }
        target.offset = *found;
        target.inclusive = true;
        target.jump = true;
      }
    } else if (name == "{" || name == "}") {
      bool forward = name == "}";
      auto index = line;
      for (size_t step = 0; step < count; ++step) {
        // Past blank lines, then to the next blank line.
        auto empty = [&](size_t at) { return s.lineStart(at) == s.lineEnd(at); };
        while (forward ? index + 1 < s.lines() && empty(index) : index > 0 && empty(index)) {
          index = forward ? index + 1 : index - 1;
        }
        while (forward ? index + 1 < s.lines() && !empty(index) : index > 0 && !empty(index)) {
          index = forward ? index + 1 : index - 1;
        }
      }
      bool reached = s.lineStart(index) == s.lineEnd(index);
      target.offset = forward && !reached ? s.lineEnd(index) : s.lineStart(index);
      target.jump = true;
    } else if (name == "f" || name == "F" || name == "t" || name == "T" || name == ";" ||
               name == ",") {
      std::string kind = name, sought = arg;
      if (name == ";" || name == ",") {
        if (find_.empty()) {
          return std::nullopt;
        }
        kind = find_;
        sought = findArg_;
        if (name == ",") {
          kind = kind == "f" ? "F" : kind == "F" ? "f" : kind == "t" ? "T" : "t";
        }
      } else {
        find_ = name;
        findArg_ = arg;
      }
      bool forward = kind == "f" || kind == "t";
      bool till = kind == "t" || kind == "T";
      auto start = s.lineStart(line), end = s.lineEnd(line);
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        auto from = offset;
        // Repeating a till skips the character it stopped before.
        if (till && (name == ";" || name == ",") && step == 0) {
          from = forward ? s.next(from) : s.previous(from);
        }
        std::optional<size_t> found;
        if (forward) {
          for (auto at = s.next(from); at < end; at = s.next(at)) {
            if (s.text(at, s.next(at)) == sought) {
              found = at;
              break;
            }
          }
        } else {
          for (auto at = from; at > start;) {
            at = s.previous(at);
            if (s.text(at, s.next(at)) == sought) {
              found = at;
              break;
            }
          }
        }
        if (!found) {
          return std::nullopt;
        }
        offset = *found;
      }
      if (till) {
        offset = forward ? s.previous(offset) : s.next(offset);
      }
      target.offset = offset;
      target.inclusive = forward;
    } else if (name == "'" || name == "`") {
      size_t offset = 0;
      auto mark = text::next(arg, offset);
      auto found = s.marks.find(mark == '`' ? '\'' : mark);
      if (found == s.marks.end()) {
        s.say("E20: Mark not set");
        return std::nullopt;
      }
      target.offset = std::min(found->second, s.size());
      if (name == "'") {
        lineTarget(s.lineOf(target.offset));
      }
      target.jump = true;
    } else if (name == "n" || name == "N" || name == "*" || name == "#" || name == "g*" ||
               name == "g#") {
      if (name == "*" || name == "#" || name == "g*" || name == "g#") {
        auto word = wordUnder(s, caret);
        if (word.empty()) {
          s.say("E348: No string under cursor");
          return std::nullopt;
        }
        search_ = {word, false, options_.ignoreCase, name.size() == 1};
        searchText_ = word;
        backward_ = name.back() == '#';
      }
      if (search_.empty()) {
        s.say("E35: No previous regular expression");
        return std::nullopt;
      }
      bool backward = backward_ != (name == "N");
      auto offset = caret;
      for (size_t step = 0; step < count; ++step) {
        auto found = s.find(search_, backward ? offset : s.next(offset), backward);
        if (!found) {
          s.say("E486: Pattern not found: " + searchText_);
          return std::nullopt;
        }
        offset = found->first;
      }
      if (highlight_) {
        s.highlight = search_;
      }
      target.offset = offset;
      target.jump = true;
    } else if (name == "<PageDown>" || name == "<PageUp>") {
      auto rows = static_cast<long>(std::max<size_t>(1, s.shownRows() - 2) * count);
      s.scroll(name == "<PageDown>" ? rows : -rows);
      return std::nullopt;
    } else {
      return std::nullopt;
    }
    return target;
  }

  // The word under or after the cursor on its line, for * and #.
  std::string wordUnder(Session &s, size_t caret) {
    auto line = s.lineOf(caret);
    auto end = s.lineEnd(line);
    auto offset = caret;
    while (offset < end && classOf(characterAt(s, offset), false) != 2) {
      offset = s.next(offset);
    }
    if (offset >= end) {
      return {};
    }
    auto first = offset, last = offset;
    auto start = s.lineStart(line);
    while (first > start && classOf(characterAt(s, s.previous(first)), false) == 2) {
      first = s.previous(first);
    }
    while (last < end && classOf(characterAt(s, last), false) == 2) {
      last = s.next(last);
    }
    return s.text(first, last);
  }

  std::optional<size_t> matchBracket(Session &s, size_t caret) {
    static const std::string_view kOpen = "([{", kClose = ")]}";
    auto end = s.lineEnd(s.lineOf(caret));
    auto offset = caret;
    while (offset < end && kOpen.find(s.at(offset)) == std::string_view::npos &&
           kClose.find(s.at(offset)) == std::string_view::npos) {
      ++offset;
    }
    if (offset >= end) {
      return std::nullopt;
    }
    char c = s.at(offset);
    auto open = kOpen.find(c);
    bool forward = open != std::string_view::npos;
    char mine = c, other = forward ? kClose[open] : kOpen[kClose.find(c)];
    long depth = 0;
    auto contents = s.doc().view();
    if (forward) {
      for (auto at = offset; at < contents.size(); ++at) {
        depth += contents[at] == mine ? 1 : contents[at] == other ? -1 : 0;
        if (!depth) {
          return at;
        }
      }
    } else {
      for (auto at = offset + 1; at-- > 0;) {
        depth += contents[at] == mine ? 1 : contents[at] == other ? -1 : 0;
        if (!depth) {
          return at;
        }
      }
    }
    return std::nullopt;
  }

  // A text object: its range, and whether it is whole lines.
  std::optional<Target> object(Session &s, const std::string &name, size_t count) {
    auto caret = s.selection.caret;
    char kind = name[1];
    bool around = name[0] == 'a';
    Target target;
    target.object = true;
    if (kind == 'w' || kind == 'W') {
      bool big = kind == 'W';
      auto line = s.lineOf(caret);
      auto start = s.lineStart(line), end = s.lineEnd(line);
      auto first = caret, last = caret;
      for (size_t step = 0; step < count; ++step) {
        if (last >= end) {
          break;
        }
        auto cls = classOf(characterAt(s, last), big);
        if (step == 0) {
          while (first > start && classOf(characterAt(s, s.previous(first)), big) == cls) {
            first = s.previous(first);
          }
        }
        while (last < end && classOf(characterAt(s, last), big) == cls) {
          last = s.next(last);
        }
        // "a word" takes the white space after it, or before it when there is none after.
        if (around && cls != 0) {
          auto spaced = last;
          while (spaced < end && classOf(characterAt(s, spaced), big) == 0) {
            spaced = s.next(spaced);
          }
          if (spaced > last) {
            last = spaced;
          } else if (step == 0) {
            while (first > start && classOf(characterAt(s, s.previous(first)), big) == 0) {
              first = s.previous(first);
            }
          }
        } else if (around && cls == 0) {
          auto worded = last;
          if (worded < end) {
            auto next = classOf(characterAt(s, worded), big);
            while (worded < end && classOf(characterAt(s, worded), big) == next) {
              worded = s.next(worded);
            }
          }
          last = worded;
        }
      }
      target.first = first;
      target.offset = last;
      return target;
    }
    if (kind == 'p') {
      auto line = s.lineOf(caret);
      bool blank = s.blank(line);
      auto first = line, last = line;
      while (first > 0 && s.blank(first - 1) == blank) {
        --first;
      }
      for (size_t step = 0; step < count; ++step) {
        if (step) {
          if (last + 1 >= s.lines()) {
            break;
          }
          ++last;
          blank = s.blank(last);
        }
        while (last + 1 < s.lines() && s.blank(last + 1) == blank) {
          ++last;
        }
        if (around && !blank) {
          while (last + 1 < s.lines() && s.blank(last + 1)) {
            ++last;
          }
        }
      }
      target.first = s.lineStart(first);
      target.offset = s.lineStart(last);
      target.linewise = true;
      return target;
    }
    if (kind == '"' || kind == '\'' || kind == '`') {
      auto line = s.lineOf(caret);
      auto start = s.lineStart(line);
      auto text = s.text(start, s.lineEnd(line));
      auto at = caret - start;
      std::vector<size_t> quotes;
      for (size_t index = 0; index < text.size(); ++index) {
        if (text[index] == kind && (index == 0 || text[index - 1] != '\\')) {
          quotes.push_back(index);
        }
      }
      for (size_t index = 0; index + 1 < quotes.size(); index += 2) {
        if (at <= quotes[index + 1]) {
          auto open = quotes[index], close = quotes[index + 1];
          if (at < open && index > 0) {
            break;
          }
          target.first = start + (around ? open : open + 1);
          target.offset = start + (around ? close + 1 : close);
          return target;
        }
      }
      return std::nullopt;
    }
    char open = 0, close = 0;
    if (kind == '(' || kind == ')' || kind == 'b') {
      open = '(';
      close = ')';
    } else if (kind == '[' || kind == ']') {
      open = '[';
      close = ']';
    } else if (kind == '{' || kind == '}' || kind == 'B') {
      open = '{';
      close = '}';
    } else if (kind == '<' || kind == '>') {
      open = '<';
      close = '>';
    }
    if (!open) {
      return std::nullopt;
    }
    auto contents = s.doc().view();
    if (caret >= contents.size()) {
      return std::nullopt;
    }
    // The open bracket around the cursor: the one it is on, the match of a close it is on, or the
    // nearest unmatched one before it; then each one around that for a count.
    auto outward = [&](size_t from) -> std::optional<size_t> {
      long depth = 0;
      for (auto at = from + 1; at-- > 0;) {
        if (contents[at] == close) {
          ++depth;
        } else if (contents[at] == open) {
          if (!depth) {
            return at;
          }
          --depth;
        }
      }
      return std::nullopt;
    };
    auto matching = [&](size_t from) -> std::optional<size_t> {
      long depth = 0;
      for (auto at = from; at < contents.size(); ++at) {
        depth += contents[at] == open ? 1 : contents[at] == close ? -1 : 0;
        if (!depth) {
          return at;
        }
      }
      return std::nullopt;
    };
    std::optional<size_t> found;
    if (contents[caret] == open) {
      found = caret;
    } else if (contents[caret] == close) {
      long depth = 0;
      for (auto at = caret + 1; at-- > 0;) {
        depth += contents[at] == close ? 1 : contents[at] == open ? -1 : 0;
        if (!depth) {
          found = at;
          break;
        }
      }
    } else {
      found = caret ? outward(caret - 1) : std::nullopt;
    }
    for (size_t step = 1; found && step < count; ++step) {
      found = *found ? outward(*found - 1) : std::nullopt;
    }
    if (!found) {
      return std::nullopt;
    }
    auto left = *found;
    auto matched = matching(left);
    if (!matched) {
      return std::nullopt;
    }
    auto right = *matched;
    if (around) {
      target.first = left;
      target.offset = right + 1;
      return target;
    }
    auto first = left + 1, last = right;
    // A block's lines alone, when its brackets end and begin lines.
    if (first < contents.size() && contents[first] == '\n') {
      ++first;
      auto closeLine = s.lineOf(right);
      if (s.firstNonBlank(closeLine) == right && closeLine > s.lineOf(left)) {
        last = s.lineStart(closeLine);
      }
    }
    target.first = first;
    target.offset = std::max(first, last);
    return target;
  }

  // Moves the cursor, or the visual selection's end.
  void move(Session &s, const Command &command) {
    if (command.motion == "/" || command.motion == "?") {
      return;
    }
    bool extend = visual();
    auto target = motion(s, command.motion, command.arg, command.total(), command.counted(), false);
    if (!target) {
      return;
    }
    if (target->jump) {
      s.marks['\''] = s.selection.caret;
    }
    if (target->vertical) {
      long by = target->object ? static_cast<long>(target->offset)
                               : static_cast<long>(target->offset) -
                                     static_cast<long>(s.lineOf(s.selection.caret));
      if (goalEnd_) {
        s.goal = UINT32_MAX;
      }
      s.vertical(by, target->object, extend);
      if (goalEnd_) {
        s.goal = UINT32_MAX;
      }
      return;
    }
    goalEnd_ = command.motion == "$" || command.motion == "<End>" || command.motion == "g$";
    s.moveTo(target->offset, extend);
    if (goalEnd_) {
      s.goal = UINT32_MAX;
    }
  }

  // ---- Operators ----

  // The range an operator takes from the cursor to a motion's target, by vi's rules for exclusive
  // motions that end at the start of a line.
  struct Range {
    size_t first = 0, last = 0;
    bool linewise = false;
  };
  std::optional<Range> rangeOf(Session &s, Command &command) {
    auto caret = s.selection.caret;
    auto count = command.total();
    if (command.motion == "line") {
      auto line = s.lineOf(caret);
      auto last = std::min(s.lines() - 1, line + count - 1);
      return Range{s.lineStart(line), s.lineEnd(last), true};
    }
    std::optional<Target> target;
    if (command.motion.size() == 2 && (command.motion[0] == 'i' || command.motion[0] == 'a') &&
        command.motion != "ge" && command.motion != "gE") {
      target = object(s, command.motion, count);
      if (!target) {
        return std::nullopt;
      }
      if (target->linewise) {
        return Range{target->first, s.lineEnd(s.lineOf(target->offset)), true};
      }
      return Range{target->first, target->offset, false};
    }
    // cw on a word changes to its end, as ce does.
    auto name = command.motion;
    if (command.op == "c" && (name == "w" || name == "W") &&
        classOf(characterAt(s, caret), false) != 0) {
      name = name == "w" ? "e" : "E";
    }
    target = motion(s, name, command.arg, count, command.counted(), true);
    if (!target) {
      return std::nullopt;
    }
    if (target->jump) {
      s.marks['\''] = caret;
    }
    if (target->vertical && !target->object) {
      auto from = s.lineOf(caret);
      auto to = target->offset;
      return Range{s.lineStart(std::min(from, to)), s.lineEnd(std::max(from, to)), true};
    }
    auto first = std::min(caret, target->offset);
    auto last = std::max(caret, target->offset);
    if (target->linewise) {
      return Range{s.lineStart(s.lineOf(first)), s.lineEnd(s.lineOf(last)), true};
    }
    if (target->inclusive) {
      last = s.next(last);
    } else if (last > first && last == s.lineStart(s.lineOf(last)) &&
               s.lineOf(last) > s.lineOf(first) && name != "/" && name != "?") {
      // An exclusive motion ending at the start of a line ends at the end of the line before, and
      // takes whole lines when it began at or before the first non-blank.
      bool before = first <= s.firstNonBlank(s.lineOf(first));
      last = s.lineEnd(s.lineOf(last) - 1);
      if (before && name != "w" && name != "W") {
        return Range{s.lineStart(s.lineOf(first)), last, true};
      }
    }
    return Range{first, last, false};
  }

  void operate(Session &s, Command &command) {
    if (command.motion == "/" || command.motion == "?") {
      // An operator with a search waits for the pattern.
      auto op = command;
      searchPrompt(s, command.motion == "?", [this, op](Session &session, size_t found) mutable {
        auto caret = session.selection.caret;
        Range range{std::min(caret, found), std::max(caret, found), false};
        apply(session, op, range);
      });
      return;
    }
    auto range = rangeOf(s, command);
    if (!range) {
      endChange(s);
      return;
    }
    apply(s, command, *range);
  }

  // Carries out an operator on a range.
  void apply(Session &s, const Command &command, Range range) {
    const auto &op = command.op;
    auto reg = command.reg;
    if (range.linewise) {
      auto text = s.text(range.first, range.last) + "\n";
      if (op == "y") {
        store(s, reg, {text, Span::Lines}, true);
        // yy and y with a downward motion leave the cursor; one going up takes it to the start.
        if (command.motion != "line") {
          s.moveTo(std::min(s.selection.caret, range.first));
          if (s.selection.caret < range.first) {
            s.moveTo(range.first);
          }
        }
        endChange(s);
        return;
      }
      if (op == "d" || op == "c") {
        store(s, reg, {text, Span::Lines}, false);
        auto firstLine = s.lineOf(range.first);
        if (op == "c") {
          auto indent = s.options.autoIndent ? s.indentation(firstLine) : std::string();
          s.replace(range.first, range.last, indent);
          s.moveTo(range.first + indent.size());
          enterInsert(s, 1);
          return;
        }
        // The newline after the lines goes with them, or the one before at the end.
        auto first = range.first, last = range.last;
        if (last < s.size()) {
          ++last;
        } else if (first > 0) {
          --first;
        }
        s.replace(first, last, {});
        s.moveTo(s.firstNonBlank(std::min(firstLine, s.lines() - 1)));
        endChange(s);
        return;
      }
      if (op == "<" || op == ">") {
        auto firstLine = s.lineOf(range.first), lastLine = s.lineOf(range.last);
        long levels = op == ">" ? 1 : -1;
        if (visualCount_ > 1) {
          levels *= static_cast<long>(visualCount_);
        }
        s.indent(firstLine, lastLine, levels);
        s.moveTo(s.firstNonBlank(firstLine));
        endChange(s);
        return;
      }
      changeCase(s, op, range.first, range.last);
      s.moveTo(s.firstNonBlank(s.lineOf(range.first)));
      endChange(s);
      return;
    }
    if (op == "y") {
      store(s, reg, {s.text(range.first, range.last), Span::Characters}, true);
      s.moveTo(range.first);
      endChange(s);
      return;
    }
    if (op == "d" || op == "c") {
      auto text = s.text(range.first, range.last);
      store(s, reg, {text, Span::Characters}, false, text.find('\n') == std::string::npos);
      s.replace(range.first, range.last, {});
      s.moveTo(range.first);
      if (op == "c") {
        enterInsert(s, 1);
        return;
      }
      endChange(s);
      return;
    }
    if (op == "<" || op == ">") {
      s.indent(s.lineOf(range.first), s.lineOf(range.last), op == ">" ? 1 : -1);
      s.moveTo(s.firstNonBlank(s.lineOf(range.first)));
      endChange(s);
      return;
    }
    changeCase(s, op, range.first, range.last);
    s.moveTo(range.first);
    endChange(s);
  }

  void changeCase(Session &s, const std::string &op, size_t first, size_t last) {
    auto text = s.text(first, last);
    std::string made;
    if (op == "gu") {
      made = lower(text);
    } else if (op == "gU") {
      made = upper(text);
    } else {
      for (size_t at = 0; at < text.size();) {
        char32_t malformed = 0;
        auto start = at;
        auto c = text::next(text, at, &malformed);
        if (malformed) {
          made.append(text, start, at - start);
          continue;
        }
        auto up = upper(c);
        text::append(made, up != c ? up : lower(c));
      }
    }
    if (made != text) {
      auto caret = s.selection;
      s.replace(first, last, made);
      s.selection = caret;
    }
  }

  // ---- Registers ----

  // Keeps text in a register as vi does: the unnamed register always, which the clipboard follows,
  // "0 for a yank, "1 to "9 for deletions of lines, and "- for a small deletion; a capital name
  // appends to its register.
  void store(Session &s, char32_t reg, Register text, bool yank, bool small = false) {
    if (reg == '_') {
      return;
    }
    bool shared = !reg || reg == '"' || reg == '+' || reg == '*';
    if (reg >= 'A' && reg <= 'Z') {
      auto &named = registers_[reg + 32];
      if (named.span == Span::Lines && text.span != Span::Lines && !named.text.empty()) {
        text.text += "\n";
      }
      named.text += text.text;
      if (text.span == Span::Lines) {
        named.span = Span::Lines;
      }
      text = named;
    } else if (!shared) {
      registers_[reg] = text;
    } else if (yank) {
      registers_['0'] = text;
    } else if (small) {
      registers_['-'] = text;
    } else {
      for (char32_t index = '9'; index > '1'; --index) {
        registers_[index] = registers_[index - 1];
      }
      registers_['1'] = text;
    }
    unnamed_ = text;
    // The clipboard follows the unnamed register. What it cannot hold, and a named register's text,
    // stay here, newer than it, until the next copy reaches it. A yank joins the clipboard's
    // history; a deletion does not, so `x` and `dd` leave it as it was.
    ahead_ = shared ? !s.copy(text.text, yank ? window::ClipboardKeep::kHistory
                                              : window::ClipboardKeep::kCurrent)
                    : true;
  }
  std::optional<Register> fetch(char32_t reg) {
    if (!reg || reg == '"') {
      return unnamed_;
    }
    if (reg >= 'A' && reg <= 'Z') {
      reg += 32;
    }
    if (reg == '/') {
      return Register{searchText_, Span::Characters};
    }
    if (reg == ':') {
      return Register{lastEx_, Span::Characters};
    }
    if (reg == '.') {
      return Register{lastInserted_, Span::Characters};
    }
    auto found = registers_.find(reg);
    if (found == registers_.end()) {
      return std::nullopt;
    }
    return found->second;
  }

  // Puts a register's text: characters after or before the cursor, lines below or above its line,
  // or a block at its column; `count` times, and with gp and gP the cursor after.
  void put(Session &s, const Register &reg, bool before, size_t count, bool after, bool inVisual) {
    if (!s.editable() || reg.text.empty()) {
      if (inVisual) {
        leaveVisual(s);
      }
      return;
    }
    s.close();
    if (inVisual) {
      putOver(s, reg, count);
      s.close();
      return;
    }
    std::string text;
    for (size_t index = 0; index < count; ++index) {
      text += reg.text;
    }
    auto caret = s.selection.caret;
    if (reg.span == Span::Lines) {
      auto line = s.lineOf(caret);
      std::string lines = text;
      size_t at;
      if (before) {
        at = s.lineStart(line);
      } else {
        auto end = s.lineEnd(line);
        if (end >= s.size()) {
          // After the last line: a newline goes first, and the text's own last one is dropped.
          lines = "\n" + text.substr(0, text.size() - 1);
          s.replace(end, end, lines);
          s.moveTo(after ? s.size() : s.firstNonBlank(line + 1));
          s.close();
          return;
        }
        at = end + 1;
      }
      s.replace(at, at, lines);
      if (after) {
        s.moveTo(std::min(s.size(), at + lines.size()));
      } else {
        s.moveTo(s.firstNonBlank(s.lineOf(at)));
      }
    } else if (reg.span == Span::Block) {
      // Each line of the block at the cursor's column on successive lines.
      auto column = s.column(caret);
      if (!before && caret < s.lineEnd(s.lineOf(caret))) {
        column = s.column(s.next(caret));
      }
      auto line = s.lineOf(caret);
      size_t from = 0, index = 0;
      while (from <= reg.text.size()) {
        auto end = reg.text.find('\n', from);
        auto piece =
            reg.text.substr(from, end == std::string::npos ? std::string::npos : end - from);
        if (line + index >= s.lines()) {
          auto last = s.size();
          s.replace(last, last, "\n");
        }
        auto target = line + index;
        auto at = s.atColumn(target, column);
        auto have = s.column(s.lineEnd(target));
        if (have < column) {
          piece = std::string(column - have, ' ') + piece;
          at = s.lineEnd(target);
        }
        s.replace(at, at, piece);
        ++index;
        if (end == std::string::npos) {
          break;
        }
        from = end + 1;
      }
      s.moveTo(s.atColumn(line, column));
    } else {
      size_t at = caret;
      if (!before && caret < s.lineEnd(s.lineOf(caret))) {
        at = s.next(caret);
      }
      s.replace(at, at, text);
      if (after) {
        s.moveTo(at + text.size());
      } else {
        auto end = at + text.size();
        s.moveTo(text.find('\n') == std::string::npos ? s.previous(end) : at);
      }
    }
    s.close();
  }

  // Visual mode's p: the register's text takes the selection's place, and what the selection held
  // goes to the unnamed register, as vi swaps them.
  void putOver(Session &s, const Register &reg, size_t count) {
    auto replaced = s.selected();
    auto range = s.selectedRange();
    bool lines = s.span == Span::Lines;
    leaveVisual(s);
    std::string text;
    for (size_t index = 0; index < count; ++index) {
      text += reg.text;
    }
    auto first = range.first;
    if (lines && reg.span == Span::Lines) {
      if (range.last >= s.size() && !s.text(range.first, range.last).ends_with('\n')) {
        text.pop_back();
      }
      s.replace(range.first, range.last, text);
      s.moveTo(s.firstNonBlank(s.lineOf(first)));
    } else if (lines) {
      s.replace(range.first, range.last, range.last < s.size() ? text + "\n" : text);
      s.moveTo(first);
    } else if (reg.span == Span::Lines) {
      s.replace(range.first, range.last, "\n" + text);
      s.moveTo(s.firstNonBlank(s.lineOf(first) + 1));
    } else {
      s.replace(range.first, range.last, text);
      s.moveTo(text.empty() ? first : s.previous(first + text.size()));
    }
    unnamed_ = {replaced, lines ? Span::Lines : Span::Characters};
    ahead_ = true;
  }

  void requestPut(Session &s, char32_t reg, bool before, size_t count, bool after, bool inVisual) {
    // The clipboard is read for the unnamed register, unless the register is newer, or the put is
    // being done again, when there is no waiting.
    if ((!reg || reg == '"' || reg == '+' || reg == '*') && !ahead_ && !replaying_) {
      put_ = Put{before, after, inVisual, false, count};
      s.paste();
      return;
    }
    auto taken = fetch(reg);
    if (!taken) {
      s.say("E353: Nothing in register " + std::string(1, static_cast<char>(reg)));
      if (inVisual) {
        leaveVisual(s);
      }
      return;
    }
    put(s, *taken, before, count, after, inVisual);
  }

  // ---- Visual mode ----

  void enterVisual(Session &s, Mode mode, bool fresh = true) {
    if (fresh) {
      s.selection.anchor = s.selection.caret;
    }
    mode_ = mode;
    s.span = mode == Mode::VisualLine    ? Span::Lines
             : mode == Mode::VisualBlock ? Span::Block
                                         : Span::Inclusive;
  }
  void leaveVisual(Session &s) {
    lastVisual_ = {s.selection, mode_};
    s.marks['<'] = s.selection.first();
    s.marks['>'] = s.selection.last();
    mode_ = Mode::Normal;
    s.span = Span::Characters;
    s.selection.anchor = s.selection.caret;
  }

  void selectObject(Session &s, const Command &command) {
    auto target = object(s, command.motion, command.total());
    if (!target) {
      return;
    }
    if (target->linewise && mode_ == Mode::Visual) {
      enterVisual(s, Mode::VisualLine, false);
    }
    auto last = target->offset > target->first ? s.previous(target->offset) : target->first;
    s.select(target->first, last);
  }

  void applyVisual(Session &s, const Command &command) {
    auto op = command.op;
    auto reg = command.reg;
    visualCount_ = command.count ? command.count : 1;
    if (op == "o" || op == "O") {
      std::swap(s.selection.caret, s.selection.anchor);
      visualCount_ = 1;
      return;
    }
    if (op == "u" || op == "U") {
      op = op == "u" ? "gu" : "gU";
    }
    if (mode_ == Mode::VisualBlock && (op == "d" || op == "c" || op == "y" || op == "x")) {
      blockOperate(s, op == "x" ? "d" : op, reg);
      visualCount_ = 1;
      return;
    }
    if (command.action == "r") {
      auto range = s.selectedRange();
      auto text = s.text(range.first, range.last);
      std::string made;
      for (size_t at = 0; at < text.size();) {
        auto start = at;
        text::next(text, at);
        made += text[start] == '\n' ? std::string("\n") : command.arg;
      }
      leaveVisual(s);
      s.replace(range.first, range.last, made);
      s.moveTo(range.first);
      endChange(s);
      return;
    }
    bool lines = mode_ == Mode::VisualLine;
    auto range = s.selectedRange();
    leaveVisual(s);
    if (lines || op == "<" || op == ">") {
      Range whole{s.lineStart(s.lineOf(range.first)),
                  s.lineEnd(s.lineOf(range.last > range.first ? range.last - 1 : range.last)),
                  true};
      if (lines) {
        whole.last = s.lineEnd(s.lineOf(range.last > range.first ? range.last - 1 : range.first));
      }
      Command made = command;
      made.op = op == "x" ? "d" : op;
      apply(s, made, whole);
    } else {
      Command made = command;
      made.op = op == "x" ? "d" : op;
      apply(s, made, {range.first, range.last, false});
    }
    visualCount_ = 1;
  }

  void blockOperate(Session &s, const std::string &op, char32_t reg) {
    auto firstLine = s.lineOf(s.selection.first());
    auto lastLine = s.lineOf(s.selection.last());
    auto left = std::min(s.column(s.selection.caret), s.column(s.selection.anchor));
    auto right = std::max(s.column(s.selection.caret), s.column(s.selection.anchor));
    auto text = s.selected();
    leaveVisual(s);
    store(s, reg, {text, Span::Block}, op == "y");
    if (op == "y") {
      s.moveTo(s.atColumn(firstLine, left));
      endChange(s);
      return;
    }
    for (auto line = firstLine; line <= lastLine; ++line) {
      auto from = s.atColumn(line, left);
      auto to = s.atColumn(line, right);
      if (to < s.lineEnd(line)) {
        to = s.next(to);
      }
      if (from < s.lineEnd(line) || from < to) {
        s.replace(from, std::max(from, to), {});
      }
    }
    s.moveTo(s.atColumn(firstLine, left));
    if (op == "c") {
      block_ = Block{firstLine, lastLine, left, s.selection.caret};
      enterInsert(s, 1);
      return;
    }
    endChange(s);
  }

  // ---- Actions ----

  void act(Session &s, Command &command) {
    const auto &name = command.action;
    auto count = command.total();
    auto caret = s.selection.caret;
    auto line = s.lineOf(caret);
    auto change = [&] {
      startChange(s, command);
      return s.editable();
    };
    if (name == "<Esc>") {
      if (visual()) {
        leaveVisual(s);
      }
      return;
    }
    if (visual() && (name == "I" || name == "A")) {
      if (!change()) {
        return;
      }
      auto firstLine = s.lineOf(s.selection.first());
      auto lastLine = s.lineOf(s.selection.last());
      auto left = std::min(s.column(s.selection.caret), s.column(s.selection.anchor));
      auto right = std::max(s.column(s.selection.caret), s.column(s.selection.anchor));
      bool block = mode_ == Mode::VisualBlock;
      auto range = s.selectedRange();
      leaveVisual(s);
      if (!block) {
        // Before the selection, or after it.
        s.moveTo(name == "I" ? range.first : std::min(range.last, s.lineEnd(s.lineOf(range.last))));
        enterInsert(s, 1);
        return;
      }
      // A block's insert goes onto each of its lines when it ends.
      auto column = name == "I" ? left : right + 1;
      auto at = s.atColumn(firstLine, column);
      if (name == "A" && s.column(s.lineEnd(firstLine)) < column) {
        at = s.lineEnd(firstLine);
      }
      s.moveTo(at);
      enterInsert(s, 1);
      block_ = Block{firstLine, lastLine, column, at};
      return;
    }
    if (name == "i" || name == "a" || name == "I" || name == "A" || name == "gI" || name == "o" ||
        name == "O") {
      if (!change()) {
        return;
      }
      if (name == "a" && caret < s.lineEnd(line)) {
        s.moveTo(s.next(caret));
      } else if (name == "I") {
        s.moveTo(s.firstNonBlank(line));
      } else if (name == "gI") {
        s.moveTo(s.lineStart(line));
      } else if (name == "A") {
        s.moveTo(s.lineEnd(line));
      } else if (name == "o" || name == "O") {
        auto indent = s.newLine(line);
        if (name == "o") {
          auto end = s.lineEnd(line);
          s.replace(end, end, "\n" + indent);
          s.moveTo(end + 1 + indent.size());
        } else {
          auto start = s.lineStart(line);
          s.replace(start, start, indent + "\n");
          s.moveTo(start + indent.size());
        }
      }
      if (visual()) {
        leaveVisual(s);
      }
      enterInsert(s, count, name == "o" || name == "O" ? name : "");
      return;
    }
    if (name == "v" || name == "V" || name == "<C-v>") {
      auto mode = name == "v" ? Mode::Visual : name == "V" ? Mode::VisualLine : Mode::VisualBlock;
      if (mode_ == mode) {
        leaveVisual(s);
      } else {
        enterVisual(s, mode, !visual());
      }
      return;
    }
    if (name == "gv") {
      if (lastVisual_.mode == Mode::Normal) {
        return;
      }
      s.select(lastVisual_.selection.anchor, lastVisual_.selection.caret);
      enterVisual(s, lastVisual_.mode, false);
      return;
    }
    if (name == "gi") {
      if (!change()) {
        return;
      }
      if (auto found = s.marks.find('^'); found != s.marks.end()) {
        s.moveTo(found->second);
      }
      enterInsert(s, 1);
      return;
    }
    if (name == "x" || name == "<Del>" || name == "X" || name == "s" || name == "D" ||
        name == "C" || name == "S") {
      if (visual()) {
        Command made = command;
        made.op = name == "x" || name == "<Del>" || name == "X" || name == "D" ? "d" : "c";
        if (name == "X" || name == "D" || name == "S" || name == "C") {
          enterVisual(s, Mode::VisualLine, false);
        }
        startChange(s, command);
        applyVisual(s, made);
        return;
      }
      Command made;
      made.reg = command.reg;
      made.count = command.count;
      if (name == "x" || name == "<Del>") {
        made.op = "d";
        made.motion = "l";
      } else if (name == "X") {
        made.op = "d";
        made.motion = "h";
      } else if (name == "s") {
        made.op = "c";
        made.motion = "l";
      } else if (name == "D") {
        made.op = "d";
        made.motion = "$";
      } else if (name == "C") {
        made.op = "c";
        made.motion = "$";
      } else {
        made.op = "c";
        made.motion = "line";
      }
      // On an empty line, x and s have nothing to delete; s still inserts.
      if ((name == "x" || name == "<Del>" || name == "s") && caret >= s.lineEnd(line)) {
        if (name == "s" && change()) {
          enterInsert(s, 1);
        }
        return;
      }
      if (!change()) {
        return;
      }
      operate(s, made);
      return;
    }
    if (name == "Y") {
      if (visual()) {
        enterVisual(s, Mode::VisualLine, false);
        Command made = command;
        made.op = "y";
        applyVisual(s, made);
        return;
      }
      Command made;
      made.reg = command.reg;
      made.count = command.count;
      made.op = "y";
      made.motion = "line";
      operate(s, made);
      return;
    }
    if (name == "p" || name == "P" || name == "gp" || name == "gP") {
      if (!change()) {
        return;
      }
      requestPut(s, command.reg, name == "P" || name == "gP", count, name[0] == 'g', visual());
      return;
    }
    if (name == "J" || name == "gJ") {
      if (!change()) {
        return;
      }
      auto first = line, last = line + std::max<size_t>(count, 2) - 1;
      if (visual()) {
        first = s.lineOf(s.selection.first());
        last = std::max(first + 1, s.lineOf(s.selection.last()));
        leaveVisual(s);
      }
      join(s, first, std::min(last, s.lines() - 1), name == "J");
      endChange(s);
      return;
    }
    if (name == "u" || name == "U" || name == "<C-r>") {
      // The cursor goes to where the change undone or redone began.
      s.close();
      bool undoing = name != "<C-r>";
      size_t done = 0;
      while (done < count && (undoing ? s.undo() : s.redo())) {
        ++done;
      }
      s.span = Span::Characters;
      if (done) {
        s.moveTo(std::min(s.doc().changedAt(), s.size()));
      } else {
        s.say(undoing ? "Already at oldest change" : "Already at newest change");
      }
      return;
    }
    if (name == ".") {
      repeat(s, command.count);
      return;
    }
    if (name == "~") {
      if (visual()) {
        Command made = command;
        made.op = "g~";
        startChange(s, command);
        applyVisual(s, made);
        return;
      }
      if (!change() || caret >= s.lineEnd(line)) {
        return;
      }
      auto end = caret;
      for (size_t step = 0; step < count && end < s.lineEnd(line); ++step) {
        end = s.next(end);
      }
      changeCase(s, "g~", caret, end);
      s.moveTo(end < s.lineEnd(line) ? end : s.previous(end));
      endChange(s);
      return;
    }
    if (name == "r") {
      if (!change()) {
        return;
      }
      auto end = caret;
      size_t replaced = 0;
      for (; replaced < count && end < s.lineEnd(line); ++replaced) {
        end = s.next(end);
      }
      if (replaced < count) {
        endChange(s);
        return;
      }
      if (command.arg == "<CR>") {
        s.replace(caret, end, "\n");
        s.moveTo(caret + 1);
      } else {
        std::string made;
        for (size_t step = 0; step < count; ++step) {
          made += command.arg;
        }
        s.replace(caret, end, made);
        s.moveTo(s.previous(caret + made.size()));
      }
      endChange(s);
      return;
    }
    if (name == "R") {
      if (!change()) {
        return;
      }
      replaced_.clear();
      enterInsert(s, count);
      mode_ = Mode::Replace;
      s.overwrite = true;
      return;
    }
    if (name == "m") {
      size_t offset = 0;
      s.marks[text::next(command.arg, offset)] = caret;
      return;
    }
    if (name == "q") {
      size_t offset = 0;
      auto named = text::next(command.arg, offset);
      if ((named >= 'a' && named <= 'z') || (named >= 'A' && named <= 'Z') ||
          (named >= '0' && named <= '9')) {
        recording_ = named >= 'A' && named <= 'Z' ? named + 32 : named;
        macro_.clear();
        if (named >= 'A' && named <= 'Z') {
          macro_ = macros_[recording_];
        }
      }
      return;
    }
    if (name == "@") {
      size_t offset = 0;
      auto named = text::next(command.arg, offset);
      if (named == '@') {
        named = lastMacro_;
      }
      if (named == ':') {
        for (size_t step = 0; step < count; ++step) {
          ex(s, lastEx_);
        }
        return;
      }
      auto found = macros_.find(named);
      if (found == macros_.end()) {
        return;
      }
      lastMacro_ = named;
      auto keys = found->second;
      ++replaying_;
      s.begin();
      for (size_t step = 0; step < count; ++step) {
        for (const auto &input : keys) {
          if (input.text.empty()) {
            key(s, input.key);
          } else {
            text(s, input.text);
          }
        }
      }
      s.end();
      --replaying_;
      return;
    }
    if (name == "/" || name == "?") {
      auto inVisual = visual();
      searchPrompt(s, name == "?", [inVisual](Session &session, size_t found) {
        session.marks['\''] = session.selection.caret;
        session.moveTo(found, inVisual);
      });
      return;
    }
    if (name == ":") {
      Prompt prompt;
      prompt.label = ":";
      if (visual()) {
        leaveVisual(s);
        prompt.text = "'<,'>";
      } else if (command.count) {
        prompt.text = ".,.+" + std::to_string(command.count - 1);
      }
      prompt.history = &exHistory_;
      prompt.entered = [this](Session &session, std::string typed) {
        if (!typed.empty()) {
          lastEx_ = typed;
        }
        session.begin();
        ex(session, typed);
        session.end();
      };
      s.ask(std::move(prompt));
      // Text it opens with is kept, not replaced, by what is typed after it.
      s.prompt->fresh = false;
      return;
    }
    if (name == "ZZ") {
      ex(s, "x");
      return;
    }
    if (name == "ZQ") {
      ex(s, "q!");
      return;
    }
    if (name == "<C-a>" || name == "<C-x>") {
      if (!change()) {
        return;
      }
      increment(s, name == "<C-a>" ? static_cast<long>(count) : -static_cast<long>(count));
      endChange(s);
      return;
    }
    if (name == "zz" || name == "z." || name == "zt" || name == "z<CR>" || name == "zb" ||
        name == "z-") {
      s.align(name == "zz" || name == "z."      ? Session::Align::Center
              : name == "zt" || name == "z<CR>" ? Session::Align::Top
                                                : Session::Align::Bottom);
      if (name == "z." || name == "z<CR>" || name == "z-") {
        s.moveTo(s.firstNonBlank(line));
        s.reveal = false;
      }
      return;
    }
    if (name == "<C-e>" || name == "<C-y>") {
      s.scroll(name == "<C-e>" ? static_cast<long>(count) : -static_cast<long>(count));
      return;
    }
    if (name == "<C-d>" || name == "<C-u>" || name == "<C-f>" || name == "<C-b>") {
      bool half = name == "<C-d>" || name == "<C-u>";
      bool down = name == "<C-d>" || name == "<C-f>";
      auto rows = static_cast<long>(half ? std::max<size_t>(1, s.shownRows() / 2)
                                         : std::max<size_t>(1, s.shownRows() - 2) * count);
      if (!down) {
        rows = -rows;
      }
      auto place = s.placeOf(caret);
      s.scroll(rows);
      auto moved = rows > 0 ? s.down(place, static_cast<size_t>(rows))
                            : s.up(place, static_cast<size_t>(-rows));
      s.moveTo(s.firstNonBlank(moved.line), visual());
      return;
    }
    if (name == "<C-g>") {
      auto shownLine = s.place().first;
      s.say("\"" + std::to_string(s.lines()) + " lines --" +
            std::to_string(s.lines() ? shownLine * 100 / s.lines() : 0) + "%--");
      return;
    }
    if (name == "&") {
      if (!lastSubstitute_.empty()) {
        ex(s, "s" + lastSubstitute_);
      }
      return;
    }
    if (name == "<Insert>") {
      if (change()) {
        enterInsert(s, count);
      }
      return;
    }
  }

  // Joins lines [first, last]: J puts one space between, removing the next line's indentation, and
  // none before a closing bracket; gJ joins them as they are.
  void join(Session &s, size_t first, size_t last, bool spaced) {
    if (first >= last) {
      return;
    }
    size_t caret = 0;
    for (auto step = first; step < last; ++step) {
      auto end = s.lineEnd(first);
      if (end >= s.size()) {
        break;
      }
      auto next = first + 1;
      auto from = end;
      auto to = spaced ? s.firstNonBlank(next) : end + 1;
      std::string between;
      if (spaced) {
        while (from > s.lineStart(first) && (s.at(from - 1) == ' ' || s.at(from - 1) == '\t')) {
          --from;
        }
        bool closing = to < s.lineEnd(next) && s.at(to) == ')';
        if (from > s.lineStart(first) && to < s.lineEnd(next) && !closing) {
          between = " ";
        }
      }
      s.replace(from, to, between);
      caret = from;
    }
    s.moveTo(caret);
  }

  void increment(Session &s, long by) {
    auto caret = s.selection.caret;
    auto line = s.lineOf(caret);
    auto start = s.lineStart(line);
    auto text = s.text(start, s.lineEnd(line));
    auto at = caret - start;
    // The number under the cursor, or after it on the line.
    while (at > 0 && text[at] >= '0' && text[at] <= '9' && text[at - 1] >= '0' &&
           text[at - 1] <= '9') {
      --at;
    }
    while (at < text.size() && !(text[at] >= '0' && text[at] <= '9')) {
      ++at;
    }
    if (at >= text.size()) {
      return;
    }
    auto first = at;
    if (first > 0 && text[first - 1] == '-') {
      --first;
    }
    auto last = at;
    while (last < text.size() && text[last] >= '0' && text[last] <= '9') {
      ++last;
    }
    long long value = 0;
    std::from_chars(text.data() + first, text.data() + last, value);
    value += by;
    auto made = std::to_string(value);
    s.replace(start + first, start + last, made);
    s.moveTo(start + first + made.size() - 1);
  }

  // ---- Insert mode ----

  void enterInsert(Session &s, size_t count, std::string opened = {}) {
    mode_ = Mode::Insert;
    s.span = Span::Characters;
    s.overwrite = false;
    insertCount_ = std::max<size_t>(1, count);
    insertOpened_ = std::move(opened);
    inserted_.clear();
    insertStart_ = s.selection.caret;
    if (!replayingDot_) {
      recordingChange_ = true;
    }
  }

  void leaveInsert(Session &s) {
    // The count repeats what was typed, and a block's insert goes onto each of its lines.
    if (insertCount_ > 1 && !inserted_.empty()) {
      for (size_t step = 1; step < insertCount_; ++step) {
        if (!insertOpened_.empty()) {
          auto line = s.lineOf(s.selection.caret);
          auto indent = s.newLine(line);
          auto end = s.lineEnd(line);
          s.replace(end, end, "\n" + indent);
          s.moveTo(end + 1 + indent.size());
        }
        insertText(s, inserted_, false);
      }
    }
    if (block_) {
      auto block = *block_;
      block_.reset();
      auto caret = s.selection.caret;
      if (s.lineOf(caret) == block.firstLine && caret >= block.start) {
        auto typed = s.text(block.start, caret);
        if (!typed.empty() && typed.find('\n') == std::string::npos) {
          for (auto line = block.firstLine + 1; line <= block.lastLine && line < s.lines();
               ++line) {
            if (s.column(s.lineEnd(line)) < block.column) {
              continue;
            }
            auto at = s.atColumn(line, block.column);
            s.replace(at, at, typed);
          }
          s.moveTo(block.start);
        }
      }
    }
    lastInserted_ = inserted_;
    s.marks['^'] = s.selection.caret;
    mode_ = Mode::Normal;
    s.overwrite = false;
    auto caret = s.selection.caret;
    if (caret > s.lineStart(s.lineOf(caret))) {
      s.moveTo(s.previous(caret));
    }
    insertCount_ = 1;
    endChange(s);
  }

  void insertText(Session &s, std::string_view text, bool record = true) {
    if (!s.editable()) {
      return;
    }
    if (mode_ == Mode::Replace) {
      // Each character typed over one remembers it, for Backspace to bring back.
      for (size_t at = 0; at < text.size();) {
        auto start = at;
        text::next(text, at);
        auto caret = s.selection.caret;
        auto end = s.lineEnd(s.lineOf(caret));
        auto over = caret < end ? s.text(caret, s.next(caret)) : std::string();
        replaced_.push_back(over);
        s.replace(caret, caret + over.size(), text.substr(start, at - start));
        s.moveTo(caret + (at - start));
      }
    } else {
      s.insert(text);
    }
    if (record) {
      inserted_.append(text);
    }
  }

  bool insertKey(Session &s, const Input &input) {
    if (!awaiting_.empty()) {
      // <C-r> and a register's name.
      awaiting_.clear();
      auto name = named(input);
      size_t offset = 0;
      auto reg = text::next(name, offset);
      if (reg == '+' || reg == '*' || reg == '"') {
        if (!ahead_ && !replaying_) {
          put_ = Put{false, false, false, true, 1};
          s.paste();
          return true;
        }
      }
      if (auto taken = fetch(reg)) {
        insertText(s, taken->text);
      }
      return true;
    }
    if (!input.text.empty()) {
      insertText(s, input.text);
      return true;
    }
    const auto &press = input.key;
    if (press.alt && press.byWord() && press.key == Key::Delete) {
      if (auto at = s.selection.caret; at < s.size()) {
        s.replace(at, s.wordRight(at), {});
      }
      return true;
    }
    if (press.alt) {
      // Alt with a key leaves insert mode and gives normal mode the key, as a terminal's vi sees
      // it.
      leaveInsert(s);
      KeyPress plain = press;
      plain.alt = false;
      if (plain.key == Key::Character && !plain.control) {
        return text(s, plain.text);
      }
      return key(s, plain);
    }
    auto name = named(input);
    auto caret = s.selection.caret;
    auto line = s.lineOf(caret);
    if (name == "<Esc>" || name == "<C-[>" || name == "<C-c>") {
      leaveInsert(s);
      return true;
    }
    if (name == "<CR>" || name == "<C-j>" || name == "<C-m>") {
      auto indent = s.newLine(line);
      auto within = caret - s.lineStart(line);
      if (within < indent.size()) {
        indent.resize(within);
      }
      auto saved = mode_;
      mode_ = Mode::Insert;
      insertText(s, "\n" + indent);
      mode_ = saved;
      return true;
    }
    if (name == "<BS>" || name == "<C-h>") {
      if (mode_ == Mode::Replace) {
        if (caret <= insertStart_ || replaced_.empty()) {
          if (caret > 0) {
            s.moveTo(s.previous(caret));
          }
          return true;
        }
        auto before = s.previous(caret);
        auto original = replaced_.back();
        replaced_.pop_back();
        s.replace(before, caret, original);
        s.moveTo(before);
        return true;
      }
      if (!caret) {
        return true;
      }
      auto from = s.previous(caret);
      // In indentation of spaces, back to the previous stop.
      if (s.options.expandTabs && caret <= s.firstNonBlank(line) && caret > s.lineStart(line) &&
          s.at(caret - 1) == ' ') {
        auto column = s.column(caret);
        auto step = std::max(1u, s.options.indentWidth);
        auto stop = (column - 1) / step * step;
        while (from > s.lineStart(line) && s.column(from) > stop && s.at(from - 1) == ' ') {
          --from;
        }
      }
      s.replace(from, caret, {});
      s.moveTo(from);
      if (!inserted_.empty()) {
        inserted_.pop_back();
      }
      return true;
    }
    if (name == "<Del>") {
      if (caret < s.size()) {
        s.replace(caret, s.next(caret), {});
      }
      return true;
    }
    if (name == "<Tab>") {
      if (s.options.expandTabs) {
        auto step = std::max(1u, s.options.indentWidth);
        insertText(s, std::string(step - s.column(caret) % step, ' '));
      } else {
        insertText(s, "\t");
      }
      return true;
    }
    if (name == "<C-w>") {
      auto start = s.lineStart(line);
      auto from = caret;
      while (from > start && classOf(characterAt(s, s.previous(from)), false) == 0) {
        from = s.previous(from);
      }
      if (from > start) {
        auto kind = classOf(characterAt(s, s.previous(from)), false);
        while (from > start && classOf(characterAt(s, s.previous(from)), false) == kind) {
          from = s.previous(from);
        }
      } else if (from == caret && caret > 0) {
        from = caret - 1;
      }
      s.replace(from, caret, {});
      s.moveTo(from);
      return true;
    }
    if (name == "<C-u>") {
      auto first = s.firstNonBlank(line);
      auto from = caret > first ? first : s.lineStart(line);
      s.replace(from, caret, {});
      s.moveTo(from);
      return true;
    }
    if (name == "<C-t>" || name == "<C-d>") {
      auto before = s.size();
      auto offset = caret - s.lineStart(line);
      s.indent(line, line, name == "<C-t>" ? 1 : -1);
      auto delta = static_cast<long>(s.size()) - static_cast<long>(before);
      s.moveTo(s.lineStart(line) +
               static_cast<size_t>(std::max(0L, static_cast<long>(offset) + delta)));
      return true;
    }
    if (name == "<C-r>") {
      awaiting_ = "<C-r>";
      return true;
    }
    if (name == "<C-o>") {
      // One command in normal mode, then back.
      oneCommand_ = true;
      mode_ = Mode::Normal;
      return true;
    }
    if (name == "<Insert>") {
      mode_ = mode_ == Mode::Replace ? Mode::Insert : Mode::Replace;
      s.overwrite = mode_ == Mode::Replace;
      return true;
    }
    // Moving in insert mode starts a new undo step, and what . repeats is typed after it.
    bool moving = true;
    if (name == "<Left>") {
      if (caret > s.lineStart(line)) {
        s.moveTo(s.previous(caret));
      }
    } else if (name == "<Right>") {
      if (caret < s.lineEnd(line)) {
        s.moveTo(s.next(caret));
      }
    } else if (name == "<Up>" || name == "<Down>") {
      s.vertical(name == "<Up>" ? -1 : 1, false, false);
    } else if (name == "<Home>") {
      s.moveTo(s.lineStart(line));
    } else if (name == "<End>") {
      s.moveTo(s.lineEnd(line));
    } else if (name == "<C-Left>" || name == "<S-Left>") {
      s.moveTo(wordBackward(s, caret, false));
    } else if (name == "<C-Right>" || name == "<S-Right>") {
      s.moveTo(wordForward(s, caret, false, false));
    } else if (name == "<PageUp>" || name == "<PageDown>") {
      auto rows = static_cast<long>(std::max<size_t>(1, s.shownRows() - 2));
      s.scroll(name == "<PageUp>" ? -rows : rows);
      s.vertical(name == "<PageUp>" ? -rows : rows, true, false);
    } else {
      moving = false;
    }
    if (moving) {
      s.close();
      inserted_.clear();
      insertStart_ = s.selection.caret;
      insertCount_ = 1;
      recordingChange_ = false;
      return true;
    }
    return false;
  }

  // ---- Repeating ----

  void repeat(Session &s, size_t count) {
    if (change_.keys.empty()) {
      return;
    }
    auto keys = change_.keys;
    // A new count replaces the one the change was made with, which its keys leave out.
    std::vector<Input> replayed;
    if (count || change_.count) {
      auto given = std::to_string(count ? count : change_.count);
      for (char digit : given) {
        replayed.push_back({std::string(1, digit), {}});
      }
    }
    // The change's keys start after any count of its own.
    size_t first = 0;
    while (first < keys.size() && isDigits(keys[first].text) &&
           (first > 0 || keys[first].text != "0")) {
      ++first;
    }
    if (first < keys.size() && keys[first].text == "\"") {
      replayed.push_back(keys[first]);
      replayed.push_back(keys[first + 1]);
      first += 2;
      while (first < keys.size() && isDigits(keys[first].text)) {
        ++first;
      }
    }
    replayed.insert(replayed.end(), keys.begin() + static_cast<ptrdiff_t>(first), keys.end());
    ++replaying_;
    replayingDot_ = true;
    for (const auto &input : replayed) {
      if (input.text.empty()) {
        feed(s, input);
      } else if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
        feed(s, input);
      } else {
        text(s, input.text);
      }
    }
    if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
      leaveInsert(s);
    }
    replayingDot_ = false;
    --replaying_;
  }

  static std::string keysText(const std::vector<Input> &keys) {
    std::string result;
    for (const auto &input : keys) {
      result += named(input);
    }
    return result;
  }

  // ---- Searching ----

  Pattern compile(std::string typed) {
    std::optional<bool> ignore;
    Pattern pattern;
    pattern.regex = true;
    pattern.text = fromVim(typed, ignore);
    bool capital =
        std::any_of(typed.begin(), typed.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
    pattern.ignoreCase = ignore.value_or(options_.ignoreCase && !(options_.smartCase && capital));
    return pattern;
  }

  // / and ?: finds as the pattern is typed, and hears where Enter found it; an empty pattern is the
  // last one again.
  void searchPrompt(Session &s, bool backward, std::function<void(Session &, size_t)> found) {
    auto started = s.selection;
    auto top = s.top;
    Prompt prompt;
    prompt.label = backward ? "?" : "/";
    prompt.history = &searchHistory_;
    prompt.changed = [this, started, top, backward](Session &session) {
      session.select(started.anchor, started.caret);
      if (session.prompt->text.empty()) {
        session.highlight = {};
        session.top = top;
        return;
      }
      auto pattern = compile(session.prompt->text);
      session.highlight = pattern;
      if (auto match = session.find(pattern, backward ? started.caret : session.next(started.caret),
                                    backward)) {
        // Shown, not moved to, until Enter.
        auto keep = session.selection;
        session.moveTo(match->first);
        session.keepCaretShown();
        session.selection = keep;
      }
    };
    prompt.canceled = [this, started, top](Session &session) {
      session.select(started.anchor, started.caret);
      session.top = top;
      session.highlight = highlight_ && !search_.empty() ? search_ : Pattern{};
    };
    prompt.entered = [this, started, backward, found](Session &session, std::string typed) {
      session.select(started.anchor, started.caret);
      if (!typed.empty()) {
        search_ = compile(typed);
        searchText_ = typed;
      }
      backward_ = backward;
      session.highlight = highlight_ ? search_ : Pattern{};
      if (search_.empty()) {
        session.say("E35: No previous regular expression");
        return;
      }
      auto match =
          session.find(search_, backward ? started.caret : session.next(started.caret), backward);
      if (!match) {
        session.say("E486: Pattern not found: " + searchText_);
        if (!highlight_) {
          session.highlight = {};
        }
        return;
      }
      found(session, match->first);
      if (mode_ == Mode::Normal) {
        clampNormal(session);
      }
    };
    s.ask(std::move(prompt));
  }

  // ---- The command line ----

  // A line address: a number, ., $, 'x, or a search, with + and - after it.
  std::optional<size_t> address(Session &s, std::string_view &text) {
    std::optional<size_t> line;
    auto current = s.lineOf(s.selection.caret);
    if (text.empty()) {
      return std::nullopt;
    }
    char c = text[0];
    if (c >= '0' && c <= '9') {
      size_t value = 0;
      auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
      text.remove_prefix(static_cast<size_t>(end - text.data()));
      line = value ? value - 1 : 0;
    } else if (c == '.') {
      text.remove_prefix(1);
      line = current;
    } else if (c == '$') {
      text.remove_prefix(1);
      line = s.lines() - 1;
    } else if (c == '\'' && text.size() > 1) {
      size_t offset = 1;
      auto mark = text::next(text, offset);
      text.remove_prefix(offset);
      auto found = s.marks.find(mark);
      if (found == s.marks.end()) {
        return std::nullopt;
      }
      line = s.lineOf(found->second);
    } else if (c == '/' || c == '?') {
      auto end = text.find(c, 1);
      auto typed = std::string(
          text.substr(1, end == std::string_view::npos ? std::string_view::npos : end - 1));
      text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
      auto pattern = typed.empty() ? search_ : compile(typed);
      auto match = s.find(pattern, c == '/' ? s.lineEnd(current) : s.lineStart(current), c == '?');
      if (!match) {
        return std::nullopt;
      }
      line = s.lineOf(match->first);
    } else if (c == '+' || c == '-') {
      line = current;
    } else {
      return std::nullopt;
    }
    while (!text.empty() && (text[0] == '+' || text[0] == '-')) {
      bool plus = text[0] == '+';
      text.remove_prefix(1);
      size_t by = 1;
      if (!text.empty() && text[0] >= '0' && text[0] <= '9') {
        auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), by);
        text.remove_prefix(static_cast<size_t>(end - text.data()));
      }
      line = plus ? *line + by : (*line >= by ? *line - by : 0);
    }
    return std::min(*line, s.lines() - 1);
  }

  bool setOption(Session &s, std::string_view setting) {
    bool value = true;
    if (setting.starts_with("no")) {
      value = false;
      setting.remove_prefix(2);
    }
    std::string_view number;
    if (auto equals = setting.find('='); equals != std::string_view::npos) {
      number = setting.substr(equals + 1);
      setting = setting.substr(0, equals);
    }
    auto as = [&](unsigned &into) {
      unsigned parsed = 0;
      auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), parsed);
      if (error != std::errc() || !parsed || parsed > 32) {
        return false;
      }
      into = parsed;
      return true;
    };
    auto is = [&](std::initializer_list<std::string_view> names) {
      return std::find(names.begin(), names.end(), setting) != names.end();
    };
    if (is({"wrap"})) {
      s.options.wrap = value;
    } else if (is({"number", "nu"})) {
      s.options.numbers = value;
    } else if (is({"list"})) {
      s.options.whitespace = value;
    } else if (is({"expandtab", "et"})) {
      s.options.expandTabs = value;
    } else if (is({"autoindent", "ai"})) {
      s.options.autoIndent = value;
    } else if (is({"cursorline", "cul"})) {
      s.options.highlightLine = value;
    } else if (is({"ignorecase", "ic"})) {
      options_.ignoreCase = value;
    } else if (is({"smartcase", "scs"})) {
      options_.smartCase = value;
    } else if (is({"hlsearch", "hls"})) {
      highlight_ = value;
      s.highlight = value ? search_ : Pattern{};
    } else if (is({"tabstop", "ts"}) && !number.empty()) {
      return as(s.options.tabWidth);
    } else if (is({"shiftwidth", "sw", "softtabstop", "sts"}) && !number.empty()) {
      return as(s.options.indentWidth);
    } else {
      return false;
    }
    s.reveal = true;
    return true;
  }

  void ex(Session &s, std::string_view line) {
    while (!line.empty() && (line[0] == ' ' || line[0] == ':')) {
      line.remove_prefix(1);
    }
    auto current = s.lineOf(s.selection.caret);
    std::optional<size_t> first, last;
    if (!line.empty() && line[0] == '%') {
      first = 0;
      last = s.lines() - 1;
      line.remove_prefix(1);
    } else {
      first = address(s, line);
      if (first && !line.empty() && (line[0] == ',' || line[0] == ';')) {
        line.remove_prefix(1);
        last = address(s, line);
        if (!last) {
          s.say("E14: Invalid address");
          return;
        }
      }
    }
    bool ranged = first.has_value();
    if (!first) {
      first = last = current;
    } else if (!last) {
      last = first;
    }
    if (*first > *last) {
      std::swap(first, last);
    }
    while (!line.empty() && line[0] == ' ') {
      line.remove_prefix(1);
    }
    // A bare address goes to its line.
    if (line.empty()) {
      if (ranged) {
        s.marks['\''] = s.selection.caret;
        s.moveTo(s.firstNonBlank(*last));
      }
      return;
    }
    size_t nameEnd = 0;
    while (nameEnd < line.size() && ((line[nameEnd] >= 'a' && line[nameEnd] <= 'z') ||
                                     (line[nameEnd] >= 'A' && line[nameEnd] <= 'Z'))) {
      ++nameEnd;
    }
    if (!nameEnd && !line.empty()) {
      nameEnd = 1;
    }
    auto name = line.substr(0, nameEnd);
    auto rest = line.substr(nameEnd);
    bool bang = !rest.empty() && rest[0] == '!';
    if (bang) {
      rest.remove_prefix(1);
    }
    while (!rest.empty() && rest[0] == ' ') {
      rest.remove_prefix(1);
    }
    auto is = [&](std::string_view full, size_t shortest) {
      return name.size() >= shortest && full.starts_with(name);
    };
    std::string path(rest);
    if (is("write", 1) || is("wq", 2) || is("xit", 1) || is("exit", 3) || is("update", 2)) {
      bool closing = is("wq", 2) || is("xit", 1) || is("exit", 3);
      bool always = is("write", 1) || is("wq", 2);
      if (!always && !s.doc().modified()) {
        if (closing) {
          s.request({Request::Kind::Close, {}, true});
        }
        return;
      }
      if (name == "x" || name == "xit" || name == "exit" || name == "wq") {
        closing = true;
      }
      Request request{path.empty() ? Request::Kind::Save : Request::Kind::SaveAs, path};
      request.close = closing;
      request.force = bang;
      s.request(request);
      return;
    }
    if (is("quit", 1) || is("qall", 2) || is("quitall", 5) || is("close", 3)) {
      if (!bang && s.doc().modified()) {
        s.say("E37: No write since last change (add ! to override)");
        return;
      }
      s.request({Request::Kind::Close, {}, true});
      return;
    }
    if (is("edit", 1)) {
      if (path.empty()) {
        if (bang) {
          s.request({Request::Kind::Revert, {}, true});
        }
        return;
      }
      if (!bang && s.doc().modified()) {
        s.say("E37: No write since last change (add ! to override)");
        return;
      }
      s.request({Request::Kind::Open, path, bang});
      return;
    }
    if (is("enew", 3)) {
      if (!bang && s.doc().modified()) {
        s.say("E37: No write since last change (add ! to override)");
        return;
      }
      s.request({Request::Kind::New, {}, bang});
      return;
    }
    if (is("saveas", 3)) {
      s.request({Request::Kind::SaveAs, path, bang});
      return;
    }
    if (is("substitute", 1) || name == "&") {
      substitute(s, name == "&" ? lastSubstitute_ : std::string(line.substr(nameEnd)), *first,
                 *last);
      return;
    }
    if (is("global", 1) || is("vglobal", 1)) {
      global(s, std::string(line.substr(nameEnd)), ranged ? *first : 0,
             ranged ? *last : s.lines() - 1, is("vglobal", 1) || bang);
      return;
    }
    if (is("delete", 1) || is("yank", 1)) {
      bool yank = is("yank", 1);
      size_t offset = 0;
      char32_t reg = rest.empty() ? 0 : text::next(rest, offset);
      Command command;
      command.op = yank ? "y" : "d";
      command.reg = reg;
      command.motion = "line";
      apply(s, command, {s.lineStart(*first), s.lineEnd(*last), true});
      return;
    }
    if (is("join", 1)) {
      join(s, *first, std::max(*last, *first + 1), !bang);
      return;
    }
    if (name == ">" || name == "<") {
      s.indent(*first, *last, name == ">" ? 1 : -1);
      return;
    }
    if (is("normal", 4)) {
      // Each line of the range gets the keys, in normal mode.
      auto keys = std::string(rest);
      for (auto index = *first; index <= *last && index < s.lines(); ++index) {
        s.moveTo(s.lineStart(index));
        ++replaying_;
        text(s, keys);
        if (mode_ != Mode::Normal) {
          if (mode_ == Mode::Insert || mode_ == Mode::Replace) {
            leaveInsert(s);
          } else {
            leaveVisual(s);
          }
        }
        --replaying_;
      }
      return;
    }
    if (is("sort", 3)) {
      // Without a range, the whole text.
      if (!ranged) {
        first = 0;
        last = s.lines() - 1;
      }
      std::vector<std::string> lines;
      for (auto index = *first; index <= *last; ++index) {
        lines.push_back(s.text(s.lineStart(index), s.lineEnd(index)));
      }
      bool numeric = rest.find('n') != std::string_view::npos;
      bool unique = rest.find('u') != std::string_view::npos;
      bool fold = rest.find('i') != std::string_view::npos;
      auto keyOf = [&](const std::string &value) {
        if (numeric) {
          long long number = 0;
          auto digit = value.find_first_of("-0123456789");
          if (digit != std::string::npos) {
            std::from_chars(value.data() + digit, value.data() + value.size(), number);
          }
          return std::to_string(number);
        }
        return fold ? lower(value) : value;
      };
      std::stable_sort(lines.begin(), lines.end(), [&](const std::string &a, const std::string &b) {
        if (numeric) {
          return std::stoll(keyOf(a)) < std::stoll(keyOf(b));
        }
        return keyOf(a) < keyOf(b);
      });
      if (bang) {
        std::reverse(lines.begin(), lines.end());
      }
      if (unique) {
        lines.erase(std::unique(lines.begin(), lines.end(),
                                [&](const std::string &a, const std::string &b) {
                                  return keyOf(a) == keyOf(b);
                                }),
                    lines.end());
      }
      std::string joined;
      for (size_t index = 0; index < lines.size(); ++index) {
        joined += lines[index];
        if (index + 1 < lines.size()) {
          joined += '\n';
        }
      }
      s.replace(s.lineStart(*first), s.lineEnd(*last), joined);
      s.moveTo(s.lineStart(*first));
      return;
    }
    if (is("nohlsearch", 3)) {
      s.highlight = {};
      return;
    }
    if (is("set", 2)) {
      size_t from = 0;
      std::string unknown;
      while (from < rest.size()) {
        auto end = rest.find(' ', from);
        auto setting =
            rest.substr(from, end == std::string_view::npos ? std::string_view::npos : end - from);
        if (!setting.empty() && !setOption(s, setting)) {
          unknown = std::string(setting);
        }
        from = end == std::string_view::npos ? rest.size() : end + 1;
      }
      if (!unknown.empty()) {
        s.say("E518: Unknown option: " + unknown);
      }
      return;
    }
    if (is("undo", 1)) {
      s.undo();
      return;
    }
    if (is("redo", 3)) {
      s.redo();
      return;
    }
    if (is("marks", 4) || is("registers", 3) || is("display", 2)) {
      s.say("E: Not shown here");
      return;
    }
    s.say("E492: Not an editor command: " + std::string(line));
  }

  // :s/pattern/replacement/flags, with any delimiter; an empty pattern is the last search.
  void substitute(Session &s, std::string text, size_t first, size_t last) {
    if (text.empty()) {
      text = lastSubstitute_;
    }
    if (text.empty()) {
      s.say("E35: No previous regular expression");
      return;
    }
    char delimiter = text[0];
    std::vector<std::string> parts;
    std::string piece;
    for (size_t at = 1; at < text.size(); ++at) {
      if (text[at] == '\\' && at + 1 < text.size() && text[at + 1] == delimiter) {
        piece += delimiter;
        ++at;
      } else if (text[at] == delimiter && parts.size() < 2) {
        parts.push_back(piece);
        piece.clear();
      } else {
        piece += text[at];
      }
    }
    parts.push_back(piece);
    while (parts.size() < 3) {
      parts.emplace_back();
    }
    lastSubstitute_ = text;
    auto pattern = parts[0].empty() ? search_ : compile(parts[0]);
    if (!parts[0].empty()) {
      search_ = pattern;
      searchText_ = parts[0];
    }
    const auto &flags = parts[2];
    if (flags.find('i') != std::string::npos) {
      pattern.ignoreCase = true;
    }
    if (flags.find('I') != std::string::npos) {
      pattern.ignoreCase = false;
    }
    bool global = flags.find('g') != std::string::npos;
    if (flags.find('n') != std::string::npos) {
      auto count = s.matches(pattern, s.lineStart(first), s.lineEnd(last)).size();
      s.say(std::to_string(count) + (count == 1 ? " match" : " matches"));
      return;
    }
    auto count = s.substitute(pattern, replacementFromVim(parts[1]), first, last, global);
    if (!count && flags.find('e') == std::string::npos) {
      s.say("E486: Pattern not found: " + parts[0]);
      return;
    }
    s.moveTo(s.firstNonBlank(s.lineOf(s.selection.caret)));
    if (count > 2) {
      s.say(std::to_string(count) + " substitutions");
    }
  }

  // :g/pattern/command runs a command on each line matching, or with :v each line not matching.
  void global(Session &s, std::string text, size_t first, size_t last, bool inverse) {
    if (text.empty()) {
      return;
    }
    char delimiter = text[0];
    auto end = text.find(delimiter, 1);
    auto typed = text.substr(1, end == std::string::npos ? std::string::npos : end - 1);
    std::string command = end == std::string::npos ? "p" : text.substr(end + 1);
    if (command.empty()) {
      command = "p";
    }
    auto pattern = typed.empty() ? search_ : compile(typed);
    // Lines are marked first, so commands that change lines do not move the ones still to go.
    std::vector<size_t> marked;
    for (auto index = first; index <= last && index < s.lines(); ++index) {
      auto start = s.lineStart(index);
      bool hit = !s.matches(pattern, start, start).empty();
      if (hit != inverse) {
        marked.push_back(start);
      }
    }
    char32_t key = 0x10ffff;
    for (size_t index = 0; index < marked.size(); ++index) {
      s.marks[key - index] = marked[index];
    }
    for (size_t index = 0; index < marked.size(); ++index) {
      auto found = s.marks.find(key - index);
      if (found == s.marks.end()) {
        continue;
      }
      auto line = s.lineOf(found->second);
      s.moveTo(s.lineStart(line));
      if (command == "p") {
        continue;
      }
      ex(s, command);
    }
    for (size_t index = 0; index < marked.size(); ++index) {
      s.marks.erase(key - index);
    }
  }

  // ---- Helpers ----

  // Normal mode's cursor rests on a character, never past the last one on its line.
  void clampNormal(Session &s) {
    auto caret = s.selection.caret;
    auto line = s.lineOf(caret);
    auto end = s.lineEnd(line);
    if (caret >= end && end > s.lineStart(line)) {
      auto keep = s.goal;
      s.moveTo(s.previous(end));
      s.goal = keep;
    }
    if (s.span != Span::Characters && !visual()) {
      s.span = Span::Characters;
    }
    if (!visual()) {
      s.selection.anchor = s.selection.caret;
    }
  }
  void moveKeeping(Session &s, size_t offset) {
    auto keep = s.goal;
    s.moveTo(offset, visual());
    s.goal = keep;
    s.reveal = false;
    if (mode_ == Mode::Normal) {
      clampNormal(s);
    }
  }

  struct Block {
    size_t firstLine = 0, lastLine = 0;
    uint32_t column = 0;
    size_t start = 0;
  };
  struct LastVisual {
    Selection selection;
    Mode mode = Mode::Normal;
  };
  struct ViOptions {
    bool ignoreCase = false;
    bool smartCase = false;
  };

  Mode mode_ = Mode::Normal;
  std::vector<std::string> pending_;
  std::vector<Input> replayable_;
  std::vector<Input> pendingInputs_;
  Change change_;
  bool recordingChange_ = false;
  bool replayingDot_ = false;
  int replaying_ = 0;
  bool oneCommand_ = false;
  std::string awaiting_;

  size_t insertCount_ = 1;
  std::string insertOpened_;
  std::string inserted_;
  std::string lastInserted_;
  size_t insertStart_ = 0;
  std::vector<std::string> replaced_;
  std::optional<Block> block_;
  LastVisual lastVisual_;
  size_t visualCount_ = 1;
  bool goalEnd_ = false;

  Register unnamed_;
  std::map<char32_t, Register> registers_;
  bool ahead_ = false;
  std::optional<Put> put_;

  char32_t recording_ = 0;
  std::vector<Input> macro_;
  std::map<char32_t, std::vector<Input>> macros_;
  char32_t lastMacro_ = 0;

  std::string find_, findArg_;
  Pattern search_;
  std::string searchText_;
  bool backward_ = false;
  bool highlight_ = true;
  ViOptions options_;
  std::vector<std::string> searchHistory_, exHistory_;
  std::string lastEx_;
  std::string lastSubstitute_;
};
} // namespace

std::unique_ptr<Keymap> viKeys() { return std::make_unique<Vi>(); }
} // namespace desktop::ui::editor
