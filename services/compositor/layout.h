/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where windows go
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace desktop::compositor {

// How a split divides what it was given. Vertical puts its two children side by side, so its
// divider is a vertical line; horizontal puts one above the other.
enum class Split {
  kVertical,
  kHorizontal,
};

// Window placement in logical units, including compositor frames. Scene converts to output pixels.
//
// Windows are tiled: the screen is a tree of splits with a window at each leaf, so windows cover it
// exactly without overlapping. A new window halves the largest one and takes the new half; a
// departing window returns its area to the node it was split from, restoring the previous
// arrangement. Nothing is positioned manually: a user can only move dividers, which changes how two
// tiles share their space.
class Layout {
public:
  // A divider's position, as the first child's fraction of the split. A ratio rather than a
  // coordinate so arrangements survive screen size changes; fixed point because both ends of the
  // arithmetic are integers. Fine enough that rounding is well under a logical unit on any screen,
  // so a divider lands exactly where it was dragged.
  static constexpr uint32_t kRatioUnit = 1u << 20;

  // The screen size in logical units. Every window follows it.
  void resize(uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // Halves the largest window and gives the new half to this one, so the screen stays exactly
  // covered. The direction alternates: the first window fills the screen, the second takes its
  // right half, and the next two take the bottoms of those halves, giving one window per quadrant.
  // Ties go to the newest window, so two halves become a half beside two quarters rather than three
  // strips. Adding an existing window does nothing.
  void add(uint32_t window);

  // Returns the window's area to the node it was split from; the inverse of add().
  void remove(uint32_t window);
  bool holds(uint32_t window) const;

  // Moves the divider forming one of a window's edges, in logical units. `grip` is the edge or
  // corner a drag grabbed and says which of `x` and `y` applies; a corner moves one divider in each
  // direction. Screen edges are not dividers and do not move, and a divider stops where either side
  // would fall below Frame::kMinimumWidth or kMinimumHeight.
  void divide(uint32_t window, Part grip, int32_t x, int32_t y);

  // What a drag on `grip` would move: the grip itself if every edge it names is a divider, the one
  // edge of a corner that is, or kNone if none is (a window alone on screen has nothing to resize
  // against). Parts other than edges and corners also give kNone. Decides whether an edge shows a
  // resize cursor.
  Part reach(uint32_t window, Part grip) const;

  // A window's area. Empty for an unknown window, and for every window while the screen has no
  // size, so callers can use it to check whether a window is placed.
  Rectangle areaOf(uint32_t window) const;

  // Oldest to newest, the draw order. Tiles do not overlap, so this does not affect visibility; it
  // is what the scene and seat receive.
  std::vector<uint32_t> order() const;

private:
  struct Node {
    // A leaf names a window and has no children; a split has two children and names none.
    uint32_t window = 0;

    // When the leaf was added. order() sorts on it and it breaks ties between equally sized
    // windows, so the tree can be reshaped without losing window age.
    uint32_t sequence = 0;

    Split split = Split::kVertical;
    uint32_t ratio = kRatioUnit / 2;
    std::unique_ptr<Node> first;
    std::unique_ptr<Node> second;

    bool leaf() const { return first == nullptr; }
  };

  // One split above a window, with the area it divides and which side the window is on.
  struct Step {
    const Node *node = nullptr;
    Rectangle area;
    bool first = false;
  };

  // The leaf holding a window, its area, and optionally the splits above it. Null for an unknown
  // window or a screen with no size.
  const Node *locate(uint32_t window, Rectangle &area, std::vector<Step> *path) const;

  // The areas of a split's two children. Exact: the second gets whatever the first leaves, so no
  // row or column is lost.
  static void halve(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second);

  static uint32_t extentOf(const Rectangle &area, Split split);

  // The minimum size of a subtree along one direction: splits across it need only their larger
  // child, splits along it need both.
  static uint32_t minimumOf(const Node &node, Split along);

  // The ratio giving a split's first child `share` of `extent`. Rounded up so halving the extent by
  // it gives exactly the requested share rather than one unit less.
  static uint32_t ratioFor(uint32_t share, uint32_t extent);

  // The ratio a split may actually use: the requested one, kept far enough from either end that
  // both children keep their minimum. A split without room for both keeps its current ratio, since
  // no ratio would help.
  static uint32_t allow(const Node &node, uint32_t extent);

  // Clamps every ratio in the tree to what the screen allows. Run after anything that changes a
  // ratio or a split's area, so stored ratios are always valid.
  static void legalize(Node &node, const Rectangle &area);

  // Moves the deepest split above a window that divides in this direction with the window on this
  // side, which is the split forming that edge of the window. Deepest because higher splits form
  // edges further out.
  static void steer(const std::vector<Step> &path, Split split, bool side, int32_t to);

  // Whether the path has a split in this direction with the window on this side, meaning steer()
  // would find something to move.
  static bool divides(const std::vector<Step> &path, Split split, bool side);

  static bool contains(const Node &node, uint32_t window);
  static void collect(const Node &node, std::vector<const Node *> &leaves);

  // The leaf a new window is put beside, with the direction to split it in.
  Node *largest(Split &across);

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  // Every window on the screen, as the splits that divide it. Null when there are none.
  std::unique_ptr<Node> root_;

  uint32_t arrivals_ = 0;
};
} // namespace desktop::compositor
