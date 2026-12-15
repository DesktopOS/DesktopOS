#include "session.h"
#include <algorithm>
#include <charconv>

// The editor's standard keys: a text field's, extended to many lines, with finding, replacing and
// going to a line at the status line's prompt. See library/ui/editor.md#standard-keys.
namespace desktop::ui::editor {
namespace {

// Whether a pattern typed into a search has a capital letter, which makes it match case.
bool hasCapital(std::string_view text) {
  return std::any_of(text.begin(), text.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}

class Standard : public Keymap {
public:
  bool key(Session &s, const KeyPress &press) override {
    if (s.prompt) {
      return s.promptKey(press);
    }
    bool shift = press.shift, control = press.control;
    if (press.key == Key::Character) {
      // Control+B, F, P and N are the arrow keys. A and E are not quite Home and End; see chord.
      if (auto motion = press.motion(); motion && *motion != Key::Home && *motion != Key::End) {
        return key(s, {.key = *motion, .shift = shift, .repeat = press.repeat});
      }
      if (auto deletion = press.deletion()) {
        return key(s, {.key = *deletion, .repeat = press.repeat});
      }
      return press.alt ? false : chord(s, press);
    }
    if (press.alt && !press.byWord()) {
      if (!control && (press.key == Key::Up || press.key == Key::Down)) {
        return moveLines(s, press.key == Key::Up ? -1 : 1);
      }
      return false;
    }
    switch (press.key) {
    case Key::Left:
    case Key::Right: {
      finish(s);
      bool right = press.key == Key::Right;
      // Without Shift a selection ends at its edge, and a move by a word goes on from there.
      bool ending = !shift && !s.selection.empty();
      auto caret = !ending ? s.selection.caret : right ? s.selection.last() : s.selection.first();
      if (press.byWord()) {
        caret = right ? s.nextWord(caret) : s.previousWord(caret);
      } else if (!ending) {
        caret = right ? s.next(caret) : s.previous(caret);
      }
      s.moveTo(caret, shift);
      return true;
    }
    case Key::Up:
    case Key::Down:
      finish(s);
      if (control) {
        return s.scroll(press.key == Key::Up ? -1 : 1);
      }
      if (!s.vertical(press.key == Key::Up ? -1 : 1, true, shift)) {
        // Up on the first row goes to its start, and Down on the last to its end.
        auto to = press.key == Key::Up ? size_t(0) : s.size();
        auto keep = s.goal;
        s.moveTo(press.key == Key::Up ? s.atAcross(s.placeOf(s.selection.caret), 0) : to, shift);
        s.goal = keep;
      }
      return true;
    case Key::PageUp:
    case Key::PageDown: {
      finish(s);
      long rows = static_cast<long>(std::max<size_t>(1, s.shownRows() - 1));
      if (press.key == Key::PageUp) {
        rows = -rows;
      }
      s.scroll(rows);
      s.vertical(rows, true, shift);
      return true;
    }
    case Key::Home: {
      finish(s);
      if (control) {
        s.moveTo(0, shift);
        return true;
      }
      // To the first character that is not white space, or to the start of the line from there.
      auto line = s.lineOf(s.selection.caret);
      auto first = s.firstNonBlank(line);
      s.moveTo(s.selection.caret == first ? s.lineStart(line) : first, shift);
      return true;
    }
    case Key::End:
      finish(s);
      s.moveTo(control ? s.size() : s.lineEnd(s.lineOf(s.selection.caret)), shift);
      return true;
    case Key::Backspace:
    case Key::Delete:
      return erase(s, press.key == Key::Delete, press.byWord());
    case Key::Enter:
      return newLine(s);
    case Key::Tab:
      return tab(s, shift);
    case Key::Insert:
      if (shift || control) {
        return false;
      }
      s.overwrite = !s.overwrite;
      return true;
    case Key::Escape:
      finish(s);
      if (!s.highlight.empty()) {
        s.highlight = {};
        return true;
      }
      if (!s.selection.empty()) {
        s.moveTo(s.selection.caret);
        return true;
      }
      return false;
    case Key::F3:
      return findAgain(s, shift);
    default:
      return false;
    }
  }

  bool text(Session &s, std::string_view text) override {
    if (s.prompt) {
      return s.promptText(text);
    }
    if (!s.editable()) {
      return false;
    }
    // Typing is undone a word at a time: a step ends where white space follows a word, and at
    // anything other than typing.
    bool space = text == " " || text == "\t";
    bool replacing = !s.selection.empty();
    if (last_ != Last::Typing || s.selection.caret != at_ || replacing || (space && !spaced_)) {
      s.close();
    }
    s.insert(text);
    // Replacing a selection is a step of its own, as in a field.
    if (replacing) {
      s.close();
    }
    last_ = Last::Typing;
    spaced_ = space;
    at_ = s.selection.caret;
    return true;
  }

  // Finds as the pattern is typed, from where the search started, and leaves the match selected on
  // Enter; Escape goes back.
  bool find(Session &s) override {
    finish(s);
    auto started = s.selection;
    Prompt prompt;
    prompt.label = kFind;
    prompt.text =
        s.selection.empty() ||
                s.text(s.selection.first(), s.selection.last()).find('\n') != std::string::npos
            ? last_pattern_
            : s.text(s.selection.first(), s.selection.last());
    prompt.history = &history_;
    prompt.changed = [this, started](Session &session) {
      auto typed = pattern(session.prompt->text);
      session.highlight = typed;
      if (typed.empty()) {
        session.select(started.anchor, started.caret);
        return;
      }
      if (auto found = session.find(typed, started.first(), false)) {
        session.select(found->first, found->last);
      } else {
        session.say("Not found");
      }
    };
    prompt.entered = [this](Session &session, std::string text) {
      if (!text.empty()) {
        last_pattern_ = text;
      }
      session.highlight = pattern(last_pattern_);
    };
    prompt.canceled = [started](Session &session) {
      session.highlight = {};
      session.select(started.anchor, started.caret);
    };
    s.ask(std::move(prompt));
    return true;
  }

  // While the pattern is being typed, the matches of what there is of it.
  bool findAgain(Session &s, bool backward) override {
    if (s.prompt) {
      if (s.prompt->label != kFind || s.prompt->text.empty()) {
        return false;
      }
      last_pattern_ = s.prompt->text;
    }
    finish(s);
    if (last_pattern_.empty()) {
      return find(s);
    }
    auto typed = pattern(last_pattern_);
    s.highlight = typed;
    auto found = s.find(typed, backward ? s.selection.first() : s.selection.last(), backward);
    if (!found) {
      s.say("Not found: " + last_pattern_);
      return true;
    }
    s.select(found->first, found->last);
    return true;
  }

  // What to replace, then what with, then every match in the document.
  bool replace(Session &s) override {
    if (!s.editable()) {
      return false;
    }
    finish(s);
    Prompt prompt;
    prompt.label = "Replace: ";
    prompt.text = last_pattern_;
    prompt.history = &history_;
    prompt.entered = [this](Session &session, std::string sought) {
      if (sought.empty()) {
        return;
      }
      last_pattern_ = sought;
      Prompt with;
      with.label = "Replace " + sought + " with: ";
      with.text = replacement_;
      with.entered = [this, sought](Session &inner, std::string replacement) {
        replacement_ = replacement;
        auto count = inner.substitute(pattern(sought), replacement, 0, inner.lines() - 1, true);
        inner.say(count ? "Replaced " + std::to_string(count) +
                              (count == 1 ? " occurrence" : " occurrences")
                        : "Not found: " + sought);
      };
      session.ask(std::move(with));
    };
    s.ask(std::move(prompt));
    return true;
  }

  std::string mode(const Session &s) const override { return s.overwrite ? "OVERWRITE" : ""; }
  Shape shape(const Session &s) const override {
    return s.overwrite ? Shape::Underline : Shape::Bar;
  }
  void pointed(Session &s, bool) override { finish(s); }
  void interrupted(Session &s) override { finish(s); }

private:
  enum class Last { None, Typing, Deleting };
  // The prompt that finds as its pattern is typed.
  static constexpr const char *kFind = "Find: ";

  // Ends a run of typing or deleting, so the next is its own undo step.
  void finish(Session &s) {
    if (last_ != Last::None) {
      s.close();
      last_ = Last::None;
    }
  }

  // Control with a key that types.
  bool chord(Session &s, const KeyPress &press) {
    if (!press.control) {
      return false;
    }
    if (press.letter('a')) {
      finish(s);
      s.moveTo(s.lineStart(s.lineOf(s.selection.caret)), press.shift);
      return true;
    }
    if (press.letter('e')) {
      finish(s);
      s.moveTo(s.lineEnd(s.lineOf(s.selection.caret)), press.shift);
      return true;
    }
    if (press.letter('z')) {
      finish(s);
      return press.shift ? s.redo() : s.undo();
    }
    if (press.letter('y')) {
      finish(s);
      return s.redo();
    }
    if (press.deletesLine()) {
      return deleteRest(s);
    }
    if (press.letter('g')) {
      finish(s);
      return goTo(s);
    }
    if (press.letter('d') && press.shift) {
      return duplicate(s);
    }
    if (press.letter('k') && press.shift) {
      return deleteLines(s);
    }
    if (press.letter('l')) {
      finish(s);
      auto first = s.lineOf(s.selection.first());
      auto last = s.lineOf(s.selection.last());
      auto end = s.lineEnd(last);
      s.select(s.lineStart(first), end < s.size() ? end + 1 : end);
      return true;
    }
    if (press.text == "]" || press.text == "[") {
      if (!s.editable()) {
        return false;
      }
      finish(s);
      s.close();
      indentSelection(s, press.text == "]" ? 1 : -1);
      s.close();
      return true;
    }
    return false;
  }

  bool erase(Session &s, bool forward, bool word) {
    if (!s.editable()) {
      return false;
    }
    auto first = s.selection.first(), last = s.selection.last();
    bool grouped = first == last && !word;
    if (first == last) {
      auto caret = s.selection.caret;
      if (forward) {
        last = word ? s.wordRight(caret) : s.next(caret);
      } else if (word) {
        first = s.wordLeft(caret);
      } else {
        first = s.previous(caret);
        // In the indentation of a line indented with spaces, back to the previous stop.
        auto line = s.lineOf(caret);
        if (s.options.expandTabs && caret <= s.firstNonBlank(line) && caret > s.lineStart(line) &&
            s.at(caret - 1) == ' ') {
          auto column = s.column(caret);
          auto step = std::max(1u, s.options.indentWidth);
          auto stop = (column - 1) / step * step;
          while (first > s.lineStart(line) && s.column(first) > stop && s.at(first - 1) == ' ') {
            --first;
          }
        }
      }
    }
    if (first == last) {
      return false;
    }
    if (!grouped || last_ != Last::Deleting) {
      finish(s);
      s.close();
    }
    s.replace(first, last, {});
    s.moveTo(first);
    last_ = grouped ? Last::Deleting : Last::None;
    if (!grouped) {
      s.close();
    }
    return true;
  }

  // Deletes from the caret to the end of its line, or at the end the line break, or what is
  // selected.
  bool deleteRest(Session &s) {
    if (!s.editable()) {
      return false;
    }
    auto first = s.selection.first(), last = s.selection.last();
    if (first == last) {
      last = s.lineEnd(s.lineOf(first));
      if (first == last && last < s.size()) {
        ++last;
      }
    }
    if (first == last) {
      return false;
    }
    finish(s);
    s.close();
    s.replace(first, last, {});
    s.moveTo(first);
    s.close();
    return true;
  }

  bool newLine(Session &s) {
    if (!s.editable()) {
      return false;
    }
    finish(s);
    s.close();
    auto line = s.lineOf(s.selection.first());
    auto indent = s.newLine(line);
    // The indentation is not carried past where the caret is, as when Enter is pressed within it.
    auto within = s.selection.first() - s.lineStart(line);
    if (within < indent.size()) {
      indent.resize(within);
    }
    s.insert("\n" + indent);
    last_ = Last::Typing;
    spaced_ = true;
    at_ = s.selection.caret;
    return true;
  }

  // Tab indents the lines a selection spans, or types a tab, as spaces to the next stop when tabs
  // are expanded; Shift+Tab outdents.
  bool tab(Session &s, bool shift) {
    if (!s.editable()) {
      return false;
    }
    bool lines = s.lineOf(s.selection.first()) != s.lineOf(s.selection.last());
    if (shift || lines) {
      finish(s);
      s.close();
      indentSelection(s, shift ? -1 : 1);
      s.close();
      return true;
    }
    if (s.options.expandTabs) {
      auto step = std::max(1u, s.options.indentWidth);
      auto column = s.column(s.selection.first());
      return text(s, std::string(step - column % step, ' '));
    }
    return text(s, "\t");
  }

  // Indents the selection's lines, keeping the selection over whole lines when it spanned them.
  void indentSelection(Session &s, long levels) {
    auto first = s.lineOf(s.selection.first());
    auto lastOffset = s.selection.last();
    auto last = s.lineOf(lastOffset);
    // A selection ending at the start of a line does not take that line.
    if (last > first && lastOffset == s.lineStart(last)) {
      --last;
    }
    bool whole = !s.selection.empty();
    s.indent(first, last, levels);
    if (whole) {
      auto end = s.lineEnd(last);
      s.select(s.lineStart(first), end < s.size() ? end + 1 : end);
    }
  }

  bool moveLines(Session &s, long direction) {
    if (!s.editable()) {
      return false;
    }
    auto first = s.lineOf(s.selection.first());
    auto lastOffset = s.selection.last();
    auto last = s.lineOf(lastOffset);
    if (last > first && lastOffset == s.lineStart(last)) {
      --last;
    }
    if ((direction < 0 && first == 0) || (direction > 0 && last + 1 >= s.lines())) {
      return false;
    }
    finish(s);
    s.close();
    auto selection = s.selection;
    auto start = s.lineStart(first);
    auto end = s.lineEnd(last);
    auto block = s.text(start, end);
    if (direction < 0) {
      auto above = s.lineStart(first - 1);
      auto moved = s.text(above, start - 1);
      s.replace(above, end, block + "\n" + moved);
      auto shift = start - above;
      s.select(selection.anchor - shift, selection.caret - shift);
    } else {
      auto belowEnd = s.lineEnd(last + 1);
      auto moved = s.text(end + 1, belowEnd);
      s.replace(start, belowEnd, moved + "\n" + block);
      auto shift = moved.size() + 1;
      s.select(selection.anchor + shift, selection.caret + shift);
    }
    s.close();
    return true;
  }

  bool duplicate(Session &s) {
    if (!s.editable()) {
      return false;
    }
    finish(s);
    s.close();
    auto selection = s.selection;
    if (!selection.empty()) {
      auto copy = s.text(selection.first(), selection.last());
      s.replace(selection.last(), selection.last(), copy);
      s.select(selection.last(), selection.last() + copy.size());
    } else {
      auto line = s.lineOf(selection.caret);
      auto copy = s.text(s.lineStart(line), s.lineEnd(line));
      auto end = s.lineEnd(line);
      s.replace(end, end, "\n" + copy);
      s.moveTo(selection.caret + copy.size() + 1);
    }
    s.close();
    return true;
  }

  bool deleteLines(Session &s) {
    if (!s.editable()) {
      return false;
    }
    finish(s);
    s.close();
    auto first = s.lineOf(s.selection.first());
    auto last = s.lineOf(s.selection.last());
    auto start = s.lineStart(first);
    auto end = s.lineEnd(last);
    if (end < s.size()) {
      ++end;
    } else if (start > 0) {
      --start;
    }
    s.replace(start, end, {});
    s.moveTo(std::min(start, s.size()));
    s.moveTo(s.firstNonBlank(s.lineOf(s.selection.caret)));
    s.close();
    return true;
  }

  Pattern pattern(std::string text) {
    Pattern made;
    made.ignoreCase = !hasCapital(text);
    made.text = std::move(text);
    return made;
  }

  // Control+G: a line, or line:column.
  bool goTo(Session &s) {
    Prompt prompt;
    prompt.label = "Go to line: ";
    prompt.entered = [](Session &session, std::string typed) {
      size_t line = 0, column = 1;
      auto colon = typed.find(':');
      auto number = std::string_view(typed).substr(0, colon);
      auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), line);
      if (error != std::errc() || !line) {
        session.say("Not a line number: " + typed);
        return;
      }
      if (colon != std::string::npos) {
        auto rest = std::string_view(typed).substr(colon + 1);
        std::from_chars(rest.data(), rest.data() + rest.size(), column);
      }
      auto index = std::min(line - 1, session.lines() - 1);
      auto laid = session.line(index);
      auto character = std::min(column ? column - 1 : 0, laid->count());
      session.moveTo(session.lineStart(index) + laid->bounds[character]);
      session.align(Session::Align::Center);
    };
    s.ask(std::move(prompt));
    return true;
  }

  Last last_ = Last::None;
  bool spaced_ = false;
  size_t at_ = 0;
  std::string last_pattern_;
  std::string replacement_;
  std::vector<std::string> history_;
};
} // namespace

std::unique_ptr<Keymap> standardKeys() { return std::make_unique<Standard>(); }
} // namespace desktop::ui::editor
