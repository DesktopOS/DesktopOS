#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <icons/cursors.h>
#include <optional>
#include <span>
#include <string>
#include <ui/control.h>
#include <utility>

// The containers: rows, columns, grids, scroll regions, menus and status bars, which place their
// children by the lengths they declare, the scrolling of regions and menus, and the etched lines
// that divide a window's parts. See library/ui/README.md#layout.
namespace desktop::ui {
namespace {
// Between scroll content and its bar.
constexpr float kBarGap = 4;

// How far an arrow or a key scrolls: one 18-unit row, which grows with the text.
constexpr float kLine = 18;
float line(const Tree &tree) { return kLine + tree.textGrowth(); }

// An etched line along the top of `r`, or down its left side: one unit of shadow, then one of
// highlight, each the width the pixel grid gives a one-unit rule.
void etch(Painter &p, Rect r, bool down) {
  drawing::PixelGrid grid(p.canvas);
  if (down) {
    float x = grid.x(r.x), width = grid.width();
    p.box({x, r.y, width, r.height}, p.colors.shadow);
    p.box({x + width, r.y, width, r.height}, p.colors.highlight);
  } else {
    float y = grid.y(r.y), height = grid.height();
    p.box({r.x, y, r.width, height}, p.colors.shadow);
    p.box({r.x, y + height, r.width, height}, p.colors.highlight);
  }
}

// A horizontal etched line: a separator outside menus, which take only their own.
class EtchedLineControl : public Control {
public:
  Role role() const override { return Role::Separator; }
  bool enabled(const Element &) const override { return false; }
  Size measure(const Tree &, const Node &, Constraints) const override { return {0, 2}; }
  void paint(Painter &p, const Tree &, const Node &node, const Shown &) const override {
    etch(p, node.bounds, false);
  }
};
bool etched(const Element &element) {
  return dynamic_cast<const EtchedLineControl *>(element.control.get()) != nullptr;
}

// What the containers share: they hold children, take no focus, paint their children, and space
// them by their arrangement.
class BoxControl : public Control {
public:
  explicit BoxControl(Arrangement arrangement) : arrangement_(arrangement) {}
  bool enabled(const Element &) const override { return false; }
  // Only a column keeps an inset.
  bool valid(const Element &, std::span<const Element *const>) const override {
    const auto inset = arrangement_.inset;
    return std::isfinite(arrangement_.gap) && arrangement_.gap >= 0 && std::isfinite(inset) &&
           inset >= 0 && (inset == 0 || role() == Role::Column);
  }
  // Anything but a menu and its items: a menu is only ever a tree's root. An etched line is the one
  // separator outside a menu.
  bool accepts(const Element &child) const override {
    auto role = child.role();
    return role != Role::Menu && role != Role::MenuItem &&
           (role != Role::Separator || etched(child));
  }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &) const override {
    for (const auto &child : node.children) {
      p.node(tree, child);
    }
  }
  const Arrangement &arrangement() const { return arrangement_; }

protected:
  Arrangement arrangement_;
};

// The width a row gives each of its children from `first` on, in `width`, `gap` apart: a definite
// one, kept to the row when they overflow it, or a share of what is left, by weight, for the
// children with none.
std::vector<float> widths(const Tree &tree, const Node &row, float gap, float width,
                          size_t first = 0) {
  auto count = row.children.size() - std::min(first, row.children.size());
  float available = std::max(0.0f, width - gap * static_cast<float>(count ? count - 1 : 0));
  std::vector<float> definite(count), weight(count);
  float fixed = 0, weights = 0;
  for (size_t i = 0; i < count; ++i) {
    const auto &child = row.children[first + i];
    definite[i] = tree.preferred(child, available).width;
    if (definite[i] == 0) {
      weight[i] = child.element.width.kind == Length::Kind::Fill
                      ? std::max(0.0f, child.element.width.value)
                      : 1;
      weights += weight[i];
    }
    fixed += definite[i];
  }
  float share = weights > 0 ? std::max(0.0f, available - fixed) / weights : 0;
  float squeeze = fixed > available && fixed > 0 ? available / fixed : 1;
  std::vector<float> result(count);
  for (size_t i = 0; i < count; ++i) {
    result[i] = definite[i] ? definite[i] * squeeze
                            : row.children[first + i].element.width.clamp(share * weight[i]);
  }
  return result;
}

class RowControl : public BoxControl {
public:
  using BoxControl::BoxControl;
  Role role() const override { return Role::Row; }

  // No natural width, so a row takes the width it is offered; as tall as its tallest child at the
  // width the row would give it.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    auto given = widths(tree, node, arrangement_.gap, width);
    float height = 0;
    for (size_t i = 0; i < node.children.size(); ++i) {
      height = std::max(height, tree.preferred(node.children[i], given[i]).height);
    }
    return {0, height};
  }

  // Each child is as tall as the row, or its own height at the top with alignTop.
  void arrange(Tree &tree, Node &node) const override {
    const auto bounds = node.bounds;
    auto given = widths(tree, node, arrangement_.gap, bounds.width);
    float x = bounds.x;
    for (size_t i = 0; i < node.children.size(); ++i) {
      auto &child = node.children[i];
      float height = arrangement_.alignTop
                         ? std::min(tree.preferred(child, given[i]).height, bounds.height)
                         : bounds.height;
      tree.place(child, {x, bounds.y, given[i], height}, node.clip);
      x += given[i] + arrangement_.gap;
    }
  }
};

// A child's width in a column: its own, up to the column's, or the column's when it fills or has
// none.
float childWidth(const Tree &tree, const Node &child, float width) {
  auto own = tree.preferred(child, width).width;
  return own ? std::min(own, width) : child.element.width.clamp(width);
}

struct ScrollState : ControlState {
  float offset = 0;  // how far the content is scrolled
  float content = 0; // how tall the content is
  // What a press on the bar holds, how far along the thumb it took hold, and whether a held arrow
  // is under the pointer. Read only while the region has the pointer captured.
  ScrollPart part = ScrollPart::None;
  float grab = 0;
  bool sunk = false;
};

// A column, a scroll region or a menu: children stacked downward. A column shares its height among
// the children whose height fills; a scroll region and a menu keep every child's preferred height
// and scroll what does not fit, with a bar at their right edge: always reserved in a region, and
// only while needed in a menu.
class ColumnControl : public BoxControl {
public:
  ColumnControl(Role kind, Arrangement arrangement) : BoxControl(arrangement), kind_(kind) {}
  Role role() const override { return kind_; }

  // No natural width; as tall as its children, the gaps between them and its inset.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    const auto inset = arrangement_.inset;
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    width = std::max(0.0f, width - 2 * inset);
    if (kind_ == Role::Scroll) {
      width = std::max(0.0f, width - ScrollBar::kWidth - kBarGap);
    }
    float height = 0;
    for (const auto &child : node.children) {
      height += tree.preferred(child, childWidth(tree, child, width)).height + arrangement_.gap;
    }
    return {0, std::max(0.0f, height - arrangement_.gap) + 2 * inset};
  }

  void arrange(Tree &tree, Node &node) const override {
    const auto inset = arrangement_.inset;
    const Rect bounds{node.bounds.x + inset, node.bounds.y + inset,
                      std::max(0.0f, node.bounds.width - 2 * inset),
                      std::max(0.0f, node.bounds.height - 2 * inset)};
    const auto gap = arrangement_.gap;
    const bool menu = kind_ == Role::Menu;
    const bool scrolls = kind_ != Role::Column;

    // The bar is reserved before the children are measured, since their heights may depend on
    // their width. A menu's comes and goes with its overflow, so it is measured both ways.
    auto inner = [&](bool bar) {
      return std::max(0.0f, bounds.width - (bar ? ScrollBar::kWidth + (menu ? 0 : kBarGap) : 0));
    };
    bool bar = scrolls && !menu;
    float width = inner(bar);
    std::vector<float> heights;
    float fixed = 0, weights = 0;
    auto measureChildren = [&] {
      heights.assign(node.children.size(), 0);
      fixed = gap * static_cast<float>(node.children.empty() ? 0 : node.children.size() - 1);
      weights = 0;
      for (size_t i = 0; i < node.children.size(); ++i) {
        const auto &child = node.children[i];
        const auto &height = child.element.height;
        if (!scrolls && height.kind == Length::Kind::Fill) {
          weights += std::max(0.0f, height.value);
        } else {
          heights[i] = tree.preferred(child, childWidth(tree, child, width)).height;
          fixed += heights[i];
        }
      }
    };
    measureChildren();
    if (menu && fixed > bounds.height) {
      bar = true;
      width = inner(true);
      measureChildren();
    }
    float share = weights > 0 ? std::max(0.0f, bounds.height - fixed) / weights : 0;
    for (size_t i = 0; i < node.children.size(); ++i) {
      const auto &height = node.children[i].element.height;
      if (!scrolls && height.kind == Length::Kind::Fill) {
        heights[i] = height.clamp(share * std::max(0.0f, height.value));
      }
    }
    float offset = 0;
    if (auto *state = stateOf<ScrollState>(node)) {
      state->content = fixed + share * weights;
      state->offset =
          std::clamp(state->offset, 0.0f, std::max(0.0f, state->content - bounds.height));
      offset = state->offset;
    }

    float y = bounds.y - offset;
    for (size_t i = 0; i < node.children.size(); ++i) {
      auto &child = node.children[i];
      tree.place(child, {bounds.x, y, childWidth(tree, child, width), heights[i]}, node.clip);
      y += heights[i] + gap;
    }
  }

protected:
  Role kind_;
};

// A scroll region or a menu: a stack whose content scrolls. Its bar's arrows move a row and its
// channel a page, held to repeat, and its thumb drags; the pointer on the bar makes it hovered. The
// wheel over anything in it that does not take the wheel, and Up, Down, Page Up and Page Down that
// the control focused in it has no use for, scroll it too.
class ScrollControl : public ColumnControl {
public:
  using ColumnControl::ColumnControl;

  // It takes the pointer on its bar, but never focus.
  bool enabled(const Element &e) const override { return e.enabled; }
  bool focusable() const override { return false; }
  bool hits(const Tree &, const Node &node, float x, float y) const override {
    auto bar = ScrollBar::of(node);
    return bar.shown && bar.bar.contains(x, y);
  }
  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<ScrollState>();
  }
  // A region that becomes a menu, or a menu a region, starts at the top.
  void updated(Tree &, Node &node, const Element &previous) const override {
    if (previous.control && previous.control->role() != kind_) {
      *stateOf<ScrollState>(node) = {};
    }
  }
  // A menu's dismissal is its action, which nothing here activates.
  void activate(Tree &, Node &) const override {}

  // Its bar, over its children.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    ColumnControl::paint(p, tree, node, shown);
    p.scrollBar(ScrollBar::of(node), shown.pointed, ScrollRegion::held(tree, node),
                ScrollRegion::sunk(tree, node));
  }

  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.control) {
      return false;
    }
    float distance = 0;
    switch (press.key) {
    case Key::Up:
      distance = -line(tree);
      break;
    case Key::Down:
      distance = line(tree);
      break;
    case Key::PageUp:
      distance = -node.bounds.height;
      break;
    case Key::PageDown:
      distance = node.bounds.height;
      break;
    default:
      return false;
    }
    // Taken at either end too, so a region around this one does not scroll instead.
    by(tree, node, distance);
    return true;
  }
  bool reveal(Tree &tree, Node &node, Rect area) const override {
    const auto b = node.bounds;
    float delta =
        area.y < b.y ? area.y - b.y : std::max(0.0f, area.y + area.height - b.y - b.height);
    return delta != 0 && by(tree, node, delta);
  }
  std::optional<bool> wheel(Tree &tree, Node &node, float distance) const override {
    return by(tree, node, distance);
  }

  // How far it can scroll and has, and that it can scroll a line either way: Increment is down.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = ColumnControl::semantics(tree, node);
    const auto &state = *stateOf<ScrollState>(node);
    result.maximum = std::max(0.0f, state.content - node.bounds.height);
    result.current = state.offset;
    result.actions = {Act::Increment, Act::Decrement};
    return result;
  }
  bool act(Tree &tree, Node &node, Act act) const override {
    if (act != Act::Increment && act != Act::Decrement) {
      return false;
    }
    return by(tree, node, act == Act::Increment ? line(tree) : -line(tree));
  }

  // A press on an arrow moves a row and on the channel a page, and is held for repeat to move more;
  // a press on the thumb takes hold of it to drag.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<ScrollState>(node);
    auto bar = ScrollBar::of(node);
    state.part = bar.at(press.x, press.y);
    state.sunk = false;
    if (state.part == ScrollPart::Thumb) {
      state.grab = press.y - bar.thumb.y;
    } else {
      state.sunk = state.part == ScrollPart::Up || state.part == ScrollPart::Down;
      step(tree, node);
    }
    return Grip::Capture;
  }
  // The thumb follows the pointer, keeping the point it was taken by under it. A held arrow sinks
  // only while the pointer is over it, so moving on or off it repaints.
  bool drag(Tree &tree, Node &node, float, float y) const override {
    auto &state = *stateOf<ScrollState>(node);
    auto bar = ScrollBar::of(node);
    if (state.part == ScrollPart::Thumb) {
      float travel = bar.channel.height - bar.thumb.height;
      if (travel > 0) {
        float along = std::clamp(y - state.grab - bar.channel.y, 0.0f, travel);
        state.offset = along / travel * (state.content - node.bounds.height);
        tree.relayout();
      }
      return true;
    }
    bool sunk = onArrow(tree, node, bar);
    return std::exchange(state.sunk, sunk) != sunk;
  }
  bool release(Tree &, Node &node, float, float) const override {
    auto &state = *stateOf<ScrollState>(node);
    state.part = ScrollPart::None;
    state.sunk = false;
    return true;
  }
  bool repeating(const Tree &, const Node &node) const override {
    auto part = stateOf<ScrollState>(node)->part;
    return part != ScrollPart::None && part != ScrollPart::Thumb;
  }
  // A held arrow repeats while the pointer is on it; a held channel while the pointer is in the
  // channel on the same side of the thumb, so the thumb stops when it reaches the pointer.
  bool repeat(Tree &tree, Node &node) const override {
    const auto &state = *stateOf<ScrollState>(node);
    auto bar = ScrollBar::of(node);
    if (state.part == ScrollPart::Up || state.part == ScrollPart::Down) {
      return onArrow(tree, node, bar) && step(tree, node);
    }
    return bar.channel.contains(tree.pointerX(), tree.pointerY()) &&
           bar.at(tree.pointerX(), tree.pointerY()) == state.part && step(tree, node);
  }

private:
  // Scrolls `distance` units, kept to the content, and lays out again. Whether it moved.
  static bool by(Tree &tree, Node &node, float distance) {
    auto &state = *stateOf<ScrollState>(node);
    float before = state.offset;
    state.offset += distance;
    tree.relayout();
    return state.offset != before;
  }
  // Moves a row for a held arrow, or a page for the channel. False at either end.
  static bool step(Tree &tree, Node &node) {
    auto part = stateOf<ScrollState>(node)->part;
    bool up = part == ScrollPart::Up || part == ScrollPart::PageUp;
    bool page = part == ScrollPart::PageUp || part == ScrollPart::PageDown;
    float row = line(tree);
    float distance = page ? std::max(row, node.bounds.height - row) : row;
    return by(tree, node, up ? -distance : distance);
  }
  static bool onArrow(const Tree &tree, const Node &node, const ScrollBar &bar) {
    auto part = stateOf<ScrollState>(node)->part;
    if (part != ScrollPart::Up && part != ScrollPart::Down) {
      return false;
    }
    return (part == ScrollPart::Up ? bar.up : bar.down).contains(tree.pointerX(), tree.pointerY());
  }
};

// A scroll region that flows its children down side-by-side columns when one column would scroll
// (see ui::flow). It measures as one column does, since a region's own height is what it declares.
class FlowControl : public ScrollControl {
public:
  FlowControl(Arrangement arrangement, float minimum)
      : ScrollControl(Role::Scroll, arrangement), minimum_(minimum) {}

  bool valid(const Element &element, std::span<const Element *const> children) const override {
    return ScrollControl::valid(element, children) && std::isfinite(minimum_) && minimum_ >= 0;
  }

  void arrange(Tree &tree, Node &node) const override {
    const auto bounds = node.bounds;
    // The bar is always reserved, as a region's is, so nothing moves when it appears.
    const float width = std::max(0.0f, bounds.width - ScrollBar::kWidth - kBarGap);
    const size_t count = node.children.size();
    size_t most = 1;
    if (minimum_ > 0 && count > 1) {
      most = std::clamp(static_cast<size_t>((width + kFlowGap) / (minimum_ + kFlowGap)), size_t(1),
                        count);
    }
    Columns chosen;
    for (size_t columns = 1; columns <= most; ++columns) {
      chosen = lay(tree, node, width, columns);
      if (chosen.tallest <= bounds.height) {
        break;
      }
    }

    auto &state = *stateOf<ScrollState>(node);
    state.content = chosen.tallest;
    state.offset = std::clamp(state.offset, 0.0f, std::max(0.0f, state.content - bounds.height));
    for (size_t column = 0, child = 0; column < chosen.ends.size(); ++column) {
      const float x = bounds.x + static_cast<float>(column) * (chosen.width + kFlowGap);
      float y = bounds.y - state.offset;
      for (; child < chosen.ends[column]; ++child) {
        auto &placed = node.children[child];
        tree.place(placed, {x, y, childWidth(tree, placed, chosen.width), chosen.heights[child]},
                   node.clip);
        y += chosen.heights[child] + arrangement_.gap;
      }
    }
  }

private:
  // The children in `columns` columns: how wide each column is, each child's height at that width,
  // where each column's run of children ends, and how tall the tallest column is.
  struct Columns {
    float width = 0;
    std::vector<float> heights;
    std::vector<size_t> ends;
    float tallest = 0;
  };

  // Splits the children, in order, into `columns` runs that leave the tallest column as short as
  // can be. Where two splits tie, the earlier columns take more, as a page is read.
  Columns lay(const Tree &tree, const Node &node, float width, size_t columns) const {
    const auto gap = arrangement_.gap;
    const size_t count = node.children.size();
    Columns result;
    result.width = std::max(0.0f, (width - kFlowGap * static_cast<float>(columns - 1)) /
                                      static_cast<float>(columns));
    result.heights.resize(count);
    std::vector<float> before(count + 1, 0); // the heights of the children before each, summed
    for (size_t i = 0; i < count; ++i) {
      const auto &child = node.children[i];
      result.heights[i] = tree.preferred(child, childWidth(tree, child, result.width)).height;
      before[i + 1] = before[i] + result.heights[i];
    }
    auto run = [&](size_t from, size_t to) {
      return to > from ? before[to] - before[from] + gap * static_cast<float>(to - from - 1) : 0;
    };
    if (count == 0) {
      result.ends.assign(1, 0);
      return result;
    }
    // tallest[k][i]: the shortest the tallest of k columns can be holding the first i children,
    // and split[k][i] where the last of those columns starts.
    columns = std::min(columns, count);
    std::vector<std::vector<float>> tallest(columns + 1, std::vector<float>(count + 1, kUnbounded));
    std::vector<std::vector<size_t>> split(columns + 1, std::vector<size_t>(count + 1, 0));
    tallest[0][0] = 0;
    for (size_t k = 1; k <= columns; ++k) {
      for (size_t i = k; i <= count; ++i) {
        for (size_t from = k - 1; from < i; ++from) {
          const float candidate = std::max(tallest[k - 1][from], run(from, i));
          if (candidate <= tallest[k][i]) {
            tallest[k][i] = candidate;
            split[k][i] = from;
          }
        }
      }
    }
    result.tallest = tallest[columns][count];
    result.ends.resize(columns);
    for (size_t k = columns, i = count; k > 0; --k) {
      result.ends[k - 1] = i;
      i = split[k][i];
    }
    return result;
  }

  float minimum_;
};

struct ListState : ScrollState {
  std::vector<size_t> rows; // the index each child shows
  bool stale = true;        // the declaration changed since the rows were made
};

// A list: a scroll region whose rows it makes as they come into view (see ui::list).
class ListControl : public ScrollControl {
public:
  ListControl(size_t count, float rowHeight, std::function<Element(size_t)> row)
      : ScrollControl(Role::List, {0, false}), count_(count),
        rowHeight_(std::isfinite(rowHeight) && rowHeight > 0 ? rowHeight : kLine),
        row_(std::move(row)) {}

  bool makesChildren() const override { return true; }
  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<ListState>();
  }
  // Its rows are made again from the new declaration.
  void updated(Tree &tree, Node &node, const Element &previous) const override {
    ScrollControl::updated(tree, node, previous);
    stateOf<ListState>(node)->stale = true;
  }
  Size measure(const Tree &tree, const Node &, Constraints) const override {
    return {0, content(tree)};
  }

  void arrange(Tree &tree, Node &node) const override {
    auto &state = *stateOf<ListState>(node);
    const auto bounds = node.bounds;
    const float rowHeight = row(tree);
    float width = std::max(0.0f, bounds.width - ScrollBar::kWidth - kBarGap);
    state.content = content(tree);
    state.offset = std::clamp(state.offset, 0.0f, std::max(0.0f, state.content - bounds.height));

    // The rows in view, and those input is on.
    std::vector<size_t> wanted;
    if (count_ > 0 && bounds.height > 0) {
      auto first = static_cast<size_t>(state.offset / rowHeight);
      auto last = std::min(
          count_, static_cast<size_t>(std::ceil((state.offset + bounds.height) / rowHeight)));
      for (auto index = first; index < last; ++index) {
        wanted.push_back(index);
      }
    }
    for (const auto *id :
         {&tree.focus(), &tree.hovered(), &tree.pressed(), &tree.captured(), &tree.overlay()}) {
      if (auto index = rowOf(node, state, *id); index && *index < count_) {
        wanted.push_back(*index);
      }
    }
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());

    if (state.stale || wanted != state.rows) {
      std::vector<Element> rows;
      for (auto index : wanted) {
        auto element = row_(index);
        if (element.key.empty()) {
          element.key = std::to_string(index);
        }
        rows.push_back(std::move(element));
      }
      state.stale = false;
      state.rows = tree.adopt(node, std::move(rows)) ? std::move(wanted) : std::vector<size_t>{};
      if (state.rows.empty()) {
        node.children.clear();
      }
    }
    for (size_t index = 0; index < node.children.size(); ++index) {
      float y = bounds.y - state.offset + static_cast<float>(state.rows[index]) * rowHeight;
      tree.place(node.children[index], {bounds.x, y, width, rowHeight}, node.clip);
    }
  }

  // Moves focus through the rows for the keys the focused row has no use for, scrolling the row it
  // reaches into view, which makes it, and focusing the first control in it that takes focus.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    auto &state = *stateOf<ListState>(node);
    auto at = rowOf(node, state, tree.focus());
    if (press.control || !at || count_ == 0) {
      return ScrollControl::key(tree, node, press);
    }
    const float rowHeight = row(tree);
    auto page = std::max<size_t>(1, static_cast<size_t>(node.bounds.height / rowHeight) - 1);
    size_t target = *at;
    switch (press.key) {
    case Key::Up:
      target = target ? target - 1 : 0;
      break;
    case Key::Down:
      target = std::min(count_ - 1, target + 1);
      break;
    case Key::PageUp:
      target -= std::min(target, page);
      break;
    case Key::PageDown:
      target = std::min(count_ - 1, target + page);
      break;
    case Key::Home:
      target = 0;
      break;
    case Key::End:
      target = count_ - 1;
      break;
    default:
      return false;
    }
    auto id = node.id;
    float top = static_cast<float>(target) * rowHeight;
    if (top < state.offset) {
      state.offset = top;
    } else if (top + rowHeight > state.offset + node.bounds.height) {
      state.offset = top + rowHeight - node.bounds.height;
    }
    tree.relayout();
    // Laying out made the row, and may have made the list's children anew.
    const auto *list = tree.node(id);
    const auto *made = list ? stateOf<ListState>(*list) : nullptr;
    if (!made) {
      return true;
    }
    for (size_t index = 0; index < list->children.size(); ++index) {
      if (made->rows[index] == target) {
        if (auto first = focusable(tree, list->children[index])) {
          tree.focusOn(*first);
          tree.revealFocus();
        }
        break;
      }
    }
    return true;
  }

  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = ScrollControl::semantics(tree, node);
    result.value = std::to_string(count_) + (count_ == 1 ? " row" : " rows");
    return result;
  }

private:
  // A row: the height the list was declared with, and the text's growth, since rows hold text.
  float row(const Tree &tree) const { return rowHeight_ + tree.textGrowth(); }
  float content(const Tree &tree) const { return static_cast<float>(count_) * row(tree); }
  // The index of the row a path is in, if it is in one of this list's.
  static std::optional<size_t> rowOf(const Node &node, const ListState &state, const Id &id) {
    auto under = node.id + "/";
    if (!id.starts_with(under)) {
      return {};
    }
    for (size_t index = 0; index < node.children.size() && index < state.rows.size(); ++index) {
      const auto &child = node.children[index].id;
      if (id == child || id.starts_with(child + "/")) {
        return state.rows[index];
      }
    }
    return {};
  }
  // The first node in a row, the row included, that takes focus.
  static std::optional<Id> focusable(const Tree &tree, const Node &node) {
    if (ui::enabled(node.element) && node.element.control->focusable()) {
      return node.id;
    }
    for (const auto &child : node.children) {
      if (auto found = focusable(tree, child)) {
        return found;
      }
    }
    return {};
  }

  size_t count_;
  float rowHeight_;
  std::function<Element(size_t)> row_;
};

// A popup menu, which is always a tree's root: its items stacked without gaps inside an inset with
// a rule around it, scrolling when they do not fit. The pointer over an enabled item selects it,
// and a press dragged between items activates the one under its release. Up and Down wrap through
// the enabled items and Home and End select the ends, Enter and Space activate the selected item,
// and Escape and Tab invoke the menu's action, its dismissal. See library/ui/README.md#interaction.
class MenuControl : public ScrollControl {
public:
  MenuControl() : ScrollControl(Role::Menu, {0, false}) {}

  bool accepts(const Element &child) const override {
    return child.role() == Role::MenuItem || (child.role() == Role::Separator && !etched(child));
  }
  float padding(float) const override { return MenuMetrics::kInset; }
  void paintPadding(Painter &p, const Tree &, const Node &node) const override {
    // A flat palette's shadow is its field color, which would not show against its face.
    const auto inset = MenuMetrics::kInset;
    const auto rule = p.colors.flat ? p.colors.latched : p.colors.shadow;
    p.ring({0, 0, node.bounds.width + 2 * inset, node.bounds.height + 2 * inset}, rule, rule);
  }

  std::optional<bool> rootKey(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.control) {
      return {};
    }
    switch (press.key) {
    case Key::Escape:
    case Key::Tab: {
      auto dismiss = node.element.action;
      tree.cancel();
      dismiss.invoke();
      return true;
    }
    case Key::Enter:
    case Key::Space: {
      auto *selected = tree.node(tree.focus());
      if (press.repeat || !selected || !ui::enabled(selected->element)) {
        return false;
      }
      selected->element.control->activate(tree, *selected);
      return true;
    }
    case Key::Up:
    case Key::Down:
    case Key::Home:
    case Key::End:
      return move(tree, node, press.key);
    default:
      // Nothing else in a menu takes keys.
      return false;
    }
  }
  // A press on the bar is the bar's. Anywhere else it selects what is under it and, inside the
  // menu, captures the pointer so its release activates the item it ends on.
  std::optional<Grip> rootPress(Tree &tree, Node &node, const PointerPress &press) const override {
    auto bar = ScrollBar::of(node);
    if (bar.shown && bar.bar.contains(press.x, press.y)) {
      return {};
    }
    stateOf<ScrollState>(node)->part = ScrollPart::None;
    select(tree, press.x, press.y, false);
    return node.bounds.contains(press.x, press.y) ? Grip::Capture : Grip::Taken;
  }
  std::optional<bool> rootHover(Tree &tree, Node &, float x, float y) const override {
    return select(tree, x, y, true);
  }
  std::optional<bool> rootLeave(Tree &tree, Node &) const override {
    bool changed = !tree.focus().empty();
    tree.focusOn({});
    return tree.hoverOn({}) || changed;
  }
  bool drag(Tree &tree, Node &node, float x, float y) const override {
    if (stateOf<ScrollState>(node)->part != ScrollPart::None) {
      return ScrollControl::drag(tree, node, x, y);
    }
    return select(tree, x, y, false);
  }
  bool release(Tree &tree, Node &node, float x, float y) const override {
    if (stateOf<ScrollState>(node)->part != ScrollPart::None) {
      return ScrollControl::release(tree, node, x, y);
    }
    if (auto *item = tree.at(x, y); item && item->element.control->focusable()) {
      item->element.control->activate(tree, *item);
    }
    return true;
  }

private:
  // Selects the enabled item under the pointer, or none, and hovers it; with `bar`, the menu itself
  // is hovered while the pointer is on its bar. Whether either changed.
  static bool select(Tree &tree, float x, float y, bool bar) {
    auto *under = tree.at(x, y);
    Id item = under && under->element.control->focusable() ? under->id : Id{};
    Id pointed = bar && under ? under->id : item;
    bool changed = tree.focus() != item;
    tree.focusOn(item);
    return tree.hoverOn(std::move(pointed)) || changed;
  }
  // Moves the selection through the enabled items, wrapping, and reveals it.
  static bool move(Tree &tree, Node &node, Key key) {
    std::vector<Id> order;
    for (auto &child : node.children) {
      if (ui::enabled(child.element)) {
        order.push_back(child.id);
      }
    }
    if (order.empty()) {
      return false;
    }
    tree.cancel();
    tree.hoverOn({});
    auto found = std::find(order.begin(), order.end(), tree.focus());
    size_t index =
        key == Key::End || (key == Key::Up && found == order.end()) ? order.size() - 1 : 0;
    if (found != order.end() && key != Key::Home && key != Key::End) {
      index =
          (size_t(found - order.begin()) + (key == Key::Up ? order.size() - 1 : 1)) % order.size();
    }
    tree.focusOn(order[index]);
    tree.revealFocus();
    return true;
  }
};

// A grid: rows whose first children line up in one column, as wide as the widest of them, or of
// the captions it was declared with, plus 4, with the rest of each row after it; anything else
// spans the grid, as a heading does. With no text measure to find their widths, the first column is
// two fifths of the grid. It stacks as a column does, at preferred heights.
class GridControl : public BoxControl {
public:
  GridControl(Arrangement arrangement, std::vector<std::string> captions)
      : BoxControl(arrangement), captions_(std::move(captions)) {}
  Role role() const override { return Role::Grid; }

  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    float column = first(tree, node, width);
    float height = 0;
    for (const auto &child : node.children) {
      height += this->height(tree, child, width, column) + arrangement_.gap;
    }
    return {0, std::max(0.0f, height - arrangement_.gap)};
  }

  void arrange(Tree &tree, Node &node) const override {
    const auto bounds = node.bounds;
    float column = first(tree, node, bounds.width);
    float y = bounds.y;
    for (auto &child : node.children) {
      float height = this->height(tree, child, bounds.width, column);
      Rect area{bounds.x, y, bounds.width, height};
      if (!lined(child)) {
        area.width = childWidth(tree, child, bounds.width);
        tree.place(child, area, node.clip);
      } else {
        // The row's own bounds span the grid; the grid places its cells.
        tree.bound(child, area, node.clip);
        auto cells = this->cells(tree, child, bounds.width, column);
        const auto &row = lined(child)->arrangement();
        float x = bounds.x;
        for (size_t i = 0; i < child.children.size(); ++i) {
          auto &cell = child.children[i];
          float tall =
              row.alignTop ? std::min(tree.preferred(cell, cells[i]).height, height) : height;
          tree.place(cell, {x, y, cells[i], tall}, child.clip);
          x += cells[i] + row.gap;
        }
      }
      y += height + arrangement_.gap;
    }
  }

private:
  // A row lines up in the grid; anything else spans it.
  static const RowControl *lined(const Node &child) {
    const auto *row = dynamic_cast<const RowControl *>(child.element.control.get());
    return row && !child.children.empty() ? row : nullptr;
  }
  // The first column: the widest first child's content, or caption, plus 4.
  float first(const Tree &tree, const Node &grid, float width) const {
    float widest = 0;
    if (const auto &measure = tree.measurer()) {
      for (const auto &caption : captions_) {
        widest = std::max(widest, measure(caption));
      }
    }
    for (const auto &child : grid.children) {
      if (lined(child)) {
        const auto &cell = child.children.front();
        if (cell.element.control) {
          widest = std::max(
              widest, cell.element.control->measure(tree, cell, {0, width, 0, kUnbounded}).width);
        }
      }
    }
    return widest > 0 ? std::min(width, std::ceil(widest) + 4) : width * 2 / 5;
  }
  // A lined row's cells: the first column, then the rest of the row as a row lays it out.
  static std::vector<float> cells(const Tree &tree, const Node &row, float width, float column) {
    auto gap = lined(row)->arrangement().gap;
    auto rest = widths(tree, row, gap, std::max(0.0f, width - column - gap), 1);
    rest.insert(rest.begin(), column);
    return rest;
  }
  float height(const Tree &tree, const Node &child, float width, float column) const {
    if (!lined(child)) {
      return tree.preferred(child, childWidth(tree, child, width)).height;
    }
    auto given = cells(tree, child, width, column);
    float tallest = 0;
    for (size_t i = 0; i < child.children.size(); ++i) {
      tallest = std::max(tallest, tree.preferred(child.children[i], given[i]).height);
    }
    return tallest;
  }

  std::vector<std::string> captions_;
};

// A status bar: an etched line across its top, then its cells as a row lays them out, 4 in from
// either end and 10 apart, with an etched line 14 tall in the middle of each gap.
class StatusBarControl : public BoxControl {
public:
  StatusBarControl() : BoxControl({kBetween, false, 0}) {}
  Role role() const override { return Role::StatusBar; }
  Size measure(const Tree &tree, const Node &, Constraints) const override {
    return {0, kStatusBarHeight + tree.textGrowth()};
  }
  void arrange(Tree &tree, Node &node) const override {
    const auto inner = cells(node);
    auto given = widths(tree, node, kBetween, inner.width);
    float x = inner.x;
    for (size_t i = 0; i < node.children.size(); ++i) {
      tree.place(node.children[i], {x, inner.y, given[i], inner.height}, node.clip);
      x += given[i] + kBetween;
    }
  }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto b = node.bounds;
    etch(p, b, false);
    const auto inner = cells(node);
    for (size_t i = 1; i < node.children.size(); ++i) {
      const auto &cell = node.children[i].bounds;
      etch(p, {cell.x - kBetween + kEnds, inner.y + std::floor((inner.height - 14) / 2), 2, 14},
           true);
    }
    BoxControl::paint(p, tree, node, shown);
  }

private:
  // The ends' margin is also what each side of a divider keeps clear.
  static constexpr float kBetween = 10, kEnds = 4;
  // Where its cells go: below its etched line, 4 in from either end.
  static Rect cells(const Node &node) {
    const auto b = node.bounds;
    return {b.x + kEnds, b.y + 2, std::max(0.0f, b.width - 2 * kEnds),
            std::max(0.0f, b.height - 2)};
  }
};

} // namespace

ScrollPart ScrollBar::at(float x, float y) const {
  if (up.contains(x, y)) {
    return ScrollPart::Up;
  }
  if (down.contains(x, y)) {
    return ScrollPart::Down;
  }
  if (thumb.contains(x, y)) {
    return ScrollPart::Thumb;
  }
  bool before = orientation == Orientation::Horizontal ? x < thumb.x : y < thumb.y;
  return before ? ScrollPart::PageUp : ScrollPart::PageDown;
}
ScrollBar ScrollBar::of(const Node &region) {
  const auto *state = stateOf<ScrollState>(region);
  return state ? in(region.bounds, state->content, state->offset) : ScrollBar{};
}
ScrollBar ScrollBar::in(Rect b, float content, float offset) {
  ScrollBar result;
  if (content <= b.height || b.height <= 0 || b.width < kWidth) {
    return result;
  }
  result.shown = true;
  result.bar = {b.x + b.width - kWidth, b.y, kWidth, b.height};
  result.up = {result.bar.x, b.y, kWidth, std::min(kArrow, b.height / 2)};
  result.down = {result.bar.x, b.y + b.height - result.up.height, kWidth, result.up.height};
  result.channel = {result.bar.x, result.up.y + result.up.height, kWidth,
                    std::max(0.0f, b.height - 2 * result.up.height)};
  float length =
      std::min(result.channel.height,
               std::max(kMinimumThumb, std::round(result.channel.height * b.height / content)));
  float travel = result.channel.height - length;
  float top = result.channel.y + std::round(travel * offset / (content - b.height));
  result.thumb = {result.channel.x + 1, top, kWidth - 2, length};
  return result;
}
ScrollBar ScrollBar::across(Rect area, float content, float offset) {
  auto turned = [](Rect r) { return Rect{r.y, r.x, r.height, r.width}; };
  auto result = in(turned(area), content, offset);
  for (auto *part : {&result.bar, &result.up, &result.down, &result.channel, &result.thumb}) {
    *part = turned(*part);
  }
  result.orientation = Orientation::Horizontal;
  return result;
}

float ScrollRegion::offset(const Node &region) {
  const auto *state = stateOf<ScrollState>(region);
  return state ? state->offset : 0;
}
float ScrollRegion::content(const Node &region) {
  const auto *state = stateOf<ScrollState>(region);
  return state ? state->content : 0;
}
ScrollPart ScrollRegion::held(const Tree &tree, const Node &region) {
  const auto *state = stateOf<ScrollState>(region);
  return state && tree.captured() == region.id ? state->part : ScrollPart::None;
}
bool ScrollRegion::sunk(const Tree &tree, const Node &region) {
  const auto *state = stateOf<ScrollState>(region);
  return state && tree.captured() == region.id && state->sunk;
}

namespace {
// Children over one another, each given all of its room, on its backdrop, the later drawn over the
// earlier and pointed at first. It hears the pointer move over anything in it, and hides the cursor
// over it while idle. See layers().
class LayersControl : public BoxControl {
public:
  explicit LayersControl(Layering layering) : BoxControl({}), layering_(std::move(layering)) {}
  Role role() const override { return Role::Column; }
  bool overlaps() const override { return true; }

  // No natural width; as tall as its tallest child.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    float height = 0;
    for (const auto &child : node.children) {
      height = std::max(height, tree.preferred(child, childWidth(tree, child, width)).height);
    }
    return {0, height};
  }
  void arrange(Tree &tree, Node &node) const override {
    for (auto &child : node.children) {
      tree.place(child, node.bounds, node.clip);
    }
  }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    if (layering_.backdrop) {
      p.box(node.bounds, *layering_.backdrop);
    }
    BoxControl::paint(p, tree, node, shown);
  }
  bool pointing(Tree &, Node &, float, float) const override {
    layering_.moved.invoke();
    return layering_.idle;
  }
  std::string_view cursor(const Tree &, const Node &) const override {
    return layering_.idle ? kHiddenCursor : icons::cursors::kArrow;
  }

private:
  Layering layering_;
};

// A column drawn as a HUD panel, in the HUD palette of a surface over windows: its face at that
// palette's opacity, inside a one-unit rule. See hud().
class HudControl : public ColumnControl {
public:
  explicit HudControl(Arrangement arrangement) : ColumnControl(Role::Column, arrangement) {}
  std::optional<Colors> palette(const Colors &outer) const override {
    return hudColors(outer, HudSurface::Panel);
  }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &bounds = node.bounds;
    SkPaint face;
    face.setColor(SkColorSetA(drawing::opaque(p.colors.face), p.colors.faceOpacity));
    p.canvas.drawRect(drawing::PixelGrid(p.canvas).rect(
                          SkRect::MakeXYWH(bounds.x, bounds.y, bounds.width, bounds.height)),
                      face);
    if (p.colors.outline) {
      p.ring(bounds, p.colors.latched, p.colors.latched);
    }
    ColumnControl::paint(p, tree, node, shown);
  }
};

// A column inside a raised edge. See notice().
class NoticeControl : public ColumnControl {
public:
  explicit NoticeControl(Arrangement arrangement) : ColumnControl(Role::Column, arrangement) {}
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    p.raise(node.bounds);
    ColumnControl::paint(p, tree, node, shown);
  }
};

Element container(std::string key, std::vector<Element> children,
                  std::shared_ptr<const Control> control) {
  Element result;
  result.key = std::move(key);
  result.control = std::move(control);
  result.children = std::move(children);
  return result;
}
} // namespace

Element column(std::string key, std::vector<Element> children, Arrangement arrangement) {
  return container(std::move(key), std::move(children),
                   std::make_shared<const ColumnControl>(Role::Column, arrangement));
}
Element row(std::string key, std::vector<Element> children, Arrangement arrangement) {
  return container(std::move(key), std::move(children),
                   std::make_shared<const RowControl>(arrangement));
}
Element layers(std::string key, std::vector<Element> children, Layering layering) {
  return container(std::move(key), std::move(children),
                   std::make_shared<const LayersControl>(std::move(layering)));
}
Element hud(std::string key, std::vector<Element> children, Arrangement arrangement) {
  return container(std::move(key), std::move(children),
                   std::make_shared<const HudControl>(arrangement));
}
Element notice(std::string key, std::vector<Element> children, Arrangement arrangement) {
  return container(std::move(key), std::move(children),
                   std::make_shared<const NoticeControl>(arrangement));
}
Element scroll(std::string key, std::vector<Element> children, float height,
               Arrangement arrangement) {
  auto result = container(std::move(key), std::move(children),
                          std::make_shared<const ScrollControl>(Role::Scroll, arrangement));
  result.height = height > 0 ? height : 240;
  return result;
}
Element flow(std::string key, std::vector<Element> children, float minimum, float height,
             Arrangement arrangement) {
  auto result = container(std::move(key), std::move(children),
                          std::make_shared<const FlowControl>(arrangement, minimum));
  result.height = height > 0 ? height : 240;
  return result;
}
Element list(std::string key, size_t count, float rowHeight, std::function<Element(size_t)> row,
             float height) {
  auto result = container(std::move(key), {},
                          std::make_shared<const ListControl>(count, rowHeight, std::move(row)));
  result.height = height > 0 ? height : 240;
  return result;
}
Element menu(std::string key, std::vector<Element> items, Action dismiss) {
  static const auto made = std::make_shared<const MenuControl>();
  auto result = container(std::move(key), std::move(items), made);
  result.action = std::move(dismiss);
  return result;
}
Element labelled(std::string key, Element caption, std::vector<Element> controls,
                 Arrangement arrangement) {
  std::vector<Element> children{std::move(caption)};
  for (auto &control : controls) {
    children.push_back(std::move(control));
  }
  return row(std::move(key), std::move(children), arrangement);
}
Element grid(std::string key, std::vector<Element> rows, Arrangement arrangement,
             std::vector<std::string> captions) {
  return container(std::move(key), std::move(rows),
                   std::make_shared<const GridControl>(arrangement, std::move(captions)));
}
Element etchedLine(std::string key) {
  static const auto made = std::make_shared<const EtchedLineControl>();
  Element result;
  result.key = std::move(key);
  result.control = made;
  return result;
}
Element statusBar(std::string key, std::vector<Element> cells) {
  static const auto made = std::make_shared<const StatusBarControl>();
  // As tall as it measures, which grows with the text.
  auto result = container(std::move(key), std::move(cells), made);
  result.height = content();
  return result;
}
} // namespace desktop::ui
