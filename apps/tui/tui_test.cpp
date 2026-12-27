/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui, checked
 *   Desktop Automation Utility
 **********************************************************/
#include "canvas.h"
#include "keys.h"
#include "layout.h"
#include "view.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// Windows laid out as text and the keys that act on them, without a window or a terminal.
namespace {

using namespace desktop;
using namespace desktop::tui;
using description::Action;
using description::Checked;
using description::Node;
using description::Role;
using Kind = Key::Kind;

int failures = 0;

void check(bool held, const char *what) {
  if (!held) {
    printf("failed: %s\n", what);
    ++failures;
  }
}

std::vector<std::string> linesOf(const Canvas &canvas) {
  std::vector<std::string> lines;
  for (int row = 0; row < canvas.height(); ++row) {
    lines.push_back(canvas.text(row));
  }
  return lines;
}

// The row and column some text starts at, in columns, or none.
struct At {
  int row = -1, column = -1;
  bool operator==(const At &) const = default;
};
At find(const Canvas &canvas, std::string_view text) {
  for (int row = 0; row < canvas.height(); ++row) {
    auto line = canvas.text(row);
    if (auto at = line.find(text); at != line.npos) {
      return {row, columnsOf(std::string_view(line).substr(0, at))};
    }
  }
  return {};
}

Node node(std::string path, Role role, description::Area bounds, std::string name = {}) {
  Node made;
  made.path = std::move(path);
  made.role = role;
  made.name = std::move(name);
  made.bounds = made.shown = bounds;
  made.enabled = role != Role::Label && role != Role::Row && role != Role::Column;
  return made;
}
Node container(std::string path, Role role, description::Area bounds, std::vector<Node> children) {
  auto made = node(std::move(path), role, bounds);
  made.children = std::move(children);
  made.childCount = static_cast<uint32_t>(made.children.size());
  return made;
}
Node button(std::string path, description::Area bounds, std::string name) {
  auto made = node(std::move(path), Role::Button, bounds, std::move(name));
  made.focusable = true;
  made.actions = {Action::Focus, Action::Activate};
  return made;
}
Node field(std::string path, description::Area bounds, std::string value) {
  auto made = node(std::move(path), Role::TextField, bounds);
  made.focusable = made.settable = true;
  made.value = std::move(value);
  made.actions = {Action::Focus};
  return made;
}
Node pages(int count, int selected) {
  auto made = node("pages", Role::Table, {8, 8, 132, 400});
  made.focusable = made.settable = true;
  made.actions = {Action::Focus, Action::Activate, Action::Increment, Action::Decrement};
  auto &table = made.table.emplace();
  table.columns = {{.key = "item", .title = ""}};
  table.count = static_cast<uint64_t>(count);
  for (int row = 0; row < count; ++row) {
    table.rows.push_back({.cells = {"Page " + std::to_string(row)},
                          .values = {},
                          .identity = {},
                          .selected = row == selected});
  }
  made.current = static_cast<float>(selected);
  made.value = "Page " + std::to_string(selected);
  return made;
}

// A window as Settings': pages down the side, and a form of captions and controls beside them.
Node form(int rows = 0) {
  auto heading = node("heading", Role::Label, {148, 62, 580, 27}, "Fonts");
  heading.heading = true;
  auto combo = node("family", Role::ComboBox, {396, 93, 120, 23});
  combo.focusable = combo.settable = true;
  combo.value = "Noto Sans";
  combo.options = {"Arimo", "Noto Sans", "Caladea"};
  combo.actions = {Action::Focus, Action::Activate, Action::Expand};
  auto bold = node("bold", Role::Checkbox, {398, 120, 50, 19}, "Bold");
  bold.focusable = bold.settable = true;
  bold.checked = Checked::On;
  bold.actions = {Action::Focus, Action::Activate};
  auto size = node("size", Role::Slider, {396, 143, 300, 23}, "Size");
  size.focusable = size.settable = true;
  size.maximum = 10;
  size.current = 5;
  size.value = "5";
  size.actions = {Action::Focus, Action::Increment, Action::Decrement};
  std::vector<Node> settings;
  settings.push_back(node("image-label", Role::Label, {148, 8, 244, 23}, "Image"));
  settings.push_back(field("image", {396, 8, 260, 23}, "/Hills.jpg"));
  settings.push_back(button("browse", {660, 8, 72, 23}, "Browse..."));
  settings.push_back(
      node("long-label", Role::Label, {148, 35, 244, 23}, "While locked, screen off after"));
  settings.push_back(button("change", {396, 35, 72, 23}, "Change"));
  settings.push_back(heading);
  settings.push_back(node("family-label", Role::Label, {148, 93, 244, 23}, "Family"));
  settings.push_back(combo);
  settings.push_back(bold);
  settings.push_back(size);
  for (int row = 0; row < rows; ++row) {
    auto y = 170 + 27 * static_cast<float>(row);
    settings.push_back(
        button("more-" + std::to_string(row), {396, y, 72, 23}, "More " + std::to_string(row)));
  }
  return container("window", Role::Column, {0, 0, 740, 440},
                   {pages(31, 2),
                    container("settings", Role::Scroll, {148, 8, 584, 400}, std::move(settings)),
                    button("reset", {148, 412, 116, 23}, "Restore")});
}

const Place *placeOf(const Laid &laid, std::string_view path) {
  auto found = std::ranges::find(laid.places, path, &Place::path);
  return found == laid.places.end() ? nullptr : &*found;
}

void canvases() {
  check(columnsOf("añ日") == 4 && columnsOf("e\xcc\x81") == 1, "text is as wide as its characters");
  check(wrapped("one two three", 7) == std::vector<std::string>{"one two", "three"} &&
            wrapped("abcdefgh", 3) == std::vector<std::string>{"abc", "def", "gh"} &&
            wrapped("a\nb", 9) == std::vector<std::string>{"a", "b"} &&
            wrapped("", 9) == std::vector<std::string>{""},
        "text breaks at spaces, line breaks and where it must");

  Canvas canvas(8, 2);
  canvas.put(0, 0, "日本語日本語", {}, 6);
  check(canvas.text(0) == "日本…", "text too long ends in an ellipsis");
  canvas.put(0, 1, "x", {}, 1);
  check(canvas.text(0) == " x本…", "writing over half a wide character blanks the other");
  canvas.put(1, 0, "a\033[31mb\nc", {}, 8);
  check(canvas.text(1) == "a [31mb…" || canvas.text(1) == "a [31mb",
        "what does not print is a space");
  check(canvas.drawn(1).find('\033') == std::string::npos, "no escape gets through");
  canvas.put(5, 0, "outside", {}, 7);
  canvas.put(0, -3, "outside", {}, 7);
  check(canvas.text(0).starts_with("side"), "text partly outside is cut");

  Canvas line(10, 1);
  line.style(0, 0, 10, {.field = true});
  line.put(0, 0, "a b", {.field = true}, 10);
  check(line.text(0) == "a b_______", "a field shows its extent in plain text");
}

void keys() {
  KeyReader reader;
  check(reader.read("\033[A\033[Z\tq\r") == std::vector<Key>{{Kind::Up, {}},
                                                             {Kind::BackTab, {}},
                                                             {Kind::Tab, {}},
                                                             {Kind::Text, "q"},
                                                             {Kind::Enter, {}}},
        "keys are read from their sequences");
  check(reader.read("\033").empty() && reader.waiting() && reader.read("[5").empty() &&
            reader.read("~") == std::vector<Key>{{Kind::PageUp, {}}} && !reader.waiting(),
        "a sequence is read over several reads");
  check(reader.read("\033").empty() && reader.expire() == std::vector<Key>{{Kind::Escape, {}}} &&
            !reader.waiting(),
        "an Escape alone is the key");
  check(reader.read("\xe6\x97").empty() &&
            reader.read("\xa5") == std::vector<Key>{{Kind::Text, "日"}},
        "a character is read over several reads");
  check(reader.read("\033[200~a\r\033[Ab").empty() && !reader.waiting() &&
            reader.read("\033[201~c") ==
                std::vector<Key>{{Kind::Paste, "a\r\033[Ab"}, {Kind::Text, "c"}},
        "what is pasted is not taken for keys");
  check(reader.read("\003\033[1;5C\033x") ==
            std::vector<Key>{{Kind::Control, "c"}, {Kind::Right, {}}},
        "a modified arrow is an arrow, and Alt with a letter nothing");
}

void layouts() {
  auto window = form();
  auto laid = lay(window, 100, 24, {});
  const auto &canvas = laid.canvas;
  auto image = find(canvas, "Image"), family = find(canvas, "Family"),
       hills = find(canvas, "/Hills.jpg"), noto = find(canvas, "Noto Sans"),
       fonts = find(canvas, "Fonts"), bold = find(canvas, "[x] Bold"),
       browse = find(canvas, "[Browse…]"), change = find(canvas, "[Change]"),
       locked = find(canvas, "While locked, screen off after"), slider = find(canvas, "[####");
  check(image.row == hills.row && hills.row == browse.row && family.row == noto.row &&
            locked.row == change.row,
        "what is beside something in the window is beside it here");
  check(image.column == family.column && image.column == fonts.column &&
            hills.column == noto.column && noto.column == change.column &&
            hills.column == slider.column && bold.column >= hills.column,
        "what lines up in the window lines up here");
  check(fonts.row == locked.row + 2 && family.row == fonts.row + 1,
        "a heading has a blank row above it");
  check(find(canvas, "› Page 2").row >= 0 && find(canvas, "Page 0").row == image.row,
        "the table is beside the form, with its row marked");
  check(find(canvas, "[Restore]").row > slider.row, "what is below a region is below it");

  // Narrower than its columns allow, everything is still there, one below the other.
  auto narrow = lay(window, 24, std::nullopt, {});
  for (auto *said : {"Image", "/Hills.jpg", "[Browse…]", "Noto Sans", "[Restore]", "Page 2"}) {
    check(find(narrow.canvas, said).row >= 0, "a narrow terminal shows every control");
  }
  for (const auto &line : linesOf(narrow.canvas)) {
    check(columnsOf(line) <= 24, "no row is wider than the terminal");
  }

  // A selected row out of view is scrolled to, as is a control in a region taller than the screen.
  window = form(60);
  window.children[0] = pages(31, 29);
  laid = lay(window, 100, 16, {.focus = "more-59", .typing = {}, .scrolled = {}});
  check(find(laid.canvas, "› Page 29").row >= 0 && find(laid.canvas, "[More 59]").row >= 0 &&
            find(laid.canvas, "Image").row < 0 && find(laid.canvas, "[Restore]").row >= 0,
        "what has the keyboard and what is selected are in view");
  const auto *place = placeOf(laid, "more-59");
  const auto *first = placeOf(laid, "image");
  check(place && place->shown && place->region == "settings" && first && !first->shown &&
            first->row < 0 && find(laid.canvas, "[More 59]") == At{place->row, place->column},
        "each control's place is where it is drawn, or would be");
  check(laid.canvas.height() == 16, "a window fits the screen's height");
  auto whole = lay(window, 100, std::nullopt, {});
  check(find(whole.canvas, "Image").row >= 0 && find(whole.canvas, "[More 59]").row >= 0,
        "without a height, a region shows all it holds");
}

View viewOf(Node window, int height = 24) {
  View view;
  view.open("Settings", {});
  view.show(std::move(window));
  (void)view.draw(100, height);
  return view;
}
std::vector<Request> press(View &view, std::string_view bytes) {
  KeyReader reader;
  std::vector<Request> requests;
  auto keys = reader.read(bytes);
  std::ranges::move(reader.expire(), std::back_inserter(keys));
  for (const auto &key : keys) {
    std::ranges::move(view.press(key), std::back_inserter(requests));
    (void)view.draw(100, 24);
  }
  return requests;
}
Request set(std::string path, std::string value) {
  return {.path = std::move(path), .action = {}, .value = std::move(value)};
}
Request act(std::string path, Action action, int times = 1) {
  return {.path = std::move(path), .action = action, .times = times, .value = {}};
}

void moving() {
  auto view = viewOf(form(60));
  check(view.focus() == "pages", "the first control has the keyboard");
  check(press(view, "\t\t").empty() && view.focus() == "browse", "Tab goes on");
  check(press(view, "\033[Z").empty() && view.focus() == "image", "Shift+Tab goes back");
  press(view, "\033[C");
  check(view.focus() == "browse", "Right goes to what is beside it");
  press(view, "\033[D\033[B");
  check(view.focus() == "change", "Down goes to what is below it");
  press(view, "\033[B\033[B\033[B\033[B\033[B");
  check(view.focus() == "more-1", "Down goes on through a region");
  press(view, "\033[F");
  check(view.focus() == "reset", "End goes to the last");
  press(view, "\t");
  check(view.focus() == "pages", "Tab goes around");

  // What had the keyboard went, so what took its place has it.
  press(view, "\033[Z");
  auto window = form();
  window.children.pop_back();
  view.show(std::move(window));
  (void)view.draw(100, 24);
  check(view.focus() == "size", "the keyboard stays near a control that went");

  auto focused = form();
  focused.children[1].children[1].focused = true;
  check(viewOf(focused).focus() == "image", "it starts where the window's keyboard is");
}

void acting() {
  auto view = viewOf(form());
  check(press(view, "\033[B") == std::vector{act("pages", Action::Increment)},
        "Down moves a table's selection");
  auto page = press(view, "\033[5~");
  check(page.size() == 1 && page[0].action == Action::Decrement && page[0].times > 10 &&
            page[0].times < 22,
        "Page Up moves it by what is in view");
  check(press(view, "\033[F") == std::vector{act("pages", Action::Increment, 31)},
        "End goes to a table's last row");
  check(press(view, "\r") == std::vector{act("pages", Action::Activate)}, "Enter opens a row");

  // Typing.
  press(view, "\t");
  check(press(view, "\r2").empty() && press(view, "\r") == std::vector{set("image", "/Hills.jpg2")},
        "typing adds to a field, and Enter sets it");
  check(press(view, "\rx\033").empty() && press(view, "\r\r").empty(),
        "Escape leaves a field as it was, and so does setting what it holds");
  check(press(view, "\r\025\033[200~a\nb\033[201~\033[D\177c\r") == std::vector{set("image", "cb")},
        "what is pasted loses its line breaks, and the caret moves");
  check(press(view, "\rq\t") == std::vector{set("image", "/Hills.jpgq")} &&
            view.focus() == "browse" && view.leaving() == View::Leaving::No,
        "Tab sets a field and goes on, and q is a letter while typing");
  check(press(view, "\r") == std::vector{act("browse", Action::Activate)} &&
            press(view, " ") == std::vector{act("browse", Action::Activate)},
        "Enter and Space press a button");

  auto window = form();
  auto &image = window.children[1].children[1];
  image.actions.push_back(Action::Activate);
  image.secret = true;
  image.value = "***";
  image.focused = true;
  auto secret = viewOf(window);
  press(secret, "\rpw");
  check(find(secret.draw(100, 24).canvas, "**__").row >= 0 &&
            find(secret.draw(100, 24).canvas, "pw").row < 0,
        "a secret is not shown as it is typed");
  check(press(secret, "\r") == std::vector{set("image", "pw"), act("image", Action::Activate)},
        "Enter runs a field's action after setting it");

  // A combo box's list.
  view = viewOf(form());
  press(view, "\t\t\t\t");
  check(view.focus() == "family" && press(view, "\r").empty(), "Enter opens a list");
  auto screen = view.draw(100, 24).canvas;
  check(find(screen, "Arimo").row >= 0 && find(screen, "Caladea").row > find(screen, "Arimo").row,
        "the list shows its choices");
  check(press(view, "\033[B\r") == std::vector{set("family", "Caladea")}, "Enter chooses");
  check(press(view, "\ra\r") == std::vector{set("family", "Arimo")}, "a letter finds a choice");
  check(press(view, "\r\033[A\033").empty() && find(view.draw(100, 24).canvas, "Arimo").row < 0,
        "Escape closes it");

  // Left and Right adjust a slider, and Enter takes a number.
  press(view, "\t\t");
  check(press(view, "\033[C\033[D") ==
            std::vector{act("size", Action::Increment), act("size", Action::Decrement)},
        "Left and Right move a slider");
  check(press(view, "\r\0257\r") == std::vector{set("size", "7")}, "a slider takes a number");

  check(press(view, "q").empty() && view.leaving() == View::Leaving::Window, "q leaves the window");
  view = viewOf(form());
  check(press(view, "\tz").empty() && view.leaving() == View::Leaving::No &&
            press(view, "q").empty() && view.leaving() == View::Leaving::Window,
        "q leaves from a field no one is typing in");
  auto quits = viewOf(form());
  check(find(quits.draw(100, 24).canvas, "q leaves") == At{0, 92} &&
            find(quits.draw(12, 24).canvas, "q leaves") == At{0, 4},
        "the first line says how to leave, however narrow");
  press(quits, "\t\r");
  check(find(quits.draw(100, 24).canvas, "q leaves").row < 0, "but not while q is typed");
  quits.open("Settings", {.quits = true});
  check(find(quits.draw(100, 24).canvas, "q quits").row == 0, "or that it ends the program");

  window = form();
  auto &spin = window.children[1].children[1];
  spin.role = Role::SpinBox;
  spin.value = "13";
  spin.focused = true;
  view = viewOf(window);
  check(press(view, "14\r") == std::vector{set("image", "14")} &&
            press(view, " \1775\r") == std::vector{set("image", "15")} &&
            press(view, "x").empty() && press(view, "\r").empty(),
        "typing replaces a number, and Space starts from it");
  view = viewOf(form());
  check(press(view, "\t\003").empty() && view.leaving() == View::Leaving::Program,
        "Ctrl+C leaves the program");
}

// Windows and terminals of every shape, which must neither fail nor draw outside the screen: a
// window's program can say anything of it.
void anything() {
  std::mt19937 random(20261226);
  auto upTo = [&](int most) {
    return static_cast<int>(random() % static_cast<uint32_t>(most + 1));
  };
  auto text = [&] {
    static constexpr std::string_view kPieces[] = {"word ", "日本",      "\033[2J", "\n", "é",
                                                   "\xff",  "e\xcc\x81", "123",     " ",  "…"};
    std::string made;
    for (int left = upTo(6); left > 0; --left) {
      made += kPieces[random() % std::size(kPieces)];
    }
    return made;
  };
  auto length = [&] {
    static constexpr float kOdd[] = {std::numeric_limits<float>::infinity(),
                                     std::numeric_limits<float>::quiet_NaN(), 1e30f, -1e30f};
    return upTo(40) ? static_cast<float>(upTo(900)) - 100 : kOdd[random() % std::size(kOdd)];
  };
  int counted = 0;
  auto make = [&](auto &&self, int depth) -> Node {
    auto made = node("n" + std::to_string(counted++), static_cast<Role>(upTo(24)),
                     {length(), length(), length(), length()}, text());
    made.enabled = upTo(3) > 0;
    made.focusable = made.enabled && upTo(1);
    made.settable = made.enabled && upTo(1);
    made.heading = upTo(5) == 0;
    made.value = text();
    made.minimum = length();
    made.maximum = length();
    made.current = length();
    for (int left = upTo(3); left > 0; --left) {
      made.options.push_back(text());
      made.actions.push_back(static_cast<Action>(upTo(5)));
    }
    if (upTo(4) == 0) {
      auto &table = made.table.emplace();
      for (int left = upTo(4); left > 0; --left) {
        table.columns.push_back({.key = text(), .title = text(), .alignEnd = upTo(1) == 1});
      }
      for (int left = upTo(20); left > 0; --left) {
        table.rows.push_back({.cells = {text(), text()},
                              .values = {},
                              .identity = {},
                              .depth = static_cast<unsigned>(random()),
                              .selected = upTo(4) == 0});
      }
      table.count = upTo(3) ? table.rows.size() : random();
      table.first = upTo(3) ? 0 : random();
    }
    for (int left = depth > 0 ? upTo(6) : 0; left > 0; --left) {
      made.children.push_back(self(self, depth - 1));
    }
    return made;
  };
  static constexpr std::string_view kKeys[] = {"\t",      "\033[Z", "\033[A", "\033[B", "\033[C",
                                               "\033[D",  "\r",     " ",      "x",      "\033[5~",
                                               "\033[6~", "\033[F", "\033[H", "\177",   "\033"};
  bool inside = true, clean = true;
  for (int round = 0; round < 400; ++round) {
    View view;
    view.open(text(), {.quits = upTo(1) == 1});
    for (int step = 0; step < 6; ++step) {
      if (step % 3 == 0) {
        view.show(make(make, 3));
      }
      auto width = 1 + upTo(120), height = 1 + upTo(40);
      auto screen = view.draw(width, height);
      inside = inside && screen.canvas.width() == width && screen.canvas.height() == height;
      for (int row = 0; row < height; ++row) {
        inside = inside && columnsOf(screen.canvas.text(row)) <= width;
        clean = clean && screen.canvas.text(row).find('\033') == std::string::npos;
      }
      KeyReader reader;
      auto keys = reader.read(kKeys[random() % std::size(kKeys)]);
      std::ranges::move(reader.expire(), std::back_inserter(keys));
      for (const auto &key : keys) {
        (void)view.press(key);
      }
    }
  }
  check(inside, "every window fits every screen");
  check(clean, "nothing a window says reaches the terminal as a sequence");
}
} // namespace

int main() {
  canvases();
  keys();
  layouts();
  moving();
  acting();
  anything();
  if (!failures) {
    printf("Windows are laid out as text.\n");
  }
  return failures ? 1 : 0;
}
