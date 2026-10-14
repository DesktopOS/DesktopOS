#pragma once
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <ui/appearance.h>
#include <ui/controls.h>

namespace desktop::ui {
class Faces;
struct Pictures;

// Draws in the framework's look on a canvas scaled to logical units: the boxes, rules, bevels and
// text library/ui/style.md describes, snapped to the device pixels under them. Controls paint with
// one; see Control::paint.
class Export Painter {
public:
  Painter(SkCanvas &canvas, Faces &faces, const Pictures &pictures, const Colors &colors);

  SkCanvas &canvas;
  Faces &faces;
  const Pictures &pictures;
  const Colors &colors;

  // Device pixels to a logical unit.
  float scale() const { return scale_; }

  // The width of `value` in the regular face, in logical units.
  float width(std::string_view value) const;

  // One line of regular text in a row `height` tall at `top`, centred on the face's ink.
  void text(std::string_view value, float x, float top, float height, uint32_t color);

  // As text, in the text color, or greyed and embossed when not `available`.
  void label(std::string_view value, float x, float top, float height, bool available);

  void box(Rect r, uint32_t color);

  // A ring inside `r`, light along the top and left and dark along the bottom and right: raised as
  // given, sunken with the colors swapped, a rule with both the same.
  void ring(Rect r, uint32_t light, uint32_t dark);
  void raise(Rect r);
  void sink(Rect r);

  // A focus rectangle of dots.
  void dotted(Rect r, uint32_t color);

  // One line of text in a label's style: regular, the same-sized bold heading, or secondary.
  void styled(std::string_view value, float x, float top, float height, uint32_t color,
              LabelStyle style);

  // The colors for an icon set's roles, with `ink` for its text role, and a picture centred in `r`.
  drawing::Palette palette(uint32_t ink) const;
  void picture(const drawing::Icon &icon, Rect r, uint32_t ink);

  // A triangle 7 wide and 4 tall pointing down, or up, with its top-left corner at `x`, `y`.
  void dropArrow(float x, float y, uint32_t color);
  void riseArrow(float x, float y, uint32_t color);

  // A scroll bar in logical coordinates; see paintScrollBar.
  void scrollBar(const ScrollBar &bar, bool pointed, ScrollPart part, bool arrowSunk);

  // A child, as a container paints its children: clipped to it, in its control's look.
  void node(const Tree &tree, const Node &node);

private:
  friend class Damage;
  float scale_;
  std::optional<Id> entered_;   // the button Enter would press, found once a paint
  const Node *alone_ = nullptr; // the only node to paint, without its children
};

// How the tree shows one node as it paints it.
struct Shown {
  bool available = false; // It is enabled and its bindings are live.
  bool focused = false;   // It has keyboard focus and the window is focused.
  bool pointed = false;   // The pointer is over it.
  bool held = false;      // A press is holding it, and would activate it if let go.
  bool entered = false;   // Enter would press it.
};

struct KeyPress {
  Key key;
  bool shift = false, control = false, repeat = false;
};

struct PointerPress {
  float x = 0, y = 0;
  bool extend = false;  // Shift is held.
  unsigned clicks = 1;  // One, two or three, for a run of presses close in time and place.
  bool focused = false; // It had keyboard focus before the press.
};

// What a press on a control did.
enum class Grip {
  // Nothing more: it changed what it changed, and its release is no one's.
  Taken,
  // Holds the control until the release, which activates it if the pointer is still over it.
  Hold,
  // Captures the pointer: its motion goes to drag and its release to release, wherever it goes.
  Capture,
};

// The behavior of a kind of element: how it is measured, painted and operated. An element's
// `control` is shared and immutable, holding what the declaration said that only its kind uses,
// such as a binding or a range; anything that has to last between declarations is the node's
// state, which a new declaration keeps only while its control is of the same type. See
// library/ui/README.md#controls.
//
// Methods that change things return whether anything changed, as Tree's input methods do. Actions
// a control invokes run last, since they may replace the tree and the node with it.
class Export Control {
public:
  virtual ~Control();

  // What it is to an accessibility provider (Semantics).
  virtual Role role() const = 0;

  // Whether its declaration is sound, given the declarations before it in the tree whose controls
  // are of the same type, as radio buttons sharing a binding must have different choices.
  // Tree::update rejects a tree with one that is not.
  virtual bool valid(const Element &element, std::span<const Element *const> earlier) const;

  // Whether it can take input: it is enabled and its bindings are live.
  virtual bool enabled(const Element &element) const;

  // Whether input it takes moves keyboard focus to it. A scroll region takes presses on its bar
  // without taking focus from the control inside it.
  virtual bool focusable() const;

  // Whether a point in its clip, and in none of its children, is its: everywhere for a control,
  // and only on the bar for a scroll region. Only an enabled control is asked.
  virtual bool hits(const Tree &tree, const Node &node, float x, float y) const;

  // The node's state when it is first declared, or null for none.
  virtual std::unique_ptr<ControlState> created(const Node &node) const;

  // A declaration of the same type replaced `previous` on `node`, keeping its state, which this may
  // bring into line with the new declaration or reset.
  virtual void updated(Tree &tree, Node &node, const Element &previous) const;

  // Its content size within `constraints`: its natural width, or zero for none, and its preferred
  // height at the width it is offered, which is how text can wrap. Element::width and height
  // decide whether that is the size it gets. Unless overridden: no natural width, and 22 tall.
  virtual Size measure(const Tree &tree, const Node &node, Constraints constraints) const;

  // Whether its declaration may have `child` among its children, which it places in arrange.
  virtual bool accepts(const Element &child) const;

  // Whether it makes its children itself as it lays them out (Tree::adopt), as a list makes the
  // rows in view, rather than taking them from its declaration. A new declaration keeps the nodes
  // it made.
  virtual bool makesChildren() const;

  // Places its children inside node.bounds with Tree::place. The tree has set its bounds and clip.
  virtual void arrange(Tree &tree, Node &node) const;

  // Layout gave the node its bounds, or changed them, and placed its children.
  virtual void arranged(Tree &tree, Node &node) const;

  virtual void paint(Painter &painter, const Tree &tree, const Node &node,
                     const Shown &shown) const = 0;

  // The Tab stop it stands at: its own ID, unless it shares one with others, as a radio group's
  // members share the selected member's. Tab visits each stop once, where it first appears.
  virtual Id tabStop(Tree &tree, Node &node) const;

  // A key while it has focus, Control included: most controls have no use for those. A key without
  // Control that the focused control has no use for goes to its containers in turn, innermost
  // first, as Up and Down scroll the region around a button.
  virtual bool key(Tree &tree, Node &node, const KeyPress &press) const;

  // Scrolls the least that shows `area` of a descendant, in the tree's coordinates, as Tab and the
  // arrows reveal what they focus. Whether it moved.
  virtual bool reveal(Tree &tree, Node &node, Rect area) const;

  // Focus moved off it, the window lost focus, or Tab was pressed on it: whatever run of input it
  // was gathering, such as typing into one undo step, is over.
  virtual void interrupted(Tree &tree, Node &node) const;

  // Pointer input. The tree has already focused it.
  virtual Grip press(Tree &tree, Node &node, const PointerPress &press) const;
  virtual bool drag(Tree &tree, Node &node, float x, float y) const;
  virtual bool release(Tree &tree, Node &node, float x, float y) const;

  // The pointer moved over it while nothing holds or captures it: whether that changed how it
  // looks, as moving from one of a table's column headers to the next does. Asked whenever the
  // pointer moves over it, including when it has just become hovered.
  virtual bool moved(Tree &tree, Node &node, float x, float y) const;

  // Typing while it has focus and is not a text field, as a table finds the row whose name begins
  // with what was typed. Whether it changed anything.
  virtual bool text(Tree &tree, Node &node, std::string_view value) const;

  // Space let go of, Enter on the default button, or a held press released over it. Invokes the
  // declaration's action unless overridden.
  virtual void activate(Tree &tree, Node &node) const;

  // Whether Enter activates it while it has focus, as it does a push button, a pressable icon or a
  // field with an action, or, with `focused` false, while focus is on nothing Enter activates, as
  // it does the window's default button. Only an enabled control is asked. See Tree::entered.
  virtual bool enters(const Element &element, bool focused) const;

  // The wheel over it, in logical units, down for positive: whether that changed anything, or empty
  // to leave it to the enabled control around it, as a slider takes the wheel and a label leaves it
  // to the scroll region it is in.
  virtual std::optional<bool> wheel(Tree &tree, Node &node, float distance) const;

  // A held part of its overlay or of a pointer capture repeats while this says so, as a held
  // scroll arrow does: see Tree::repeat.
  virtual bool repeating(const Tree &tree, const Node &node) const;
  virtual bool repeat(Tree &tree, Node &node) const;

  // The cursor it wants under the pointer, by name in the Cursors icon set.
  virtual std::string_view cursor() const;

  // What it is to an accessibility provider. Unless overridden: its role, its label as its name and
  // its tooltip as its description, whether it is enabled, focusable and focused, and that it can
  // be focused and activated when it is focusable.
  virtual Semantics semantics(const Tree &tree, const Node &node) const;

  // An accessibility provider's request (Tree::act), other than Focus, which the tree handles.
  // Whether it did anything. Unless overridden, Activate activates it when it can take focus and
  // the rest do nothing.
  virtual bool act(Tree &tree, Node &node, Act act) const;

  // A secondary press on it, the tree having focused it if it takes focus: whether that did
  // anything, such as opening a context menu as its overlay.
  virtual bool context(Tree &tree, Node &node, float x, float y) const;

  // Where a popup showing its open overlay hangs from, in the tree's logical units, and the size it
  // asks for, or empty to draw the overlay in its window. With `toggles`, the anchor's own control
  // opens and closes it, so a press there that dismisses the popup is consumed rather than
  // reopening it (Input::accept's popup trigger).
  struct OverlayPopup {
    Rect anchor;
    float width = 0, height = 0;
    bool toggles = true;
  };
  virtual std::optional<OverlayPopup> overlayPopup(const Tree &tree, const Node &node) const;
  // A popup host gave its overlay an area, or took it away (Tree::overlayArea).
  virtual void overlayPlaced(Tree &tree, Node &node) const;

  // An overlay the control opened with Tree::openOverlay: drawn over everything else, or in a popup
  // a window host opens for it, and taking every key, press and motion while it is open. Tab is
  // offered and then closes it.
  virtual void paintOverlay(Painter &painter, const Tree &tree, const Node &node) const;
  virtual bool overlayKey(Tree &tree, Node &node, const KeyPress &press) const;
  virtual bool overlayPress(Tree &tree, Node &node, float x, float y) const;
  virtual bool overlayHover(Tree &tree, Node &node, float x, float y) const;
  virtual bool overlayRelease(Tree &tree, Node &node, float x, float y) const;
  // Whether the wheel changed anything, or empty to leave it to what is under the pointer.
  virtual std::optional<bool> overlayWheel(Tree &tree, Node &node, float x, float y,
                                           float distance) const;
  // The pointer left the window or input was lost. The overlay closes unless it holds: a drag is
  // under way in it, or a popup hosts it and has the pointer.
  virtual bool overlayHolds(const Tree &tree, const Node &node) const;
  virtual bool overlayLeave(Tree &tree, Node &node) const;
  // The tree closed it: a cancel, a lost focus, or the node removed or disabled.
  virtual void closed(Tree &tree, Node &node) const;

  // As the tree's root, it sees input before anything else does, after an overlay or a capture,
  // and lays the tree out within its padding. A menu chooses and activates its items here. Each
  // returns whether it took the input, and if so whether that changed anything; a press it takes
  // can hold or capture the pointer for the root. Leaving is the pointer leaving the window or
  // queued input being lost.
  virtual std::optional<bool> rootKey(Tree &tree, Node &node, const KeyPress &press) const;
  virtual std::optional<Grip> rootPress(Tree &tree, Node &node, const PointerPress &press) const;
  virtual std::optional<bool> rootHover(Tree &tree, Node &node, float x, float y) const;
  virtual std::optional<bool> rootLeave(Tree &tree, Node &node) const;
  // The padding around it, given what the tree's owner asked for (Tree::layout), and what it draws
  // there, as a menu's inset and rule. Unless overridden: what was asked, and nothing.
  virtual float padding(float requested) const;
  virtual void paintPadding(Painter &painter, const Tree &tree, const Node &node) const;
};

// The node's state as the control that made it declared it, or null.
template <typename State> State *stateOf(Node &node) {
  return dynamic_cast<State *>(node.state.get());
}
template <typename State> const State *stateOf(const Node &node) {
  return dynamic_cast<const State *>(node.state.get());
}
} // namespace desktop::ui
