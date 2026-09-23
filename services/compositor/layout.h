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
// Windows are tiled: the screen is a tree of splits with a window at every leaf, so the windows
// cover it exactly and none of them overlaps. A window arriving halves the largest one and takes
// the new half; a window leaving gives its half back to whatever it was split from, which is the
// same arrangement the screen had before it arrived. Nothing here is positioned by hand -- what a
// person can move is a divider, and that only changes how two tiles share what they already have.
class Layout {
public:
  // A divider's place, as the first child's fraction of what the split divides. A share rather than
  // a coordinate, so that an arrangement survives a screen that changed size; fixed point because
  // both ends of the arithmetic are integers. Fine enough that the rounding is well under a logical
  // unit on any screen, which is what lets a divider land exactly where it was dragged.
  static constexpr uint32_t kRatioUnit = 1u << 20;

  // The screen, in logical units. Every window follows it, because every window is part of it.
  void resize(uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // Halves the largest window and gives the new half to this one, so the screen stays covered
  // exactly. The direction alternates: the first window fills the screen, the second takes the
  // right of it, and the two after that take the bottoms of those halves -- a window to a quadrant.
  // Ties go to the newest window, which is what turns two halves into a half beside two quarters
  // rather than into three strips. Adding one that is already here does nothing.
  void add(uint32_t window);

  // Gives the window's area back to whatever it was split from, which is the inverse of add().
  void remove(uint32_t window);
  bool holds(uint32_t window) const;

  // Moves the divider that makes one of a window's edges, in logical units. `grip` is the edge or
  // the corner a drag took hold of and says which of `x` and `y` is meant; a corner moves one
  // divider of each direction. An edge of the screen is not a divider and nothing moves it, and a
  // divider stops where either side would fall below Frame::kMinimumWidth or kMinimumHeight.
  void divide(uint32_t window, Part grip, int32_t x, int32_t y);

  // What a drag on `grip` would move: the grip itself when every edge it names is a divider, the
  // one edge of a corner that is, and kNone when none is -- a window alone on the screen has
  // nothing to resize against. Any part that is not an edge or a corner is kNone too. It is what
  // decides whether an edge shows a resize cursor.
  Part reach(uint32_t window, Part grip) const;

  // Where a window goes. Empty for one this does not hold, and for every window while the screen
  // has no size, which is how a caller asks whether it is placed at all.
  Rectangle areaOf(uint32_t window) const;

  // Oldest to newest, which is the order they are drawn in. Tiles do not overlap, so this decides
  // nothing about what is seen; it is what the scene and the seat are handed.
  std::vector<uint32_t> order() const;

private:
  struct Node {
    // A leaf names a window and has no children; a split has two children and names none.
    uint32_t window = 0;

    // When the leaf arrived. It is what order() sorts on and what breaks a tie between two windows
    // of the same size, so the tree can be reshaped without losing how old a window is.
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

  // The leaf holding a window, its area, and optionally the splits passed through on the way down.
  // Null for a window this does not hold or a screen with no size.
  const Node *locate(uint32_t window, Rectangle &area, std::vector<Step> *path) const;

  // What a split's two children get. Exact: the second takes what the first left, so no row or
  // column of the screen belongs to neither.
  static void halve(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second);

  static uint32_t extentOf(const Rectangle &area, Split split);

  // The smallest a subtree can be along one direction: splits across it need only their larger
  // child, splits along it need both.
  static uint32_t minimumOf(const Node &node, Split along);

  // The ratio that gives a split's first child this much of an extent. Rounded up, so that halving
  // the extent by it gives back exactly the share asked for rather than a unit less.
  static uint32_t ratioFor(uint32_t share, uint32_t extent);

  // The ratio a split may actually have, which is the one it asks for held far enough from either
  // end that both children keep their minimum. A split with no room for both keeps what it has,
  // because no ratio would help.
  static uint32_t allow(const Node &node, uint32_t extent);

  // Holds every ratio in the tree to what the screen allows. Run after anything that changes a
  // ratio or the area one divides, so that a stored ratio is always one the screen can honour.
  static void legalize(Node &node, const Rectangle &area);

  // Moves the deepest split above a window that divides in this direction with the window on this
  // side of it, which is the one whose divider is that edge of the window. Deepest because the
  // splits above it make edges further out.
  static void steer(const std::vector<Step> &path, Split split, bool side, int32_t to);

  // Whether a split of this direction, with the window on this side of it, is above it on the path:
  // whether steer() would find anything to move.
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
