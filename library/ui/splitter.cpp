#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <icons/cursors.h>
#include <string>
#include <ui/control.h>

// The splitter: a bar between two parts of a row or column that a press captures the pointer
// for, and dragging moves, giving one part more room and the other less. See
// library/ui/README.md#splitters.
namespace desktop::ui {
namespace {
struct SplitterState : ControlState {
  // Where the press was along the bar's axis, and the size it found.
  float from = 0, size = 0;
};

class SplitterControl : public Control {
public:
  SplitterControl(Binding<float> size, Split split) : size_(std::move(size)), split_(split) {}
  Role role() const override { return Role::Splitter; }
  bool enabled(const Element &e) const override { return e.enabled && size_.valid(); }
  bool focusable() const override { return false; }
  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<SplitterState>();
  }
  // A drag goes on through a declaration with the same binding and axis, and stops otherwise.
  void updated(Tree &tree, Node &node, const Element &previous) const override {
    const auto *before = dynamic_cast<const SplitterControl *>(previous.control.get());
    if (tree.captured() == node.id &&
        (!before || split_.orientation != before->split_.orientation ||
         !size_.same(before->size_))) {
      tree.dropCapture();
    }
  }
  Size measure(const Tree &, const Node &, Constraints) const override {
    return split_.orientation == Orientation::Horizontal ? Size{kSplitterWidth, 0}
                                                         : Size{0, kSplitterWidth};
  }

  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.minimum = split_.least;
    result.maximum = split_.most;
    result.current = size_.get();
    char text[32];
    std::snprintf(text, sizeof text, "%g", result.current);
    result.value = text;
    result.settable = result.enabled;
    return result;
  }
  bool set(Tree &, Node &node, std::string_view value) const override {
    std::string text(value);
    char *end = nullptr;
    const float parsed = std::strtof(text.c_str(), &end);
    if (text.empty() || *end != '\0' || !std::isfinite(parsed)) {
      return false;
    }
    resize(parsed);
    node.element.action.invoke();
    return true;
  }

  // The face color, as the room between two panes is in Windows, with a rule down its middle
  // while the pointer is on it or holds it, so a person can see it will move. In a flat palette,
  // the field color.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto b = node.bounds;
    const auto &colors = p.colors;
    p.box(b, colors.flat ? colors.window : colors.face);
    if (shown.available && (shown.pointed || tree.captured() == node.id)) {
      auto rule = split_.orientation == Orientation::Horizontal
                      ? Rect{b.x + std::floor((b.width - 1) / 2), b.y, 1, b.height}
                      : Rect{b.x, b.y + std::floor((b.height - 1) / 2), b.width, 1};
      p.box(rule, colors.shadow);
    }
  }

  Grip press(Tree &, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<SplitterState>(node);
    state.from = along(press.x, press.y);
    // From the size it is shown at, which a size kept from a larger room may be more than.
    state.size = std::clamp(size_.get(), split_.least, std::max(split_.least, split_.most));
    return Grip::Capture;
  }
  // The part it sizes follows the pointer, wherever it goes, within its limits.
  bool drag(Tree &, Node &node, float x, float y) const override {
    const auto &state = *stateOf<SplitterState>(node);
    auto moved = along(x, y) - state.from;
    return resize(state.size + (split_.after ? -moved : moved));
  }
  // The size a person leaves it at is theirs to keep.
  bool release(Tree &, Node &node, float, float) const override {
    const auto &state = *stateOf<SplitterState>(node);
    if (std::abs(size_.get() - state.size) >= 1) {
      node.element.action.invoke();
    }
    return true;
  }

  std::string_view cursor(const Tree &, const Node &node) const override {
    if (!enabled(node.element)) {
      return icons::cursors::kArrow;
    }
    return split_.orientation == Orientation::Horizontal ? icons::cursors::kResizeEw
                                                         : icons::cursors::kResizeNs;
  }

private:
  float along(float x, float y) const {
    return split_.orientation == Orientation::Horizontal ? x : y;
  }
  bool resize(float size) const {
    size = std::round(std::clamp(size, split_.least, std::max(split_.least, split_.most)));
    if (size == size_.get()) {
      return false;
    }
    size_.set(size);
    return true;
  }

  Binding<float> size_;
  Split split_;
};
} // namespace

Element splitter(std::string key, std::string name, Binding<float> size, Split split,
                 Action changed) {
  Element result;
  result.key = std::move(key);
  result.label = std::move(name);
  result.control = std::make_shared<const SplitterControl>(std::move(size), split);
  result.action = std::move(changed);
  if (split.orientation == Orientation::Horizontal) {
    result.width = kSplitterWidth;
    result.height = fill();
  } else {
    result.width = fill();
    result.height = kSplitterWidth;
  }
  return result;
}
} // namespace desktop::ui
