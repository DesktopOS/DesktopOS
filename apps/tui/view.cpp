/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui: a window at the keyboard
 *   Desktop Automation Utility
 **********************************************************/
#include "view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <text/utf8.h>
#include <text/width.h>

namespace desktop::tui {
namespace {

using description::Action;
using description::Node;
using description::Role;
using Kind = Key::Kind;

// The rows of the screen that are not the window's: its title, and the line that says things.
constexpr int kAround = 2;

const Node *find(const Node &node, const std::string &path) {
  if (node.path == path) {
    return &node;
  }
  for (const auto &child : node.children) {
    if (const auto *found = find(child, path)) {
      return found;
    }
  }
  return nullptr;
}

Request execute(std::string path, Action action, int times = 1) {
  return {.path = std::move(path), .action = action, .times = std::max(1, times)};
}
Request set(std::string path, std::string value) {
  return {.kind = Request::Kind::Set, .path = std::move(path), .value = std::move(value)};
}

const Node *focusedIn(const Node &node) {
  if (node.focused && usable(node)) {
    return &node;
  }
  for (const auto &child : node.children) {
    if (const auto *found = focusedIn(child)) {
      return found;
    }
  }
  return nullptr;
}

// Adds keys and what they do to the end of a line, the keys standing out.
void append(std::vector<Span> &line, const std::vector<Shortcut> &shortcuts) {
  for (const auto &[key, does] : shortcuts) {
    if (!line.empty()) {
      line.push_back({"  "});
    }
    line.push_back({key, {.bold = true}});
    line.push_back({" " + does, {.faint = true}});
  }
}

// What of some text a field can hold: no line break or other control character.
std::string typable(std::string_view text) {
  std::string result;
  for (size_t offset = 0; offset < text.size();) {
    auto start = offset;
    char32_t malformed = 0;
    auto character = text::next(text, offset, &malformed);
    if (!malformed && text::columns(character) >= 0) {
      result += text.substr(start, offset - start);
    }
  }
  return result;
}

// The byte a character before or after `at` starts at.
size_t before(const std::string &text, size_t at) {
  while (at > 0 && (static_cast<unsigned char>(text[--at]) & 0xc0) == 0x80) {
  }
  return at;
}
size_t after(const std::string &text, size_t at) {
  if (at < text.size()) {
    ++at;
  }
  while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xc0) == 0x80) {
    ++at;
  }
  return at;
}

std::string number(float value) {
  char text[32];
  std::snprintf(text, sizeof text, "%g", static_cast<double>(value));
  return text;
}

bool adjusted(const Node &node) {
  return node.role == Role::Slider || node.role == Role::SpinBox || node.role == Role::Tabs;
}

// What a number or a color can begin with, which starts typing one.
bool numeric(std::string_view text) {
  return text.size() == 1 && std::string_view("0123456789-.#").contains(text.front());
}

// Whether typing gives a control its value.
bool typed(const Node &node) {
  return node.settable && !multiline(node) &&
         (node.role == Role::TextField || node.role == Role::SpinBox || node.role == Role::Slider ||
          node.role == Role::ColorPicker);
}
} // namespace

void View::open(std::string title, Ways ways) {
  auto message = std::move(message_);
  *this = {};
  title_ = std::move(title);
  ways_ = ways;
  look_.pictures = true;
  message_ = std::move(message);
}

const Node *View::focused() const { return focus_.empty() ? nullptr : find(tree_, focus_); }

const Place *View::place() const {
  return index_ < places_.size() && places_[index_].path == focus_ ? &places_[index_] : nullptr;
}

void View::show(Node tree) {
  tree_ = std::move(tree);
  answered_.clear();
  std::erase_if(look_.given, [this](const auto &each) {
    const auto *node = find(tree_, each.first);
    return !node || !node->image;
  });
  const auto *node = focused();
  if (look_.column && (!node || !node->table || !node->table->sorts ||
                       *look_.column >= node->table->columns.size())) {
    look_.column.reset();
  }
  if (focus_.empty()) {
    // At first, what has the keyboard in the window.
    const auto *there = focusedIn(tree_);
    focus_ = there ? there->path : std::string();
  } else if (!node || !usable(*node)) {
    look_.typing.reset();
    list_.reset();
  } else if (list_ && (node->options.empty() || node->role != Role::ComboBox)) {
    list_.reset();
  } else if (list_) {
    list_->chosen = std::min(list_->chosen, node->options.size() - 1);
  }
}

// Keeps the keyboard on a control that is there: the one it was on, or what took its place.
void View::refocus() {
  auto found = std::ranges::find(places_, focus_, &Place::path);
  if (found != places_.end()) {
    index_ = static_cast<size_t>(found - places_.begin());
    return;
  }
  index_ = places_.empty() ? 0 : std::min(index_, places_.size() - 1);
  focus_ = places_.empty() ? std::string() : places_[index_].path;
}

View::Rows View::wanted(const Node &node, int height) const {
  auto count = node.table ? node.table->count : node.lines ? node.lines->count : 0;
  // What is shown is within a screen of the selected row, or of where it is scrolled to, which for
  // a text is at first where its caret is.
  auto screen = static_cast<uint64_t>(std::max(1, height));
  uint64_t from = 0;
  if (auto selected = selectedRow(node)) {
    from = static_cast<uint64_t>(*selected);
  } else if (auto found = look_.scrolled.find(node.path); found != look_.scrolled.end()) {
    from = static_cast<uint64_t>(std::max(0, found->second));
  } else if (node.lines && node.current > 0) {
    from = static_cast<uint64_t>(std::min(node.current, 1e9f));
  }
  auto first = from > screen ? from - screen : 0;
  return {std::min(first, count), 3 * screen};
}

std::optional<Want> View::want() const {
  auto lacks = [this](const Want &want) { return !std::ranges::contains(answered_, want); };
  auto found = std::ranges::find_if(wants_, lacks);
  return found == wants_.end() ? std::nullopt : std::optional(*found);
}

void View::give(const Want &want, description::Lines lines) {
  answered_.push_back(want);
  auto *node = const_cast<Node *>(find(tree_, want.path));
  if (node && node->lines && !lines.lines.empty()) {
    node->lines = std::move(lines);
  }
}

void View::give(const Want &want, description::Pixels pixels) {
  answered_.push_back(want);
  if (!pixels.bytes.empty()) {
    look_.given[want.path] = {want, std::move(pixels)};
  }
}

void View::step(int by) {
  if (places_.empty()) {
    return;
  }
  auto count = static_cast<int>(places_.size());
  index_ = static_cast<size_t>((static_cast<int>(index_) + by + count) % count);
  focus_ = places_[index_].path;
}

// Moves the keyboard to the nearest control in a direction. One in the same scroll region goes
// before any other, since the rest of the region is out of view and not where it seems to be; of
// the others, only what is in view counts.
bool View::move(Kind direction) {
  const auto *from = place();
  if (!from) {
    return false;
  }
  auto vertical = direction == Kind::Up || direction == Kind::Down;
  auto forward = direction == Kind::Down || direction == Kind::Right;
  // How far apart two spans are, zero where they overlap.
  auto apart = [](int a, int aLength, int b, int bLength) {
    return std::max({0, b - (a + aLength - 1), a - (b + bLength - 1)});
  };
  for (auto within : {true, false}) {
    std::optional<std::pair<int, int>> nearest;
    size_t chosen = index_;
    for (size_t index = 0; index < places_.size(); ++index) {
      const auto &to = places_[index];
      if (index == index_ || (to.region == from->region) != within || (!within && !to.shown)) {
        continue;
      }
      auto rows = apart(from->row, from->height, to.row, to.height);
      auto columns = apart(from->column, from->width, to.column, to.width);
      auto ahead = vertical  ? forward ? to.row > from->row : to.row < from->row
                   : forward ? to.column > from->column
                             : to.column < from->column;
      auto along = vertical ? rows : columns, across = vertical ? columns : rows;
      // Left and Right stay on the row.
      if (!ahead || along == 0 || (!vertical && across > 0)) {
        continue;
      }
      std::pair<int, int> distance{along, across};
      if (!nearest || distance < *nearest) {
        nearest = distance;
        chosen = index;
      }
    }
    if (nearest) {
      index_ = chosen;
      focus_ = places_[index_].path;
      return true;
    }
  }
  return false;
}

// Starts typing into a control, with the caret after `text`.
void View::type(const Node &node, std::string text) {
  auto caret = text.size();
  look_.typing = Typing{std::move(text), caret, node.secret};
}

std::vector<Request> View::activate(const Node &node) {
  if (node.role == Role::ComboBox && !node.options.empty()) {
    auto found = std::ranges::find(node.options, node.value);
    list_ =
        List{found == node.options.end() ? 0 : static_cast<size_t>(found - node.options.begin())};
    return {};
  }
  if (typed(node)) {
    type(node, node.secret ? std::string() : node.value);
    return {};
  }
  if (node.takes(Action::Activate)) {
    return {execute(node.path, Action::Activate)};
  }
  if (multiline(node)) {
    say("The text can be edited only in the window.");
  }
  return {};
}

std::vector<Request> View::pressTyping(const Key &key) {
  auto &[text, caret, secret] = *look_.typing;
  switch (key.kind) {
  case Kind::Text:
  case Kind::Paste: {
    auto added = typable(key.text);
    text.insert(caret, added);
    caret += added.size();
    return {};
  }
  case Kind::Backspace: {
    auto from = before(text, caret);
    text.erase(from, caret - from);
    caret = from;
    return {};
  }
  case Kind::Delete:
    text.erase(caret, after(text, caret) - caret);
    return {};
  case Kind::Left:
    caret = before(text, caret);
    return {};
  case Kind::Right:
    caret = after(text, caret);
    return {};
  case Kind::Home:
    caret = 0;
    return {};
  case Kind::End:
    caret = text.size();
    return {};
  case Kind::Control:
    if (key.text == "u") {
      text.clear();
      caret = 0;
    }
    return {};
  case Kind::Escape:
    look_.typing.reset();
    return {};
  default:
    break;
  }
  // Enter, and any key that leaves the field, gives the window what was typed; Enter then does what
  // it does there.
  std::vector<Request> requests;
  const auto *node = focused();
  if (node && (text != node->value || node->secret)) {
    requests.push_back(set(focus_, text));
  }
  if (node && key.kind == Kind::Enter && node->role == Role::TextField &&
      node->takes(Action::Activate)) {
    requests.push_back(execute(focus_, Action::Activate));
  }
  look_.typing.reset();
  if (key.kind == Kind::Tab || key.kind == Kind::BackTab) {
    step(key.kind == Kind::Tab ? 1 : -1);
  } else if (key.kind == Kind::Up || key.kind == Kind::Down) {
    move(key.kind);
  }
  return requests;
}

std::vector<Request> View::pressList(const Key &key) {
  const auto *node = focused();
  if (!node || node->options.empty()) {
    list_.reset();
    return {};
  }
  auto &chosen = list_->chosen;
  auto last = node->options.size() - 1;
  switch (key.kind) {
  case Kind::Up:
    chosen = chosen > 0 ? chosen - 1 : 0;
    return {};
  case Kind::Down:
    chosen = std::min(chosen + 1, last);
    return {};
  case Kind::PageUp:
    chosen = chosen > 10 ? chosen - 10 : 0;
    return {};
  case Kind::PageDown:
    chosen = std::min(chosen + 10, last);
    return {};
  case Kind::Home:
    chosen = 0;
    return {};
  case Kind::End:
    chosen = last;
    return {};
  case Kind::Text:
    if (key.text != " ") {
      // The next choice that begins with it, going around.
      for (size_t step = 1; step <= node->options.size(); ++step) {
        auto index = (chosen + step) % node->options.size();
        const auto &option = node->options[index];
        if (!option.empty() && (option.front() | 0x20) == (key.text.front() | 0x20)) {
          chosen = index;
          break;
        }
      }
      return {};
    }
    break;
  case Kind::Enter:
    break;
  default:
    list_.reset();
    return {};
  }
  auto choice = node->options[chosen];
  list_.reset();
  if (choice == node->value) {
    return {};
  }
  return {set(focus_, choice)};
}

// Keys while a table's column is being chosen to sort by.
std::vector<Request> View::pressHeader(const Key &key) {
  const auto &table = *focused()->table;
  auto &column = *look_.column;
  auto last = table.columns.size() - 1;
  switch (key.kind) {
  case Kind::Left:
    column = column > 0 ? column - 1 : 0;
    return {};
  case Kind::Right:
    column = std::min(column + 1, last);
    return {};
  case Kind::Home:
    column = 0;
    return {};
  case Kind::End:
    column = last;
    return {};
  case Kind::Text:
    if (key.text != " ") {
      break;
    }
    [[fallthrough]];
  case Kind::Enter: {
    // As a press on the header does: the column it is sorted by turns around, and one of numbers
    // begins with the largest.
    const auto &chosen = table.columns[column];
    auto again = table.order.column == chosen.key;
    return {{.kind = Request::Kind::Sort,
             .path = focus_,
             .order = {chosen.key, again ? !table.order.descending : chosen.numeric}}};
  }
  default:
    break;
  }
  // Any other key is done with it, and Escape and s are only that.
  look_.column.reset();
  auto done = key.kind == Kind::Escape || (key.kind == Kind::Text && key.text == "s");
  return done ? std::vector<Request>{} : press(key);
}

// Right shows the rows beneath an outline's selected one, or goes to the first of them, and Left
// hides them, or goes to the row it is beneath.
std::vector<Request> View::pressOutline(const Node &node, bool right) const {
  const auto &table = *node.table;
  auto selected = selectedRow(node);
  auto index = selected ? static_cast<uint64_t>(*selected) - table.first : table.rows.size();
  if (index >= table.rows.size()) {
    return {};
  }
  const auto &row = table.rows[index];
  using description::Disclosure;
  if (right) {
    if (row.disclosure == Disclosure::Closed) {
      return {execute(node.path, Action::Expand)};
    }
    if (index + 1 < table.rows.size() && table.rows[index + 1].depth > row.depth) {
      return {execute(node.path, Action::Increment)};
    }
    return {};
  }
  if (row.disclosure == Disclosure::Open) {
    return {execute(node.path, Action::Collapse)};
  }
  for (auto above = index; row.depth > 0 && above-- > 0;) {
    if (table.rows[above].depth < row.depth) {
      return {execute(node.path, Action::Decrement, static_cast<int>(index - above))};
    }
  }
  return {};
}

std::vector<Request> View::press(const Key &key) {
  message_.clear();
  if (key.kind == Kind::Control && key.text == "c") {
    leaving_ = Leaving::Program;
    return {};
  }
  if (list_) {
    return pressList(key);
  }
  if (look_.typing) {
    return pressTyping(key);
  }
  if (look_.column) {
    return pressHeader(key);
  }

  const auto *node = focused();
  auto ask = [&](Action action, int times = 1) {
    return std::vector<Request>{execute(focus_, action, times)};
  };
  auto rows = rows_.contains(focus_) ? std::max(1, rows_.at(focus_) - 1) : 10;
  auto table = node && node->role == Role::Table && node->table && node->table->count > 0;
  auto text = node && multiline(*node);
  switch (key.kind) {
  case Kind::Tab:
    step(1);
    return {};
  case Kind::BackTab:
    step(-1);
    return {};
  case Kind::Up:
  case Kind::Down:
    if (table) {
      return ask(key.kind == Kind::Down ? Action::Increment : Action::Decrement);
    }
    if (text) {
      look_.scrolled[focus_] += key.kind == Kind::Down ? 1 : -1;
      return {};
    }
    move(key.kind);
    return {};
  case Kind::PageUp:
  case Kind::PageDown: {
    auto on = key.kind == Kind::PageDown;
    if (table) {
      return ask(on ? Action::Increment : Action::Decrement, rows);
    }
    if (text) {
      look_.scrolled[focus_] += on ? rows : -rows;
      return {};
    }
    const auto *from = place();
    auto start = from ? from->row : 0;
    while (move(on ? Kind::Down : Kind::Up) && place() && std::abs(place()->row - start) < rows) {
    }
    return {};
  }
  case Kind::Home:
  case Kind::End:
    if (table) {
      return ask(key.kind == Kind::End ? Action::Increment : Action::Decrement,
                 static_cast<int>(std::min<uint64_t>(node->table->count, 1 << 20)));
    }
    if (text) {
      look_.scrolled[focus_] = key.kind == Kind::End ? 1 << 20 : 0;
    } else if (!places_.empty()) {
      index_ = key.kind == Kind::End ? places_.size() - 1 : 0;
      focus_ = places_[index_].path;
    }
    return {};
  case Kind::Left:
  case Kind::Right:
    if (node && adjusted(*node)) {
      return ask(key.kind == Kind::Right ? Action::Increment : Action::Decrement);
    }
    if (table && node->takes(Action::Expand)) {
      return pressOutline(*node, key.kind == Kind::Right);
    }
    move(key.kind);
    return {};
  case Kind::Enter:
    return node ? activate(*node) : std::vector<Request>{};
  case Kind::Text:
    if (key.text == " ") {
      return node ? activate(*node) : std::vector<Request>{};
    }
    // Letters are the program's own until Enter starts typing, so `q` leaves a window whatever has
    // the keyboard.
    if (key.text == "q") {
      leaving_ = Leaving::Window;
    } else if (real() && (key.text == "h" || key.text == "v" || key.text == "x")) {
      return {{.kind = key.text == "h"   ? Request::Kind::Hide
                       : key.text == "v" ? Request::Kind::Visit
                                         : Request::Kind::Close,
               .path = focus_}};
    } else if (key.text == "s" && table && node->table->sorts) {
      auto sorted = std::ranges::find(node->table->columns, node->table->order.column,
                                      &description::Column::key);
      look_.column = sorted == node->table->columns.end()
                         ? 0
                         : static_cast<size_t>(sorted - node->table->columns.begin());
    } else if (node && typed(*node)) {
      if (node->role != Role::TextField && numeric(key.text)) {
        // In place of the number it holds.
        type(*node, {});
        return pressTyping(key);
      }
      say("Press Enter to type.");
    }
    return {};
  case Kind::Paste:
    if (node && typed(*node)) {
      // Added to what a field holds, and in place of a number or a secret.
      type(*node, node->role == Role::TextField && !node->secret ? node->value : std::string());
      return pressTyping(key);
    }
    return {};
  case Kind::Escape:
    return ways_.closes ? std::vector<Request>{{.kind = Request::Kind::Dismiss}}
                        : std::vector<Request>{};
  default:
    return {};
  }
}

// What the last line says of the control with the keyboard: what its keys do while it is being
// changed, or what it holds that its drawing does not say, and its tooltip.
std::vector<Span> View::hint() const {
  if (!message_.empty()) {
    return {{message_}};
  }
  std::vector<Span> line;
  if (list_) {
    append(line, {{"Enter", "Choose"}, {"Esc", "Close"}});
    return line;
  }
  if (look_.typing) {
    append(line, {{"Enter", "Set"}, {"Esc", "Cancel"}});
    return line;
  }
  if (look_.column) {
    append(line, {{"Left/Right", "Choose column"}, {"Enter", "Sort"}, {"Esc", "Back"}});
    return line;
  }
  const auto *node = focused();
  if (!node) {
    return line;
  }
  std::string said;
  switch (node->role) {
  case Role::Slider:
  case Role::SpinBox:
    said = (node->name.empty() ? "" : node->name + ": ") + node->value + " (" +
           number(node->minimum) + " to " + number(node->maximum) + ")";
    break;
  case Role::ColorPicker:
    said = node->value;
    break;
  case Role::Table:
    if (auto selected = selectedRow(*node)) {
      said = "Row " + std::to_string(*selected + 1) + " of " + std::to_string(node->table->count);
    } else if (node->table) {
      said = std::to_string(node->table->count) + (node->table->count == 1 ? " row" : " rows");
    }
    break;
  case Role::TextField:
    if (multiline(*node)) {
      auto top = look_.scrolled.find(focus_);
      said = "Line " + std::to_string(top == look_.scrolled.end() ? 1 : top->second + 1) + " of " +
             std::to_string(node->lines->count);
    }
    break;
  default:
    break;
  }
  if (!said.empty()) {
    line.push_back({said});
  }
  if (node->role == Role::Table && node->table && node->table->sorts && node->table->count > 0) {
    append(line, {{"s", "Sort"}});
  }
  if (!node->description.empty() && node->description != node->name) {
    line.push_back({(line.empty() ? "" : "  ") + node->description});
  }
  return line;
}

const View::Real *View::real() const {
  auto found = std::ranges::find_if(
      real_, [this](const Real &real) { return real.on.empty() || real.on == focus_; });
  return found == real_.end() ? nullptr : &*found;
}

// The keys the first line gives, the way out of the window last.
std::vector<Shortcut> View::keys() const {
  std::vector<Shortcut> keys = {{"Tab", "Move"}, {"Enter", "Use"}};
  if (list_ || look_.typing) {
    // Letters are typed.
    keys.push_back({"Ctrl+C", "Quit"});
    return keys;
  }
  if (const auto *window = real()) {
    keys.push_back({"h", window->hidden ? "Unhide" : "Hide"});
    keys.push_back({"v", "View"});
    keys.push_back({"x", "Close"});
  }
  if (ways_.closes) {
    keys.push_back({"Esc", "Cancel"});
  }
  keys.push_back({"q", ways_.quits ? "Quit" : "Back"});
  return keys;
}

// Draws the open list in a box below its combo box, or above it where there is more room.
void View::drawList(Canvas &canvas, int top, int bottom) const {
  const auto *node = focused();
  const auto *at = place();
  constexpr int kNarrowest = 5; // Its sides, the space inside them and a character.
  if (!node || !at || canvas.width() < kNarrowest) {
    return;
  }
  auto count = static_cast<int>(node->options.size());
  int width = at->width;
  for (const auto &option : node->options) {
    width = std::max(width, columnsOf(option) + 4);
  }
  width = std::min(width, canvas.width());
  auto row = top + at->row;
  auto under = bottom - row - 1, over = row - top;
  auto above = under < count + 2 && over > under;
  auto rows = std::min(count, (above ? over : under) - 2);
  if (rows < 1) {
    // No room beside it, so over it.
    rows = std::min(count, bottom - top - 2);
    row = top - 1;
    above = false;
  }
  if (rows < 1) {
    return;
  }
  auto first = std::clamp(static_cast<int>(list_->chosen) - rows / 2, 0, count - rows);
  auto column = std::clamp(at->column, 0, canvas.width() - width);
  auto from = above ? row - rows - 2 : row + 1;
  std::string rule;
  for (int each = 0; each < width - 2; ++each) {
    rule += "─";
  }
  canvas.put(from, column, "┌" + rule + "┐", {}, width);
  for (int each = 0; each < rows; ++each) {
    auto index = static_cast<size_t>(first + each);
    Style style{.reverse = index == list_->chosen};
    canvas.put(from + 1 + each, column, "│", {}, 1);
    canvas.put(from + 1 + each, column + 1, std::string(static_cast<size_t>(width - 2), ' '), style,
               width - 2);
    canvas.put(from + 1 + each, column + 2, node->options[index], style, width - 4);
    canvas.put(from + 1 + each, column + width - 1,
               (each == 0 && first > 0)                     ? "▴"
               : (each == rows - 1 && first + rows < count) ? "▾"
                                                            : "│",
               {}, 1);
  }
  canvas.put(from + rows + 1, column, "└" + rule + "┘", {}, width);
}

View::Screen View::draw(int width, int height) {
  auto around = height > 4 ? kAround : 0;
  auto top = around ? 1 : 0;
  auto inside = std::max(1, height - around);
  look_.focus = focus_;
  auto laid = lay(tree_, width, inside, look_);
  places_ = std::move(laid.places);
  auto had = focus_;
  refocus();
  if (focus_ != had) {
    // The control is not there any more, so what took its place is shown with the keyboard.
    look_.focus = focus_;
    laid = lay(tree_, width, inside, look_);
    places_ = std::move(laid.places);
  }
  look_.scrolled = std::move(laid.scrolled);
  rows_ = std::move(laid.rows);
  wants_ = std::move(laid.wants);

  Screen screen{Canvas(width, height), {}};
  screen.canvas.paint(laid.canvas, 0, inside, top, 0);
  if (laid.caret) {
    screen.caret = {top + laid.caret->first, laid.caret->second};
  }
  if (around) {
    // As many keys as there is room for beside the title, and the way out whatever that is cut to.
    std::vector<Span> said;
    for (auto shown = keys(); !shown.empty(); shown.erase(shown.begin())) {
      said.clear();
      append(said, shown);
      if (columnsOf(title_) + 2 + columnsOf(said) <= width) {
        break;
      }
    }
    screen.canvas.put(0, 0, title_, {.bold = true}, std::max(0, width - columnsOf(said) - 2));
    screen.canvas.put(0, width - columnsOf(said), said, columnsOf(said));
    screen.canvas.put(height - 1, 0, hint(), width);
  }
  if (list_) {
    drawList(screen.canvas, top, top + inside);
  }
  return screen;
}
} // namespace desktop::tui
