#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <icons/controls.h>
#include <string>
#include <ui/control.h>
#include <ui/paint.h>
#include <window/geometry.h>

// The controls a press holds and its release activates: buttons, icons, check boxes, radio buttons
// and menu items; and the labels and separators that only show. See
// library/ui/README.md#interaction.
namespace desktop::ui {
namespace {
Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}

// A label, or a spacer, which is an empty one: never focused or pressed.
class LabelControl : public Control {
public:
  Role role() const override { return Role::Label; }
  bool enabled(const Element &) const override { return false; }
  // Its text's width, which a grid's first column is sized by; a label's width fills unless it
  // declares otherwise. A wrapping label is a line tall for each line its text takes at the width
  // it is offered.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    const auto &e = node.element;
    const auto &measure = tree.measurer();
    float width = measure ? std::ceil(measure(e.label)) : 0;
    if (!e.wrap || !std::isfinite(constraints.maxWidth)) {
      return {width, kLine};
    }
    auto lines = wrapLines(e.label, constraints.maxWidth,
                           [&](std::string_view text) { return tree.measureText(text); });
    return {width, kLine * static_cast<float>(std::max<size_t>(1, lines.size()))};
  }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &) const override {
    const auto &e = node.element;
    auto color = e.labelStyle == LabelStyle::Secondary ? p.colors.secondaryText : p.colors.text;
    if (!e.wrap) {
      p.styled(e.label, node.bounds.x, node.bounds.y, node.bounds.height, color, e.labelStyle);
      return;
    }
    // Broken with the tree's measure, as measure broke it, so the lines are the ones it counted.
    float top = node.bounds.y;
    for (auto line : wrapLines(e.label, node.bounds.width,
                               [&](std::string_view text) { return tree.measureText(text); })) {
      p.styled(line, node.bounds.x, top, kLine, color, e.labelStyle);
      top += kLine;
    }
  }

private:
  static constexpr float kLine = 18;
};

// What Space does on the controls a press holds: holds it too, for its release to activate.
class HeldControl : public Control {
public:
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.control) {
      return false;
    }
    if (press.key == Key::Space) {
      if (press.repeat) {
        return false;
      }
      tree.hold(node.element.id);
      return true;
    }
    return false;
  }
};

class ButtonControl : public HeldControl {
public:
  Role role() const override { return Role::Button; }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = HeldControl::semantics(tree, node);
    result.isDefault = node.element.isDefault;
    return result;
  }
  // As wide as its label plus 8 either side, and at least 72, once there is a text measure.
  Size measure(const Tree &tree, const Node &node, Constraints) const override {
    const auto &measure = tree.measurer();
    return {measure ? std::max(72.0f, std::ceil(measure(node.element.label)) + 16) : 0, 22};
  }
  // A rule at rest, a raise under the pointer, a sink while held. The button Enter would press has
  // a darkShadow rule instead, with the raise or sink one unit inside it.
  void paint(Painter &p, const Tree &, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    p.box(b, colors.face);
    auto edge = b;
    if (shown.entered) {
      p.ring(b, colors.darkShadow, colors.darkShadow);
      drawing::PixelGrid grid(p.canvas);
      auto inner = grid.rect(SkRect::MakeXYWH(b.x, b.y, b.width, b.height));
      inner.inset(grid.width(), grid.height());
      edge = {inner.x(), inner.y(), inner.width(), inner.height()};
    }
    if (shown.held) {
      p.sink(edge);
    } else if (shown.pointed) {
      p.raise(edge);
    } else if (edge.width == b.width) {
      p.ring(b, colors.shadow, colors.shadow);
    }
    // A held control's contents move one unit down and right, so it reads as pushed in.
    float shift = shown.held ? 1 : 0;
    float x = b.x + (b.width - p.width(e.label)) / 2;
    p.label(e.label, x + shift, b.y + shift, b.height, shown.available);
    if (shown.focused) {
      p.dotted(inset(b, 4), colors.text);
    }
  }
};

// What a battery shows in its middle, centred on the rectangle its picture reserves for the level:
// the percentage in the figures face, or a bolt or a plug drawn in the battery's own cell. Nothing
// for a percentage when there is no reading or no figures face.
void supply(Painter &p, SkRect area, float level, Supply shown, uint32_t ink) {
  auto &canvas = p.canvas;
  if (shown == Supply::Charging || shown == Supply::Mains) {
    const auto &glyph = (shown == Supply::Charging) ? p.pictures.charging : p.pictures.plug;
    if (glyph) {
      glyph->draw(canvas, p.palette(ink));
    }
    return;
  }
  auto *figures = p.faces.figures();
  if (level < 0 || !figures) {
    return;
  }
  auto percent = std::to_string(static_cast<int>(std::lround(std::min(level, 1.0f) * 100)));
  float scale = p.scale();
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.scale(1 / scale, 1 / scale);
  auto left =
      std::lround(area.x() * scale + (area.width() * scale - figures->measure(percent)) / 2);
  auto baseline = std::lround(area.y() * scale + (area.height() * scale + p.faces.figureTop()) / 2);
  figures->draw(canvas, percent, static_cast<int32_t>(left), static_cast<int32_t>(baseline),
                drawing::opaque(ink));
}

// A battery, filled in proportion to `level` across the rectangle its picture reserves, with
// `shown` in its middle. A negative level leaves it empty: the firmware did not report a level,
// which must not look like a flat battery. What is in the middle is drawn in the fill's color over
// the empty part and the background's over the filled part, so it reads across both.
void battery(Painter &p, Rect r, float level, Supply shown, uint32_t color) {
  const auto &icon = p.pictures.battery;
  if (!icon) {
    return;
  }
  auto &canvas = p.canvas;
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.translate(r.x + (r.width - icon->size().width()) / 2,
                   r.y + (r.height - icon->size().height()) / 2);
  icon->draw(canvas, p.palette(color));

  auto area = icon->anchor(icons::controls::anchors::kLevel);
  if (!area) {
    return;
  }
  auto filled = *area;
  filled.fRight = filled.fLeft + std::clamp(level, 0.0f, 1.0f) * area->width();
  if (!filled.isEmpty()) {
    SkPaint paint;
    paint.setColor(drawing::opaque(color));
    canvas.drawRect(filled, paint);
  }
  {
    SkAutoCanvasRestore empty(&canvas, true);
    canvas.clipRect(filled, SkClipOp::kDifference);
    supply(p, *area, level, shown, color);
  }
  if (!filled.isEmpty()) {
    SkAutoCanvasRestore full(&canvas, true);
    canvas.clipRect(filled);
    supply(p, *area, level, shown, p.colors.window);
  }
}

// A picture in a fixed cell. With an action it is a toolbar button; without, a reading.
class IconControl : public HeldControl {
public:
  Role role() const override { return Role::Icon; }
  // A battery's reading is its value: its percentage, when there is one, and whether it is
  // charging or on mains power.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = HeldControl::semantics(tree, node);
    const auto &e = node.element;
    if (e.icon == Icon::Battery) {
      if (e.value >= 0) {
        result.value =
            std::to_string(static_cast<int>(std::lround(std::min(e.value, 1.0f) * 100))) + "%";
      }
      auto supplied = e.supply == Supply::Charging ? "charging"
                      : e.supply == Supply::Mains  ? "plugged in"
                                                   : "";
      if (*supplied) {
        result.value += result.value.empty() ? supplied : std::string(", ") + supplied;
      }
    }
    return result;
  }
  // A pressable icon is a toolbar button: nothing at rest, a raise under the pointer, a sink while
  // held. An icon with no action is a reading, drawn in the normal color, since greying it would
  // suggest the reading is not valid.
  void paint(Painter &p, const Tree &, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    const auto &pictures = p.pictures;
    if (e.action.valid()) {
      if (shown.held) {
        p.sink(b);
      } else if (shown.pointed) {
        p.raise(b);
      }
    }
    {
      SkAutoCanvasRestore pushed(&p.canvas, true);
      float shift = shown.held ? 1 : 0;
      p.canvas.translate(shift, shift);
      auto tint = (e.action.valid() && !e.enabled) ? colors.grayText : colors.text;
      if (e.icon == Icon::Battery) {
        battery(p, b, e.value, e.supply, tint);
      } else if (e.icon == Icon::Power && pictures.power) {
        p.picture(*pictures.power, b, tint);
      } else if (e.icon == Icon::Volume && pictures.volume) {
        p.picture(*pictures.volume, b, tint);
      } else if (e.icon == Icon::Brightness && pictures.brightness) {
        p.picture(*pictures.brightness, b, tint);
      } else if (e.icon == Icon::Wireless && pictures.wireless) {
        p.picture(*pictures.wireless, b, e.value > 0 ? tint : colors.grayText);
      } else if (e.icon == Icon::WirelessOff && pictures.wirelessOff) {
        p.picture(*pictures.wirelessOff, b, tint);
      } else if (e.icon == Icon::WirelessJoining && pictures.wirelessJoining) {
        p.picture(*pictures.wirelessJoining, b, tint);
      }
    }
    if (shown.focused) {
      p.dotted(inset(b, 3), colors.text);
    }
  }
};

// What check boxes and radio buttons share: a 14-unit indicator on an 18-unit row, the label six
// units after it, and focus drawn around the label.
class IndicatorControl : public HeldControl {
public:
  // The indicator and its label, with room for the label's focus rule, on an 18-unit row.
  Size measure(const Tree &tree, const Node &node, Constraints) const override {
    const auto &measure = tree.measurer();
    return {measure ? std::ceil(measure(node.element.label)) + 22 : 0, 18};
  }
  void paint(Painter &p, const Tree &, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    Rect indicator{b.x, b.y + std::floor((b.height - 14) / 2), 14, 14};
    auto fill = shown.held || !shown.available ? colors.face : colors.window;
    auto rule = shown.pointed ? colors.pointedRule : colors.shadow;
    auto ink = shown.available ? colors.text : colors.grayText;
    mark(p, node, indicator, fill, rule, ink);
    float x = b.x + 20;
    p.label(e.label, x, b.y, b.height, shown.available);
    if (shown.focused) {
      p.dotted({x - 2, b.y + 1, p.width(e.label) + 4, b.height - 2}, colors.text);
    }
  }

protected:
  virtual void mark(Painter &p, const Node &node, Rect indicator, uint32_t fill, uint32_t rule,
                    uint32_t ink) const = 0;
};

class CheckControl : public IndicatorControl {
public:
  Role role() const override { return Role::Checkbox; }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = IndicatorControl::semantics(tree, node);
    result.checked = checkboxState(node.element);
    return result;
  }
  bool enabled(const Element &e) const override {
    return e.enabled && (e.checked.valid() || e.checkState.valid());
  }
  // Off becomes On, On becomes Off, and Mixed becomes On. The binding is written before the action.
  void activate(Tree &, Node &node) const override {
    auto &e = node.element;
    auto action = e.action;
    if (e.checkState.valid()) {
      e.checkState.set(checkboxState(e) == CheckState::On ? CheckState::Off : CheckState::On);
    } else {
      e.checked.set(!e.checked.get());
    }
    action.invoke();
  }

protected:
  void mark(Painter &p, const Node &node, Rect indicator, uint32_t fill, uint32_t rule,
            uint32_t ink) const override {
    p.box(indicator, fill);
    p.ring(indicator, rule, rule);
    auto state = checkboxState(node.element);
    if (state == CheckState::On && p.pictures.check) {
      p.picture(*p.pictures.check, indicator, ink);
    } else if (state == CheckState::Mixed) {
      drawing::PixelGrid grid(p.canvas);
      p.box({grid.x(indicator.x + 3), grid.y(indicator.y + 6), grid.width(8), grid.height(2)}, ink);
    }
  }
};

class RadioControl : public IndicatorControl {
public:
  Role role() const override { return Role::RadioButton; }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = IndicatorControl::semantics(tree, node);
    const auto &e = node.element;
    result.checked = e.text.get() == e.choice ? CheckState::On : CheckState::Off;
    return result;
  }
  bool enabled(const Element &e) const override { return e.enabled && e.text.valid(); }

  // A group shares one stop: its selected enabled member, or its first enabled one.
  Id tabStop(Tree &tree, Node &node) const override {
    auto members = group(tree, node.element);
    for (auto *member : members) {
      if (member->element.choice == member->element.text.get()) {
        return member->element.id;
      }
    }
    return members.empty() ? node.element.id : members.front()->element.id;
  }
  // The arrows move through the group's enabled members, wrapping, and select as they go.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (!press.control && (press.key == Key::Left || press.key == Key::Right ||
                           press.key == Key::Up || press.key == Key::Down)) {
      auto members = group(tree, node.element);
      auto found = std::find(members.begin(), members.end(), &node);
      bool previous = press.key == Key::Left || press.key == Key::Up;
      auto index =
          (size_t(found - members.begin()) + (previous ? members.size() - 1 : 1)) % members.size();
      auto id = members[index]->element.id;
      tree.focusOn(id);
      tree.revealFocus();
      // Activation runs last: its callback can replace the tree.
      if (auto *chosen = tree.node(id)) {
        activate(tree, *chosen);
      }
      return true;
    }
    return HeldControl::key(tree, node, press);
  }
  // Selects its choice, never deselects, and runs the action only when that changed the value.
  void activate(Tree &, Node &node) const override {
    auto &e = node.element;
    if (e.text.get() == e.choice) {
      return;
    }
    auto action = e.action;
    e.text.set(e.choice);
    action.invoke();
  }

protected:
  void mark(Painter &p, const Node &node, Rect indicator, uint32_t fill, uint32_t rule,
            uint32_t ink) const override {
    drawing::PixelGrid grid(p.canvas);
    // Filled nested ovals keep the ring inside its bounds with the shared pixel-snapped rule. All
    // radio indicators use the same rounded diameter, independent of their position.
    auto outer =
        SkRect::MakeXYWH(grid.x(indicator.x), grid.y(indicator.y), grid.width(14), grid.height(14));
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(drawing::opaque(rule));
    p.canvas.drawOval(outer, paint);
    auto inner = outer;
    inner.inset(grid.width(), grid.height());
    paint.setColor(drawing::opaque(fill));
    p.canvas.drawOval(inner, paint);
    if (node.element.text.get() == node.element.choice) {
      auto dot =
          SkRect::MakeXYWH(outer.centerX() - grid.width(6) / 2,
                           outer.centerY() - grid.height(6) / 2, grid.width(6), grid.height(6));
      paint.setColor(drawing::opaque(ink));
      p.canvas.drawOval(dot, paint);
    }
  }

private:
  // The enabled radio buttons sharing a binding with `element`, in declaration order.
  static std::vector<Node *> group(Tree &tree, const Element &element) {
    std::vector<Node *> members;
    tree.each([&](Node &node) {
      if (node.element.role == Role::RadioButton && ui::enabled(node.element) &&
          node.element.text.same(element.text)) {
        members.push_back(&node);
      }
    });
    return members;
  }
};

// A row of a menu: a gutter for its mark, its label, and its shortcut at the right. A menu's
// keys and presses are the tree's; see Tree::key.
class MenuItemControl : public Control {
public:
  Role role() const override { return Role::MenuItem; }
  // A check or radio mark is its checked state.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    if (node.element.mark != MenuMark::None) {
      result.checked = CheckState::On;
    }
    return result;
  }
  Size measure(const Tree &, const Node &, Constraints) const override {
    return {0, MenuMetrics::kRow};
  }
  void paint(Painter &p, const Tree &, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    bool selected = shown.available && shown.focused;
    auto ink = selected ? colors.selectionText : shown.available ? colors.text : colors.grayText;
    if (selected) {
      p.box(b, colors.selection);
    }
    Rect mark{b.x + 3, b.y + (b.height - 14) / 2, 14, 14};
    if (e.mark == MenuMark::Check && p.pictures.check) {
      p.picture(*p.pictures.check, mark, ink);
    } else if (e.mark == MenuMark::Radio) {
      SkPaint dot;
      dot.setColor(drawing::opaque(ink));
      dot.setAntiAlias(true);
      p.canvas.drawCircle(mark.x + 7, mark.y + 7, 2.5f, dot);
    }
    auto textRight = b.x + b.width - 4;
    if (!e.shortcut.empty()) {
      auto x = textRight - p.width(e.shortcut);
      p.text(e.shortcut, x, b.y, b.height, ink);
      textRight = x - 20;
    }
    SkAutoCanvasRestore labelRestore(&p.canvas, true);
    p.canvas.clipRect(SkRect::MakeXYWH(b.x + MenuMetrics::kGutter, b.y,
                                       std::max(0.0f, textRight - b.x - MenuMetrics::kGutter),
                                       b.height));
    p.text(e.label, b.x + MenuMetrics::kGutter, b.y, b.height, ink);
  }
};

class SeparatorControl : public Control {
public:
  Role role() const override { return Role::Separator; }
  bool enabled(const Element &) const override { return false; }
  Size measure(const Tree &, const Node &, Constraints) const override {
    return {0, MenuMetrics::kSeparator};
  }
  void paint(Painter &p, const Tree &, const Node &node, const Shown &) const override {
    const auto b = node.bounds;
    Rect rule{b.x + MenuMetrics::kGutter, b.y + std::floor(b.height / 2),
              std::max(0.0f, b.width - MenuMetrics::kGutter - 4), 1};
    drawing::PixelGrid grid(p.canvas);
    rule.height = grid.height();
    p.box(rule, p.colors.shadow);
  }
};

template <typename Kind> const std::shared_ptr<const Control> &shared() {
  static const std::shared_ptr<const Control> made = std::make_shared<const Kind>();
  return made;
}
} // namespace

Element label(Id id, std::string text, LabelStyle style) {
  Element result;
  result.id = std::move(id);
  result.control = shared<LabelControl>();
  result.width = fill();
  result.label = std::move(text);
  result.labelStyle = style;
  return result;
}
Element button(Id id, std::string name, Action action, bool available) {
  auto result = label(std::move(id), std::move(name));
  result.width = content();
  result.role = Role::Button;
  result.control = shared<ButtonControl>();
  result.action = std::move(action);
  result.enabled = available;
  return result;
}
Element menuItem(Id id, std::string name, Action action, bool available, MenuMark mark,
                 std::string shortcut) {
  auto result = button(std::move(id), std::move(name), std::move(action), available);
  result.role = Role::MenuItem;
  result.control = shared<MenuItemControl>();
  result.mark = mark;
  result.shortcut = std::move(shortcut);
  return result;
}
Element separator(Id id) {
  auto result = label(std::move(id), {});
  result.width = content();
  result.role = Role::Separator;
  result.control = shared<SeparatorControl>();
  return result;
}
Element checkbox(Id id, std::string name, Binding<bool> value, Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.width = content();
  result.role = Role::Checkbox;
  result.control = shared<CheckControl>();
  result.checked = std::move(value);
  result.action = std::move(changed);
  return result;
}
Element checkbox(Id id, std::string name, Binding<CheckState> value, Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.width = content();
  result.role = Role::Checkbox;
  result.control = shared<CheckControl>();
  result.checkState = std::move(value);
  result.action = std::move(changed);
  return result;
}
Element radioButton(Id id, std::string name, std::string choice, Binding<std::string> value,
                    Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.width = content();
  result.role = Role::RadioButton;
  result.control = shared<RadioControl>();
  result.choice = std::move(choice);
  result.text = std::move(value);
  result.action = std::move(changed);
  return result;
}
Element icon(Id id, Icon glyph, std::string name, Action action, float value) {
  auto result = label(std::move(id), std::move(name));
  result.width = content();
  result.role = Role::Icon;
  result.control = shared<IconControl>();
  result.icon = glyph;
  result.action = std::move(action);
  result.value = value;
  // The battery lies on its side, so it is wider than the square the other pictures fit.
  result.width = (glyph == Icon::Battery) ? 30 : 22;
  return result;
}
} // namespace desktop::ui
