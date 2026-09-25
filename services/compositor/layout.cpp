/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where windows go
 *   Desktop Core Program
 **********************************************************/
#include "layout.h"
#include <algorithm>

namespace desktop::compositor {
namespace {

// The whole screen's share while placing windows. Shares are compared rather than rectangles, so
// which window is halved next does not depend on the screen's size or whether it has one. Large
// enough that thirty halvings still distinguish two tiles.
constexpr uint64_t kShare = 1ull << 32;

Split across(Split split) {
  return split == Split::kVertical ? Split::kHorizontal : Split::kVertical;
}

} // namespace

void Layout::halve(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second) {
  if (node.split == Split::kVertical) {
    auto width =
        static_cast<uint32_t>((static_cast<uint64_t>(area.width) * node.ratio) / kRatioUnit);
    first = {area.x, area.y, width, area.height};
    second = {area.x + width, area.y, area.width - width, area.height};
    return;
  }

  auto height =
      static_cast<uint32_t>((static_cast<uint64_t>(area.height) * node.ratio) / kRatioUnit);
  first = {area.x, area.y, area.width, height};
  second = {area.x, area.y + height, area.width, area.height - height};
}

uint32_t Layout::extentOf(const Rectangle &area, Split split) {
  return split == Split::kVertical ? area.width : area.height;
}

uint32_t Layout::minimumOf(const Node &node, Split along) {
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

  node.ratio = allow(node, extentOf(area, node.split));

  Rectangle first;
  Rectangle second;
  halve(node, area, first, second);
  legalize(*node.first, first);
  legalize(*node.second, second);
}

bool Layout::contains(const Node &node, uint32_t window) {
  if (node.leaf()) {
    return node.window == window;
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
    halve(*node, area, left, right);

    if (path != nullptr) {
      path->push_back({node, area, first});
    }

    node = first ? node->first.get() : node->second.get();
    area = first ? left : right;
  }

  return node->window == window ? node : nullptr;
}

void Layout::resize(uint32_t width, uint32_t height) {
  width_ = width;
  height_ = height;

  if (root_ != nullptr) {
    legalize(*root_, {0, 0, width_, height_});
  }
}

Layout::Node *Layout::largest(Split &direction) {
  struct Choice {
    Node *node = nullptr;
    uint64_t share = 0;
    uint32_t sequence = 0;
    Split parent = Split::kHorizontal;
  };

  // A recursive local rather than a member, since this walk carries three values down and one up,
  // and declaring it in the header would expose Choice as well.
  auto consider = [](auto &&self, Node &node, uint64_t share, Split parent, Choice &best) -> void {
    if (node.leaf()) {
      if (best.node == nullptr || share > best.share ||
          (share == best.share && node.sequence > best.sequence)) {
        best = {&node, share, node.sequence, parent};
      }

      return;
    }

    auto first = (share * node.ratio) / kRatioUnit;
    self(self, *node.first, first, node.split, best);
    self(self, *node.second, share - first, node.split, best);
  };

  Choice best;
  consider(consider, *root_, kShare, Split::kHorizontal, best);

  // Split across the direction of the chosen window's last split, so directions alternate. The root
  // counts as horizontal, so the first split is vertical: two windows are side by side rather than
  // stacked.
  direction = across(best.parent);
  return best.node;
}

void Layout::add(uint32_t window) {
  if (window == 0 || holds(window)) {
    return;
  }

  auto sequence = ++arrivals_;

  if (root_ == nullptr) {
    root_ = std::make_unique<Node>();
    root_->window = window;
    root_->sequence = sequence;
    return;
  }

  Split direction = Split::kVertical;
  auto *host = largest(direction);

  auto moved = std::make_unique<Node>();
  moved->window = host->window;
  moved->sequence = host->sequence;

  auto added = std::make_unique<Node>();
  added->window = window;
  added->sequence = sequence;

  // The existing window keeps the first half, so a new one appears to the right of or below what it
  // split rather than displacing what the user was looking at.
  host->window = 0;
  host->sequence = 0;
  host->split = direction;
  host->ratio = kRatioUnit / 2;
  host->first = std::move(moved);
  host->second = std::move(added);

  legalize(*root_, {0, 0, width_, height_});
}

void Layout::remove(uint32_t window) {
  if (root_ == nullptr) {
    return;
  }

  if (root_->leaf()) {
    if (root_->window == window) {
      root_.reset();
    }

    return;
  }

  // The split above the window is replaced by its other child, returning the area to whatever the
  // window was split from and leaving the rest of the screen unchanged.
  auto prune = [](auto &&self, std::unique_ptr<Node> &node, uint32_t leaving) -> bool {
    if (node->leaf()) {
      return node->window == leaving;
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

  prune(prune, root_, window);
  legalize(*root_, {0, 0, width_, height_});
}

bool Layout::holds(uint32_t window) const { return root_ != nullptr && contains(*root_, window); }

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
    order.push_back(leaf->window);
  }

  return order;
}

Rectangle Layout::areaOf(uint32_t window) const {
  Rectangle area;
  return locate(window, area, nullptr) != nullptr ? area : Rectangle{};
}

void Layout::steer(const std::vector<Step> &path, Split split, bool side, int32_t to) {
  for (auto step = path.rbegin(); step != path.rend(); ++step) {
    if (step->node->split != split || step->first != side) {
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
    if (step.node->split == split && step.first == side) {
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
