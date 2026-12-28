#include <algorithm>
#include <cmath>
#include <string>
#include <ui/control.h>
#include <utility>
#include <vector>

// Columns side by side that scroll across, as a column browser's are: the keyboard goes to the one
// the declaration names, and it is scrolled into view when the declaration asks. See
// library/ui/README.md#columns.
namespace desktop::ui {
namespace {
// How far an arrow at the end of the bar scrolls, and the wheel over it for each detent.
constexpr float kStep = 40;

struct ColumnsState : ControlState {
  float offset = 0;  // how far the columns are scrolled
  float content = 0; // how wide they are together
  float slack = 0;   // room kept after the last, so those that went leave the rest where they are
  float width = 0;   // how wide the view was at the last layout
  bool reveal = true;

  // Whether focus was in one of them at the last layout, to go to the current one when a
  // declaration takes the one that had it away.
  bool within = false;

  // What a press on the bar holds, as a scroll region's state has.
  ScrollPart part = ScrollPart::None;
  float grab = 0;
  bool sunk = false;
};

Rect overlap(Rect a, Rect b) {
  float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
  return {x, y, std::max(0.0f, std::min(a.x + a.width, b.x + b.width) - x),
          std::max(0.0f, std::min(a.y + a.height, b.y + b.height) - y)};
}

class ColumnsControl : public Control {
public:
  explicit ColumnsControl(Columns columns) : columns_(std::move(columns)) {}
  Role role() const override { return Role::Row; }

  // It takes the pointer on its bar, but never focus.
  bool enabled(const Element &e) const override { return e.enabled; }
  bool focusable() const override { return false; }
  bool hits(const Tree &, const Node &node, float x, float y) const override {
    auto bar = barOf(node);
    return bar.shown && bar.bar.contains(x, y);
  }
  bool accepts(const Element &child) const override {
    auto role = child.role();
    return role != Role::Menu && role != Role::MenuItem && role != Role::Separator;
  }
  // The current column is one of them.
  bool valid(const Element &e, std::span<const Element *const>) const override {
    return std::ranges::find(e.children, columns_.current, &Element::key) != e.children.end();
  }
  Size measure(const Tree &, const Node &, Constraints) const override { return {0, 240}; }

  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<ColumnsState>();
  }
  void updated(Tree &tree, Node &node, const Element &previous) const override {
    auto &state = *stateOf<ColumnsState>(node);
    const auto *before = dynamic_cast<const ColumnsControl *>(previous.control.get());
    if (!before || before->columns_.asked != columns_.asked) {
      state.reveal = true;
    }
    // The keyboard follows the current column, from another or from one that has gone.
    const auto &focus = tree.focus();
    if (focus.empty() ? state.within : focus.starts_with(node.id + "/")) {
      auto wanted = node.id + "/" + columns_.current;
      if (focus != wanted && !focus.starts_with(wanted + "/") && tree.node(wanted)) {
        tree.focusOn(wanted);
      }
    }
  }

  void arrange(Tree &tree, Node &node) const override {
    auto &state = *stateOf<ColumnsState>(node);
    const auto b = node.bounds;
    std::vector<float> widths;
    state.content = 0;
    for (const auto &child : node.children) {
      widths.push_back(tree.preferred(child, b.width).width);
      state.content += widths.back();
    }
    // A wider view shows more of them rather than room after the last, and one of another width
    // shows again what was asked for. A window's first layout can be before it has a size.
    if (b.width != state.width) {
      state.offset = std::min(state.offset, std::max(0.0f, state.content - b.width));
      state.width = b.width;
      state.reveal = true;
    }
    if (b.width > 0 && std::exchange(state.reveal, false)) {
      for (const auto &key : {columns_.shown, columns_.current}) {
        float left = b.x;
        for (size_t i = 0; i < node.children.size(); left += widths[i], ++i) {
          if (node.children[i].element.key == key) {
            state.offset += scrolling(b, {left - state.offset, b.y, widths[i], b.height});
          }
        }
      }
    }
    if (tree.captured() != node.id) {
      state.slack = std::max(0.0f, state.offset + b.width - state.content);
    }
    state.offset = std::clamp(state.offset, 0.0f, farthest(state, b));

    auto view = viewOf(node);
    float x = b.x - state.offset;
    for (size_t i = 0; i < node.children.size(); ++i) {
      tree.place(node.children[i], {x, b.y, widths[i], view.height}, overlap(node.clip, view));
      x += widths[i];
    }
  }
  void arranged(Tree &tree, Node &node) const override {
    stateOf<ColumnsState>(node)->within = tree.focus().starts_with(node.id + "/");
  }

  // The columns over the field color, which shows after the last, and the bar beneath them.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &state = *stateOf<ColumnsState>(node);
    p.box(node.bounds, p.colors.window);
    for (const auto &child : node.children) {
      p.node(tree, child);
    }
    bool held = tree.captured() == node.id;
    p.scrollBar(barOf(node), shown.pointed, held ? state.part : ScrollPart::None,
                held && state.sunk);
    p.ring(node.bounds, p.colors.shadow, p.colors.shadow);
  }

  bool key(Tree &, Node &, const KeyPress &press) const override {
    if (press.control || press.shift || (press.key != Key::Left && press.key != Key::Right)) {
      return false;
    }
    auto action = press.key == Key::Left ? columns_.left : columns_.right;
    action.invoke();
    return true;
  }
  bool reveal(Tree &tree, Node &node, Rect area) const override {
    auto distance = scrolling(node.bounds, area);
    return distance != 0 && by(tree, node, distance);
  }
  std::optional<bool> wheel(Tree &tree, Node &node, float distance) const override {
    return by(tree, node, distance);
  }

  // The bar works as a scroll region's does.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<ColumnsState>(node);
    auto bar = barOf(node);
    state.part = bar.at(press.x, press.y);
    state.sunk = state.part == ScrollPart::Up || state.part == ScrollPart::Down;
    if (state.part == ScrollPart::Thumb) {
      state.grab = press.x - bar.thumb.x;
    } else {
      step(tree, node);
    }
    return Grip::Capture;
  }
  bool drag(Tree &tree, Node &node, float x, float) const override {
    auto &state = *stateOf<ColumnsState>(node);
    auto bar = barOf(node);
    if (state.part == ScrollPart::Thumb) {
      if (float travel = bar.channel.width - bar.thumb.width; travel > 0) {
        float along = std::clamp(x - state.grab - bar.channel.x, 0.0f, travel);
        state.offset = along / travel * farthest(state, node.bounds);
        tree.relayout();
      }
      return true;
    }
    bool sunk = onArrow(tree, state, bar);
    return std::exchange(state.sunk, sunk) != sunk;
  }
  bool release(Tree &tree, Node &node, float, float) const override {
    auto &state = *stateOf<ColumnsState>(node);
    state.part = ScrollPart::None;
    state.sunk = false;
    tree.relayout();
    return true;
  }
  bool repeating(const Tree &, const Node &node) const override {
    auto part = stateOf<ColumnsState>(node)->part;
    return part != ScrollPart::None && part != ScrollPart::Thumb;
  }
  bool repeat(Tree &tree, Node &node) const override {
    const auto &state = *stateOf<ColumnsState>(node);
    auto bar = barOf(node);
    if (state.part == ScrollPart::Up || state.part == ScrollPart::Down) {
      return onArrow(tree, state, bar) && step(tree, node);
    }
    return bar.channel.contains(tree.pointerX(), tree.pointerY()) &&
           bar.at(tree.pointerX(), tree.pointerY()) == state.part && step(tree, node);
  }

private:
  // The most they scroll: to the last of them, or as far as they were when others went.
  static float farthest(const ColumnsState &state, Rect bounds) {
    return std::max(0.0f, state.content + state.slack - bounds.width);
  }
  static ScrollBar barOf(const Node &node) {
    const auto &state = *stateOf<ColumnsState>(node);
    return ScrollBar::across(node.bounds, state.content + state.slack, state.offset);
  }
  // What the columns are seen through, above the bar.
  static Rect viewOf(const Node &node) {
    auto view = node.bounds;
    if (auto bar = barOf(node); bar.shown) {
      view.height = std::max(0.0f, view.height - bar.bar.height);
    }
    return view;
  }
  // The least to scroll that shows `area` in `view`, or its left where it is wider.
  static float scrolling(Rect view, Rect area) {
    float right = area.x + area.width - view.x - view.width;
    float left = area.x - view.x;
    return left < 0 || right <= 0 ? std::min(left, 0.0f) : std::min(right, left);
  }
  static bool by(Tree &tree, Node &node, float distance) {
    auto &state = *stateOf<ColumnsState>(node);
    float before = state.offset;
    state.offset = std::clamp(before + distance, 0.0f, farthest(state, node.bounds));
    tree.relayout();
    return state.offset != before;
  }
  static bool step(Tree &tree, Node &node) {
    auto part = stateOf<ColumnsState>(node)->part;
    bool back = part == ScrollPart::Up || part == ScrollPart::PageUp;
    bool page = part == ScrollPart::PageUp || part == ScrollPart::PageDown;
    float distance = page ? std::max(kStep, node.bounds.width - kStep) : kStep;
    return by(tree, node, back ? -distance : distance);
  }
  static bool onArrow(const Tree &tree, const ColumnsState &state, const ScrollBar &bar) {
    if (state.part != ScrollPart::Up && state.part != ScrollPart::Down) {
      return false;
    }
    return (state.part == ScrollPart::Up ? bar.up : bar.down)
        .contains(tree.pointerX(), tree.pointerY());
  }

  Columns columns_;
};
} // namespace

Element columns(std::string key, std::vector<Element> children, Columns columns) {
  Element result;
  result.key = std::move(key);
  result.control = std::make_shared<const ColumnsControl>(std::move(columns));
  result.children = std::move(children);
  return result;
}
} // namespace desktop::ui
