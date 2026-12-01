#include "include/effects/SkGradient.h"
#include <algorithm>
#include <cmath>
#include <span>
#include <ui/control.h>

// The color picker: a swatch that opens an HSV panel over the window as the tree's overlay. See
// library/ui/README.md#color-picking.
namespace desktop::ui {
namespace {
SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }

struct ColorState : ControlState {
  // While the panel is open: the binding it writes, the value it last read or wrote, the color
  // that value is, and what a press on the panel is dragging.
  Binding<std::string> binding;
  std::string value;
  ColorHSV color;
  enum class Drag { None, Spectrum, Hue } drag = Drag::None;
};

class PickerControl : public Control {
public:
  explicit PickerControl(Binding<std::string> value) : value_(std::move(value)) {}
  Role role() const override { return Role::ColorPicker; }
  bool enabled(const Element &e) const override { return e.enabled && value_.valid(); }
  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<ColorState>();
  }

  // A changed binding closes the panel; an external change to the same one moves its markers.
  void updated(Tree &tree, Node &node, const Element &) const override {
    if (tree.overlay() != node.id) {
      return;
    }
    auto &state = *stateOf<ColorState>(node);
    if (!enabled(node.element) || !value_.same(state.binding)) {
      tree.closeOverlay();
    } else {
      sync(state);
    }
  }

  // Its color, and whether its panel is open.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.value = value_.get();
    result.expanded = tree.overlay() == node.id;
    result.settable = result.enabled;
    if (result.focusable) {
      result.actions = {Act::Focus, Act::Activate, result.expanded ? Act::Collapse : Act::Expand};
    }
    return result;
  }
  // Activate and Expand open its panel, and Collapse closes it, keeping what it chose.
  bool act(Tree &tree, Node &node, Act act) const override {
    bool opened = tree.overlay() == node.id;
    if (!enabled(node.element)) {
      return false;
    }
    if ((act == Act::Activate || act == Act::Expand) && !opened) {
      return open(tree, node);
    }
    return act == Act::Collapse && opened && tree.closeOverlay();
  }
  // A color as #RRGGBB, written in capitals as the panel writes it, which an open panel then shows.
  bool set(Tree &tree, Node &node, std::string_view value) const override {
    auto rgb = parseColor(value);
    if (!rgb) {
      return false;
    }
    auto written = formatColor(*rgb);
    if (written != value_.get()) {
      value_.set(std::move(written));
      if (tree.overlay() == node.id) {
        sync(*stateOf<ColorState>(node));
      }
      auto action = node.element.action;
      action.invoke();
    }
    return true;
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto b = node.bounds;
    const auto &colors = p.colors;
    bool open = tree.overlay() == node.id;
    p.box(b, colors.face);
    if (open) {
      p.sink(b);
    } else if (shown.pointed) {
      p.raise(b);
    } else {
      p.ring(b, colors.shadow, colors.shadow);
    }
    Rect swatch{b.x + 4, b.y + 4, std::max(0.0f, b.width - 18), std::max(0.0f, b.height - 8)};
    auto rgb = parseColor(value_.get());
    p.box(swatch, shown.available && rgb ? *rgb : colors.face);
    p.ring(swatch, colors.shadow, colors.shadow);
    // Empty is no color rather than a wrong one, as an optional setting left unset is.
    if (!rgb && !value_.get().empty()) {
      p.text("?", swatch.x + 3, swatch.y, swatch.height, colors.grayText);
    }
    p.dropArrow(b.x + b.width - 11, b.y + (b.height - 4) / 2,
                shown.available ? colors.text : colors.grayText);
    if (shown.focused && !open) {
      p.focus({b.x + 2, b.y + 2, std::max(0.0f, b.width - 4), std::max(0.0f, b.height - 4)});
    }
  }

  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.control) {
      return false;
    }
    if (press.key == Key::Space) {
      return !press.repeat && open(tree, node);
    }
    return false;
  }
  Grip press(Tree &tree, Node &node, const PointerPress &) const override {
    open(tree, node);
    return Grip::Taken;
  }

  void paintOverlay(Painter &p, const Tree &tree, const Node &node) const override {
    auto shown = panel(tree, node);
    if (!shown.shown) {
      return;
    }
    auto &canvas = p.canvas;
    const auto &colors = p.colors;
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(rect(shown.panel));
    p.box(shown.panel, colors.face);
    p.ring(shown.panel, colors.shadow, colors.shadow);
    auto gradient = [&](Rect area, std::span<const SkColor4f> stops, bool vertical) {
      if (area.width <= 0 || area.height <= 0) {
        return;
      }
      const SkPoint points[] = {
          {area.x, area.y},
          {area.x + (vertical ? 0 : area.width), area.y + (vertical ? area.height : 0)}};
      SkPaint paint;
      paint.setShader(
          SkShaders::LinearGradient(points, SkGradient({stops, SkTileMode::kClamp}, {})));
      canvas.drawRect(rect(area), paint);
    };
    auto pure = ColorHSV{shown.color.hue, 1, 1}.rgb();
    const SkColor4f saturation[] = {SkColor4f::FromColor(0xffffffff),
                                    SkColor4f::FromColor(drawing::opaque(pure))};
    gradient(shown.spectrum, saturation, false);
    const SkColor4f brightness[] = {SkColor4f::FromColor(0x00000000),
                                    SkColor4f::FromColor(0xff000000)};
    gradient(shown.spectrum, brightness, true);
    const SkColor4f hues[] = {SkColor4f::FromColor(0xffff0000), SkColor4f::FromColor(0xffffff00),
                              SkColor4f::FromColor(0xff00ff00), SkColor4f::FromColor(0xff00ffff),
                              SkColor4f::FromColor(0xff0000ff), SkColor4f::FromColor(0xffff00ff),
                              SkColor4f::FromColor(0xffff0000)};
    gradient(shown.hue, hues, false);
    // Fixed white and black markers stay visible independently of the selected appearance colors.
    if (shown.spectrum.width > 0 && shown.spectrum.height > 0) {
      SkAutoCanvasRestore markerRestore(&canvas, true);
      canvas.clipRect(rect(shown.spectrum));
      float x = shown.spectrum.x + shown.color.saturation * shown.spectrum.width;
      float y = shown.spectrum.y + (1 - shown.color.brightness) * shown.spectrum.height;
      SkPaint marker;
      marker.setAntiAlias(true);
      marker.setStyle(SkPaint::kStroke_Style);
      marker.setStrokeWidth(1);
      marker.setColor(0xff000000);
      canvas.drawCircle(x, y, 4, marker);
      marker.setColor(0xffffffff);
      canvas.drawCircle(x, y, 3, marker);
    }
    if (shown.hue.width > 0 && shown.hue.height > 0) {
      SkAutoCanvasRestore markerRestore(&canvas, true);
      canvas.clipRect(rect(shown.hue));
      float x = shown.hue.x + shown.color.hue * shown.hue.width;
      p.ring({x - 2, shown.hue.y, 5, shown.hue.height}, 0, 0);
      p.ring({x - 1, shown.hue.y + 1, 3, std::max(0.0f, shown.hue.height - 2)}, 0xffffff, 0xffffff);
    }
    float help = shown.hue.y + shown.hue.height + 6;
    float line = 18 + tree.textGrowth();
    p.text("Arrows: saturation / brightness", shown.panel.x + 8, help, line, colors.text);
    p.text("Ctrl+Left/Right: hue", shown.panel.x + 8, help + line, line, colors.text);
  }

  bool overlayKey(Tree &tree, Node &node, const KeyPress &press) const override {
    auto &state = *stateOf<ColorState>(node);
    if (press.key == Key::Escape || press.key == Key::Enter || press.key == Key::Space) {
      return !press.repeat && tree.closeOverlay();
    }
    auto before = state.color;
    auto &color = state.color;
    if (press.control && (press.key == Key::Left || press.key == Key::Right)) {
      color.hue = std::fmod(color.hue + (press.key == Key::Left ? -1.0f : 1.0f) / 360 + 1, 1.0f);
    } else if (!press.control) {
      switch (press.key) {
      case Key::Left:
        color.saturation = std::max(0.0f, color.saturation - 0.01f);
        break;
      case Key::Right:
        color.saturation = std::min(1.0f, color.saturation + 0.01f);
        break;
      case Key::Down:
        color.brightness = std::max(0.0f, color.brightness - 0.01f);
        break;
      case Key::Up:
        color.brightness = std::min(1.0f, color.brightness + 0.01f);
        break;
      default:
        return false;
      }
    } else {
      return false;
    }
    bool changed = moved(before, color);
    return write(tree, node) || changed;
  }
  bool overlayPress(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<ColorState>(node);
    auto shown = panel(tree, node);
    if (shown.spectrum.contains(x, y)) {
      state.drag = ColorState::Drag::Spectrum;
      dragPanel(tree, node, x, y);
    } else if (shown.hue.contains(x, y)) {
      state.drag = ColorState::Drag::Hue;
      dragPanel(tree, node, x, y);
    } else if (!shown.panel.contains(x, y)) {
      tree.closeOverlay();
    }
    return true;
  }
  bool overlayHover(Tree &tree, Node &node, float x, float y) const override {
    auto id = node.id;
    auto inside = node.clip.contains(x, y);
    bool changed = dragPanel(tree, node, x, y);
    // The drag's action may have replaced the tree, so the swatch is found again by its ID.
    return tree.hoverOn(inside ? id : Id{}) || changed;
  }
  bool overlayRelease(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<ColorState>(node);
    bool dragged = state.drag != ColorState::Drag::None;
    bool changed = dragPanel(tree, node, x, y);
    if (auto *still = tree.node(tree.overlay()); still && stateOf<ColorState>(*still)) {
      stateOf<ColorState>(*still)->drag = ColorState::Drag::None;
    }
    return dragged || changed;
  }
  // Dismisses rather than scrolling, so the panel cannot drift away from its swatch.
  std::optional<bool> overlayWheel(Tree &tree, Node &, float, float, float) const override {
    return tree.closeOverlay();
  }
  // A drag in the panel goes on outside it, and a popup showing it has the pointer.
  bool overlayHolds(const Tree &tree, const Node &node) const override {
    return tree.overlayHosted() || stateOf<ColorState>(node)->drag != ColorState::Drag::None;
  }
  // A popup hangs below the swatch, the panel's size, so the panel can leave the window.
  std::optional<OverlayPopup> overlayPopup(const Tree &tree, const Node &node) const override {
    return OverlayPopup{node.bounds, kWidth, height(tree)};
  }
  void closed(Tree &tree, Node &node) const override {
    auto &state = *stateOf<ColorState>(node);
    state.binding = {};
    state.drag = ColorState::Drag::None;
    tree.hoverOn({});
  }

  // The panel: the area a popup was granted, or else below the swatch, or above it when there is
  // no room, inside the window.
  static ColorPanel panel(const Tree &tree, const Node &node) {
    ColorPanel result;
    const auto *state = stateOf<ColorState>(node);
    if (!state || tree.overlay() != node.id || !ui::enabled(node.element)) {
      return result;
    }
    float x = 0, y = 0, width = 0, height = 0;
    if (tree.overlayHosted()) {
      auto area = tree.overlayArea();
      if (area.width <= 0 || area.height <= 0) {
        return result;
      }
      x = area.x;
      y = area.y;
      width = area.width;
      height = area.height;
    } else {
      auto window = tree.area();
      width = std::min(kWidth, window.width);
      height = std::min(PickerControl::height(tree), window.height);
      x = std::clamp(node.bounds.x, 0.0f, window.width - width);
      float below = node.bounds.y + node.bounds.height;
      y = below + height <= window.height ? below : node.bounds.y - height;
      y = std::clamp(y, 0.0f, window.height - height);
    }
    result.shown = true;
    result.panel = {x, y, width, height};
    // Below the spectrum: the hue strip, then two lines of help, which grow with the text.
    float inside = std::max(0.0f, width - 16),
          spectrumHeight = std::max(0.0f, height - 78 - 2 * tree.textGrowth());
    result.spectrum = {x + 8, y + 8, inside, spectrumHeight};
    result.hue = {x + 8, y + 16 + spectrumHeight, inside,
                  std::clamp(height - spectrumHeight - 24, 0.0f, 16.0f)};
    result.color = state->color;
    return result;
  }

private:
  // The panel at the default font; its help lines grow with the text.
  static constexpr float kWidth = 220, kHeight = 206;
  static float height(const Tree &tree) { return kHeight + 2 * tree.textGrowth(); }

  static bool moved(const ColorHSV &before, const ColorHSV &after) {
    return before.hue != after.hue || before.saturation != after.saturation ||
           before.brightness != after.brightness;
  }
  static void sync(ColorState &state) {
    auto value = state.binding.get();
    if (value != state.value) {
      state.value = value;
      state.color = ColorHSV::fromRGB(parseColor(value).value_or(0));
    }
  }
  bool open(Tree &tree, Node &node) const {
    auto &state = *stateOf<ColorState>(node);
    tree.openOverlay(node.id);
    state.binding = value_;
    state.value.clear();
    state.color = {};
    state.drag = ColorState::Drag::None;
    sync(state);
    tree.hoverOn(node.id);
    return true;
  }
  // Writes the panel's color to the binding and runs the action, last, if that changed it.
  bool write(Tree &tree, Node &node) const {
    auto &state = *stateOf<ColorState>(node);
    if (!ui::enabled(node.element)) {
      return tree.closeOverlay();
    }
    auto value = formatColor(state.color.rgb());
    if (value == state.binding.get()) {
      return false;
    }
    state.value = value;
    state.binding.set(std::move(value));
    auto action = node.element.action;
    action.invoke();
    return true;
  }
  bool dragPanel(Tree &tree, Node &node, float x, float y) const {
    auto &state = *stateOf<ColorState>(node);
    if (state.drag == ColorState::Drag::None) {
      return false;
    }
    auto shown = panel(tree, node);
    auto area = state.drag == ColorState::Drag::Hue ? shown.hue : shown.spectrum;
    if (!shown.shown || area.width <= 0 || area.height <= 0) {
      return false;
    }
    auto before = state.color;
    float along = std::clamp((x - area.x) / area.width, 0.0f, 1.0f);
    if (state.drag == ColorState::Drag::Hue) {
      state.color.hue = along;
    } else {
      state.color.saturation = along;
      state.color.brightness = 1 - std::clamp((y - area.y) / area.height, 0.0f, 1.0f);
    }
    bool changed = moved(before, state.color);
    return write(tree, node) || changed;
  }

  Binding<std::string> value_;
};

} // namespace

const Id &ColorPicker::opened(const Tree &tree) {
  static const Id none;
  const auto *node = tree.overlay().empty() ? nullptr : tree.find(tree.overlay());
  return node && stateOf<ColorState>(*node) ? tree.overlay() : none;
}
ColorPanel ColorPicker::panel(const Tree &tree) {
  const auto *node = opened(tree).empty() ? nullptr : tree.find(tree.overlay());
  return node ? PickerControl::panel(tree, *node) : ColorPanel{};
}

Element colorPicker(std::string key, std::string name, Binding<std::string> value, Action changed) {
  Element swatch;
  swatch.key = "swatch";
  swatch.label = name;
  swatch.control = std::make_shared<const PickerControl>(value);
  swatch.action = changed;
  swatch.width = 44;
  auto hex = field("hex", std::move(name), value,
                   {.compact = true, .maxLength = 7, .finished = std::move(changed)});
  hex.width = 90;
  return row(std::move(key), {std::move(swatch), std::move(hex)});
}
std::optional<uint32_t> parseColor(std::string_view hex) {
  if (hex.size() != 7 || hex.front() != '#') {
    return {};
  }
  uint32_t rgb = 0;
  for (char c : hex.substr(1)) {
    int digit = c >= '0' && c <= '9'   ? c - '0'
                : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                       : -1;
    if (digit < 0) {
      return {};
    }
    rgb = (rgb << 4) | static_cast<uint32_t>(digit);
  }
  return rgb;
}
std::string formatColor(uint32_t rgb) {
  std::string hex = "#000000";
  constexpr char digits[] = "0123456789ABCDEF";
  for (size_t i = 1; i < hex.size(); ++i) {
    hex[i] = digits[(rgb >> ((6 - i) * 4)) & 15];
  }
  return hex;
}
ColorHSV ColorHSV::fromRGB(uint32_t rgb) {
  float r = ((rgb >> 16) & 255) / 255.0f;
  float g = ((rgb >> 8) & 255) / 255.0f;
  float b = (rgb & 255) / 255.0f;
  float high = std::max({r, g, b}), low = std::min({r, g, b}), delta = high - low;
  ColorHSV color{0, high > 0 ? delta / high : 0, high};
  if (delta > 0) {
    float sector = high == r   ? (g - b) / delta
                   : high == g ? (b - r) / delta + 2
                               : (r - g) / delta + 4;
    color.hue = sector / 6;
    if (color.hue < 0) {
      color.hue += 1;
    }
  }
  return color;
}
uint32_t ColorHSV::rgb() const {
  float h = std::clamp(hue, 0.0f, 1.0f) * 6;
  float s = std::clamp(saturation, 0.0f, 1.0f), v = std::clamp(brightness, 0.0f, 1.0f);
  float chroma = v * s, x = chroma * (1 - std::abs(std::fmod(h, 2.0f) - 1)), m = v - chroma;
  float r = 0, g = 0, b = 0;
  switch (static_cast<int>(h) % 6) {
  case 0:
    r = chroma;
    g = x;
    break;
  case 1:
    r = x;
    g = chroma;
    break;
  case 2:
    g = chroma;
    b = x;
    break;
  case 3:
    g = x;
    b = chroma;
    break;
  case 4:
    r = x;
    b = chroma;
    break;
  case 5:
    r = chroma;
    b = x;
    break;
  }
  auto byte = [m](float channel) {
    return static_cast<uint32_t>(std::lround((channel + m) * 255));
  };
  return (byte(r) << 16) | (byte(g) << 8) | byte(b);
}
} // namespace desktop::ui
