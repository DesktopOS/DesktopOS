#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include <cstdio>
#include <string>
#include <text/utf8.h>
#include <ui/control.h>
#include <ui/editor/editor.h>
#include <ui/fonts.h>
#include <ui/paint.h>
#include <vector>

#include "editor_test.h"

// The editor control and its keys, driven through a tree as a window's input reaches it.
namespace desktop::ui::editor::test {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "FAILED: %s\n", message);
    ++failures;
  }
}

Fixture::Fixture(std::string text, Options given, float width, float height)
    : document(std::make_shared<Document>(text)), options(std::move(given)) {
  options.owner = lifetime.token();
  options.requested = [this](const Request &request) { requests.push_back(request); };
  tree.cell({8, 16});
  tree.update(view("editor", document, options));
  tree.layout(width, height);
  tree.act("editor", Act::Focus);
}
const Node &Fixture::node() const { return *tree.find("editor"); }
Selection Fixture::selection() const { return Editor::selection(node()); }
size_t Fixture::caret() const { return selection().caret; }
std::string Fixture::text() const { return document->text(); }
std::string Fixture::mode() const { return Editor::mode(node()); }
std::string Fixture::status() const { return Editor::status(node()); }
std::pair<size_t, size_t> Fixture::place() const { return Editor::place(node()); }
void Fixture::relayout() {
  tree.update(view("editor", document, options));
  tree.relayout();
}
std::string Fixture::selected() {
  auto target = tree.textTarget();
  return target ? target->selected : std::string();
}

// Keys written as vi's documentation writes them: characters type themselves, and <Esc>, <CR>,
// <BS>, <C-x>, <M-x>, <S-Tab>, <Up> and their like are keys and chords. <lt> is a <. <D-z>,
// <D-S-z>, <D-f>, <D-S-f>, <D-g> and <D-S-g> are the window's keys with Super.
void Fixture::keys(std::string_view written) {
  for (size_t at = 0; at < written.size();) {
    if (written[at] == '<') {
      auto end = written.find('>', at + 1);
      // A > that is itself the key, as in <M->>.
      if (end == at + 3 && written.substr(at + 1, 2) == "M-" && at + 4 < written.size() &&
          written[at + 4] == '>') {
        end = at + 4;
      }
      if (end != std::string_view::npos) {
        named(written.substr(at + 1, end - at - 1));
        at = end + 1;
        continue;
      }
    }
    // A space is a key first, as Input sends it, and typed only when nothing takes it.
    if (written[at] == ' ') {
      named("Space");
      ++at;
      continue;
    }
    auto start = at;
    text::next(written, at);
    tree.text(std::string(written.substr(start, at - start)));
    service();
  }
}

void Fixture::service() {
  if (auto copy = tree.takeCopy()) {
    clipboard = std::move(copy->text);
    clipboardKeep = copy->keep;
  }
  auto edit = tree.takeEdit();
  auto target = tree.textTarget();
  if (!edit || !target) {
    return;
  }
  switch (*edit) {
  case Tree::Edit::Copy:
    clipboard = target->selected;
    break;
  case Tree::Edit::Cut:
    clipboard = target->selected;
    tree.edit(*target, Tree::Edit::Cut);
    break;
  case Tree::Edit::Paste:
    tree.edit(*target, Tree::Edit::Paste,
              clipboard.empty() ? std::nullopt : std::optional<std::string>(clipboard));
    break;
  }
}

void Fixture::named(std::string_view name) {
  static const std::pair<std::string_view, Tree::Search> kSearches[] = {
      {"D-f", Tree::Search::Find},
      {"D-S-f", Tree::Search::Replace},
      {"D-g", Tree::Search::Next},
      {"D-S-g", Tree::Search::Previous},
  };
  for (const auto &[written, search] : kSearches) {
    if (name == written) {
      tree.search(search);
      return;
    }
  }
  if (name == "D-z" || name == "D-S-z") {
    tree.undo(name == "D-S-z");
    return;
  }
  KeyPress press;
  for (;;) {
    if (name.starts_with("C-") && name.size() > 2) {
      press.control = true;
    } else if ((name.starts_with("M-") || name.starts_with("A-")) && name.size() > 2) {
      press.alt = true;
    } else if (name.starts_with("S-") && name.size() > 2) {
      press.shift = true;
    } else {
      break;
    }
    name.remove_prefix(2);
  }
  struct Named {
    std::string_view name;
    Key key;
  };
  static const Named kNamed[] = {
      {"Esc", Key::Escape},    {"CR", Key::Enter},          {"Enter", Key::Enter},
      {"BS", Key::Backspace},  {"Del", Key::Delete},        {"Tab", Key::Tab},
      {"Left", Key::Left},     {"Right", Key::Right},       {"Up", Key::Up},
      {"Down", Key::Down},     {"Home", Key::Home},         {"End", Key::End},
      {"PageUp", Key::PageUp}, {"PageDown", Key::PageDown}, {"Insert", Key::Insert},
      {"F3", Key::F3},         {"Space", Key::Space},
  };
  for (const auto &entry : kNamed) {
    if (name == entry.name) {
      press.key = entry.key;
      if (!tree.key(press) && entry.key == Key::Space && !press.control && !press.alt) {
        tree.text(" ");
      }
      service();
      return;
    }
  }
  if (name == "lt") {
    name = "<";
  }
  if (!press.control && !press.alt) {
    tree.text(std::string(name));
    service();
    return;
  }
  press.key = Key::Character;
  press.text = std::string(name);
  if (press.shift && press.text.size() == 1 && press.text[0] >= 'a' && press.text[0] <= 'z') {
    press.text[0] = static_cast<char>(press.text[0] - 32);
  }
  tree.key(press);
  service();
}

// Where a column of a row shown is, in the tree's coordinates, with the 8 by 16 cell.
float Fixture::x(size_t column) const {
  return node().bounds.x + 1 + (options.numbers ? 0 : 0) + 3 + static_cast<float>(column) * 8;
}
float Fixture::y(size_t row) const {
  return node().bounds.y + 1 + static_cast<float>(row) * 16 + 8;
}

namespace {
void documents() {
  Fixture f("one\ntwo\n");
  check(f.caret() == 0 && f.mode().empty() && f.place() == std::pair<size_t, size_t>{1, 1},
        "an editor starts at the top of its document");
  f.document->reset("other");
  f.tree.relayout();
  check(f.caret() == 0, "a reset document starts again at the top");
  f.keys("<C-End>");
  check(f.caret() == 5, "Control+End goes to the end");
  f.document->unsaved();
  check(f.document->modified(), "a draft read back is not what was last saved");
  f.keys("x<C-z>");
  check(f.document->modified() && f.document->text() == "other",
        "undoing does not make a draft the saved text");
  f.document->saved();
  check(!f.document->modified(), "saving a draft leaves nothing unsaved");
  Fixture lines("  one\ntwo");
  lines.keys("<Right><Right><Right><C-e>");
  check(lines.caret() == 5, "Control+E goes to the end of the line");
  lines.keys("<C-a>");
  check(lines.caret() == 0, "Control+A goes to the very start of the line, past its indentation");
  lines.keys("<C-S-e>");
  auto chosen = lines.tree.textTarget();
  check(chosen && chosen->selected == "  one", "Shift selects as they move");
  auto expired = std::make_shared<Document>("gone");
  f.tree.update(view("editor", expired, f.options));
  expired.reset();
  f.tree.relayout();
  check(!f.tree.key(Key::Right) && !f.tree.text("x"), "an expired document disables the editor");
}

void typing() {
  Fixture f("  a");
  f.keys("<C-End><CR>b");
  check(f.text() == "  a\n  b", "Enter starts a line indented as the one it was made from");
  f.keys("<C-z>");
  check(f.text() == "  a", "the new line and what was typed on it undo together");
  f.keys("<C-y>");
  check(f.text() == "  a\n  b", "Control+Y redoes");
  f.tree.selectAll();
  f.keys("hello world");
  check(f.text() == "hello world", "typing replaces what Super+A selected");
  f.keys("<C-z>");
  check(f.text() == "hello", "typing is undone a word at a time");
  f.keys("<C-z>");
  check(f.text() == "h", "and replacing the selection is a step of its own");
  f.keys("<C-z>");
  check(f.text() == "  a\n  b", "undo gives back what was selected");
  f.keys("<C-S-z>");
  check(f.text() == "h", "Control+Shift+Z redoes too");

  Fixture home("   abc");
  home.keys("<End><Home>");
  check(home.caret() == 3, "Home goes to the first character that is not white space");
  home.keys("<Home>");
  check(home.caret() == 0, "and from there to the start of the line");
  home.keys("<S-Right><S-Right>");
  check(home.selected() == "  ", "Shift extends the selection");
  home.keys("<Right>");
  check(home.caret() == 2 && home.selected().empty(), "Right collapses a selection to its end");

  Fixture words("one two_three, four");
  words.keys("<A-Right>");
  check(words.caret() == 3, "Alt+Right goes to the end of a word");
  words.keys("<A-Right>");
  check(words.caret() == 13, "past the space before the next, which holds underscores");
  words.keys("<A-Right>");
  check(words.caret() == 14, "and punctuation is a word of its own");
  words.keys("<C-S-Right>");
  check(words.selected() == " four", "Control+Shift+Right selects to a word's end");
  words.keys("<A-Left>");
  check(words.caret() == 13, "Alt+Left goes to the start of the word before a selection");
  words.keys("<C-Del><C-Del><C-BS>");
  check(words.text() == "one ", "Control+Delete and Control+Backspace delete by words");
  words.keys("two three<Home><A-Del>");
  check(words.text() == " two three", "Alt+Delete deletes to a word's end");
  words.keys("<A-Del><End><A-BS>");
  check(words.text() == " ", "past the space before it, and Alt+Backspace to a word's start");

  Fixture rest("one two\nthree");
  rest.keys("<C-d><A-Right><C-h><C-k>");
  check(rest.text() == "n\nthree", "Control+D, H and K delete on, back and the rest of the line");
  rest.keys("<C-k>");
  check(rest.text() == "nthree", "and at its end the line break");
  rest.keys("<S-Right><S-Right><C-k>");
  check(rest.text() == "nree", "with a selection Control+K deletes that");
  rest.keys("<C-z>");
  check(rest.text() == "nthree", "as a step of its own");

  Fixture across("one\n\n  two  \nthree");
  across.keys("<A-Right><A-Right>");
  check(across.caret() == 10, "Alt+Right goes on to the next line with a word");
  across.keys("<A-Right>");
  check(across.caret() == across.text().size(), "past white space at the end of one");
  across.keys("<A-Left><A-Left>");
  check(across.caret() == 7, "Alt+Left goes back to the line before");
  across.keys("<A-Left>");
  check(across.caret() == 0, "past an indentation and an empty line");
  across.keys("<A-Left>");
  check(across.caret() == 0, "and stops at the start");

  Fixture motions("one\ntwo\nthree");
  motions.keys("<C-f><C-n>");
  check(motions.caret() == 5, "Control+F goes a character forward and Control+N a line down");
  motions.keys("<C-b><C-n><C-p><C-p>");
  check(motions.caret() == 0, "Control+B goes back and Control+P up");
  motions.keys("<C-S-f><C-S-n>");
  check(motions.selected() == "one\nt", "and Shift selects as they move");

  Fixture goal("abcdef\nab\nabcdef");
  goal.keys("<Right><Right><Right><Right><Right><Down>");
  check(goal.caret() == 9, "Down stops at the end of a shorter line");
  goal.keys("<Down>");
  check(goal.caret() == 15, "and keeps to the column it came from");
  goal.keys("<Down>");
  check(goal.caret() == goal.text().size(), "Down on the last line goes to its end");

  Fixture overwrite("abc");
  overwrite.keys("<Insert>xy");
  check(overwrite.text() == "xyc" && overwrite.mode() == "OVERWRITE",
        "Insert makes typing replace characters");
  overwrite.keys("zw");
  check(overwrite.text() == "xyzw", "but not the end of the line");
}

void indenting() {
  Options options;
  options.indentWidth = 4;
  Fixture f("one\ntwo\nthree", options);
  f.keys("<Tab>");
  check(f.text() == "\tone\ntwo\nthree", "Tab types a tab");
  f.keys("<C-z><S-Down><S-Right><Tab>");
  check(f.text() == "    one\n    two\nthree", "Tab indents the lines a selection spans");
  f.keys("<S-Tab>");
  check(f.text() == "one\ntwo\nthree", "Shift+Tab outdents them");

  options.expandTabs = true;
  Fixture spaces("ab", options);
  spaces.keys("<Right><Tab>");
  check(spaces.text() == "a   b", "with tabs expanded, Tab types spaces to the next stop");
  spaces.keys("<Home><C-]>");
  check(spaces.text() == "    a   b", "Control+] indents");
  spaces.keys("<End><Home><BS>");
  check(spaces.text() == "a   b", "Backspace in the indentation goes back a whole stop");
}

void lines() {
  Fixture f("one\ntwo\nthree");
  f.keys("<A-Down>");
  check(f.text() == "two\none\nthree" && f.place().first == 2, "Alt+Down moves a line down");
  f.keys("<A-Up>");
  check(f.text() == "one\ntwo\nthree", "Alt+Up moves it back");
  f.keys("<C-S-d>");
  check(f.text() == "one\none\ntwo\nthree" && f.place().first == 2, "Control+Shift+D duplicates");
  f.keys("<C-S-k>");
  check(f.text() == "one\ntwo\nthree", "Control+Shift+K deletes the line");
  f.keys("<C-l>");
  check(f.selected() == "two\n", "Control+L selects the line");
}

void finding() {
  Fixture f("alpha beta\nAlpha gamma\nbeta");
  f.keys("<D-f>beta");
  check(f.selected() == "beta" && f.caret() == 10, "a search finds as the pattern is typed");
  f.keys("<CR><F3>");
  check(f.selection().first() == 23, "F3 finds the next match");
  f.keys("<F3>");
  check(f.selection().first() == 6, "and wraps past the end");
  f.keys("<S-F3>");
  check(f.selection().first() == 23, "Shift+F3 goes back");
  f.keys("<Esc><C-Home><D-f>alpha<CR>");
  check(f.selection().first() == 0, "a pattern without capitals matches either case");
  f.keys("<F3>");
  check(f.selection().first() == 11, "so it finds Alpha too");
  f.keys("<D-f>zzz");
  check(f.status() == "Find: zzz", "the prompt shows what is typed");
  f.keys("<D-z>");
  check(f.status() == "Find: zzz" && f.text().starts_with("alpha"),
        "an open prompt keeps Super+Z from the text");
  f.keys("<A-Left>a<C-e><C-p>");
  check(f.status() == "Find: alpha", "its keys move as a field's do, and Control+P goes back");
  f.keys("<C-n>");
  f.keys("<Esc>");
  check(f.selection().first() == 11 && f.status().empty(), "Escape goes back to where it began");

  f.keys("<D-S-f>beta<CR>BETA<CR>");
  check(f.text() == "alpha BETA\nAlpha gamma\nBETA", "Super+Shift+F replaces every match");
  check(f.status() == "Replaced 2 occurrences", "and says how many");
  f.keys("<C-z>");
  check(f.text() == "alpha beta\nAlpha gamma\nbeta", "replacing is one undo step");

  f.keys("<C-g>3<CR>");
  check(f.place() == std::pair<size_t, size_t>{3, 1}, "Control+G goes to a line");
  f.keys("<C-g>2:4<CR>");
  check(f.place() == std::pair<size_t, size_t>{2, 4}, "and to a line and column");
}

void requests() {
  // Saving, opening, starting and closing are the window's commands, on keys with Super. Control
  // with the same letters does nothing, and leaves what the status line says.
  Fixture f("text");
  f.keys("<C-g>x<CR>");
  auto said = f.status();
  f.keys("<C-s><C-S-s><C-o><C-w>");
  check(f.requests.empty() && !said.empty() && f.status() == said,
        "the standard keys have no use for Control+S, O and W");
}

void clipboard() {
  Fixture f("one two\nthree");
  f.keys("<A-Right><Right><S-End>");
  auto target = f.tree.textTarget();
  check(target && target->selected == "two" && target->plumbed == "two",
        "the clipboard takes the selection");
  check(f.tree.edit(*target, Tree::Edit::Paste, "a\r\nb"), "a paste replaces it");
  check(f.text() == "one a\nb\nthree", "with its line endings as newlines");
  f.keys("<C-z>");
  check(f.text() == "one two\nthree", "and is undone as one step");
  f.keys("<C-End>");
  target = f.tree.textTarget();
  check(target && target->selected.empty() && target->plumbed == "three",
        "with nothing selected, Super+Shift+O takes the word around the caret");
  f.keys("<S-Home>");
  target = f.tree.textTarget();
  f.keys("x");
  check(!f.tree.edit(*target, Tree::Edit::Cut),
        "a cut of text that has changed since does nothing");
  f.tree.selectAll();
  target = f.tree.textTarget();
  check(f.tree.edit(*target, Tree::Edit::Cut) && f.text().empty(), "a cut deletes the selection");

  for (auto keys : {Keys::Standard, Keys::Vi, Keys::Emacs}) {
    Options options;
    options.keys = keys;
    Fixture all("one\ntwo\n", options);
    all.tree.selectAll();
    target = all.tree.textTarget();
    check(target && all.tree.edit(*target, Tree::Edit::Paste, "three") && all.text() == "three",
          "whichever the keys, a paste after Super+A replaces everything");
  }
}

// The keys with Super, which do the same whichever the keys.
void shared() {
  for (auto keys : {Keys::Standard, Keys::Vi, Keys::Emacs}) {
    Options options;
    options.keys = keys;
    Fixture f("one two", options);
    if (keys == Keys::Vi) {
      f.keys("i");
    }
    f.keys("x<D-z>");
    check(f.text() == "one two", "Super+Z undoes what was just typed");
    f.keys("<D-S-z>");
    check(f.text() == "xone two", "and Super+Shift+Z does it again");
    f.keys("<D-z><D-f>two<CR>");
    check(f.text() == "one two" && f.selection().first() >= 4, "Super+F finds");
    Fixture again("a two\nb two\nc two", options);
    auto line = [&] { return again.place().first; };
    again.keys("<D-g>two<CR>");
    check(line() == 1, "Super+G asks when nothing was found yet");
    again.keys("<D-g><D-g>");
    check(line() == 3, "and then goes to the next match");
    again.keys("<D-S-g>");
    check(line() == 2, "and Super+Shift+G to the one before");
    again.keys("<CR>");
    Fixture replaced("one two\ntwo", options);
    replaced.keys(keys == Keys::Vi      ? "<D-S-f>two/2/g<CR>"
                  : keys == Keys::Emacs ? "<D-S-f>two<CR>2<CR>!"
                                        : "<D-S-f>two<CR>2<CR>");
    check(replaced.text() == "one 2\n2", "Super+Shift+F replaces, as the keys' own command does");
  }
}

void pointer() {
  Fixture f("one two three\nfour five");
  f.tree.press(f.x(5), f.y(0));
  f.tree.release(f.x(5), f.y(0));
  check(f.caret() == 5, "a click places the caret at the nearest boundary");
  f.tree.press(f.x(3), f.y(1), true);
  f.tree.release(f.x(3), f.y(1));
  check(f.selection().anchor == 5 && f.caret() == 17, "Shift+click extends the selection");
  f.tree.press(f.x(5), f.y(0), false, 2);
  f.tree.release(f.x(5), f.y(0));
  check(f.selected() == "two", "a double click selects a word");
  f.tree.press(f.x(5), f.y(0), false, 2);
  f.tree.hover(f.x(11), f.y(0));
  f.tree.release(f.x(11), f.y(0));
  check(f.selected() == "two three", "dragging a double click extends by words");
  f.tree.press(f.x(1), f.y(1), false, 3);
  f.tree.release(f.x(1), f.y(1));
  check(f.selected() == "four five", "a triple click selects the line");
  f.tree.press(f.x(1), f.y(0));
  f.tree.hover(f.x(2), f.y(1));
  f.tree.release(f.x(2), f.y(1));
  check(f.selected() == "ne two three\nfo", "a drag selects across lines");
}

// A context menu item acts on the editor as it is declared when the item is chosen, since every
// rebuild while the menu is open brings a new control.
void menu() {
  Fixture f("one");
  f.keys("<C-End>x");
  check(f.tree.context(f.x(1), f.y(0)) && !f.tree.overlay().empty(),
        "a secondary press opens the menu");
  auto shown = std::make_shared<Document>("two");
  shown->replace(3, 3, "y", {3, 3});
  shown->close({4, 4});
  f.tree.update(view("editor", shown, f.options));
  f.tree.relayout();
  check(!f.tree.overlay().empty(), "the menu stays open through a rebuild");
  f.tree.key(Key::Down);
  f.tree.key(Key::Enter);
  check(f.tree.overlay().empty() && shown->text() == "two" && f.text() == "onex",
        "Undo undoes the document the editor shows when it is chosen");

  // Below the text of a file that ends in a newline is the end of the document, where Select All's
  // selection ends.
  Fixture all("one\ntwo\n");
  all.clipboard = "three";
  all.tree.selectAll();
  check(all.tree.context(all.x(1), all.y(4)) && all.selected() == "one\ntwo\n",
        "a secondary press at the end of a selection keeps it");
  all.keys("<Down><Down><Down><CR>");
  check(all.text() == "three", "so the menu's Paste replaces everything selected");
}

void wrapping() {
  Options options;
  options.wrap = true;
  // The tree's padding and the editor's rule, margin and scroll bar leave 8 columns.
  Fixture f("one two three four\nx", options, 16 + 20 + 8 * 8, 200);
  auto rows = f.document->lines();
  check(rows == 2, "wrapping leaves the lines alone");
  f.keys("<Down>");
  check(f.caret() == 8, "Down moves to the next row of a wrapped line");
  f.keys("<End>");
  check(f.caret() == 18, "End goes to the line's end");
  f.keys("<C-Home>");
  f.tree.press(f.x(1), f.y(2));
  f.tree.release(f.x(1), f.y(2));
  check(f.caret() == 15, "a click finds the wrapped row under it");
}

// A character of several code points takes the cells it is drawn over.
void clusters() {
  auto cells = [](const char *text) {
    Fixture f(text, {}, 200, 200);
    return widths(*f.document, 8).front();
  };
  check(cells("\U0001f1ef\U0001f1f5") == 2 && cells("\U0001f1ef") == 1, "a flag takes two cells");
  check(cells("\u261d\U0001f3fb") == 2 && cells("\u261d\ufe0f") == 2 && cells("\u261d") == 1,
        "a symbol takes two with a skin tone or as an emoji");
  check(cells("\U0001f468\u200d\U0001f469\u200d\U0001f467") == 2 && cells("e\u0301") == 1,
        "a joined family takes two, and an accented letter one");
}

void scrolling() {
  std::string text;
  for (int line = 1; line <= 100; ++line) {
    text += "line " + std::to_string(line) + "\n";
  }
  Fixture f(text);
  auto shown = Editor::top(f.node());
  f.keys("<PageDown>");
  check(Editor::top(f.node()) > shown && f.place().first > 1, "Page Down scrolls and moves");
  f.keys("<C-End>");
  f.tree.relayout();
  // 101 lines, counting the empty one after the last newline, in 16 rows.
  check(f.place().first == 101 && Editor::top(f.node()) == 85,
        "the end of the text is at the bottom");
  f.tree.wheel(f.x(1), f.y(1), kWheelDetent * 3);
  f.tree.relayout();
  check(Editor::top(f.node()) == 85, "the wheel stops with the last row at the bottom");
  f.tree.wheel(f.x(1), f.y(1), -kWheelDetent);
  check(Editor::top(f.node()) < 85 && f.place().first == 101, "the wheel scrolls rows");
  Editor::moveTo(f.tree, "editor", 1, 1);
  f.tree.relayout();
  f.tree.press(f.x(2), f.y(1));
  f.tree.wheel(f.x(2), f.y(1), kWheelDetent * 3);
  auto reached = f.place().first;
  check(reached > 2 && reached == size_t(Editor::top(f.node())) + 2,
        "the wheel during a drag selects to the pointer");
  f.tree.release(f.x(2), f.y(1));
  check(f.place().first == reached, "which the release keeps");
  Editor::moveTo(f.tree, "editor", 40, 3);
  f.tree.relayout();
  check(f.place() == std::pair<size_t, size_t>{40, 3},
        "an application can put the caret on a line");

  Options viKeys;
  viKeys.keys = Keys::Vi;
  Fixture aligned(text, viKeys);
  aligned.keys("Gzt");
  aligned.tree.relayout();
  check(Editor::top(aligned.node()) == 85, "putting the last line at the top stops at the end");

  Fixture shrinking(text);
  shrinking.keys("<C-End>");
  shrinking.tree.relayout();
  shrinking.tree.selectAll();
  shrinking.keys("x");
  shrinking.tree.relayout();
  check(Editor::top(shrinking.node()) == 0, "the view follows text that shrinks");

  Fixture shortText("one\ntwo\n");
  shortText.tree.wheel(shortText.x(1), shortText.y(1), kWheelDetent * 3);
  shortText.tree.relayout();
  check(Editor::top(shortText.node()) == 0, "text that fits does not scroll");

  Options wrapped;
  wrapped.wrap = true;
  std::string pairs;
  for (int line = 0; line < 20; ++line) {
    pairs += "aaaaaaa bbbbbbb\n";
  }
  pairs.pop_back();
  // 16 rows of 8 columns, over 40 rows.
  Fixture wrappedEnd(pairs, wrapped, 16 + 20 + 8 * 8, 300);
  wrappedEnd.keys("<C-End>");
  wrappedEnd.tree.relayout();
  check(Editor::top(wrappedEnd.node()) == 12, "a wrapped end is at the bottom");
  wrappedEnd.tree.wheel(wrappedEnd.x(1), wrappedEnd.y(1), kWheelDetent * 3);
  wrappedEnd.tree.relayout();
  check(Editor::top(wrappedEnd.node()) == 12, "the wheel stops at a wrapped end");
}

// Paints an editor at twice the logical size, and writes it as a PPM when given a path.
void picture(Fixture &f, ui::Faces &faces, float width, float height, const char *output) {
  int pw = static_cast<int>(width * 2), ph = static_cast<int>(height * 2);
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(pw, ph));
  surface->getCanvas()->clear(SK_ColorWHITE);
  check(ui::paint(*surface->getCanvas(), f.tree, faces, ui::Pictures{}, ui::Colors{}),
        "a realistic editor paints");
  if (!output) {
    return;
  }
  SkPixmap pixels;
  if (!surface->peekPixels(&pixels)) {
    return;
  }
  if (auto *file = std::fopen(output, "wb")) {
    std::fprintf(file, "P6\n%d %d\n255\n", pw, ph);
    for (int y = 0; y < ph; ++y) {
      for (int x = 0; x < pw; ++x) {
        auto color = pixels.getColor(x, y);
        unsigned char rgb[] = {static_cast<unsigned char>(SkColorGetR(color)),
                               static_cast<unsigned char>(SkColorGetG(color)),
                               static_cast<unsigned char>(SkColorGetB(color))};
        std::fwrite(rgb, 1, 3, file);
      }
    }
    std::fclose(file);
  }
}

void painting(const char *output) {
  Options options;
  options.numbers = true;
  options.whitespace = true;
  Fixture f("one\ttwo \xc3\xa9\xe4\xb8\xad\x01\nsecond line\n", options);
  auto faces = ui::Faces::open("Noto Sans", 12, 240, false, nullptr);
  ui::Font mono{"JetBrainsMono Nerd Font Mono", 12, false};
  auto withMono = ui::Faces::open("Noto Sans", 12, 240, false, &mono);
  check(withMono && withMono->monospace(), "the faces carry the fixed-width font");
  if (!withMono) {
    return;
  }
  f.tree.cell(withMono->cell());
  f.tree.relayout();
  f.keys("<S-Down>");
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(800, 600));
  check(ui::paint(*surface->getCanvas(), f.tree, *withMono, ui::Pictures{}, ui::Colors{}),
        "an editor paints");
  f.keys("<C-f>two");
  check(ui::paint(*surface->getCanvas(), f.tree, *faces, ui::Pictures{}, ui::Colors{}),
        "and paints a prompt without a fixed-width font");

  Options shown;
  shown.numbers = true;
  shown.wrap = true;
  std::string code =
      "#include <cstdio>\n\n// A comment long enough to wrap onto the row below it in a "
      "narrow window.\nint main() {\n\tstd::printf(\"hello, w\xc3\xb6rld "
      "\xe4\xb8\xad\xe6\x96\x87\\n\");"
      "\n\treturn 0;\n}\n";
  Fixture realistic(code, shown, 520, 260);
  realistic.tree.cell(withMono->cell());
  realistic.tree.relayout();
  realistic.keys("<Down><Down><Down><End><S-Up><S-Left><S-Left>");
  picture(realistic, *withMono, 520, 260, output);
}
} // namespace
} // namespace desktop::ui::editor::test

int main(int argc, char **argv) {
  using namespace desktop::ui::editor::test;
  documents();
  typing();
  indenting();
  lines();
  finding();
  requests();
  clipboard();
  shared();
  pointer();
  menu();
  wrapping();
  clusters();
  scrolling();
  painting(argc > 1 ? argv[1] : nullptr);
  vi();
  emacs();
  if (failures) {
    std::fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  return 0;
}
