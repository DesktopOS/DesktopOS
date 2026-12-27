/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where windows go
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace desktop::compositor {

// How a split divides what it was given. Vertical puts its two children side by side, so its
// divider is a vertical line; horizontal puts one above the other.
enum class Split {
  kVertical,
  kHorizontal,
};

// A side of a stack, where split() puts the window it moves out.
enum class Side {
  kLeft,
  kRight,
  kTop,
  kBottom,
};

// Where a dragged window would land: into the stack showing `beside` as a tab, in a new stack on
// one side of it, or out of the tree into the floating layer. `area` is the part of the screen it
// would take in the tree, in logical units, which the compositor shows while the drag lasts; where
// a floating window goes is the compositor's to say. Nowhere when neither `beside` nor `floats` is
// set.
struct Drop {
  uint32_t beside = 0;
  bool into = false;
  Side side = Side::kLeft;
  Rectangle area;
  bool floats = false;

  bool operator==(const Drop &) const = default;
};

// Window placement in logical units, including compositor frames. Scene converts to output pixels.
//
// Windows are tiled: the screen is a tree of splits with a stack of windows at each leaf, so stacks
// cover it exactly without overlapping. A stack shows one of its windows, the selected one, and the
// others wait behind it as tabs; every window in a stack has the stack's area. add() puts a window
// in a stack, arrive() divides the screen when only one stack is on it, and split() moves a window
// out into a stack of its own. A stack whose last window leaves returns its area to the node it was
// split from, restoring the previous arrangement.
//
// A kept stack whose last window leaves collapses instead: it stays in the tree with no area, its
// space given to its neighbors as if it had gone, until a window is placed in it again and it takes
// back the share its dividers record. Which stacks are kept is the caller's to say; see
// Workspaces. See services/windows.md.
class Layout {
public:
  Layout() = default;
  Layout(Layout &&) = default;
  Layout &operator=(Layout &&) = default;

  // A copy with the same windows in the same stacks, which changes on its own.
  Layout(const Layout &other);

  // The tree without its windows, for saving an arrangement and restoring it later. A leaf names a
  // stack by its identifier and has no children; a split has both.
  struct Shape {
    uint32_t stack = 0;
    Split split = Split::kVertical;
    uint32_t ratio = 0;
    std::unique_ptr<Shape> first;
    std::unique_ptr<Shape> second;

    bool leaf() const { return first == nullptr; }
  };

  // A divider's position, as the first child's fraction of the split. A ratio rather than a
  // coordinate so arrangements survive screen size changes; fixed point because both ends of the
  // arithmetic are integers. Fine enough that rounding is well under a logical unit on any screen,
  // so a divider lands exactly where it was dragged.
  static constexpr uint32_t kRatioUnit = 1u << 20;

  // The screen size in logical units. Every window follows it.
  void resize(uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // Adds a window as the last tab of the stack holding `beside`, and selects it. Nothing else
  // moves. The first window makes a stack filling the screen; a `beside` the layout does not hold
  // (none, or a window outside the layout such as an overlay) means the largest stack, ties going
  // to the newest. With every stack collapsed, that is the one that was largest, which takes the
  // screen. Adding an existing window does nothing.
  void add(uint32_t window, uint32_t beside = 0);

  // Adds a window where one opened or sent here goes. With exactly one stack on screen, the window
  // goes beside it: into the collapsed stack across the split above it, which takes back its share,
  // choosing among several there as add() chooses among collapsed stacks; or, with no split above
  // it, into a new stack taking the right half of the screen, or the bottom half when the screen is
  // taller than wide. Otherwise, as with no room for two stacks across the screen, it is added as
  // add() adds it. Adding an existing window does nothing.
  void arrive(uint32_t window, uint32_t beside = 0);

  // Adds a window to a stack named by its identifier, and selects it: before the tab `before`, or
  // last when the stack does not hold that. A collapsed stack takes back its space. False, changing
  // nothing, for an unknown stack, a window already held, or zero.
  bool place(uint32_t window, uint32_t stack, uint32_t before = 0);

  // The identifier of the stack holding a window, or zero. A stack keeps it for its life, across
  // the splits and moves around it, and it is unique within the layout.
  uint32_t stack(uint32_t window) const;

  // Whether a stack collapses rather than going when its last window leaves. A collapsed stack no
  // longer kept goes at once. Does nothing for an unknown stack.
  void keep(uint32_t stack, bool kept);

  // Every stack's identifier, in tree order, collapsed ones included.
  std::vector<uint32_t> stacks() const;

  // Whether a stack is collapsed: kept, and holding no windows. False for an unknown stack.
  bool collapsed(uint32_t stack) const;

  // The tree's shape, or null when it has no stacks.
  std::unique_ptr<Shape> shape() const;

  // Replaces an empty layout's tree with a shape, every stack collapsed and kept. False, changing
  // nothing, while the layout holds a window, or for a shape that is not a tree of whole splits
  // with distinct nonzero stack identifiers and ratios strictly between 0 and kRatioUnit.
  bool restore(const Shape &shape);

  // Takes a window out of its stack. If it was selected, the tab that took its place is selected,
  // or the one before it if it was last. A stack left empty returns its area to the node it was
  // split from, the inverse of split(). Returns the window its stack now shows, or zero if the
  // stack went with it or the window was not held.
  uint32_t remove(uint32_t window);
  bool holds(uint32_t window) const;

  // Moves a window out of its stack into a new stack on one side of it: the stack is halved, and
  // the window is selected in the half on that side. False, changing nothing, for a window alone in
  // its stack or not held.
  bool split(uint32_t window, Side side);

  // Makes a window the one its stack shows. Does nothing for a window the layout does not hold.
  void select(uint32_t window);

  // Whether a window is on screen: the one its stack shows.
  // False for a window the layout does not hold.
  bool shown(uint32_t window) const;

  // The windows in a window's stack, in tab order, and which of them is shown. Empty, and zero, for
  // a window the layout does not hold.
  std::vector<uint32_t> tabs(uint32_t window) const;
  uint32_t selected(uint32_t window) const;

  // The tab after a window's in its stack, or before it, wrapping around. The window itself if it
  // is alone, and zero if it is not held.
  uint32_t neighbor(uint32_t window, bool forward) const;

  // The window shown by the stack across one side of a window's: of the stacks along that edge, the
  // one sharing most of it, the first along it of equals. Zero for a screen edge, a window not
  // held, or a screen with no size.
  uint32_t adjacent(uint32_t window, Side side) const;

  // Moves a window one step toward a side. A window sharing its stack moves out into a new stack on
  // that side, as split() does; one alone moves into the stack across that side as its last tab,
  // shown, and its own stack's area returns to the node it was split from. False, changing nothing,
  // where there is nowhere to go.
  bool move(uint32_t window, Side side);

  // Where `window` would land if dropped at a point, in logical units. Over a stack's caption it
  // joins as a tab; over the quarter of the stack nearest one of its edges, it takes the half on
  // that side; anywhere else in a stack it floats. Nowhere outside every stack shown, and nowhere
  // in the tree that would leave the window where it is: its own stack as a tab, or an edge of it
  // when it is alone there. The window need not be held, as a floating one is not.
  Drop dropAt(uint32_t window, int32_t x, int32_t y) const;

  // The window shown by the stack at a point, in logical units, or zero where no stack is shown.
  uint32_t at(int32_t x, int32_t y) const;

  // Moves a window into the tree where dropAt() said, shown there. The window need not be held
  // already. False, changing nothing, for nowhere and for floating, which
  // the caller does by removing the window.
  bool drop(uint32_t window, const Drop &drop);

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

  // A window's area, which is its stack's whether it is shown or not. Empty for an unknown window,
  // and for every window while the screen has no size, so callers can check whether it is placed.
  Rectangle areaOf(uint32_t window) const;

  // The window each stack shows, oldest stack first.
  // Stacks do not overlap, so the order does not affect visibility.
  std::vector<uint32_t> order() const;

  // Every window held, stack by stack in tree order and in tab order within each.
  std::vector<uint32_t> windows() const;

private:
  struct Node {
    // A leaf is a stack: its windows in tab order, and the one shown. It has no children. A split
    // has two children and no windows. A collapsed stack has no windows and shows none.
    std::vector<uint32_t> windows;
    uint32_t selected = 0;

    // When the stack was made, which is also its identifier. order() sorts on it and it breaks ties
    // between equally sized stacks, so the tree can be reshaped without losing stack age.
    uint32_t sequence = 0;

    // Collapses rather than going when its last window leaves. See keep().
    bool kept = false;

    Split split = Split::kVertical;
    uint32_t ratio = kRatioUnit / 2;
    std::unique_ptr<Node> first;
    std::unique_ptr<Node> second;

    bool leaf() const { return first == nullptr; }
  };

  // One split above a window, with the area it divides and which side the window is on. A split
  // with a collapsed side gives the window all of its area, and its divider is not on screen.
  struct Step {
    const Node *node = nullptr;
    Rectangle area;
    bool first = false;
    bool divided = false;
  };

  // The leaf holding a window, its area, and optionally the splits above it. Null for an unknown
  // window or a screen with no size.
  const Node *locate(uint32_t window, Rectangle &area, std::vector<Step> *path) const;

  // The leaf holding a window, whether or not the screen has a size. Null for an unknown window.
  Node *stackOf(uint32_t window) const;

  // Every stack on screen with its area, in tree order: left before right, top before bottom.
  // Collapsed stacks have no area and are left out.
  void stacks(const Node &node, const Rectangle &area,
              std::vector<std::pair<const Node *, Rectangle>> &into) const;

  // The areas of a split's two children by its ratio. Exact: the second gets whatever the first
  // leaves, so no row or column is lost.
  static void halve(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second);

  // The areas a split actually gives its children: halve()'s, unless one side is collapsed, which
  // gets an empty area at the corner while the other has the whole.
  static void share(const Node &node, const Rectangle &area, Rectangle &first, Rectangle &second);

  // Whether a subtree holds a window, so has any area.
  static bool live(const Node &node);

  // Whether both of a split's sides hold windows, so its divider is on screen and its ratio
  // applies.
  static bool divided(const Node &node) { return live(*node.first) && live(*node.second); }

  // The leaf with an identifier, or null.
  Node *find(uint32_t stack) const;

  // The split directly above a node, or null for the root or a node not in the tree.
  Node *parentOf(const Node *node) const;

  // Removes a leaf from the tree, giving its area to its sibling, the inverse of split().
  void prune(const Node *leaf);

  // Makes a leaf a split of its stack, which keeps its identifier, and `added`, which takes the
  // half on `side`.
  void cleave(Node &leaf, std::unique_ptr<Node> added, Side side);

  // A new stack holding one window.
  std::unique_ptr<Node> leafFor(uint32_t window);

  static uint32_t extentOf(const Rectangle &area, Split split);

  // The minimum size of a subtree along one direction: splits across it need only their larger
  // child, splits along it need both. A collapsed subtree needs nothing.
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

  // The stack under a node with the largest share of it, ties going to the newest. Shares rather
  // than areas, so the choice does not depend on whether the screen has a size yet. Collapsed
  // stacks have none unless every stack under the node is collapsed, when the shares their
  // dividers record decide.
  static Node *largest(Node &under);

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  // Every window on the screen, as the splits that divide it. Null when there are none.
  std::unique_ptr<Node> root_;

  uint32_t arrivals_ = 0;
};
} // namespace desktop::compositor
