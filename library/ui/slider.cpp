#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ui/control.h>

// The slider: a trackbar in whole steps whose thumb a press captures the pointer for. See
// library/ui/README.md#sliders.
namespace desktop::ui {
namespace {
// A slider's range, how far an arrow key and Page Up or Down move it, which way it runs, and
// whether the wheel moves it.
struct Track {
  float minimum, maximum, step, page;
  Orientation orientation;
  SliderWheel wheel;
};

// A slider's value kept to its range and to whole steps from its minimum.
float kept(const Track &slider, float value) {
  if (!std::isfinite(value)) {
    value = slider.minimum;
  }
  if (value <= slider.minimum || value >= slider.maximum) {
    return std::clamp(value, slider.minimum, slider.maximum);
  }
  auto steps = std::round((value - slider.minimum) / slider.step);
  return std::clamp(slider.minimum + steps * slider.step, slider.minimum, slider.maximum);
}

struct SliderState : ControlState {
  float grab = 0; // how far along the thumb a press took hold of it
};

class SliderControl : public Control {
public:
  SliderControl(Binding<float> value, Track track) : value_(std::move(value)), track_(track) {}
  Role role() const override { return Role::Slider; }
  bool enabled(const Element &e) const override { return e.enabled && value_.valid(); }
  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<SliderState>();
  }
  // A drag goes on through a declaration with the same binding and axis, and stops otherwise.
  void updated(Tree &tree, Node &node, const Element &previous) const override {
    const auto &before = *of(previous);
    if (tree.captured() == node.id &&
        (track_.orientation != before.track_.orientation || !value_.same(before.value_))) {
      tree.dropCapture();
    }
  }
  // A horizontal one is a control's height, growing with the text as the fields it lines up with
  // do, with its track and thumb centered in it.
  Size measure(const Tree &tree, const Node &, Constraints) const override {
    return {0, track_.orientation == Orientation::Horizontal ? 22 + tree.textGrowth() : 100.0f};
  }

  // Its range and value, and that it can be moved a step either way.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.minimum = track_.minimum;
    result.maximum = track_.maximum;
    result.current = value_.get();
    char text[32];
    std::snprintf(text, sizeof text, "%g", result.current);
    result.value = text;
    result.settable = result.enabled;
    if (result.focusable) {
      result.actions = {Act::Focus, Act::Increment, Act::Decrement};
    }
    return result;
  }
  bool act(Tree &, Node &node, Act act) const override {
    if (!enabled(node.element) || (act != Act::Increment && act != Act::Decrement)) {
      return false;
    }
    return slide(node, value_.get() + (act == Act::Increment ? track_.step : -track_.step));
  }
  // A number within its range, which lands on a whole step as a drag to it would.
  bool set(Tree &, Node &node, std::string_view value) const override {
    std::string text(value);
    char *end = nullptr;
    const float parsed = std::strtof(text.c_str(), &end);
    if (text.empty() || *end != '\0' || !std::isfinite(parsed) || parsed < track_.minimum ||
        parsed > track_.maximum) {
      return false;
    }
    slide(node, parsed);
    return true;
  }

  // A trackbar with no ticks: a sunken channel in `latched`, and a face-grey thumb with a rule at
  // rest that raises while the pointer is on the slider or holds it. With no ticks on either side,
  // the thumb is square-ended, as Windows draws such a trackbar. Focus (Painter::focus)
  // surrounds the thumb's row or column. In a flat palette the channel is a plain `latched` track
  // and the thumb a plate in the secondary text color, brightening to the text color while the
  // pointer is on the slider or holds it.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto b = node.bounds;
    const auto &colors = p.colors;
    auto bar = Trackbar::of(node);
    p.box(bar.channel, colors.latched);
    auto engaged = shown.pointed || tree.captured() == node.id;
    if (colors.flat) {
      p.box(bar.thumb, !shown.available ? colors.grayText
                       : engaged        ? colors.text
                                        : colors.secondaryText);
    } else {
      p.sink(bar.channel);
      p.box(bar.thumb, colors.face);
      if (shown.available && engaged) {
        p.raise(bar.thumb);
      } else {
        p.ring(bar.thumb, colors.shadow, colors.shadow);
      }
    }
    if (shown.focused) {
      auto focus = track_.orientation == Orientation::Horizontal
                       ? Rect{b.x, bar.thumb.y - 2, b.width, bar.thumb.height + 4}
                       : Rect{bar.thumb.x - 2, b.y, bar.thumb.width + 4, b.height};
      p.focus(focus);
    }
  }

  // Up and Right move a step up, Down and Left a step down, Page Up and Page Down a page, and Home
  // and End go to the ends. Space does nothing.
  bool key(Tree &, Node &node, const KeyPress &press) const override {
    if (press.control) {
      return false;
    }
    auto value = value_.get();
    switch (press.key) {
    case Key::Up:
    case Key::Right:
      return slide(node, value + track_.step);
    case Key::Down:
    case Key::Left:
      return slide(node, value - track_.step);
    case Key::PageUp:
      return slide(node, value + track_.page);
    case Key::PageDown:
      return slide(node, value - track_.page);
    case Key::Home:
      return slide(node, track_.minimum);
    case Key::End:
      return slide(node, track_.maximum);
    default:
      return false;
    }
  }

  // Held by the point it was taken by, or by its middle after jumping to a press beside it.
  Grip press(Tree &, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<SliderState>(node);
    auto bar = Trackbar::of(node);
    bool horizontal = track_.orientation == Orientation::Horizontal;
    float position = horizontal ? press.x : press.y;
    if (bar.thumb.contains(press.x, press.y)) {
      state.grab = position - (horizontal ? bar.thumb.x : bar.thumb.y);
    } else {
      state.grab = Trackbar::kThumbHeight / 2;
      slide(node, Trackbar::valueAt(node.element, bar, position - state.grab));
    }
    return Grip::Capture;
  }
  // The thumb follows the pointer, keeping the point it was taken by under it, wherever the
  // pointer goes; the compositor keeps sending the motion while the button is down.
  bool drag(Tree &, Node &node, float x, float y) const override {
    float position = track_.orientation == Orientation::Horizontal ? x : y;
    return slide(node, Trackbar::valueAt(node.element, Trackbar::of(node),
                                         position - stateOf<SliderState>(node)->grab));
  }
  // Each detent is a step, away from the user up, where it takes the wheel; otherwise the wheel
  // goes on to the region around it.
  std::optional<bool> wheel(Tree &tree, Node &node, float distance) const override {
    if (track_.wheel != SliderWheel::Step) {
      return {};
    }
    auto moved = tree.wheelSteps(node.id, distance, kWheelDetent);
    return moved != 0 && slide(node, value_.get() - static_cast<float>(moved) * track_.step);
  }

  // The slider an element declares, or null.
  static const SliderControl *of(const Element &element) {
    return dynamic_cast<const SliderControl *>(element.control.get());
  }
  float value() const { return value_.get(); }
  const Track &track() const { return track_; }

private:
  // Moves to `value`, kept to the range and steps, and runs the action if that changed it. The
  // action runs last, since it may replace the tree.
  bool slide(Node &node, float value) const {
    auto next = kept(track_, value);
    if (next == value_.get()) {
      return false;
    }
    auto action = node.element.action;
    value_.set(next);
    action.invoke();
    return true;
  }

  Binding<float> value_;
  Track track_;
};
} // namespace

Trackbar Trackbar::of(const Node &slider) {
  Trackbar result;
  const auto *control = SliderControl::of(slider.element);
  if (!control) {
    return result;
  }
  const auto &e = control->track();
  const auto b = slider.bounds;
  float range = e.maximum - e.minimum;
  float fraction = range > 0 ? (kept(e, control->value()) - e.minimum) / range : 0;
  bool horizontal = e.orientation == Orientation::Horizontal;
  result.start = horizontal ? b.x : b.y;
  result.travel = std::max(0.0f, (horizontal ? b.width : b.height) - kThumbHeight);
  float position =
      result.start + std::round((horizontal ? fraction : 1 - fraction) * result.travel);
  if (horizontal) {
    result.thumb = {position, b.y + std::floor((b.height - kThumbWidth) / 2), kThumbHeight,
                    kThumbWidth};
    result.channel = {b.x + kChannelInset,
                      result.thumb.y + std::floor((kThumbWidth - kChannelWidth) / 2),
                      std::max(0.0f, b.width - 2 * kChannelInset), kChannelWidth};
  } else {
    result.thumb = {b.x + std::floor((b.width - kThumbWidth) / 2), position, kThumbWidth,
                    kThumbHeight};
    result.channel = {result.thumb.x + std::floor((kThumbWidth - kChannelWidth) / 2),
                      b.y + kChannelInset, kChannelWidth,
                      std::max(0.0f, b.height - 2 * kChannelInset)};
  }
  return result;
}
float Trackbar::valueAt(const Element &element, const Trackbar &bar, float position) {
  const auto *control = SliderControl::of(element);
  if (!control) {
    return 0;
  }
  const auto &slider = control->track();
  if (bar.travel <= 0) {
    return slider.minimum;
  }
  float fraction = std::clamp((position - bar.start) / bar.travel, 0.0f, 1.0f);
  if (slider.orientation == Orientation::Vertical) {
    fraction = 1 - fraction;
  }
  return kept(slider, slider.minimum + fraction * (slider.maximum - slider.minimum));
}

Element slider(std::string key, std::string name, Binding<float> value, float minimum,
               float maximum, float step, float page, Action changed, Orientation orientation,
               SliderWheel wheel) {
  Element result;
  result.key = std::move(key);
  result.label = std::move(name);
  step = step > 0 ? step : 1;
  result.control = std::make_shared<const SliderControl>(
      std::move(value),
      Track{minimum, std::max(minimum, maximum), step, page > 0 ? page : step, orientation, wheel});
  result.action = std::move(changed);
  return result;
}
} // namespace desktop::ui
