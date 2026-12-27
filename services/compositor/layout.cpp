/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where windows go
 *   Desktop Core Program
 **********************************************************/
#include "layout.h"
#include <algorithm>

namespace desktop::compositor {
namespace {

// The whole screen's share while choosing a stack. Shares are compared rather than rectangles, so
// the choice does not depend on the screen's size or whether it has one. Large enough that thirty
// halvings still distinguish two stacks.
constexpr uint64_t kShare = 1ull << 32;

} // namespace

Layout::Layout(const Layout &other)
    : width_(other.width_), height_(other.height_), arrivals_(other.arrivals_) {
  auto copy = [](auto &&self, const Node &node) -> std::unique_ptr<Node> {
    auto made = std::make_unique<Node>();
    made->windows = node.windows;
    made->selected = node.selected;
    made->sequence = node.sequence;
    made->kept = node.kept;
    made->split = node.split;
    made->ratio = node.ratio;
    if (!node.leaf()) {
      made->first = self(self, *node.first);
      made->second = self(self, *node.second);
    }
    return made;
  };
  root_ = other.root_ ? copy(copy, *other.root_) : nullptr;
}

void Layout::halve(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second) {
  if (node.split == Split::kVertical) {
    auto width =
        static_cast<uint32_t>((static_cast<uint64_t>(area.width) * node.ratio) / kRatioUnit);
    first = {area.x, area.y, width, area.height};
    second = {area.x + static_cast<int32_t>(width), area.y, area.width - width, area.height};
    return;
  }

  auto height =
      static_cast<uint32_t>((static_cast<uint64_t>(area.height) * node.ratio) / kRatioUnit);
  first = {area.x, area.y, area.width, height};
  second = {area.x, area.y + static_cast<int32_t>(height), area.width, area.height - height};
}

void Layout::share(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second) {
  auto firstLive = live(*node.first);
  auto secondLive = live(*node.second);
  if (firstLive == secondLive) {
    halve(node, area, first, second);
    return;
  }

  Rectangle none{area.x, area.y, 0, 0};
  first = firstLive ? area : none;
  second = secondLive ? area : none;
}

bool Layout::live(const Node &node) {
  if (node.leaf()) {
    return !node.windows.empty();
  }
  return live(*node.first) || live(*node.second);
}

Layout::Node *Layout::find(uint32_t stack) const {
  if (root_ == nullptr || stack == 0) {
    return nullptr;
  }
  std::vector<const Node *> leaves;
  collect(*root_, leaves);
  for (const auto *leaf : leaves) {
    if (leaf->sequence == stack) {
      // The tree is the layout's own, reached through a const walk.
      return const_cast<Node *>(leaf);
    }
  }
  return nullptr;
}

uint32_t Layout::extentOf(const Rectangle &area, Split split) {
  return split == Split::kVertical ? area.width : area.height;
}

uint32_t Layout::minimumOf(const Node &node, Split along) {
  if (!live(node)) {
    return 0;
  }
  if (node.leaf()) {
    return along == Split::kVertical ? Frame::kMinimumWidth : Frame::kMinimumHeight;
  }

  auto first = minimumOf(*node.first, along);
  auto second = minimumOf(*node.second, along);

  return node.split == along ? first + second : std::max(first, second);
}

uint32_t Layout::ratioFor(uint32_t share, uint32_t extent) {
  if (extent == 0) {
    return kRatioUnit / 2;
  }

  return static_cast<uint32_t>((static_cast<uint64_t>(share) * kRatioUnit + extent - 1) / extent);
}

uint32_t Layout::allow(const Node &node, uint32_t extent) {
  if (extent == 0) {
    return node.ratio;
  }

  auto least = minimumOf(*node.first, node.split);
  auto other = minimumOf(*node.second, node.split);
  if (least + other > extent) {
    return node.ratio;
  }

  auto most = extent - other;
  auto share = static_cast<uint32_t>((static_cast<uint64_t>(extent) * node.ratio) / kRatioUnit);
  if (share >= least && share <= most) {
    // Kept as stored rather than recomputed from the share it implies, so repeated resizing does
    // not drift a divider away from where the user put it.
    return node.ratio;
  }

  return ratioFor(share < least ? least : most, extent);
}

void Layout::legalize(Node &node, const Rectangle &area) {
  if (node.leaf()) {
    return;
  }

  // A divider with a collapsed side is not on screen, so it keeps the ratio the stack will take
  // back, checked again once it does.
  if (divided(node)) {
    node.ratio = allow(node, extentOf(area, node.split));
  }

  Rectangle first;
  Rectangle second;
  share(node, area, first, second);
  legalize(*node.first, first);
  legalize(*node.second, second);
}

bool Layout::contains(const Node &node, uint32_t window) {
  if (node.leaf()) {
    return std::ranges::contains(node.windows, window);
  }

  return contains(*node.first, window) || contains(*node.second, window);
}

void Layout::collect(const Node &node, std::vector<const Node *> &leaves) {
  if (node.leaf()) {
    leaves.push_back(&node);
    return;
  }

  collect(*node.first, leaves);
  collect(*node.second, leaves);
}

const Layout::Node *Layout::locate(uint32_t window, Rectangle &area,
                                   std::vector<Step> *path) const {
  if (root_ == nullptr || width_ == 0 || height_ == 0) {
    return nullptr;
  }

  const auto *node = root_.get();
  area = {0, 0, width_, height_};

  while (!node->leaf()) {
    auto first = contains(*node->first, window);
    if (!first && !contains(*node->second, window)) {
      return nullptr;
    }

    Rectangle left;
    Rectangle right;
    share(*node, area, left, right);

    if (path != nullptr) {
      path->push_back({node, area, first, divided(*node)});
    }

    node = first ? node->first.get() : node->second.get();
    area = first ? left : right;
  }

  return std::ranges::contains(node->windows, window) ? node : nullptr;
}

Layout::Node *Layout::stackOf(uint32_t window) const {
  if (root_ == nullptr || window == 0) {
    return nullptr;
  }

  auto *node = root_.get();
  while (!node->leaf()) {
    if (contains(*node->first, window)) {
      node = node->first.get();
    } else if (contains(*node->second, window)) {
      node = node->second.get();
    } else {
      return nullptr;
    }
  }

  return std::ranges::contains(node->windows, window) ? node : nullptr;
}

void Layout::resize(uint32_t width, uint32_t height) {
  width_ = width;
  height_ = height;

  if (root_ != nullptr) {
    legalize(*root_, {0, 0, width_, height_});
  }
}

Layout::Node *Layout::largest(Node &under) {
  struct Choice {
    Node *node = nullptr;
    uint64_t share = 0;
    uint32_t sequence = 0;
  };

  // A recursive local rather than a member, since this walk carries two values down and one up,
  // and declaring it in the header would expose Choice as well. `nominal` divides by the ratios
  // alone, as if no stack were collapsed.
  auto consider = [](auto &&self, Node &node, uint64_t share, bool nominal, Choice &best) -> void {
    if (node.leaf()) {
      if ((nominal || !node.windows.empty()) &&
          (best.node == nullptr || share > best.share ||
           (share == best.share && node.sequence > best.sequence))) {
        best = {&node, share, node.sequence};
      }

      return;
    }

    auto first = (share * node.ratio) / kRatioUnit;
    if (!nominal && !divided(node)) {
      first = live(*node.first) ? share : 0;
    }
    self(self, *node.first, first, nominal, best);
    self(self, *node.second, share - first, nominal, best);
  };

  Choice best;
  consider(consider, under, kShare, !live(under), best);
  return best.node;
}

std::unique_ptr<Layout::Node> Layout::leafFor(uint32_t window) {
  auto leaf = std::make_unique<Node>();
  leaf->windows.push_back(window);
  leaf->selected = window;
  leaf->sequence = ++arrivals_;
  return leaf;
}

void Layout::add(uint32_t window, uint32_t beside) {
  if (window == 0 || holds(window)) {
    return;
  }

  if (root_ == nullptr) {
    root_ = leafFor(window);
    return;
  }

  auto *stack = stackOf(beside);
  if (stack == nullptr) {
    stack = largest(*root_);
  }

  stack->windows.push_back(window);
  stack->selected = window;
  legalize(*root_, {0, 0, width_, height_});
}

void Layout::arrive(uint32_t window, uint32_t beside) {
  if (window == 0 || holds(window) || root_ == nullptr) {
    add(window, beside);
    return;
  }

  std::vector<const Node *> leaves;
  collect(*root_, leaves);
  std::erase_if(leaves, [](const Node *leaf) { return leaf->windows.empty(); });
  if (leaves.size() != 1) {
    add(window, beside);
    return;
  }

  // Every other stack is collapsed, so the whole of the far side of the split above this one is.
  auto *only = const_cast<Node *>(leaves.front());
  if (auto *parent = parentOf(only)) {
    auto *across = largest(parent->first.get() == only ? *parent->second : *parent->first);
    across->windows.push_back(window);
    across->selected = window;
    legalize(*root_, {0, 0, width_, height_});
    return;
  }

  auto side = width_ >= height_ ? Side::kRight : Side::kBottom;
  auto room = side == Side::kRight ? width_ >= 2 * Frame::kMinimumWidth
                                   : height_ >= 2 * Frame::kMinimumHeight;
  if (!room && width_ != 0) {
    add(window, beside);
    return;
  }
  cleave(*only, leafFor(window), side);
}

bool Layout::place(uint32_t window, uint32_t stack, uint32_t before) {
  auto *node = find(stack);
  if (window == 0 || node == nullptr || holds(window)) {
    return false;
  }

  node->windows.insert(std::ranges::find(node->windows, before), window);
  node->selected = window;
  legalize(*root_, {0, 0, width_, height_});
  return true;
}

uint32_t Layout::stack(uint32_t window) const {
  const auto *node = stackOf(window);
  return node ? node->sequence : 0;
}

void Layout::keep(uint32_t stack, bool kept) {
  auto *node = find(stack);
  if (node == nullptr) {
    return;
  }

  node->kept = kept;
  if (!kept && node->windows.empty()) {
    prune(node);
  }
}

std::vector<uint32_t> Layout::stacks() const {
  std::vector<uint32_t> stacks;
  if (root_ == nullptr) {
    return stacks;
  }
  std::vector<const Node *> leaves;
  collect(*root_, leaves);
  for (const auto *leaf : leaves) {
    stacks.push_back(leaf->sequence);
  }
  return stacks;
}

bool Layout::collapsed(uint32_t stack) const {
  const auto *node = find(stack);
  return node && node->windows.empty();
}

std::unique_ptr<Layout::Shape> Layout::shape() const {
  if (root_ == nullptr) {
    return nullptr;
  }

  auto copy = [](auto &&self, const Node &node) -> std::unique_ptr<Shape> {
    auto shape = std::make_unique<Shape>();
    if (node.leaf()) {
      shape->stack = node.sequence;
      return shape;
    }
    shape->split = node.split;
    shape->ratio = node.ratio;
    shape->first = self(self, *node.first);
    shape->second = self(self, *node.second);
    return shape;
  };
  return copy(copy, *root_);
}

bool Layout::restore(const Shape &shape) {
  if (root_ != nullptr && live(*root_)) {
    return false;
  }

  std::vector<uint32_t> seen;
  auto build = [&seen](auto &&self, const Shape &shape) -> std::unique_ptr<Node> {
    auto node = std::make_unique<Node>();
    if (shape.leaf()) {
      if (shape.second != nullptr || shape.stack == 0 || std::ranges::contains(seen, shape.stack)) {
        return nullptr;
      }
      seen.push_back(shape.stack);
      node->sequence = shape.stack;
      node->kept = true;
      return node;
    }

    if (shape.second == nullptr || shape.ratio == 0 || shape.ratio >= kRatioUnit) {
      return nullptr;
    }
    node->split = shape.split;
    node->ratio = shape.ratio;
    node->first = self(self, *shape.first);
    node->second = self(self, *shape.second);
    if (node->first == nullptr || node->second == nullptr) {
      return nullptr;
    }
    return node;
  };

  auto root = build(build, shape);
  if (root == nullptr) {
    return false;
  }

  root_ = std::move(root);
  arrivals_ = std::ranges::max(seen);
  return true;
}

bool Layout::split(uint32_t window, Side side) {
  auto *stack = stackOf(window);
  if (stack == nullptr || stack->windows.size() < 2) {
    return false;
  }

  // What stays behind is the stack minus this window, showing what it would after a close.
  auto &windows = stack->windows;
  auto at = static_cast<size_t>(std::ranges::find(windows, window) - windows.begin());
  windows.erase(windows.begin() + static_cast<ptrdiff_t>(at));
  if (stack->selected == window) {
    stack->selected = windows[std::min(at, windows.size() - 1)];
  }
  cleave(*stack, leafFor(window), side);
  return true;
}

void Layout::cleave(Node &leaf, std::unique_ptr<Node> added, Side side) {
  auto staying = std::make_unique<Node>();
  staying->windows = std::move(leaf.windows);
  staying->selected = leaf.selected;
  staying->sequence = leaf.sequence;
  staying->kept = leaf.kept;

  // The leaf becomes the split, so the stacks around it keep their places.
  auto before = side == Side::kLeft || side == Side::kTop;
  leaf.windows.clear();
  leaf.selected = 0;
  leaf.sequence = 0;
  leaf.kept = false;
  leaf.split = side == Side::kLeft || side == Side::kRight ? Split::kVertical : Split::kHorizontal;
  leaf.ratio = kRatioUnit / 2;
  leaf.first = before ? std::move(added) : std::move(staying);
  leaf.second = before ? std::move(staying) : std::move(added);

  legalize(*root_, {0, 0, width_, height_});
}

void Layout::select(uint32_t window) {
  if (auto *stack = stackOf(window)) {
    stack->selected = window;
  }
}

bool Layout::shown(uint32_t window) const {
  const auto *stack = stackOf(window);
  return stack != nullptr && stack->selected == window;
}

std::vector<uint32_t> Layout::tabs(uint32_t window) const {
  const auto *stack = stackOf(window);
  return stack ? stack->windows : std::vector<uint32_t>{};
}

uint32_t Layout::selected(uint32_t window) const {
  const auto *stack = stackOf(window);
  return stack ? stack->selected : 0;
}

void Layout::stacks(const Node &node, const Rectangle &area,
                    std::vector<std::pair<const Node *, Rectangle>> &into) const {
  if (!live(node)) {
    return;
  }
  if (node.leaf()) {
    into.push_back({&node, area});
    return;
  }

  Rectangle first;
  Rectangle second;
  share(node, area, first, second);
  stacks(*node.first, first, into);
  stacks(*node.second, second, into);
}

uint32_t Layout::adjacent(uint32_t window, Side side) const {
  Rectangle area;
  const auto *from = locate(window, area, nullptr);
  if (from == nullptr) {
    return 0;
  }

  std::vector<std::pair<const Node *, Rectangle>> all;
  stacks(*root_, {0, 0, width_, height_}, all);

  // A stack across the edge begins where this one ends, or ends where it begins, and shares some of
  // the edge's length.
  auto horizontal = side == Side::kLeft || side == Side::kRight;
  const Node *best = nullptr;
  uint32_t bestShare = 0;
  for (const auto &[node, other] : all) {
    bool across = false;
    switch (side) {
    case Side::kLeft:
      across = other.right() == area.x;
      break;
    case Side::kRight:
      across = other.x == area.right();
      break;
    case Side::kTop:
      across = other.bottom() == area.y;
      break;
    case Side::kBottom:
      across = other.y == area.bottom();
      break;
    }
    if (!across || node == from) {
      continue;
    }

    auto start = horizontal ? std::max(area.y, other.y) : std::max(area.x, other.x);
    auto end = horizontal ? std::min(area.bottom(), other.bottom())
                          : std::min(area.right(), other.right());
    if (end > start && end - start > bestShare) {
      best = node;
      bestShare = end - start;
    }
  }

  return best ? best->selected : 0;
}

bool Layout::move(uint32_t window, Side side) {
  auto *stack = stackOf(window);
  if (stack == nullptr) {
    return false;
  }

  if (stack->windows.size() > 1) {
    return split(window, side);
  }

  auto beside = adjacent(window, side);
  if (beside == 0) {
    return false;
  }

  remove(window);
  add(window, beside);
  return true;
}

Drop Layout::dropAt(uint32_t window, int32_t x, int32_t y) const {
  const auto *from = stackOf(window);
  if (window == 0 || root_ == nullptr || width_ == 0 || height_ == 0 || x < 0 || y < 0) {
    return {};
  }

  std::vector<std::pair<const Node *, Rectangle>> all;
  stacks(*root_, {0, 0, width_, height_}, all);

  auto point = Rectangle{x, y, 1, 1};
  for (const auto &[node, area] : all) {
    if (!area.holds(point)) {
      continue;
    }

    // Distances to each edge as a share of the stack's extent across it, so a narrow stack's edge
    // zones are as easy to hit as a wide one's.
    auto column = static_cast<uint64_t>(x) - area.x;
    auto row = static_cast<uint64_t>(y) - area.y;
    struct Edge {
      Side side;
      uint64_t distance;
      uint64_t extent;
    };
    const Edge edges[] = {
        {Side::kLeft, column, area.width},
        {Side::kRight, area.width - 1 - column, area.width},
        {Side::kTop, row, area.height},
        {Side::kBottom, area.height - 1 - row, area.height},
    };

    const Edge *nearest = nullptr;
    for (const auto &edge : edges) {
      if (nearest == nullptr || edge.distance * nearest->extent < nearest->distance * edge.extent) {
        nearest = &edge;
      }
    }

    constexpr uint32_t kCaption = Frame::kRing * Frame::kRings + Frame::kCaptionHeight;
    auto into = row < kCaption;
    if (!into && nearest->distance * 4 >= nearest->extent) {
      Drop drop;
      drop.floats = true;
      return drop;
    }

    if (node == from && (into || node->windows.size() < 2)) {
      return {};
    }

    Drop drop{node->selected, into, nearest->side, area};
    if (!into) {
      Rectangle first;
      Rectangle second;
      Node half;
      half.split = drop.side == Side::kLeft || drop.side == Side::kRight ? Split::kVertical
                                                                         : Split::kHorizontal;
      halve(half, area, first, second);
      drop.area = drop.side == Side::kLeft || drop.side == Side::kTop ? first : second;
    }

    return drop;
  }

  return {};
}

uint32_t Layout::at(int32_t x, int32_t y) const {
  if (root_ == nullptr || width_ == 0 || height_ == 0 || x < 0 || y < 0) {
    return 0;
  }

  std::vector<std::pair<const Node *, Rectangle>> all;
  stacks(*root_, {0, 0, width_, height_}, all);
  for (const auto &[node, area] : all) {
    if (area.holds({x, y, 1, 1})) {
      return node->selected;
    }
  }
  return 0;
}

bool Layout::drop(uint32_t window, const Drop &drop) {
  auto *from = stackOf(window);
  auto *to = stackOf(drop.beside);
  if (window == 0 || to == nullptr || drop.floats) {
    return false;
  }

  if (from == to) {
    if (drop.into) {
      select(window);
      return true;
    }
    return split(window, drop.side);
  }

  // The window leaves first, so a stack it leaves empty returns its area before the window is
  // placed beside its target.
  if (from != nullptr) {
    remove(window);
  }
  add(window, drop.beside);
  if (!drop.into) {
    split(window, drop.side);
  }
  return true;
}

uint32_t Layout::neighbor(uint32_t window, bool forward) const {
  const auto *stack = stackOf(window);
  if (stack == nullptr) {
    return 0;
  }

  const auto &windows = stack->windows;
  auto at = static_cast<size_t>(std::ranges::find(windows, window) - windows.begin());
  auto count = windows.size();
  return windows[forward ? (at + 1) % count : (at + count - 1) % count];
}

uint32_t Layout::remove(uint32_t window) {
  auto *stack = stackOf(window);
  if (stack == nullptr) {
    return 0;
  }

  if (stack->windows.size() > 1) {
    auto &windows = stack->windows;
    auto at = static_cast<size_t>(std::ranges::find(windows, window) - windows.begin());
    windows.erase(windows.begin() + static_cast<ptrdiff_t>(at));
    if (stack->selected == window) {
      stack->selected = windows[std::min(at, windows.size() - 1)];
    }

    return stack->selected;
  }

  if (stack->kept) {
    stack->windows.clear();
    stack->selected = 0;
    legalize(*root_, {0, 0, width_, height_});
    return 0;
  }

  prune(stack);
  return 0;
}

Layout::Node *Layout::parentOf(const Node *node) const {
  if (root_ == nullptr) {
    return nullptr;
  }
  auto search = [node](auto &&self, Node &from) -> Node * {
    if (from.leaf()) {
      return nullptr;
    }
    if (from.first.get() == node || from.second.get() == node) {
      return &from;
    }
    if (auto *found = self(self, *from.first)) {
      return found;
    }
    return self(self, *from.second);
  };
  return search(search, *root_);
}

void Layout::prune(const Node *leaf) {
  if (root_.get() == leaf) {
    root_.reset();
    return;
  }

  // The split above the stack is replaced by its other child, returning the area to whatever the
  // stack was split from and leaving the rest of the screen unchanged.
  auto replace = [](auto &&self, std::unique_ptr<Node> &node, const Node *leaving) -> bool {
    if (node.get() == leaving) {
      return true;
    }
    if (node->leaf()) {
      return false;
    }

    if (self(self, node->first, leaving)) {
      auto survivor = std::move(node->second);
      node = std::move(survivor);
      return false;
    }

    if (self(self, node->second, leaving)) {
      auto survivor = std::move(node->first);
      node = std::move(survivor);
    }

    return false;
  };

  replace(replace, root_, leaf);
  legalize(*root_, {0, 0, width_, height_});
}

bool Layout::holds(uint32_t window) const { return root_ != nullptr && contains(*root_, window); }

std::vector<uint32_t> Layout::windows() const {
  std::vector<uint32_t> windows;
  if (root_ == nullptr) {
    return windows;
  }

  std::vector<const Node *> leaves;
  collect(*root_, leaves);
  for (const auto *leaf : leaves) {
    windows.insert(windows.end(), leaf->windows.begin(), leaf->windows.end());
  }
  return windows;
}

std::vector<uint32_t> Layout::order() const {
  std::vector<uint32_t> order;
  if (root_ == nullptr) {
    return order;
  }

  std::vector<const Node *> leaves;
  collect(*root_, leaves);
  std::sort(leaves.begin(), leaves.end(),
            [](const Node *left, const Node *right) { return left->sequence < right->sequence; });

  order.reserve(leaves.size());
  for (const auto *leaf : leaves) {
    if (!leaf->windows.empty()) {
      order.push_back(leaf->selected);
    }
  }

  return order;
}

Rectangle Layout::areaOf(uint32_t window) const {
  Rectangle area;
  return locate(window, area, nullptr) != nullptr ? area : Rectangle{};
}

void Layout::steer(const std::vector<Step> &path, Split split, bool side, int32_t to) {
  for (auto step = path.rbegin(); step != path.rend(); ++step) {
    if (!step->divided || step->node->split != split || step->first != side) {
      continue;
    }

    auto extent = extentOf(step->area, split);
    if (extent == 0) {
      return;
    }

    // The path is const because it describes window positions; this is the only place that changes
    // a split, and only the ratio of the split found.
    auto &node = *const_cast<Node *>(step->node);
    auto origin = static_cast<int32_t>(split == Split::kVertical ? step->area.x : step->area.y);
    auto reached = to <= origin ? 0u : static_cast<uint32_t>(to - origin);

    node.ratio = ratioFor(std::min(reached, extent), extent);
    return;
  }
}

bool Layout::divides(const std::vector<Step> &path, Split split, bool side) {
  for (const auto &step : path) {
    if (step.divided && step.node->split == split && step.first == side) {
      return true;
    }
  }
  return false;
}

Part Layout::reach(uint32_t window, Part grip) const {
  if (!resizes(grip)) {
    return Part::kNone;
  }

  std::vector<Step> path;
  Rectangle area;
  if (locate(window, area, &path) == nullptr) {
    return Part::kNone;
  }

  // The same edges divide() would move, queried instead of moved.
  auto left = movesLeftEdge(grip) && divides(path, Split::kVertical, false);
  auto right = movesRightEdge(grip) && divides(path, Split::kVertical, true);
  auto top = movesTopEdge(grip) && divides(path, Split::kHorizontal, false);
  auto bottom = movesBottomEdge(grip) && divides(path, Split::kHorizontal, true);

  if (top) {
    return left ? Part::kTopLeft : right ? Part::kTopRight : Part::kTop;
  }
  if (bottom) {
    return left ? Part::kBottomLeft : right ? Part::kBottomRight : Part::kBottom;
  }
  return left ? Part::kLeft : right ? Part::kRight : Part::kNone;
}

void Layout::divide(uint32_t window, Part grip, int32_t x, int32_t y) {
  if (!resizes(grip)) {
    return;
  }

  std::vector<Step> path;
  Rectangle area;
  if (locate(window, area, &path) == nullptr) {
    return;
  }

  // A window's left edge is a divider it is on the second side of; its right edge, one it is on the
  // first side of. An edge with no such split above it is the screen's, and steer() finds nothing
  // to move.
  if (movesLeftEdge(grip)) {
    steer(path, Split::kVertical, false, x);
  } else if (movesRightEdge(grip)) {
    steer(path, Split::kVertical, true, x);
  }

  if (movesTopEdge(grip)) {
    steer(path, Split::kHorizontal, false, y);
  } else if (movesBottomEdge(grip)) {
    steer(path, Split::kHorizontal, true, y);
  }

  legalize(*root_, {0, 0, width_, height_});
}
} // namespace desktop::compositor
