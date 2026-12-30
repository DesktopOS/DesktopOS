#pragma once
#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <functional>
#include <icons/controls.h>
#include <memory>
#include <optional>
#include <string>
#include <ui/control.h>
#include <ui/controls.h>
#include <ui/paint.h>
#include <utility>
#include <vector>

// How a launcher draws its list: each row a picture, the name, where a search result lives or the
// keys that choose it, and an arrow on a menu, over the selection color when it is selected, and
// grayed when it cannot be chosen; a separator between groups; the list they are in, which the
// wheel scrolls, and a scroll bar beside it when they do not all fit; and the back button beside
// the search field inside a menu. Neither rows nor the button take keyboard focus, which stays in
// the search field; a click chooses a row. See library/ui/launcher.md.
namespace desktop::ui::launcher {

// The picture at the start of a row.
enum class Picture : uint8_t {
  kNone,
  kApplication,
  kLauncher,
  kPower,
  kWorkspaces,
  kClipboard,
  kDisk,
};

struct Look {
  std::string name;
  std::string detail;

  // A second line below the name, in the secondary text color, for a row kNotedRowHeight tall.
  std::string note;
  Picture picture = Picture::kNone;

  // An application's own icon, drawn in place of the generic picture; see
  // apps/shell/launcher.md#icons.
  std::shared_ptr<const drawing::Icon> icon;
  bool menu = false;
  bool selected = false;
  bool confirming = false;

  // An action that cannot run now, drawn grayed, which a click does not choose.
  bool disabled = false;

  // An action that turns something on and off: whether it is on, which the row shows with a box,
  // checked while it is on, in place of its picture, and an accessibility provider as its state.
  // Empty for any other row. With `radio`, it is one of a set of which one is on, shown with a
  // radio button instead.
  std::optional<bool> checked;
  bool radio = false;
};

// The heights of a row, before the text grows, of one with a second line, and of a separator, in
// logical units. A row grows with the text (Tree::textGrowth), for each of its lines.
inline constexpr float kRowHeight = 26;
inline constexpr float kNotedRowHeight = 42;
inline constexpr float kSeparatorHeight = 9;

class RowControl : public ui::Control {
public:
  explicit RowControl(Look look) : look_(std::move(look)) {}

  ui::Role role() const override { return ui::Role::Button; }
  bool focusable() const override { return false; }

  // Chosen without taking focus from the field, by a click or by an accessibility provider.
  ui::Semantics semantics(const ui::Tree &tree, const ui::Node &node) const override {
    auto result = ui::Control::semantics(tree, node);
    if (result.enabled) {
      result.actions = {ui::Act::Activate};
    }
    if (look_.checked) {
      result.checked = ui::checkedOf(*look_.checked);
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
  ui::Size measure(const ui::Tree &tree, const ui::Node &, ui::Constraints) const override {
    return {0, look_.note.empty() ? kRowHeight + tree.textGrowth()
                                  : kNotedRowHeight + 2 * tree.textGrowth()};
  }

  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    const auto &colors = p.colors;
    auto b = node.bounds;
    if (look_.selected) {
      p.box(b, colors.selection);
    } else if (shown.pointed) {
      p.box(b, colors.latched);
    }
    auto ink = look_.selected ? colors.selectionText : colors.text;
    auto quiet = look_.selected ? colors.selectionText : colors.secondaryText;
    if (look_.disabled) {
      ink = quiet = colors.secondaryText;
    }

    ui::Rect cell{b.x + kInset, b.y + std::floor((b.height - kPicture) / 2), kPicture, kPicture};
    if (look_.checked) {
      mark(p, cell, ink, quiet);
    } else if (look_.icon) {
      p.picture(*look_.icon, cell, ink);
    } else if (const auto *found = picture().empty() ? nullptr : p.pictures.find(picture())) {
      p.picture(*found, cell, ink);
    }

    auto right = b.x + b.width - kInset;
    if (look_.menu) {
      auto arrow = std::string("›");
      right -= p.width(arrow);
      p.text(arrow, right, b.y, b.height, ink);
      right -= kGap;
    }
    auto detail = look_.confirming ? std::string("Press Enter again") : look_.detail;
    if (!detail.empty()) {
      right -= p.width(detail);
      p.text(detail, right, b.y, b.height, quiet);
      right -= kGap;
    }

    SkAutoCanvasRestore restore(&p.canvas, true);
    auto left = b.x + kInset + kPicture + kGap;
    p.canvas.clipRect(SkRect::MakeLTRB(left, b.y, std::max(left, right), b.y + b.height));
    auto name = look_.confirming ? look_.name + "?" : look_.name;
    if (look_.note.empty()) {
      p.text(name, left, b.y, b.height, ink);
      return;
    }
    auto line = std::floor((b.height - 2 * kNoteInset) / 2);
    p.text(name, left, b.y + kNoteInset, line, ink);
    p.text(look_.note, left, b.y + kNoteInset + line, line, quiet);
  }

private:
  static constexpr float kInset = 10;
  static constexpr float kPicture = 16;
  static constexpr float kGap = 10;

  // Above the first of two lines and below the second.
  static constexpr float kNoteInset = 3;

  std::string_view picture() const {
    switch (look_.picture) {
    case Picture::kApplication:
      return icons::controls::kApplication;
    case Picture::kLauncher:
      return icons::controls::kLauncher;
    case Picture::kPower:
      return icons::controls::kPower;
    case Picture::kWorkspaces:
      return icons::controls::kWorkspaces;
    case Picture::kClipboard:
      return icons::controls::kClipboard;
    case Picture::kDisk:
      return icons::controls::kDisk;
    case Picture::kNone:
      break;
    }
    return {};
  }

  // A toggle's box, or a choice's radio button, 14 units in the picture's cell: the field color
  // inside a rule in the quiet color, with the check or dot in the ink while it is on.
  void mark(ui::Painter &p, ui::Rect cell, uint32_t ink, uint32_t quiet) const {
    ui::Rect indicator{cell.x + 1, cell.y + 1, 14, 14};
    bool on = *look_.checked;
    if (!look_.radio) {
      p.box(indicator, p.colors.window);
      p.ring(indicator, quiet, quiet);
      if (const auto *check = on ? p.pictures.find(icons::controls::kCheck) : nullptr) {
        p.picture(*check, indicator, ink);
      }
      return;
    }
    drawing::PixelGrid grid(p.canvas);
    auto outer =
        SkRect::MakeXYWH(grid.x(indicator.x), grid.y(indicator.y), grid.width(14), grid.height(14));
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(drawing::opaque(quiet));
    p.canvas.drawOval(outer, paint);
    auto inner = outer;
    inner.inset(grid.width(), grid.height());
    paint.setColor(drawing::opaque(p.colors.window));
    p.canvas.drawOval(inner, paint);
    if (on) {
      auto dot =
          SkRect::MakeXYWH(outer.centerX() - grid.width(6) / 2,
                           outer.centerY() - grid.height(6) / 2, grid.width(6), grid.height(6));
      paint.setColor(drawing::opaque(ink));
      p.canvas.drawOval(dot, paint);
    }
  }

  Look look_;
};

// A line between groups of rows: one unit of `latched`, which is the HUD's rule, across the row's
// text.
class SeparatorControl : public ui::Control {
public:
  // A label to its column, which turns away a menu's separators, and a separator to an
  // accessibility provider.
  ui::Role role() const override { return ui::Role::Label; }
  ui::Semantics semantics(const ui::Tree &tree, const ui::Node &node) const override {
    auto result = ui::Control::semantics(tree, node);
    result.role = ui::Role::Separator;
    return result;
  }
  bool focusable() const override { return false; }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {0, kSeparatorHeight};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &) const override {
    auto b = node.bounds;
    drawing::PixelGrid grid(p.canvas);
    auto y = grid.y(b.y + std::floor(b.height / 2));
    p.box({b.x + kInset, y, std::max(0.0f, b.width - 2 * kInset), grid.height(1)},
          p.colors.latched);
  }

private:
  static constexpr float kInset = 10;
};

// The rows in view, one below another, the first of them starting `above` units over the list's top
// and the last cut off where the list ends. It takes the wheel for everything in it, whatever that
// is, so scrolling goes on as rows of any kind pass under the pointer: `wheel` is given the
// distance and says whether it scrolled.
class ListControl : public ui::Control {
public:
  ListControl(float above, std::function<bool(float)> wheel)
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

// The button that goes up a level, left of the search field and as tall as it: the Controls set's
// back arrow in the text color, on `latched` under the pointer and on the selection while held, as
// a pressable icon is in a flat palette, but taking no focus from the field.
class BackControl : public ui::Control {
public:
  ui::Role role() const override { return ui::Role::Button; }
  bool focusable() const override { return false; }

  // Pressed without taking focus from the field, by a click or by an accessibility provider.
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

  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    const auto &colors = p.colors;
    auto b = node.bounds;
    auto ink = colors.text;
    if (shown.held) {
      p.box(b, colors.selection);
      ink = colors.selectionText;
    } else if (shown.pointed) {
      p.box(b, colors.latched);
    }
    if (const auto *arrow = p.pictures.find(icons::controls::kBack)) {
      p.picture(*arrow,
                {b.x + std::floor((b.width - kPicture) / 2),
                 b.y + std::floor((b.height - kPicture) / 2), kPicture, kPicture},
                ink);
    }
  }

private:
  static constexpr float kPicture = 16;
};

// Where a list is scrolled, in logical units: how tall all its rows are, how much of that shows,
// and how much of it is above what shows.
struct Scrolled {
  float content = 0;
  float shown = 0;
  float offset = 0;
};

// A flat scroll bar beside the rows, drawn when they do not all fit: a channel in `latched`, the
// HUD's rule, and a thumb in the secondary text color, brightening to the text color while the
// pointer is on the bar or drags it. A press on the thumb takes hold of it, and one beside it
// brings the thumb's middle to the pointer and takes hold of it there; dragging scrolls. `to` asks
// for an offset.
class ScrollBarControl : public ui::Control {
public:
  static constexpr float kWidth = 6;
  static constexpr float kMinimumThumb = 16;

  ScrollBarControl(Scrolled scrolled, std::function<void(float)> to,
                   std::function<bool(float)> wheel)
      : scrolled_(scrolled), to_(std::move(to)), wheel_(std::move(wheel)) {}

  ui::Role role() const override { return ui::Role::Scroll; }
  bool focusable() const override { return false; }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {kWidth, 0};
  }
  std::unique_ptr<ui::ControlState> created(const ui::Node &) const override {
    return std::make_unique<Held>();
  }
  std::optional<bool> wheel(ui::Tree &, ui::Node &, float distance) const override {
    if (!wheel_) {
      return {};
    }
    return wheel_(distance);
  }

  ui::Grip press(ui::Tree &tree, ui::Node &node, const ui::PointerPress &press) const override {
    auto thumb = thumbOf(node.bounds);
    auto *held = ui::stateOf<Held>(node);
    held->grab = thumb.contains(press.x, press.y) ? press.y - thumb.y : thumb.height / 2;
    drag(tree, node, press.x, press.y);
    return ui::Grip::Capture;
  }
  bool drag(ui::Tree &, ui::Node &node, float, float y) const override {
    const auto *held = ui::stateOf<Held>(node);
    auto b = node.bounds;
    auto thumb = thumbOf(b);
    auto travel = b.height - thumb.height;
    auto range = scrolled_.content - scrolled_.shown;
    if (travel <= 0 || range <= 0 || !to_) {
      return false;
    }
    auto fraction = std::clamp((y - (held ? held->grab : 0) - b.y) / travel, 0.0f, 1.0f);
    to_(fraction * range);
    return true;
  }
  bool release(ui::Tree &, ui::Node &, float, float) const override { return true; }

  void paint(ui::Painter &p, const ui::Tree &tree, const ui::Node &node,
             const ui::Shown &shown) const override {
    const auto &colors = p.colors;
    p.box(node.bounds, colors.latched);
    auto engaged = shown.pointed || tree.captured() == node.id;
    p.box(thumbOf(node.bounds), engaged ? colors.text : colors.secondaryText);
  }

private:
  struct Held : ui::ControlState {
    // How far below the thumb's top the pointer took hold of it.
    float grab = 0;
  };

  ui::Rect thumbOf(ui::Rect b) const {
    if (scrolled_.content <= 0) {
      return b;
    }
    auto length = std::clamp(b.height * scrolled_.shown / scrolled_.content,
                             std::min(kMinimumThumb, b.height), b.height);
    auto range = scrolled_.content - scrolled_.shown;
    auto fraction = range > 0 ? std::clamp(scrolled_.offset / range, 0.0f, 1.0f) : 0.0f;
    return {b.x, b.y + std::round(fraction * (b.height - length)), b.width, std::round(length)};
  }

  Scrolled scrolled_;
  std::function<void(float)> to_;
  std::function<bool(float)> wheel_;
};

// One row of the launcher's list, `height` tall: kRowHeight and the text's growth. `chosen` runs
// when it is clicked.
inline ui::Element row(std::string key, Look look, ui::Action chosen, float height = kRowHeight) {
  ui::Element element;
  element.key = std::move(key);
  element.label = look.name;
  element.enabled = !look.disabled;
  element.action = std::move(chosen);
  element.height = height;
  element.control = std::make_shared<const RowControl>(std::move(look));
  return element;
}

inline ui::Element separator(std::string key) {
  ui::Element element;
  element.key = std::move(key);
  element.height = kSeparatorHeight;
  element.control = std::make_shared<const SeparatorControl>();
  return element;
}

// The list, `height` tall and as wide as its room, of the rows in view: see ListControl.
inline ui::Element list(std::string key, std::vector<ui::Element> rows, float height, float above,
                        std::function<bool(float)> wheel) {
  ui::Element element;
  element.key = std::move(key);
  element.children = std::move(rows);
  element.width = ui::fill();
  element.height = height;
  element.control = std::make_shared<const ListControl>(above, std::move(wheel));
  return element;
}

// The back button, `size` units square. `pressed` runs when it is clicked.
inline ui::Element back(std::string key, float size, ui::Action pressed) {
  ui::Element element;
  element.key = std::move(key);
  element.label = "Back";
  element.action = std::move(pressed);
  element.width = size;
  element.height = size;
  element.control = std::make_shared<const BackControl>();
  return element;
}

// The list's scroll bar, as tall as the rows' room.
inline ui::Element scrollBar(std::string key, Scrolled scrolled, std::function<void(float)> to,
                             std::function<bool(float)> wheel) {
  ui::Element element;
  element.key = std::move(key);
  element.label = "Scroll";
  element.width = ScrollBarControl::kWidth;
  element.height = scrolled.shown;
  element.control =
      std::make_shared<const ScrollBarControl>(scrolled, std::move(to), std::move(wheel));
  return element;
}

} // namespace desktop::ui::launcher
