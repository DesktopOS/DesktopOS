#pragma once
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <vector>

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

  // The width of `value` in logical units, in the regular face or the one `style` draws with.
  float width(std::string_view value, LabelStyle style = LabelStyle::Normal) const;

  // One line of regular text, or in `style`'s face, in a row `height` tall at `top`, centered on
  // the face's ink.
  void text(std::string_view value, float x, float top, float height, uint32_t color,
            LabelStyle style = LabelStyle::Normal);

  // As text, in the text color, or grayed, and embossed if the scheme embosses (Colors::emboss),
  // when not `available`.
  void label(std::string_view value, float x, float top, float height, bool available,
             LabelStyle style = LabelStyle::Normal);

  void box(Rect r, uint32_t color);

  // A ring inside `r`, light along the top and left and dark along the bottom and right: raised as
  // given, sunken with the colors swapped, a rule with both the same.
  void ring(Rect r, uint32_t light, uint32_t dark);
  void raise(Rect r);
  void sink(Rect r);

  // A field's well inside `r`: a two-unit ring of the face around the window color, whose outer
  // unit is a sink while `sunk`, as under the pointer or with the caret, and otherwise the
  // scheme's field rule, if it has one (Colors::fieldRule).
  void well(Rect r, bool sunk);

  // Keyboard focus around `r`: a one-unit rule in `pointedRule`, or in a flat palette, as on a HUD
  // surface, in the selection color.
  void focus(Rect r);

  // One line of text in a label's style. Secondary is drawn in the regular face, in `color`.
  void styled(std::string_view value, float x, float top, float height, uint32_t color,
              LabelStyle style);

  // The colors for an icon set's roles, with `ink` for its text role, and a picture centered in
  // `r`.
  drawing::Palette palette(uint32_t ink) const;
  void picture(const drawing::Icon &icon, Rect r, uint32_t ink);

  // A triangle 7 wide and 4 tall pointing down, or up, with its top-left corner at `x`, `y`.
  void dropArrow(float x, float y, uint32_t color);
  void riseArrow(float x, float y, uint32_t color);
  // A triangle 5 wide and 3 tall pointing up or down, as a spin box's arrows are, with its top-left
  // corner at `x`, `y`.
  void spinArrow(float x, float y, bool up, uint32_t color);
  // A triangle 4 wide and 7 tall pointing right, with its top-left corner at `x`, `y`.
  void sideArrow(float x, float y, uint32_t color);

  // A graph's field, grid and series inside `area`, with no edge around it: see ui::graph.
  void graph(Rect area, const Graph &graph);

  // A sunken field filled from its left to `fraction` of its width, 0 to 1, in `color` or the
  // selection's; in a flat palette a plain one.
  void meter(Rect bar, float fraction, std::optional<uint32_t> color = std::nullopt);

  // A scroll bar in logical coordinates; see paintScrollBar.
  void scrollBar(const ScrollBar &bar, bool pointed, ScrollPart part, bool arrowSunk);

  // A child, as a container paints its children: clipped to it, in its control's look, and in its
  // palette, if it has one (Control::palette), as is everything in it.
  void node(const Tree &tree, const Node &node);

private:
  friend class Damage;
  // node() in this painter's colors.
  void paintNode(const Tree &tree, const Node &node);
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
  bool entered = false;   // Enter would press it, and the window is focused.
};

struct PointerPress {
  float x = 0, y = 0;
  bool extend = false;  // Shift is held.
  unsigned clicks = 1;  // One, two or three, for a run of presses close in time and place.
  bool focused = false; // It had keyboard focus before the press.
  bool toggle = false;  // Control is held.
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
// state, which a new declaration keeps only while its control is of the same type. Each declaration
// brings a control of its own, so a callback that outlives the call that made it, as a context
// menu item's does, finds its node again and uses the control the node holds then. See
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

  // Whether it takes `press` while it has focus before the tree acts on it, as an editor takes Tab
  // and Enter rather than have them move focus or press the default button. Only a control that
  // claims a key with Alt held is given it. Claimed keys go to key(), and not to the containers.
  virtual bool claims(const Tree &tree, const Node &node, const KeyPress &press) const;

  // Scrolls the least that shows `area` of a descendant, in the tree's coordinates, as Tab and the
  // arrows reveal what they focus. Whether it moved.
  virtual bool reveal(Tree &tree, Node &node, Rect area) const;

  // Focus moved off it, the window lost focus, or Tab was pressed on it: whatever run of input it
  // was gathering, such as typing into one undo step, is over.
  virtual void interrupted(Tree &tree, Node &node) const;

  // Focus moved from it to another control, or the window lost focus: an edit in it is over, as a
  // text field's is when a person leaves it. Called after interrupted() once focus is elsewhere, so
  // it may run an action that replaces the tree. A press in the control focused, which interrupts
  // it, does not leave it.
  virtual void left(Tree &tree, Node &node) const;

  // Pointer input. The tree has already focused it.
  virtual Grip press(Tree &tree, Node &node, const PointerPress &press) const;
  virtual bool drag(Tree &tree, Node &node, float x, float y) const;
  virtual bool release(Tree &tree, Node &node, float x, float y) const;

  // The pointer moved over it while nothing holds or captures it: whether that changed how it
  // looks, as moving from one of a table's column headers to the next does. Asked whenever the
  // pointer moves over it, including when it has just become hovered.
  virtual bool moved(Tree &tree, Node &node, float x, float y) const;

  // The pointer moved over it or anything in it while nothing holds or captures it: whether that
  // changed anything, which rebuilds the declaration, as layers showing a film's hidden controls
  // do. Asked of every node whose clip holds the pointer, from the root in, whatever control is
  // under it. An action it runs must not replace the tree.
  virtual bool pointing(Tree &tree, Node &node, float x, float y) const;

  // Whether its children lie over one another, each later one over those before it, so a point
  // is the last one's that holds it, as layers' children do.
  virtual bool overlaps() const;

  // The colors it and everything in it are drawn in, made from those it would otherwise be drawn
  // in, or none to keep those, as a HUD panel's are.
  virtual std::optional<Colors> palette(const Colors &outer) const;

  // Typing while it has focus: a field inserts it, and a table finds the row whose name begins with
  // what was typed. Whether it changed anything.
  virtual bool text(Tree &tree, Node &node, std::string_view value) const;

  // Selects everything it edits, as Super+A asks while it has focus. Whether it changed anything.
  virtual bool selectAll(Tree &tree, Node &node) const;

  // Undoes its last edit, or with `redo` does again what was last undone, as Super+Z and
  // Super+Shift+Z ask while it has focus. Whether it changed anything.
  virtual bool undo(Tree &tree, Node &node, bool redo) const;

  // Finds in it, as Super+F, Super+G, Super+Shift+G and Super+Shift+F ask while it has focus.
  // Whether it can be searched.
  virtual bool search(Tree &tree, Node &node, Tree::Search search) const;

  // The text it edits, for the clipboard and plumbing, while it has focus: what is selected, what
  // Super+Shift+O sends, and what tells an edit finishing later whether it has changed
  // (Tree::textTarget). None, unless overridden: it edits no text.
  virtual std::optional<TextTarget> target(Tree &tree, Node &node) const;

  // Where the caret typing goes to is, in the tree's coordinates, while it has focus in the tree,
  // whether or not the window has the focus. None, unless overridden: it edits no text.
  virtual std::optional<Rect> caret(const Tree &tree, const Node &node) const;

  // The end of a clipboard edit on the target it gave, which the tree has checked still matches: a
  // Cut whose copy was written deletes the selection, and a Paste replaces it with `text`, or with
  // nothing when the clipboard held no text. Whether it changed anything.
  virtual bool edit(Tree &tree, Node &node, Tree::Edit edit, std::optional<std::string> text) const;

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

  // The cursor it wants under the pointer, by name in the Cursors icon set, or kHiddenCursor for
  // none: where the pointer is over it (Tree::pointerX and pointerY), or wherever a capture it
  // holds has taken the pointer.
  virtual std::string_view cursor(const Tree &tree, const Node &node) const;

  // Text it drew cut off at a point over it, in the tree's coordinates, to be shown whole in place
  // (Tip::inPlace), as a table's cell too narrow for its text: in place of the element's own
  // tooltip there. Unless overridden: none.
  virtual std::optional<Tip> tip(const Tree &tree, const Node &node, float x, float y) const;

  // What it is to an accessibility provider. Unless overridden: its role, its label as its name and
  // its tooltip as its description, whether it is enabled, focusable and focused, and that it can
  // be focused and activated when it is focusable.
  virtual Semantics semantics(const Tree &tree, const Node &node) const;

  // The rows from `first` on, at most `count` of them, of a control whose semantics describe a
  // table (Semantics::table). Unless overridden: none.
  virtual std::vector<description::Row> rows(const Tree &tree, const Node &node, size_t first,
                                             size_t count) const;

  // The lines from `first` on, at most `count` of them, of a control whose semantics say it has
  // lines (Semantics::lines), without their line breaks. Unless overridden: none.
  virtual std::vector<std::string> lines(const Tree &tree, const Node &node, size_t first,
                                         size_t count) const;

  // The picture it shows, whose size its semantics give (Semantics::image). Unless overridden:
  // null, for none.
  virtual sk_sp<SkImage> image(const Tree &tree, const Node &node) const;

  // An accessibility provider sorting a table by one of its columns, as a press on its header would
  // (Semantics::table's `sorts`): whether it has the column. Unless overridden: none.
  virtual bool sort(Tree &tree, Node &node, const description::Order &order) const;

  // An accessibility provider's request (Tree::act), other than Focus, which the tree handles.
  // Whether it did anything. Unless overridden, Activate activates it when it can take focus and
  // the rest do nothing.
  virtual bool act(Tree &tree, Node &node, Act act) const;

  // An accessibility provider giving it a value (Tree::set), as a person could by typing or
  // choosing it, in the text its semantics report it holds: whether it took it. A control that
  // takes values says so in its semantics (Semantics::settable). Unless overridden: none.
  virtual bool set(Tree &tree, Node &node, std::string_view value) const;

  // A secondary press on it, the tree having focused it if it takes focus: whether that did
  // anything, such as opening a context menu as its overlay.
  virtual bool context(Tree &tree, Node &node, float x, float y) const;

  // A middle press on it, as opens a folder in another tab: whether it had a use for that. Unless
  // overridden: none.
  virtual bool aside(Tree &tree, Node &node, float x, float y) const;

  // A drag over it (Tree::dragOver): what a drop at the point would do with what is offered, one of
  // its actions or none, setting `changed` if it now looks different, as a table drawing the row a
  // drop would land on does. dragLeave is the drag going elsewhere, and drop its landing with the
  // action last answered; each returns whether it changed anything. Unless overridden: none.
  virtual uint8_t dragOver(Tree &tree, Node &node, float x, float y, const DragOffer &offer,
                           bool &changed) const;
  virtual bool dragLeave(Tree &tree, Node &node) const;
  virtual bool drop(Tree &tree, Node &node, float x, float y, uint8_t action,
                    std::vector<window::ClipboardItem> items) const;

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

// A menu a control opens at the pointer as its overlay on a secondary press (Control::context), as
// a text field's Cut, Copy and Paste and a table's declared menu are: a tree of its own holding a
// ui::menu of the items it was given. A ContextMenuControl keeps it in its node's state and passes
// it the overlay's input. An item's action runs once the menu has closed, after the tree has closed
// the overlay, so it may replace the tree. See library/ui/README.md#context-menus.
class Export ContextMenu {
public:
  // Menu items and separators, at `x`, `y` in `owner`'s units.
  ContextMenu(const Tree &owner, float x, float y, std::vector<Element> items);
  ContextMenu(const ContextMenu &) = delete;
  ContextMenu &operator=(const ContextMenu &) = delete;

  // It hangs from the pointer, and is not a toggle: a press on its control that dismisses it
  // reaches the control.
  Control::OverlayPopup popup() const;
  // Where it is: the area a popup was granted, or at the pointer, kept inside the window.
  Rect area(const Tree &owner) const;
  void place(const Tree &owner);
  void paint(Painter &painter, const Tree &owner) const;

  // Input in the owner's coordinates, each returning whether anything changed. It takes every key,
  // and a press outside it dismisses it. Input that chooses an item or dismisses it closes the
  // owner's overlay, which destroys this, and then runs the item's action.
  bool key(Tree &owner, const KeyPress &press);
  bool press(Tree &owner, float x, float y);
  bool hover(Tree &owner, float x, float y);
  bool release(Tree &owner, float x, float y);
  std::optional<bool> wheel(Tree &owner, float x, float y, float distance);
  bool leave();
  bool repeating() const;
  bool repeat();

  // Its own tree, as tests find its items.
  const Tree &tree() const { return tree_; }

private:
  bool settle(Tree &owner);

  Tree tree_;
  Rect at_;
  std::function<void()> chosen_;
  bool dismissed_ = false;
  Lifetime lifetime_;
};

// What a control that opens a ContextMenu keeps for it, as part of its node's state.
struct Export ContextMenuState : ControlState {
  std::unique_ptr<ContextMenu> menu;
};

// A control whose overlay is the ContextMenu its node's ContextMenuState holds: the overlay's
// painting and input go to the menu, and the tree closing the overlay drops it.
class Export ContextMenuControl : public Control {
public:
  std::optional<OverlayPopup> overlayPopup(const Tree &tree, const Node &node) const override;
  void overlayPlaced(Tree &tree, Node &node) const override;
  void paintOverlay(Painter &painter, const Tree &tree, const Node &node) const override;
  bool overlayKey(Tree &tree, Node &node, const KeyPress &press) const override;
  bool overlayPress(Tree &tree, Node &node, float x, float y) const override;
  bool overlayHover(Tree &tree, Node &node, float x, float y) const override;
  bool overlayRelease(Tree &tree, Node &node, float x, float y) const override;
  std::optional<bool> overlayWheel(Tree &tree, Node &node, float x, float y,
                                   float distance) const override;
  // A popup showing the menu has the pointer.
  bool overlayHolds(const Tree &tree, const Node &node) const override;
  bool overlayLeave(Tree &tree, Node &node) const override;
  bool repeating(const Tree &tree, const Node &node) const override;
  bool repeat(Tree &tree, Node &node) const override;
  void closed(Tree &tree, Node &node) const override;

protected:
  // Opens a menu of `items` at the pointer as the node's overlay.
  static void openMenu(Tree &tree, Node &node, float x, float y, std::vector<Element> items);
  static ContextMenu *menuOf(const Node &node);
};

// The node's state as the control that made it declared it, or null.
template <typename State> State *stateOf(Node &node) {
  return dynamic_cast<State *>(node.state.get());
}
template <typename State> const State *stateOf(const Node &node) {
  return dynamic_cast<const State *>(node.state.get());
}
} // namespace desktop::ui
