#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <icons/controls.h>
#include <span>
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

// A label, a paragraph, which wraps, or a spacer, which is an empty label: never focused or
// pressed.
class LabelControl : public Control {
public:
  LabelControl(LabelStyle style, bool wrap) : style_(style), wrap_(wrap) {}
  Role role() const override { return Role::Label; }
  bool enabled(const Element &) const override { return false; }
  // Its text's width, which a grid's first column is sized by; a label's width fills unless it
  // declares otherwise. A paragraph is a line tall for each line its text takes at the width it is
  // offered.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    const auto &e = node.element;
    // In the face it is drawn in, which Tree::measureStyle gives for the styles that have their
    // own: tabular figures can be wider than a font's default ones.
    float width = tree.measurer() ? std::ceil(tree.measureStyled(style_, e.label)) : 0;
    auto line = lineHeight(tree);
    if (!wrap_ || !std::isfinite(constraints.maxWidth)) {
      return {width, line};
    }
    auto lines = wrapLines(e.label, constraints.maxWidth,
                           [&](std::string_view text) { return tree.measureStyled(style_, text); });
    return {width, line * static_cast<float>(std::max<size_t>(1, lines.size()))};
  }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.heading = style_ == LabelStyle::Heading;
    return result;
  }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &) const override {
    const auto &e = node.element;
    auto color = !e.enabled                        ? p.colors.grayText
                 : style_ == LabelStyle::Secondary ? p.colors.secondaryText
                                                   : p.colors.text;
    if (!wrap_) {
      p.styled(e.label, node.bounds.x, node.bounds.y, node.bounds.height, color, style_);
      return;
    }
    // Broken with the tree's measure, as measure broke it, so the lines are the ones it counted.
    auto height = lineHeight(tree);
    float top = node.bounds.y;
    for (auto line : wrapLines(e.label, node.bounds.width, [&](std::string_view text) {
           return tree.measureStyled(style_, text);
         })) {
      p.styled(line, node.bounds.x, top, height, color, style_);
      top += height;
    }
  }

private:
  // A line is 18 units, and grows with the text; display text is twice the size, on lines twice as
  // tall.
  static constexpr float kLine = 18;
  float lineHeight(const Tree &tree) const {
    auto line = kLine + tree.textGrowth();
    return style_ == LabelStyle::Display ? 2 * line : line;
  }
  LabelStyle style_;
  bool wrap_;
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
      tree.hold(node.id);
      return true;
    }
    return false;
  }
};

class ButtonControl : public HeldControl {
public:
  explicit ButtonControl(bool isDefault) : default_(isDefault) {}
  Role role() const override { return Role::Button; }
  // Enter presses it while it has focus, and the default button from elsewhere too.
  bool enters(const Element &, bool focused) const override { return focused || default_; }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = HeldControl::semantics(tree, node);
    result.isDefault = default_;
    return result;
  }
  // As wide as its label plus 8 either side, and at least 72, once there is a text measure, and
  // 22 tall, growing with the text.
  Size measure(const Tree &tree, const Node &node, Constraints) const override {
    const auto &measure = tree.measurer();
    return {measure ? std::max(72.0f, std::ceil(measure(node.element.label)) + 16) : 0,
            22 + tree.textGrowth()};
  }
  // A rule at rest, a raise under the pointer, a sink while held. The button Enter would press has
  // a darkShadow rule instead, with the raise or sink one unit inside it. In a flat palette it is a
  // plate instead: the field color at rest, `latched` under the pointer and the selection while
  // held, with the selection as the rule of the button Enter would press or that has focus.
  void paint(Painter &p, const Tree &, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    if (colors.flat) {
      p.box(b, shown.held ? colors.selection : shown.pointed ? colors.latched : colors.window);
      if (shown.entered) {
        p.ring(b, colors.selection, colors.selection);
      }
      float x = b.x + (b.width - p.width(e.label)) / 2;
      p.label(e.label, x, b.y, b.height, shown.available);
      if (shown.focused) {
        p.focus(b);
      }
      return;
    }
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
      p.focus(inset(b, 3));
    }
  }

private:
  bool default_;
};

// What a battery shows in its middle, centred on the rectangle its picture reserves for the level:
// the percentage in the figures face, or a bolt or a plug drawn in the battery's own cell. Nothing
// for a percentage when there is no reading or no figures face. The cell is `cell` pixels.
void supply(Painter &p, SkISize cell, SkRect area, float level, Supply shown, uint32_t ink) {
  auto &canvas = p.canvas;
  if (shown == Supply::Charging || shown == Supply::Mains) {
    const auto *glyph = p.pictures.find(shown == Supply::Charging ? icons::controls::kCharging
                                                                  : icons::controls::kPlug);
    if (glyph) {
      glyph->fitted(p.scale(), cell).draw(canvas, p.palette(ink));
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
// the empty part and the background's over the filled part, so it reads across both. Everything is
// on whole pixels, so the fill meets the outline with no seam at a fractional scale.
void battery(Painter &p, Rect r, float level, Supply shown, uint32_t color) {
  const auto *picture = p.pictures.find(icons::controls::kBattery);
  if (!picture) {
    return;
  }
  // The size that suits the plug, whose cord and prongs are across the middle, whatever is shown,
  // so the battery stays the same when it is plugged in.
  float scale = p.scale();
  const auto *plug = p.pictures.find(icons::controls::kPlug);
  auto size = (plug ? plug : picture)->fitted(scale).size();
  SkISize cell{static_cast<int32_t>(std::lround(size.width() * scale)),
               static_cast<int32_t>(std::lround(size.height() * scale))};
  auto icon = picture->fitted(scale, cell);
  auto &canvas = p.canvas;
  SkAutoCanvasRestore restore(&canvas, true);
  drawing::PixelGrid grid(canvas);
  canvas.translate(grid.x(r.x + (r.width - icon.size().width()) / 2),
                   grid.y(r.y + (r.height - icon.size().height()) / 2));
  icon.draw(canvas, p.palette(color));

  auto reserved = icon.anchor(icons::controls::anchors::kLevel);
  if (!reserved) {
    return;
  }
  auto area = *reserved;

  // In whole pixels. An unfilled strip a pixel wide, or thinner than the outline, would look like a
  // flaw in the outline, so it is filled.
  auto across = std::lround(area.width() * scale);
  auto full = std::lround(std::clamp(level, 0.0f, 1.0f) * static_cast<float>(across));
  if (across - full < std::max<long>(2, std::lround(grid.width() * scale))) {
    full = across;
  }
  auto filled = area;
  filled.fRight = filled.fLeft + static_cast<float>(full) / scale;
  if (!filled.isEmpty()) {
    SkPaint paint;
    paint.setColor(drawing::opaque(color));
    canvas.drawRect(filled, paint);
  }
  {
    SkAutoCanvasRestore empty(&canvas, true);
    canvas.clipRect(filled, SkClipOp::kDifference);
    supply(p, cell, area, level, shown, color);
  }
  if (!filled.isEmpty()) {
    SkAutoCanvasRestore full(&canvas, true);
    canvas.clipRect(filled);
    supply(p, cell, area, level, shown, p.colors.window);
  }
}

// A picture in a fixed cell. With an action it is a toolbar button; without, a reading. A latching
// one is a toolbar button that stays pressed while it is on.
class IconControl : public HeldControl {
public:
  IconControl(Icon glyph, float value, Supply supply, std::optional<bool> latched = std::nullopt)
      : glyph_(glyph), value_(value), supply_(supply), latched_(latched) {}
  // A graph icon: the picture, and beside it a graph of `history` (ui::graphIcon).
  IconControl(Icon glyph, std::vector<float> history, std::string reading)
      : glyph_(glyph), value_(0), supply_(Supply::Battery), history_(std::move(history)),
        reading_(std::move(reading)), graphed_(true) {}
  Role role() const override { return Role::Icon; }
  // A pressable icon is a toolbar button, so Enter presses it while it has focus.
  bool enters(const Element &, bool focused) const override { return focused; }
  // A battery's reading is its value: its percentage, when there is one, and whether it is
  // charging or on mains power.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = HeldControl::semantics(tree, node);
    if (graphed_) {
      result.value = reading_;
    }
    if (latched_) {
      result.checked = checkedOf(*latched_);
    }
    if (glyph_ == Icon::Battery) {
      if (value_ >= 0) {
        result.value =
            std::to_string(static_cast<int>(std::lround(std::min(value_, 1.0f) * 100))) + "%";
      }
      auto supplied = supply_ == Supply::Charging ? "charging"
                      : supply_ == Supply::Mains  ? "plugged in"
                                                  : "";
      if (*supplied) {
        result.value += result.value.empty() ? supplied : std::string(", ") + supplied;
      }
    }
    return result;
  }
  // A pressable icon is a toolbar button: nothing at rest, a raise under the pointer, a sink while
  // held, or in a flat palette a plate, `latched` under the pointer and the selection while held.
  // A latching one that is on is drawn sunk on the `latched` color, or on the face while pointed
  // at, or in a flat palette on the selection. An icon with no action is a reading, drawn in the
  // normal color, since greying it would suggest the reading is not valid.
  void paint(Painter &p, const Tree &, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    const auto &pictures = p.pictures;
    auto on = latched_.value_or(false);
    auto selected = false;
    if (e.action.valid() && colors.flat) {
      if (shown.held || on) {
        p.box(b, colors.selection);
        selected = true;
      } else if (shown.pointed) {
        p.box(b, colors.latched);
      }
    } else if (e.action.valid()) {
      if (on && !shown.held && !shown.pointed) {
        p.box(inset(b, 1), colors.latched);
      }
      if (shown.held || on) {
        p.sink(b);
      } else if (shown.pointed) {
        p.raise(b);
      }
    }
    {
      SkAutoCanvasRestore pushed(&p.canvas, true);
      float shift = shown.held || (on && !colors.flat) ? 1 : 0;
      p.canvas.translate(shift, shift);
      auto tint = (e.action.valid() && !e.enabled) ? colors.grayText
                  : selected                       ? colors.selectionText
                                                   : colors.text;
      if (graphed_) {
        if (const auto *picture = pictures.of(glyph_)) {
          p.picture(*picture, {b.x, b.y, kGraphGlyph, b.height}, tint);
        }
        Graph graph;
        graph.series.push_back({history_, std::nullopt, {}});
        graph.samples = static_cast<size_t>(kGraphWidth);
        graph.lines = 0;
        graph.every = 0;
        p.graph({b.x + kGraphGlyph, b.y + std::floor((b.height - kGraphHeight) / 2), kGraphWidth,
                 kGraphHeight},
                graph);
      } else if (glyph_ == Icon::Battery) {
        battery(p, b, value_, supply_, tint);
      } else if ((glyph_ == Icon::Wireless || glyph_ == Icon::Bluetooth) && value_ <= 0) {
        if (const auto *picture = pictures.of(glyph_)) {
          p.picture(*picture, b, colors.grayText);
        }
      } else if (const auto *picture = pictures.of(glyph_)) {
        // Given room for twice its size or more, as a file's picture in its preview is, it is drawn
        // at the largest whole multiple of its size that fits.
        auto size = picture->size();
        auto multiple =
            std::max(1.0f, std::floor(std::min(b.width / size.width(), b.height / size.height())));
        if (multiple > 1) {
          p.canvas.translate(b.x + b.width / 2, b.y + b.height / 2);
          p.canvas.scale(multiple, multiple);
          p.picture(*picture, {-size.width() / 2, -size.height() / 2, size.width(), size.height()},
                    tint);
        } else {
          p.picture(*picture, b, tint);
        }
      }
    }
    // A unit clear of the picture, or around the whole icon in a flat palette.
    if (shown.focused) {
      p.focus(colors.flat ? b : inset(b, 2));
    }
  }

private:
  // A graph icon's picture takes the usual square, and its graph a unit of readings each, 16
  // units tall, with 2 after it.
  static constexpr float kGraphGlyph = 22, kGraphWidth = 24, kGraphHeight = 16;

  Icon glyph_;
  float value_;
  Supply supply_;
  std::optional<bool> latched_;
  std::vector<float> history_;
  std::string reading_;
  bool graphed_ = false;
};

// What check boxes and radio buttons share: a 14-unit indicator on an 18-unit row, the label six
// units after it, and focus drawn around the label.
class IndicatorControl : public HeldControl {
public:
  // The indicator and its label, with room for the label's focus rule, on an 18-unit row that
  // grows with the text.
  Size measure(const Tree &tree, const Node &node, Constraints) const override {
    const auto &measure = tree.measurer();
    return {measure ? std::ceil(measure(node.element.label)) + 22 : 0, 18 + tree.textGrowth()};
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
      p.focus({x - 2, b.y + 1, p.width(e.label) + 4, b.height - 2});
    }
  }

protected:
  virtual void mark(Painter &p, const Node &node, Rect indicator, uint32_t fill, uint32_t rule,
                    uint32_t ink) const = 0;
};

// A check box bound to a boolean, or to a CheckState that can also be Mixed.
class CheckControl : public IndicatorControl {
public:
  explicit CheckControl(Binding<bool> checked) : checked_(std::move(checked)) {}
  explicit CheckControl(Binding<CheckState> state) : state_(std::move(state)) {}
  Role role() const override { return Role::Checkbox; }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = IndicatorControl::semantics(tree, node);
    result.checked = checkedOf(state());
    result.settable = result.enabled;
    return result;
  }
  // "on" or "off", as activating it would make it, running the action only for a change. A person
  // cannot make it mixed, so neither can this.
  bool set(Tree &tree, Node &node, std::string_view value) const override {
    if (value != "on" && value != "off") {
      return false;
    }
    if ((value == "on") != (state() == CheckState::On)) {
      activate(tree, node);
    }
    return true;
  }
  bool enabled(const Element &e) const override {
    return e.enabled && (checked_.valid() || state_.valid());
  }
  // Off becomes On, On becomes Off, and Mixed becomes On. The binding is written before the action.
  void activate(Tree &, Node &node) const override {
    auto action = node.element.action;
    if (state_.valid()) {
      state_.set(state() == CheckState::On ? CheckState::Off : CheckState::On);
    } else {
      checked_.set(!checked_.get());
    }
    action.invoke();
  }
  CheckState state() const {
    return state_.valid() ? state_.get() : checked_.get() ? CheckState::On : CheckState::Off;
  }

protected:
  void mark(Painter &p, const Node &, Rect indicator, uint32_t fill, uint32_t rule,
            uint32_t ink) const override {
    p.box(indicator, fill);
    p.ring(indicator, rule, rule);
    auto state = this->state();
    const auto *check = p.pictures.find(icons::controls::kCheck);
    if (state == CheckState::On && check) {
      p.picture(*check, indicator, ink);
    } else if (state == CheckState::Mixed) {
      drawing::PixelGrid grid(p.canvas);
      p.box({grid.x(indicator.x + 3), grid.y(indicator.y + 6), grid.width(8), grid.height(2)}, ink);
    }
  }

private:
  Binding<bool> checked_;
  Binding<CheckState> state_;
};

// A radio button: selecting it writes its choice to the binding the members of its group share.
class RadioControl : public IndicatorControl {
public:
  RadioControl(std::string choice, Binding<std::string> value)
      : choice_(std::move(choice)), value_(std::move(value)) {}
  Role role() const override { return Role::RadioButton; }
  // Choices are unique within a group.
  bool valid(const Element &, std::span<const Element *const> earlier) const override {
    return std::none_of(earlier.begin(), earlier.end(), [&](const Element *other) {
      const auto &radio = static_cast<const RadioControl &>(*other->control);
      return radio.value_.same(value_) && radio.choice_ == choice_;
    });
  }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = IndicatorControl::semantics(tree, node);
    result.checked = checkedOf(selected());
    result.settable = result.enabled;
    return result;
  }
  // "on" selects it, as activating it would; a person can only turn a radio button off by selecting
  // another, so "off" is refused.
  bool set(Tree &tree, Node &node, std::string_view value) const override {
    if (value != "on") {
      return false;
    }
    activate(tree, node);
    return true;
  }
  bool enabled(const Element &e) const override { return e.enabled && value_.valid(); }

  // A group shares one stop: its selected enabled member, or its first enabled one.
  Id tabStop(Tree &tree, Node &node) const override {
    auto members = group(tree);
    for (auto *member : members) {
      if (of(*member).selected()) {
        return member->id;
      }
    }
    return members.empty() ? node.id : members.front()->id;
  }
  // The arrows move through the group's enabled members, wrapping, and select as they go.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (!press.control && (press.key == Key::Left || press.key == Key::Right ||
                           press.key == Key::Up || press.key == Key::Down)) {
      auto members = group(tree);
      auto found = std::find(members.begin(), members.end(), &node);
      bool previous = press.key == Key::Left || press.key == Key::Up;
      auto index =
          (size_t(found - members.begin()) + (previous ? members.size() - 1 : 1)) % members.size();
      auto id = members[index]->id;
      tree.focusOn(id);
      tree.revealFocus();
      // Activation runs last: its callback can replace the tree.
      if (auto *chosen = tree.node(id)) {
        chosen->element.control->activate(tree, *chosen);
      }
      return true;
    }
    return HeldControl::key(tree, node, press);
  }
  // Selects its choice, never deselects, and runs the action only when that changed the value.
  void activate(Tree &, Node &node) const override {
    if (selected()) {
      return;
    }
    auto action = node.element.action;
    value_.set(choice_);
    action.invoke();
  }

protected:
  void mark(Painter &p, const Node &, Rect indicator, uint32_t fill, uint32_t rule,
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
    if (selected()) {
      auto dot =
          SkRect::MakeXYWH(outer.centerX() - grid.width(6) / 2,
                           outer.centerY() - grid.height(6) / 2, grid.width(6), grid.height(6));
      paint.setColor(drawing::opaque(ink));
      p.canvas.drawOval(dot, paint);
    }
  }

private:
  bool selected() const { return value_.get() == choice_; }
  static const RadioControl &of(const Node &node) {
    return static_cast<const RadioControl &>(*node.element.control);
  }
  // The enabled radio buttons sharing this one's binding, in declaration order.
  std::vector<Node *> group(Tree &tree) const {
    std::vector<Node *> members;
    tree.each([&](Node &node) {
      const auto *radio = dynamic_cast<const RadioControl *>(node.element.control.get());
      if (radio && ui::enabled(node.element) && radio->value_.same(value_)) {
        members.push_back(&node);
      }
    });
    return members;
  }

  std::string choice_;
  Binding<std::string> value_;
};

// A row of a menu: a gutter for its mark, its label, and its shortcut at the right. A menu's
// keys and presses are the tree's; see Tree::key.
class MenuItemControl : public Control {
public:
  MenuItemControl(MenuMark mark, std::string shortcut)
      : mark_(mark), shortcut_(std::move(shortcut)) {}
  Role role() const override { return Role::MenuItem; }
  // A check or radio mark is its checked state.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    if (mark_ != MenuMark::None) {
      result.checked = Checked::On;
    }
    return result;
  }
  const std::string &shortcut() const { return shortcut_; }
  Size measure(const Tree &tree, const Node &, Constraints) const override {
    return {0, MenuMetrics::kRow + tree.textGrowth()};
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
    const auto *check = p.pictures.find(icons::controls::kCheck);
    if (mark_ == MenuMark::Check && check) {
      p.picture(*check, mark, ink);
    } else if (mark_ == MenuMark::Radio) {
      SkPaint dot;
      dot.setColor(drawing::opaque(ink));
      dot.setAntiAlias(true);
      p.canvas.drawCircle(mark.x + 7, mark.y + 7, 2.5f, dot);
    }
    auto textRight = b.x + b.width - 4;
    if (!shortcut_.empty()) {
      auto x = textRight - p.width(shortcut_);
      p.text(shortcut_, x, b.y, b.height, ink);
      textRight = x - 20;
    }
    SkAutoCanvasRestore labelRestore(&p.canvas, true);
    p.canvas.clipRect(SkRect::MakeXYWH(b.x + MenuMetrics::kGutter, b.y,
                                       std::max(0.0f, textRight - b.x - MenuMetrics::kGutter),
                                       b.height));
    p.text(e.label, b.x + MenuMetrics::kGutter, b.y, b.height, ink);
  }

private:
  MenuMark mark_;
  std::string shortcut_;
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

const std::shared_ptr<const Control> &labelControl(LabelStyle style, bool wrap) {
  static const std::shared_ptr<const Control> made[5][2] = {
      {std::make_shared<const LabelControl>(LabelStyle::Normal, false),
       std::make_shared<const LabelControl>(LabelStyle::Normal, true)},
      {std::make_shared<const LabelControl>(LabelStyle::Heading, false),
       std::make_shared<const LabelControl>(LabelStyle::Heading, true)},
      {std::make_shared<const LabelControl>(LabelStyle::Secondary, false),
       std::make_shared<const LabelControl>(LabelStyle::Secondary, true)},
      {std::make_shared<const LabelControl>(LabelStyle::Tabular, false),
       std::make_shared<const LabelControl>(LabelStyle::Tabular, true)},
      {std::make_shared<const LabelControl>(LabelStyle::Display, false),
       std::make_shared<const LabelControl>(LabelStyle::Display, true)}};
  return made[static_cast<size_t>(style)][wrap ? 1 : 0];
}
Element text(std::string key, std::string text, LabelStyle style, bool wrap) {
  Element result;
  result.key = std::move(key);
  result.control = labelControl(style, wrap);
  result.width = fill();
  result.label = std::move(text);
  return result;
}
// An element of `control` named `name`, as wide as its content.
Element named(std::string key, std::string name, std::shared_ptr<const Control> control,
              Action action = {}) {
  Element result;
  result.key = std::move(key);
  result.control = std::move(control);
  result.label = std::move(name);
  result.action = std::move(action);
  return result;
}
} // namespace

Element label(std::string key, std::string text, LabelStyle style) {
  return ui::text(std::move(key), std::move(text), style, false);
}
Element paragraph(std::string key, std::string text, LabelStyle style) {
  return ui::text(std::move(key), std::move(text), style, true);
}
Element spacer(std::string key) { return label(std::move(key), {}); }
Element button(std::string key, std::string name, Action action, bool available) {
  static const auto made = std::make_shared<const ButtonControl>(false);
  auto result = named(std::move(key), std::move(name), made, std::move(action));
  result.enabled = available;
  return result;
}
Element defaultButton(std::string key, std::string name, Action action, bool available) {
  static const auto made = std::make_shared<const ButtonControl>(true);
  auto result = named(std::move(key), std::move(name), made, std::move(action));
  result.enabled = available;
  return result;
}
Element menuItem(std::string key, std::string name, Action action, bool available, MenuMark mark,
                 std::string shortcut) {
  auto result =
      named(std::move(key), std::move(name),
            std::make_shared<const MenuItemControl>(mark, std::move(shortcut)), std::move(action));
  result.enabled = available;
  return result;
}
Element separator(std::string key) {
  static const auto made = std::make_shared<const SeparatorControl>();
  return named(std::move(key), {}, made);
}
float menuHeight(const Element &menu, float growth) {
  float height = 2 * MenuMetrics::kInset;
  for (const auto &item : menu.children) {
    height += item.role() == Role::Separator ? MenuMetrics::kSeparator : MenuMetrics::kRow + growth;
  }
  return height;
}
float menuWidth(const Element &menu, const std::function<float(std::string_view)> &measure) {
  float width = 0;
  for (const auto &item : menu.children) {
    const auto *control = dynamic_cast<const MenuItemControl *>(item.control.get());
    if (control && measure) {
      const auto &shortcut = control->shortcut();
      width =
          std::max(width, measure(item.label) + (shortcut.empty() ? 0 : 20 + measure(shortcut)));
    }
  }
  return std::ceil(width) + MenuMetrics::kGutter + 8 + 2 * MenuMetrics::kInset;
}
Element checkbox(std::string key, std::string name, Binding<bool> value, Action changed) {
  return named(std::move(key), std::move(name),
               std::make_shared<const CheckControl>(std::move(value)), std::move(changed));
}
Element checkbox(std::string key, std::string name, Binding<CheckState> value, Action changed) {
  return named(std::move(key), std::move(name),
               std::make_shared<const CheckControl>(std::move(value)), std::move(changed));
}
CheckState checkboxState(const Element &element) {
  const auto *control = dynamic_cast<const CheckControl *>(element.control.get());
  return control ? control->state() : CheckState::Off;
}
Element radioButton(std::string key, std::string name, std::string choice,
                    Binding<std::string> value, Action changed) {
  return named(std::move(key), std::move(name),
               std::make_shared<const RadioControl>(std::move(choice), std::move(value)),
               std::move(changed));
}
Element icon(std::string key, Icon glyph, std::string name, Action action, float value,
             Supply supply) {
  auto result = named(std::move(key), std::move(name),
                      std::make_shared<const IconControl>(glyph, value, supply), std::move(action));
  // The battery lies on its side, so it is wider than the square the other pictures fit.
  result.width = (glyph == Icon::Battery) ? 30 : 22;
  return result;
}
Element graphIcon(std::string key, Icon glyph, std::string name, std::vector<float> history,
                  std::string value, Action action) {
  auto result =
      named(std::move(key), std::move(name),
            std::make_shared<const IconControl>(glyph, std::move(history), std::move(value)),
            std::move(action));
  result.width = kGraphIconWidth;
  return result;
}
Element latch(std::string key, Icon glyph, std::string name, bool on, Action action) {
  auto result = named(std::move(key), std::move(name),
                      std::make_shared<const IconControl>(glyph, 0.0f, Supply::Battery, on),
                      std::move(action));
  result.width = 22;
  return result;
}
} // namespace desktop::ui
