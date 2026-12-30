/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The emoji picker's surface
 *   Desktop Shell
 **********************************************************/
#include "picker.h"
#include "emoji_table.h"

#include <algorithm>
#include <base/log.h>
#include <cmath>
#include <drawing/text.h>
#include <keyboard.capnp.h>
#include <map>
#include <settings/state.h>
#include <sys/stat.h>
#include <ui/control.h>
#include <ui/keys.h>
#include <ui/launcher/rows.h>
#include <utility>
#include <vector>
#include <window/geometry.h>

namespace desktop::shell::emoji {
namespace {

// In logical units: a cell of the grid and the emoji in it, a group's button and the emoji on it,
// the lines shown where there is room, a heading before the text grows, and the spaces between.
constexpr size_t kColumns = 13;
constexpr float kCell = 38;
constexpr uint32_t kCellEmoji = 24;
constexpr float kGroup = 30;
constexpr uint32_t kGroupEmoji = 16;
constexpr float kLines = 8;
constexpr float kHeading = 24;
constexpr float kField = 22;
constexpr float kFooter = 18;
constexpr float kGap = 6;
constexpr float kBarGap = 4;

// The emoji on the button of each group in the table's order, after the recent emoji's.
constexpr std::string_view kRecentPicture = "🕘";
constexpr std::string_view kGroupPictures[] = {"😀", "👋", "🐻", "🍔", "🚗",
                                               "⚽", "💡", "🔣", "🏁"};

} // namespace

class Glyphs {
public:
  // The emoji font at an em of `size` logical units, or null if it is not installed.
  drawing::Text *at(uint32_t size, float scale) {
    auto pixels = static_cast<float>(size) * scale;
    auto &text = sizes_[pixels];
    if (!text) {
      text = drawing::Text::open("Noto Color Emoji", false, pixels);
    }
    return text.get();
  }

private:
  std::map<float, std::unique_ptr<drawing::Text>> sizes_;
};

namespace {

// An emoji on a button that takes no focus from the search field: in the grid, a group's, or the
// skin tone's. On the selection's color while selected, and `latched` under the pointer.
class EmojiControl : public ui::Control {
public:
  struct Look {
    std::string text;
    uint32_t size = kCellEmoji;
    bool selected = false;
  };

  EmojiControl(std::shared_ptr<Glyphs> glyphs, Look look, std::function<bool()> pointed = nullptr)
      : glyphs_(std::move(glyphs)), look_(std::move(look)), pointed_(std::move(pointed)) {}

  ui::Role role() const override { return ui::Role::Button; }
  bool focusable() const override { return false; }
  ui::Semantics semantics(const ui::Tree &tree, const ui::Node &node) const override {
    auto result = ui::Control::semantics(tree, node);
    if (result.enabled) {
      result.actions = {ui::Act::Activate};
    }
    return result;
  }
  bool act(ui::Tree &tree, ui::Node &node, ui::Act act) const override {
    if (act != ui::Act::Activate || !enabled(node.element)) {
      return false;
    }
    activate(tree, node);
    return true;
  }
  bool moved(ui::Tree &, ui::Node &, float, float) const override { return pointed_ && pointed_(); }

  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    if (look_.selected) {
      p.box(b, p.colors.selection);
    } else if (shown.pointed) {
      p.box(b, p.colors.latched);
    }
    auto *text = glyphs_->at(look_.size, p.scale());
    if (!text) {
      return;
    }
    // Centered in pixels, by its advance across and by the font's box down.
    SkAutoCanvasRestore restore(&p.canvas, true);
    p.canvas.scale(1 / p.scale(), 1 / p.scale());
    const auto &metrics = text->metrics();
    auto across =
        (b.x + b.width / 2) * p.scale() - static_cast<float>(text->measure(look_.text)) / 2;
    auto down =
        (b.y + b.height / 2) * p.scale() + static_cast<float>(metrics.ascent - metrics.descent) / 2;
    text->draw(p.canvas, look_.text, static_cast<int32_t>(std::lround(across)),
               static_cast<int32_t>(std::lround(down)), drawing::opaque(p.colors.text));
  }

private:
  std::shared_ptr<Glyphs> glyphs_;
  Look look_;
  std::function<bool()> pointed_;
};

// The grid's lines in view, the first of them starting `above` units over its top. It takes the
// wheel for everything in it, headings and the blank ends of lines among them, so scrolling goes on
// whatever comes under the pointer.
class LinesControl : public ui::Control {
public:
  LinesControl(float above, std::function<bool(float)> wheel)
      : above_(above), wheel_(std::move(wheel)) {}

  ui::Role role() const override { return ui::Role::Column; }
  bool enabled(const ui::Element &element) const override { return element.enabled; }
  bool focusable() const override { return false; }
  bool hits(const ui::Tree &, const ui::Node &, float, float) const override { return false; }
  bool accepts(const ui::Element &) const override { return true; }
  void arrange(ui::Tree &tree, ui::Node &node) const override {
    auto y = node.bounds.y - above_;
    for (auto &child : node.children) {
      auto height = tree.preferred(child, node.bounds.width).height;
      tree.place(child, {node.bounds.x, y, node.bounds.width, height}, node.clip);
      y += height;
    }
  }
  std::optional<bool> wheel(ui::Tree &, ui::Node &, float distance) const override {
    return wheel_(distance);
  }
  void paint(ui::Painter &p, const ui::Tree &tree, const ui::Node &node,
             const ui::Shown &) const override {
    for (const auto &child : node.children) {
      p.node(tree, child);
    }
  }

private:
  float above_;
  std::function<bool(float)> wheel_;
};

ui::Element button(std::string key, std::string name, float size, ui::Action action,
                   std::shared_ptr<const EmojiControl> control) {
  ui::Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.width = size;
  element.height = size;
  element.action = std::move(action);
  element.control = std::move(control);
  return element;
}

} // namespace

Panel::Panel(std::string state, Hooks hooks)
    : state_(std::move(state)), hooks_(std::move(hooks)), glyphs_(std::make_shared<Glyphs>()) {}
Panel::~Panel() = default;

void Panel::open() {
  if (!picker_) {
    picker_.emplace(Table::read(kTable), kColumns);
  }
  load();
  picker_->reset();
  query_.set("");
  offset_ = 0;
  reveal_ = false;
  pointed_.reset();
  leftShift_ = rightShift_ = false;
}

float Panel::width() const {
  return kColumns * kCell + kBarGap + ui::launcher::ScrollBarControl::kWidth + 2 * kPadding;
}

// What the field, the groups' buttons and the footer take, with the spaces between them.
float Panel::height() const {
  return 2 * kPadding + kField + growth_ + kGap + kGroup + kGap + kLines * kCell + kGap + kFooter +
         growth_;
}

float Panel::room() const {
  auto rest = height() - kLines * kCell;
  return granted_ > 0 ? std::max(kCell, granted_ - rest) : kLines * kCell;
}

float Panel::lineHeight(size_t line) const {
  return picker_->lines()[line].count ? kCell : kHeading + growth_;
}

float Panel::topOf(size_t line) const {
  float top = 0;
  for (size_t index = 0; index < line; ++index) {
    top += lineHeight(index);
  }
  return top;
}

size_t Panel::lineAt(float offset) const {
  size_t line = 0;
  for (auto bottom = 0.0f; line + 1 < picker_->lines().size(); ++line) {
    bottom += lineHeight(line);
    if (bottom > offset) {
      break;
    }
  }
  return line;
}

float Panel::mostOffset() const { return std::max(0.0f, topOf(picker_->lines().size()) - room()); }

ui::Element Panel::content(float granted) {
  granted_ = granted;
  if (picker_->type(query_.get())) {
    offset_ = 0;
    reveal_ = true;
    pointed_.reset();
  }
  if (std::exchange(reveal_, false)) {
    reveal();
  }
  offset_ = std::min(offset_, mostOffset());

  auto field =
      ui::field("search", "Search Emoji", query_.bind(), {.compact = true, .maxLength = 64});
  field.width = ui::fill();
  return ui::column("emoji", {std::move(field), groups(), grid(), footer()}, {.gap = kGap});
}

// A button for the recent emoji, if there are any, and for each group, the one the first line shown
// is under marked; and the skin tone's, at the end.
ui::Element Panel::groups() {
  const auto &headings = picker_->headings();
  auto shown = picker_->lines().empty() ? std::nullopt : picker_->headingOf(lineAt(offset_));
  // While searching there are no headings, and a button goes back to everything.
  auto recent = picker_->recentFirst();
  auto names = picker_->table().groups;
  std::vector<ui::Element> buttons;
  for (size_t index = 0; index < names.size() + (recent ? 1 : 0); ++index) {
    auto first = recent && index == 0;
    auto group = index - (recent ? 1 : 0);
    auto name = first ? std::string_view("Recent") : names[group].name;
    auto picture = first                               ? kRecentPicture
                   : group < std::size(kGroupPictures) ? kGroupPictures[group]
                                                       : std::string_view("❔");
    EmojiControl::Look look{std::string(picture), kGroupEmoji, !headings.empty() && shown == index};
    buttons.push_back(button("group-" + std::to_string(index), std::string(name), kGroup,
                             {lifetime_.token(), [this, index] { show(index); }},
                             std::make_shared<const EmojiControl>(glyphs_, std::move(look))));
  }
  buttons.push_back(ui::spacer("space"));
  EmojiControl::Look hand{"✋" + std::string(kTones[picker_->tone()]), kGroupEmoji, false};
  buttons.push_back(button("tone", "Skin Tone", kGroup, {lifetime_.token(), [this] { nextTone(); }},
                           std::make_shared<const EmojiControl>(glyphs_, std::move(hand))));
  auto row = ui::row("groups", std::move(buttons), {.gap = 0});
  row.height = kGroup;
  return row;
}

ui::Element Panel::grid() {
  const auto &lines = picker_->lines();
  auto room = this->room();
  auto wheel = [this, token = lifetime_.token()](float distance) {
    auto live = token.lock();
    return live && *live && scrollTo(offset_ + distance);
  };

  // Every line with any of it in the room.
  std::vector<ui::Element> children;
  auto first = lineAt(offset_);
  auto above = offset_ - topOf(first);
  for (auto [index, top] = std::pair(first, -above); index < lines.size() && top < room; ++index) {
    top += lineHeight(index);
    const auto &line = lines[index];
    auto key = "line-" + std::to_string(index);
    if (!line.count) {
      auto heading =
          ui::label(std::move(key), std::string(line.heading), ui::LabelStyle::Secondary);
      heading.height = kHeading + growth_;
      children.push_back(std::move(heading));
      continue;
    }
    std::vector<ui::Element> cells;
    for (auto place = line.first; place < line.first + line.count; ++place) {
      const auto &emoji = picker_->at(place);
      EmojiControl::Look look{emoji.with(picker_->tone()), kCellEmoji,
                              place == picker_->selected()};
      auto pointed = [this, place, token = lifetime_.token()] {
        auto live = token.lock();
        if (!live || !*live || pointed_ == place) {
          return false;
        }
        pointed_ = place;
        if (hooks_.invalidate) {
          hooks_.invalidate();
        }
        return true;
      };
      auto chosen = [this, place] {
        picker_->select(place);
        insert();
      };
      cells.push_back(button(
          "place-" + std::to_string(place), std::string(emoji.name), kCell,
          {lifetime_.token(), std::move(chosen)},
          std::make_shared<const EmojiControl>(glyphs_, std::move(look), std::move(pointed))));
    }
    auto row = ui::row(std::move(key), std::move(cells), {.gap = 0});
    row.height = kCell;
    children.push_back(std::move(row));
  }
  if (lines.empty()) {
    auto empty = ui::label("empty", "Nothing here", ui::LabelStyle::Secondary);
    empty.height = kHeading + growth_;
    children.push_back(std::move(empty));
  }
  ui::Element list;
  list.key = "lines";
  list.children = std::move(children);
  list.width = ui::fill();
  list.height = room;
  list.control = std::make_shared<const LinesControl>(above, wheel);

  std::vector<ui::Element> beside;
  beside.push_back(std::move(list));
  if (auto content = topOf(lines.size()); content > room) {
    auto to = [this, token = lifetime_.token()](float wanted) {
      if (auto live = token.lock(); live && *live) {
        scrollTo(wanted);
      }
    };
    beside.push_back(ui::launcher::scrollBar(
        "scroll", {.content = content, .shown = room, .offset = offset_}, std::move(to), wheel));
  }
  auto grid = ui::row("grid", std::move(beside), {.gap = kBarGap});
  grid.height = room;
  return grid;
}

// The name of the emoji under the pointer or selected.
ui::Element Panel::footer() {
  auto place = pointed_ && *pointed_ < picker_->count() ? *pointed_ : picker_->selected();
  std::string name(picker_->count() ? picker_->at(place).name : std::string_view());
  auto shown = ui::label("name", std::move(name), ui::LabelStyle::Secondary);
  shown.width = ui::fill();
  shown.height = kFooter + growth_;
  return shown;
}

void Panel::changed() {
  if (hooks_.invalidate) {
    hooks_.invalidate();
  }
}

void Panel::insert() {
  auto text = picker_->choose();
  if (text.empty()) {
    return;
  }
  save();
  if (hooks_.insert) {
    hooks_.insert(std::move(text));
  }
  changed();
}

void Panel::show(size_t heading) {
  if (picker_->searching()) {
    query_.set("");
    picker_->type("");
  }
  if (heading >= picker_->headings().size()) {
    return;
  }
  auto line = picker_->headings()[heading];
  picker_->select(picker_->lines()[line].first);
  pointed_.reset();
  offset_ = topOf(line);
  changed();
}

void Panel::turn(int by) {
  if (!picker_->count() || picker_->headings().empty()) {
    return;
  }
  auto count = static_cast<int64_t>(picker_->headings().size());
  auto at =
      static_cast<int64_t>(picker_->headingOf(picker_->lineOf(picker_->selected())).value_or(0));
  show(static_cast<size_t>((at + by + count) % count));
}

void Panel::nextTone() {
  picker_->setTone((picker_->tone() + 1) % kTones.size());
  save();
  changed();
}

// Scrolls the least that shows the selected emoji whole, with its heading if it is just under one.
void Panel::reveal() {
  if (!picker_->count()) {
    offset_ = 0;
    return;
  }
  auto line = picker_->lineOf(picker_->selected());
  auto top = topOf(line), bottom = top + lineHeight(line);
  if (line > 0 && !picker_->lines()[line - 1].count) {
    top -= lineHeight(line - 1);
  }
  offset_ = std::min(std::max(offset_, bottom - room()), top);
}

bool Panel::scrollTo(float offset) {
  offset = std::clamp(offset, 0.0f, mostOffset());
  if (offset == offset_) {
    return false;
  }
  offset_ = offset;
  pointed_.reset();
  changed();
  return true;
}

bool Panel::accept(const window::Event &event) {
  if (event.kind == window::Input::kUnfocused || event.kind == window::Input::kReset) {
    leftShift_ = rightShift_ = false;
  }
  // Followed through every event, for the modifiers held.
  auto pressed = chords_.accept(event);
  if (event.kind != window::Input::kKey) {
    return false;
  }
  auto physical = static_cast<::Key>(event.key);
  auto down = event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
  if (physical == ::Key::LEFT_SHIFT || physical == ::Key::RIGHT_SHIFT) {
    (physical == ::Key::LEFT_SHIFT ? leftShift_ : rightShift_) = down;
    return false;
  }
  if (!down || !picker_) {
    return false;
  }
  // What the field holds may be newer than what was last built.
  if (picker_->type(query_.get())) {
    offset_ = 0;
    reveal_ = true;
  }
  auto control = pressed && pressed->chord.control, alt = pressed && pressed->chord.alt;
  auto shift = leftShift_ || rightShift_;
  // Control+P and N are Up and Down, as in every list; the field keeps its other motions.
  if (control && !alt && !shift && pressed->chord.character.size() == 1) {
    switch (ui::motionOf(pressed->chord.character[0]).value_or(ui::Key::Character)) {
    case ui::Key::Up:
      physical = ::Key::UP;
      break;
    case ui::Key::Down:
      physical = ::Key::DOWN;
      break;
    default:
      return false;
    }
  } else if (control || alt) {
    return false;
  }

  auto page = std::max(1, static_cast<int>(room() / kCell) - 1);
  bool moved = false;
  switch (physical) {
  case ::Key::ENTER:
  case ::Key::KP_ENTER:
    insert();
    if (!shift && hooks_.close) {
      hooks_.close();
    }
    return true;
  case ::Key::TAB:
    turn(shift ? -1 : 1);
    return true;
  case ::Key::ESCAPE:
    // Clears what is typed first, as a launcher's does.
    if (!query_.get().empty()) {
      query_.set("");
      changed();
    } else if (hooks_.close) {
      hooks_.close();
    }
    return true;
  case ::Key::LEFT:
  case ::Key::RIGHT:
    // With Shift they select in the field.
    if (shift) {
      return false;
    }
    moved = picker_->step(physical == ::Key::LEFT ? -1 : 1);
    break;
  case ::Key::UP:
  case ::Key::DOWN:
    moved = picker_->stepLines(physical == ::Key::UP ? -1 : 1);
    break;
  case ::Key::PAGE_UP:
  case ::Key::PAGE_DOWN:
    moved = picker_->stepLines(physical == ::Key::PAGE_UP ? -page : page);
    break;
  default:
    return false;
  }
  if (moved) {
    reveal_ = true;
    pointed_.reset();
    changed();
  }
  return true;
}

// Kept in the Shell's state on the user volume, which may attach after the Shell starts.
void Panel::load() {
  struct stat user{};
  if (loaded_ || ::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  loaded_ = true;
  settings::Value value;
  settings::Diagnostic error;
  bool missing = false;
  if (!settings::state::read(state_, value, missing, error)) {
    if (!missing) {
      base::logWarning("The emoji used lately could not be read (%s); they are started again.",
                       error.format().c_str());
    }
    return;
  }
  if (const auto *tone = value.find("tone"); tone && tone->isInteger() && tone->asInteger() > 0) {
    picker_->setTone(static_cast<size_t>(tone->asInteger()));
  }
  std::vector<std::string> recent;
  if (const auto *texts = value.find("recent"); texts && texts->isArray()) {
    for (const auto &text : texts->asArray()) {
      if (text.isString()) {
        recent.push_back(text.asString());
      }
    }
  }
  picker_->setRecent(recent);
}

void Panel::save() {
  if (!loaded_) {
    return;
  }
  settings::Value::Array recent;
  for (auto &text : picker_->recent()) {
    recent.emplace_back(std::move(text));
  }
  settings::Diagnostic error;
  if (!settings::state::write(
          state_,
          settings::Value(settings::Value::Object{
              {"recent", settings::Value(std::move(recent))},
              {"tone", settings::Value(static_cast<int64_t>(picker_->tone()))}}),
          error)) {
    base::logWarning("Could not keep the emoji used lately: %s.", error.format().c_str());
  }
}

} // namespace desktop::shell::emoji
