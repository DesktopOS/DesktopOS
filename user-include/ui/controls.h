#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <description/node.h>
#include <desktop/export.h>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <typeindex>
#include <ui/keys.h>
#include <unordered_map>
#include <utility>
#include <vector>
#include <window/clipboard.h>
#include <window/drag.h>

class SkCanvas;

namespace desktop::window {
struct Configuration;
struct Event;
} // namespace desktop::window

namespace desktop::ui {
inline constexpr float kUnbounded = std::numeric_limits<float>::infinity();

// How long an element is along one axis, in logical units: as long as its content, a fixed length,
// or a share of what its container has left. Content is the control's natural width (a button's
// label and its margins) or its preferred height; with no natural width, as for a text field, or
// with no text measure to find one, it fills. A fill's value is its weight against the other fills.
// Whatever the kind, the length is kept between `minimum` and `maximum`. A number converts to a
// fixed length. See library/ui/README.md#layout.
struct Length {
  enum class Kind : uint8_t { Content, Fixed, Fill };
  Kind kind = Kind::Content;
  float value = 0;
  float minimum = 0, maximum = kUnbounded;
  // How many lines of text a fixed height holds, each of which adds the text's growth
  // (Tree::textGrowth) to it; see textHeight.
  float lines = 0;

  constexpr Length() = default;
  constexpr Length(float fixed) : kind(Kind::Fixed), value(fixed) {}
  constexpr Length(Kind kind, float value) : kind(kind), value(value) {}
  constexpr Length atLeast(float length) const {
    auto result = *this;
    result.minimum = length;
    return result;
  }
  constexpr Length atMost(float length) const {
    auto result = *this;
    result.maximum = length;
    return result;
  }
  constexpr float clamp(float length) const { return std::max(minimum, std::min(maximum, length)); }
  constexpr bool operator==(const Length &) const = default;
};
constexpr Length content() { return {}; }
constexpr Length fixed(float length) { return {Length::Kind::Fixed, length}; }
// A fixed height for something that holds `lines` lines of text or rows of controls, such as a
// heading's row or a table shown some rows tall: `length` before the text grows, and taller by the
// text's growth (Tree::textGrowth) for each, as the toolkit's own rows are.
constexpr Length textHeight(float length, float lines = 1) {
  Length result{Length::Kind::Fixed, length};
  result.lines = lines;
  return result;
}
constexpr Length fill(float weight = 1) { return {Length::Kind::Fill, weight}; }

struct Size {
  float width = 0, height = 0;
};

// The cell a fixed-width face lays text out in, in logical units: one character's advance, and the
// distance between lines. See Tree::cell.
struct Cell {
  float width = 8, height = 16;
  bool operator==(const Cell &) const = default;
};

// What a dialog sized to what it shows may take (Popup::fit): the most content a floating window
// may have on the screen, in logical units, unbounded until the compositor has said; device pixels
// to a logical unit; the fixed-width face's cell; and the text's growth (Tree::textGrowth), which
// its rows and controls add. Once a person has resized the dialog by its frame, which it then keeps
// until it closes, `resized` says so and `given` is the size of its content now, in logical units.
// `tall` answers how tall what the dialog declares is at a width, its padding included
// (Tree::tall).
struct Room {
  float width = kUnbounded, height = kUnbounded;
  float scale = 1;
  Cell cell;
  float growth = 0;
  bool resized = false;
  Size given;
  std::function<float(float width)> tall;
};

// The room a container offers a child: a range for each axis.
struct Constraints {
  float minWidth = 0, maxWidth = kUnbounded;
  float minHeight = 0, maxHeight = kUnbounded;
};

// How far one wheel detent scrolls, in logical units: three lines of text, as Windows scrolls.
inline constexpr float kWheelDetent = 40;

// State, bindings and callbacks belong to one UI thread.
template <typename T> class Binding {
public:
  Binding() = default;
  explicit Binding(std::weak_ptr<T> value) : value_(std::move(value)) {}
  bool valid() const { return !value_.expired(); }
  bool same(const Binding &other) const {
    return !value_.owner_before(other.value_) && !other.value_.owner_before(value_);
  }
  T get() const {
    auto value = value_.lock();
    return value ? *value : T{};
  }
  void set(T value) const {
    if (auto owned = value_.lock()) {
      *owned = std::move(value);
    }
  }

private:
  std::weak_ptr<T> value_;
};

template <typename T> class State {
public:
  explicit State(T value) : value_(std::make_shared<T>(std::move(value))) {}
  State(const State &) = delete;
  State &operator=(const State &) = delete;
  Binding<T> bind() const { return Binding<T>(value_); }
  const T &get() const { return *value_; }
  void set(T value) { *value_ = std::move(value); }

private:
  std::shared_ptr<T> value_;
};

// Invalidate before stopping/draining asynchronous work that references the view.
class Lifetime {
public:
  Lifetime() = default;
  ~Lifetime() { cancel(); }
  Lifetime(const Lifetime &) = delete;
  Lifetime &operator=(const Lifetime &) = delete;
  std::weak_ptr<bool> token() const { return alive_; }
  void cancel() { *alive_ = false; }

private:
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
struct Action {
  std::weak_ptr<bool> owner;
  std::function<void()> callback;
  bool valid() const {
    auto alive = owner.lock();
    return alive && *alive && bool(callback);
  }
  void invoke() const {
    if (valid()) {
      callback();
    }
  }
};

// What a control is to a program outside the window, in the words every description uses; see
// library/ui/README.md#accessibility.
using Role = description::Role;

// What an accessibility provider can ask of a control (Tree::act).
using Act = description::Action;

using Checked = description::Checked;
using Disclosure = description::Disclosure;

// What a control's semantics say: its kind, what it is called and holds, the state it is in, and
// what can be asked of it.
using Semantics = description::Control;

// What a check box is bound to, and what it is in a control's semantics.
enum class CheckState { Off, On, Mixed };
constexpr Checked checkedOf(bool on) { return on ? Checked::On : Checked::Off; }
constexpr Checked checkedOf(CheckState state) {
  return state == CheckState::Mixed ? Checked::Mixed : checkedOf(state == CheckState::On);
}
enum class MenuMark { None, Check, Radio };
// A menu's metrics before the text grows. Its rows grow with it (Tree::textGrowth); the gutter,
// inset and separators do not.
struct MenuMetrics {
  static constexpr float kInset = 3;
  static constexpr float kRow = 22;
  static constexpr float kSeparator = 8;
  static constexpr float kGutter = 22;
};
// A label's text: regular, a same-sized bold heading, secondary, regular with tabular figures
// (Faces::tabular), for numbers that should line up or hold still, such as a clock, or display:
// bold at twice the size, on a line twice as tall, for the one thing a person reads off the screen
// to act on, such as a passkey to type on a keyboard (Faces::display).
enum class LabelStyle { Normal, Heading, Secondary, Tabular, Display };
enum class Orientation { Horizontal, Vertical };

// The picture an icon draws. One role with a glyph rather than a role per picture, since they
// share the behavior (a fixed hit-tested square that hovers and activates like a button), which is
// better written once.
enum class Icon : uint8_t {
  None,

  // A battery filled in proportion to `value`, with `supply` in its middle. A negative
  // `value` draws an empty outline, meaning no reading rather than a flat battery.
  Battery,

  // A ring with a gap at the top and a stem through it.
  Power,

  // Nine squares in a grid, for the launcher.
  Launcher,

  // A sun: a disc with rays, for the screen's brightness.
  Brightness,

  // A speaker with sound waves, for master output volume, and crossed out for muted output.
  Volume,
  VolumeMuted,

  // Wi-Fi connection, hardware/software off, and connection in progress. Wireless uses a
  // nonpositive value for a grey disconnected indicator.
  Wireless,
  WirelessOff,
  WirelessJoining,

  // The Bluetooth rune, which a nonpositive value draws grey while nothing is connected, and struck
  // through while Bluetooth is off.
  Bluetooth,
  BluetoothOff,

  // A folder and a page, for the rows of a table of files, a disk drive, for a volume, and a
  // network drive, for a share another machine serves mounted as a folder; and a bin, for the
  // Trash.
  Folder,
  File,
  Disk,
  Share,
  Trash,

  // Block arrows for going back, forward and up a level, as a file browser's toolbar does.
  Back,
  Forward,
  Up,

  // A player's symbols: playing and pausing, going to the previous and next item, shuffling and
  // repeating what it goes through, a slide show, the list it goes through, and entering and
  // leaving full screen.
  Play,
  Pause,
  SkipBack,
  SkipForward,
  Shuffle,
  Repeat,
  SlideShow,
  Playlist,
  FullScreen,
  LeaveFullScreen,

  // A processor chip, a memory module and a graphics card, for what a meter on the bar reads.
  Processor,
  Memory,
  Gpu,

  // A video camera and a microphone, for the bar while a program uses one, and a microphone crossed
  // out while it is muted.
  Camera,
  Microphone,
  MicrophoneMuted,

  // The power symbol's ring turned into an arrow, for restarting the machine.
  Restart,

  // The ways a file browser shows a folder: large pictures, rows of details, and columns side by
  // side.
  ViewIcons,
  ViewDetails,
  ViewColumns,
};

// What a battery icon shows in its middle: the percentage `value` stands for, a charging bolt,
// or a mains-power plug. The caller selects which to show independently of the charge level.
enum class Supply : uint8_t { Battery, Charging, Mains };

class Control;
struct Embedded;
class Faces;
struct Popup;
struct PointerPress;
class Tree;

// What a node keeps between declarations for its control: an open list's highlighted row, a drag
// in progress. Each control derives its own; see Control::created in ui/control.h.
struct Export ControlState {
  virtual ~ControlState();
};

// A node's identity: the keys of the elements from the root to it, separated by slashes, such as
// "window/footer/apply". See library/ui/README.md#state-and-identity.
using Id = std::string;

// What an application declares: a tree of these, which Tree::update keeps its interaction state
// against. What only one kind of element uses, such as a field's binding or a slider's range, is
// its control's, which the builders below make from their arguments.
struct Element {
  // What tells it from its siblings: unique among them, without a slash, and not starting with #.
  // Empty takes its role and its place among the siblings of that role with no key of their own,
  // such as "#label2" for the third, so only a child that keeps state while siblings before it of
  // its role come and go needs one.
  std::string key;

  // What it is: how it is measured, painted and operated, holding what its declaration said that
  // only it uses (ui/control.h). Shared and immutable; the builders make it.
  std::shared_ptr<const Control> control;

  // The text it shows, or what it is called where it shows none, as an icon or a slider.
  std::string label;
  std::string tooltip; // Plain text; newlines separate tooltip rows. Empty means no tooltip.
  bool enabled = true;

  // Its length along each axis. A fill shares what a row has left of its width, or what a column
  // has left of its height; elsewhere it takes all it is offered. Scroll content does not fill;
  // it keeps its preferred height and scrolls when necessary.
  Length width, height;

  // What activating it does, or a check box's, radio button's, combo box's, color picker's or
  // slider's change, or a menu's dismissal. A text field with one runs it on Enter, rather than
  // Enter pressing the default button; a table runs it to open the selected row.
  Action action;
  std::vector<Element> children;

  // Windows shown on this element's behalf while the declaration includes them. See Popup.
  std::vector<Popup> popups;

  // What it is to an accessibility provider: its control's role.
  Export Role role() const;
};

// How a declared popup is shown: hanging below its anchor element, as a menu or a slider is, as a
// dialog that the compositor centers and frames, owned by the anchor's window, or as a HUD surface
// the compositor places, which only the desktop panel's window can open
// (services/windows.md#hud-surfaces).
enum class PopupKind : uint8_t { Anchored, Dialog, Hud };

// Where the compositor places a HUD surface: centered below the panel for the launcher, at the
// right under it for a notification, over another window's content, at its size, for keyboard hints
// (Popup::over), where a notification goes for what interrupts a person: a toast, and one shown
// only while the session is locked; or beside the caret of the window in use, for what types into
// it. See window::HudPlacement.
enum class HudPlace : uint8_t { Launcher, Notification, Over, Toast, LockedToast, Caret };

struct Colors;

// Which edges an anchored popup lines up with its anchor's: the left, the center or the right.
enum class PopupAlign : uint8_t { Start, Center, End };

// A window declared on an element. The window host showing the element's tree opens it when a
// declaration first includes it, updates its tree from each later declaration, and closes it when
// one leaves it out, so a popup is shown for as long as the state the view reads says it is. See
// library/ui/README.md#declared-popups.
struct Popup {
  Id id; // Unique among the popups a tree declares.
  PopupKind kind = PopupKind::Anchored;
  std::string title; // A dialog's caption, which a later declaration changes; also names the
                     // popup in logged failures.

  // The size it opens at, in logical units. Later declarations do not resize it, unless `fit`
  // says so.
  float width = 0, height = 0;

  // A dialog sized to what it shows: the size it is to have within the room it may take, asked
  // for each declaration in place of `width` and `height`, and given it as each declaration
  // changes it, until a person resizes it, after which it keeps their size until it closes.
  std::function<Size(const Room &)> fit;

  PopupAlign align = PopupAlign::Start;

  // Hangs from the bottom of the anchor's window rather than the anchor, as the desktop bar's
  // menus do.
  bool belowWindow = false;

  float padding = 8;       // Tree::layout's outer padding.
  bool focus = false;      // Focuses its first control when it opens, so keys reach it at once.
  Id focusOn;              // Or focuses this control, by its path or the end of one.
  bool selectText = false; // And selects all of that control's text, so typing replaces it.
  bool escape = false;     // Escape dismisses it.

  // A dialog that is neither modal nor ever takes the keyboard: its anchor's window keeps its
  // presses and its focus, and the dialog shows what they choose, as a file's preview does. Its
  // owner handles any keys for it, which reach the owner's window. See
  // services/windows.md#dialogs.
  bool modeless = false;

  // A modeless dialog shown over the whole display, which the host asks the compositor for each
  // time a declaration changes it; a person can still take it out, as with Super+Enter, and the
  // compositor can refuse, as while the anchor's window is not focused. `fullscreened` hears
  // whether it is, as its configuration says, each time that changes however it came about, for
  // the owner to declare it so; the host rebuilds the declaration after invoking it.
  bool fullscreen = false;
  std::function<void(bool)> fullscreened;

  // A HUD surface's placement, and whether it takes keyboard focus, which losing dismisses it as it
  // does an anchored popup. A passive one takes no input. A toast takes presses, but the keyboard
  // only when its window is activated, and stays when it loses it. Unlike the other kinds, a HUD
  // surface takes a later declaration's size.
  HudPlace place = HudPlace::Launcher;
  bool interactive = true;
  // The window a HudPlace::Over surface lies over, as the compositor numbers windows
  // (Compositor.windows).
  uint32_t over = 0;

  // The colors it is drawn in, rather than its owner's, as a HUD surface's are. A later
  // declaration's colors replace them.
  std::shared_ptr<const Colors> colors;

  // Sees each event before its host does, and returns true to consume it, as WindowHost::Options'
  // intercept does.
  std::function<bool(const window::Event &)> intercept;

  Element content;

  // It was closed other than by the declaration leaving it out: an anchored popup lost focus, its
  // close button or Escape was pressed, the compositor withdrew it, or its window ended. The host
  // rebuilds the declaration after invoking it. A dismissed popup stays closed until a
  // declaration leaves it out.
  Action dismissed;

  // It could not be opened, as when its owner is not focused. Dismissed is invoked when empty.
  Action failed;

  // Draws over the painted content in pixels, and hears each frame presented. See
  // WindowHost::Options.
  std::function<void(SkCanvas &, Faces &, const window::Configuration &)> decorate;
  std::function<void()> presented;
};

// What a control's cursor (Control::cursor, Tree::cursor) is to hide the cursor, as over a film
// whose controls are hidden while it plays. Not a name in the Cursors icon set.
inline constexpr std::string_view kHiddenCursor = "hidden";

// How a container spaces its children: `gap` units between them, and in a row, whether they keep
// their preferred heights at its top, as a caption beside a column of radio buttons does, rather
// than being as tall as the row. A column keeps `inset` units clear inside each of its edges, as a
// window with a status bar keeps its margin around the rest (statusBar); nothing else has one.
struct Arrangement {
  float gap = 4;
  bool alignTop = false;
  float inset = 0;
};
Export Element row(std::string key, std::vector<Element> children, Arrangement arrangement = {});
Export Element column(std::string key, std::vector<Element> children, Arrangement arrangement = {});
Export Element scroll(std::string key, std::vector<Element> children, float height = 0,
                      Arrangement arrangement = {});

// How layers() shows its children: on a `backdrop` color, if it has one, as a film is shown on
// black. `moved` runs whenever the pointer moves over it, whatever child it is over. While `idle`,
// as a film's layers are while its controls are hidden, the cursor is hidden over it and the
// pointer moving over it is a change, which rebuilds the declaration.
struct Layering {
  std::optional<uint32_t> backdrop;
  Action moved;
  bool idle = false;
};

// Its children over one another, each given all of its room: a later one drawn over those before
// it and pointed at first, as a film's controls lie over its picture. No natural width, and as
// tall as its tallest child. See library/ui/README.md#layers.
Export Element layers(std::string key, std::vector<Element> children, Layering layering = {});

// A column drawn as a panel of the desktop's HUD look within a window, as a film's controls are
// over it: on the HUD's background at a panel's opacity, inside a one-unit rule, with its children
// in the HUD palette (hudColors with HudSurface::Panel). See
// library/ui/style.md#hud-surfaces.
Export Element hud(std::string key, std::vector<Element> children, Arrangement arrangement = {});

// A column on a raised plate, its children 8 units inside its edge unless `arrangement` says
// otherwise: something a window says for a while beside what it shows, such as how far copying
// files has come, without a dialog. See library/ui/style.md#controls.
Export Element notice(std::string key, std::vector<Element> children,
                      Arrangement arrangement = {.inset = 8});

// A scroll region whose children, the sections of a page, flow down columns side by side, in order,
// as a newspaper's do: one column while they fit its height, and otherwise as few more as it takes
// to fit them, each at least `minimum` wide and kFlowGap apart, or as many as its width holds if
// none fit, to scroll the least. A child stays whole in one column, and the columns share its width
// evenly and are as tall as the tallest. `arrangement.gap` is between the children in a column.
// 240 units tall unless `height` says otherwise. See library/ui/README.md#flows.
Export Element flow(std::string key, std::vector<Element> children, float minimum, float height = 0,
                    Arrangement arrangement = {});
inline constexpr float kFlowGap = 24;

// A scroll region of `count` rows, each `rowHeight` tall, of which it declares only those it shows:
// as it lays out, it calls `row` for each index in view, and keeps a row while focus, the pointer,
// a press, a capture or an overlay is on it. A row with no key of its own is keyed by its index, so
// its state stays with the index; a key of its own keeps it with the item as rows come and go. Up,
// Down, Page Up, Page Down, Home and End that a row has no use for move focus through the rows,
// making the one they reach. 240 units tall unless `height` says otherwise.
Export Element list(std::string key, size_t count, float rowHeight,
                    std::function<Element(size_t)> row, float height = 0);

// A table's column: the title its header shows, how wide it is, and whether its cells line up at
// their end, as sizes do. `key` names it to the table's sort.
struct TableColumn {
  std::string key;
  std::string title;
  // Fixed, or a fill sharing by weight what the fixed columns leave.
  Length width = fill();
  bool alignEnd = false;
  // Its cells are numbers, such as sizes and dates: drawn in the tabular face so they line up from
  // row to row, and sorted largest or latest first by the first press on its header.
  bool numeric = false;
  // Its cells are shares of a whole, each drawn as a meter of its value (TableRow::values) with its
  // text at the end.
  bool meter = false;
};

// A picture made of what a row stands for, as a photograph's file is shown (ui/image.h).
struct Thumbnail;

// A table's row: the picture drawn before its first cell, and its cells' text, one per column. In
// an outline (Table::outline), `depth` is how many rows it is beneath, which indents its first
// cell, and `disclosure` its triangle, which points at the cell while the rows beneath it are
// hidden and down at them while they are shown. A dimmed row's picture is drawn half transparent,
// as a file cut and not yet pasted is. `identity` names what the row is, such as a file's path, so
// the table can tell a selected row that only moved, because rows came or went above it, from a new
// selection; empty, every change of the selected index is a new selection.
struct TableRow {
  Icon icon = Icon::None;
  std::vector<std::string> cells;
  unsigned depth = 0;
  Disclosure disclosure = Disclosure::None;
  bool dimmed = false;
  std::string identity;

  // A title over the rows after it, drawn in the heading face without a picture. It is never
  // selected, opened or dragged. For a table that selects one row at a time.
  bool heading = false;

  // A triangle at the row's right edge points at what selecting it shows beside the table, as a
  // folder's contents are in the next of ui::columns.
  bool leads = false;

  // What its cells come to where they are numbers: none, or one for each column, empty for a cell
  // that is only its text. A meter's is from 0 to 1.
  std::vector<std::optional<double>> values;

  // Drawn in the icon's place where the row is a tile (Table::tiles): as large as the tile's
  // picture allows, but no larger than its own, keeping its proportions.
  std::shared_ptr<const Thumbnail> thumbnail;
};

// Which column a table is sorted by, and which way. The table only shows it and changes it; the
// application sorts the rows.
struct TableSort {
  std::string column;
  bool descending = false;
  bool operator==(const TableSort &) const = default;
};

// Drag and drop; see library/ui/README.md#drag-and-drop.
//
// What a drag over the window offers: the formats what it carries is in, and the actions a drop
// may take (window/drag.h's bits). A drag this window's own tree started also lends its items,
// which a target may read to refuse a drop that would do nothing, such as a folder on itself; no
// other drag's items are readable until the drop.
struct DragOffer {
  std::vector<std::string> formats;
  uint8_t actions = window::kDragNone;
  const std::vector<window::ClipboardItem> *own = nullptr;

  bool holds(std::string_view format) const {
    return std::find(formats.begin(), formats.end(), format) != formats.end();
  }
};

// What a control drags out: items in formats as the clipboard holds them, the actions their drop
// may take, and the icon that follows the pointer, a picture and a label, with the point of it on
// the pointer's tip in logical units from its top left corner.
struct DragOut {
  std::vector<window::ClipboardItem> items;
  uint8_t actions = window::kDragNone;
  Icon icon = Icon::None;
  std::string label;
  float hotspotX = 0, hotspotY = 0;
  // Files and folders the drop hands to the program it lands on (window::Window::drag).
  std::vector<window::DragFile> files;
};

// Where a drag is over a table: the row under it, or none below the rows; the gap between rows
// nearest it, by how many rows are above that gap; and whether it is within a quarter of a row of
// that gap, or below the rows, for a table that takes some drops on its rows and some between them.
struct TableSpot {
  std::optional<size_t> row;
  size_t gap = 0;
  bool between = false;
};

// Where a drop on a table would land: what it would do, one of the actions offered or none, and
// what is drawn as where it goes, if anything: a row, as a selection, or a gap between rows, as a
// line.
struct TableDrop {
  uint8_t action = window::kDragNone;
  std::optional<size_t> row;
  std::optional<size_t> gap;
};

// The widths a person has given a table's columns by dragging the dividers between their headers,
// by column key, in logical units.
using TableWidths = std::map<std::string, float, std::less<>>;

// A text field in place of a row's first cell, as renaming a file where it is shown has. It gets
// the keyboard as it appears, with its row scrolled into view, and the table gets it back once it
// goes.
struct TableEdit {
  size_t row = 0;
  Element field;       // ui::field, compact
  std::string refused; // why what was typed cannot be the name, shown beneath it, or empty
  Action canceled;     // Escape in it
};

// What a table shows: its columns, its rows, made on demand by `row` as they come into view, and
// the bindings it shares with the application. See library/ui/README.md#tables.
struct Table {
  std::vector<TableColumn> columns;
  size_t count = 0;
  std::function<TableRow(size_t)> row;

  // The selected row, by index, or none. In a table that selects more than one row, it is the
  // row the keyboard is on, which is among them while any is selected.
  Binding<std::optional<size_t>> selected;
  Binding<TableSort> sort;

  // Every selected row, by index, which lets the table select more than one: Control with a press
  // adds a row or takes it away, Shift with a press or a navigation key selects the rows from the
  // last one pressed or moved to without it, and Super+A selects them all. A press on a row
  // already selected keeps the others until its release, so they can be dragged together. A drag
  // from beside a row's name, between tiles or below the rows draws a box and selects the rows it
  // touches, with Control or Shift along with those selected already. Without
  // a binding, one row is selected. See library/ui/README.md#tables.
  Binding<std::set<size_t>> selection;

  // The widths dragging the dividers between headers has set, which take the place of those
  // columns' declared widths. Without a binding the columns cannot be resized.
  Binding<TableWidths> widths;

  // What the rows are of, such as a folder's path. A change scrolls back to the top, or to the row
  // selected.
  std::string contents;

  // Set in a table whose rows slide closed over ones that are deleted: each time it changes and
  // there are fewer rows of the same `contents`, those left start from where they were drawn, by
  // their TableRow::identity, and ease to where they are now. A change of rows for another reason,
  // as a filter's, leaves it as it was, and they are where they are at once. Where a row is pressed
  // is where it is going. See library/ui/README.md#animation.
  std::optional<uint64_t> deleted;

  // Whether it has a header. Without one the rows take its place, the columns have no titles to
  // sort or resize by, and its natural width is its widest first cell (see ui::listBox), which it
  // measures every row for only while its width is its content's.
  bool header = true;

  // Shows the rows as tiles, as Windows' large icons are: each row's picture, `tilePicture` units
  // each way, over its first cell's text, on up to two lines, filling the table's width and then
  // downward, with no header. Up and Down move the selection by a row of tiles, and Left and Right
  // by a tile.
  bool tiles = false;
  float tilePicture = 32;

  // How tall its header and each of its rows are, in place of the usual, or 0. Tiles have their
  // own height.
  float rowHeight = 0;

  // Whether its rows scroll, with a scroll bar beside them. One whose rows do not is declared tall
  // enough to show them all.
  bool scrolls = true;

  // Whether a press below the last row leaves the selection as it is, as in a list of choices,
  // rather than selecting nothing.
  bool keepSelection = false;

  // Whether one press opens a row, as in a list of places to go, where `selected` is the place
  // shown. The row is opened, and selected, once the press is released on it, so a press that
  // becomes a drag does neither, and a secondary press leaves the selection alone. The keys move
  // the selection without opening anything until Enter.
  bool openOnPress = false;

  // Shows the rows as an outline: each first cell indented by its row's depth, after room for a
  // disclosure triangle. A press on a triangle, or Right or Left on the selected row, asks
  // `disclose` to show the rows beneath the row at an index, or to hide them; the application
  // changes the rows, and the table only asks. It runs only while `selected` is live.
  bool outline = false;
  std::function<void(size_t index, bool open)> disclose;

  // The field one row has in place of its first cell, while it is edited.
  std::optional<TableEdit> edit;

  // Runs after input changes the selection, after a header press changes the sort, and after a
  // divider drag that changed a width ends.
  Action selectionChanged;
  Action sorted;
  Action resized;

  // For a table that is one of ui::columns: runs as a press on its rows begins, before that
  // selects anything. The second press of a double click does nothing in a table with one unless
  // the first was on the same row, since that may have scrolled the columns under the pointer.
  Action pressed;

  // The key of the sibling whose Tab stop this table shares, as columns share the one the keyboard
  // is in, or empty for its own.
  std::string tabStop;

  // The items of the context menu a secondary press opens: menu items and separators (ui::menu),
  // for the row under the press, or none below the rows. The press selects that row first, unless
  // openOnPress, so the items can act on the selection. Without it, or with no items, there is no
  // menu.
  std::function<std::vector<Element>(std::optional<size_t> row)> menu;

  // A middle press on the row at an index, which opens it aside from what is shown, as a folder is
  // in another tab. The press leaves the selection alone.
  std::function<void(size_t index)> aside;

  // Dragging rows out: asked what the row at an index carries once a press on it has moved
  // Tree::kDragThreshold units, or nothing to leave the press a press; in a table that selects more
  // than one row, a press on its picture or name. See
  // library/ui/README.md#drag-and-drop.
  std::function<std::optional<DragOut>(size_t index)> drag;

  // Dropping on the table: asked, while a drag is over the rows, what a drop there would do with
  // what it offers, which the table shows by drawing the row or the gap it names as the target; and
  // given the drop, at the same place, with the action and the items. Without `dropping` nothing is
  // dropped on the table.
  std::function<TableDrop(const TableSpot &at, const DragOffer &offer)> dropping;
  std::function<void(const TableSpot &at, uint8_t action, std::vector<window::ClipboardItem> items)>
      dropped;
};

// A list view of rows in columns, under a header whose items sort by their column: rows 18 units
// tall, growing with the text, each with a 16-unit picture before its first cell, scrolling
// beneath the header. Pressing
// a row selects it, or with a selection binding, adds to it as Table::selection describes, and
// pressing it twice in quick succession runs `opened`, as Enter does. Up,
// Down, Page Up, Page Down, Home and End move the selection, and typing selects the next row whose
// first cell begins with what was typed, or else holds it. Dragging the divider at a header's right
// edge resizes its column, when the table has a widths binding. In an outline, Right and Left show
// and hide the rows beneath the selected one, or move into them and back out. 240 units tall unless
// declared otherwise.
Export Element table(std::string key, Table table, Action opened = {});

// A list of rows to choose one from, such as a window's pages: a table of one column with no
// header, one row per item, which shares a table's selection and keys. `changed` runs after input
// changes the selection. As wide as its widest item, with room for its scroll bar, once the tree
// has a text measure, and 240 units tall unless declared otherwise. See
// library/ui/README.md#list-boxes.
Export Element listBox(std::string key, std::vector<std::string> items,
                       Binding<std::optional<size_t>> selected, Action changed = {});

// How columns() works. `current` is the key of the column the keyboard is in: focus in any of them
// goes to it as a declaration names another, or takes away the one that had it. `left` and `right`
// run for those keys where the focused column has no use for them, to go to the column before and
// after. Each time `asked` changes, it scrolls the least that shows the column keyed `shown`, and
// then the current one.
struct Columns {
  std::string current;
  std::string shown;
  uint64_t asked = 0;
  Action left, right;
};

// Columns side by side, each as wide as it declares and as tall as this, scrolling across with a
// bar along the bottom where they do not fit, as folders within folders are in a column browser:
// tables, usually, with a splitter after each. Columns that go leave the rest where they are until
// it is scrolled. 240 units tall unless declared otherwise. See library/ui/README.md#columns.
Export Element columns(std::string key, std::vector<Element> children, Columns columns);

// One line of text in `style` (LabelStyle). It clips what does not fit.
Export Element label(std::string key, std::string text, LabelStyle style = LabelStyle::Normal);

// Text broken into lines to fit its width (wrapLines), 18 units tall for each line, growing with
// the text (Tree::textGrowth).
Export Element paragraph(std::string key, std::string text, LabelStyle style = LabelStyle::Normal);

// A single-line text field. A compact one uses its name as a hint instead of a caption above it. A
// secret one draws asterisks and allows paste, but neither copy nor cut. It holds at most
// `maxLength` bytes of UTF-8, none of them control characters. Set Element::action for Enter in it
// to run that rather than press the default button.
struct FieldOptions {
  bool compact = false;
  bool secret = false;
  size_t maxLength = 4096;
  // The part of its value a new field starts with selected, from `first` to `last` in bytes, as
  // naming a file selects its name without the extension; without, the caret starts at the end.
  struct Selected {
    size_t first = 0, last = 0;
  };
  std::optional<Selected> selected;
  // Runs after input changes its value, as a field that narrows a list as it is typed in needs.
  Action changed;
  // Each time this is another number than before, other than zero, the field takes the keyboard
  // with all of its value selected: as it appears, or when it is asked for again.
  uint64_t asked = 0;
  // Runs when an edit in it is finished: focus moves to another control or the window loses focus
  // (Control::left), as a form that saves each setting once it is typed needs. Enter runs
  // Element::action instead, which such a form sets to the same.
  Action finished;
};
Export Element field(std::string key, std::string name, Binding<std::string> value,
                     FieldOptions options = {});

// A part of the path a pathField shows, what pressing it does, and what a middle press on it does.
struct Crumb {
  std::string name;
  Action action;
  Action aside;
};

// What completes a path being typed: while it is `typed` and the caret is at its end, `rest` is
// drawn after it in gray, and Tab, Right or End makes it `value`.
struct Completion {
  std::string typed;
  std::string rest;
  std::string value;
};

// What a pathField shows while it is not being edited: `parts`, each a button, with a triangle
// between them. The first of those that do not fit give way to a button whose menu lists them.
// Focus goes to the control `after` names, as Tree::find finds it, once a part is pressed, and when
// editing ends: at Escape, and when a declaration has another `edition`, as once a path typed there
// is shown, where nothing else has the keyboard. `changed` runs after input changes the path, for
// the owner to declare what completes it.
struct Crumbs {
  std::vector<Crumb> parts;
  std::string after;
  uint64_t edition = 0;
  Completion completion;
  Action changed;
};

// A compact text field holding a path, as an address bar does, which shows it as its parts until it
// is edited. A press beside them, or focus reaching it from the keyboard, edits the path as text,
// all of it selected. Enter runs Element::action and goes on editing, until a declaration ends it.
// `finished` runs as focus leaves it (FieldOptions::finished), for its owner to put back the path
// shown. See library/ui/README.md#path-fields.
Export Element pathField(std::string key, std::string name, Binding<std::string> value,
                         Crumbs crumbs, Action finished = {});
Export Element button(std::string key, std::string name, Action action, bool enabled = true);

// The window's default push button: Enter activates it from a text field, a check box or anywhere
// else that is not another push button, and it is drawn with the darker rule until focus moves to
// another push button. If a tree declares several, the first in declaration order is the default.
Export Element defaultButton(std::string key, std::string name, Action action, bool enabled = true);
// A flat popup menu used as the tree root. Only MenuItem and Separator children are accepted.
// Escape or Tab invokes `dismiss`; Up/Down wrap through enabled items, Home/End select the ends,
// Enter/Space activate. Pointer hover selects a row, and dragging a press between rows activates
// the release row. A root menu uses MenuMetrics::kInset instead of layout's padding and scrolls
// when constrained.
Export Element menu(std::string key, std::vector<Element> items, Action dismiss = {});
Export Element menuItem(std::string key, std::string name, Action action, bool enabled = true,
                        MenuMark mark = MenuMark::None, std::string shortcut = {});
Export Element separator(std::string key);
// Preferred popup dimensions, including its border/inset, from the declared rows and text measure.
// `growth` is the text's (Tree::textGrowth, Fonts::growth), which each row adds.
Export float menuHeight(const Element &menu, float growth);
Export float menuWidth(const Element &menu, const std::function<float(std::string_view)> &measure);
// Checkboxes toggle on release and invoke changed after writing the binding. A mixed checkbox
// becomes On when activated; subsequent activations toggle On/Off.
Export Element checkbox(std::string key, std::string name, Binding<bool> value,
                        Action changed = {});
Export Element checkbox(std::string key, std::string name, Binding<CheckState> value,
                        Action changed = {});
Export CheckState checkboxState(const Element &element);
// Radio buttons with the same binding form one group, in declaration order. Choices must be
// unique within a group. Activation selects choice, never deselects, and invokes changed only
// when the value changes. Tab visits the selected enabled member (or first enabled member);
// arrows wrap through enabled members and select immediately, Space selects on release.
Export Element radioButton(std::string key, std::string name, std::string choice,
                           Binding<std::string> value, Action changed = {});

// A drop-down list: a field showing `value`, which is one of `choices`, and a button that drops the
// list below it to choose another. `changed` runs after a choice changes the value, whether from
// the list or from Up and Down on the closed box. See Tree for how it is operated.
Export Element comboBox(std::string key, std::vector<std::string> choices,
                        Binding<std::string> value, Action changed = {});

// A number in a text field, with two arrows at its right that step it. `page` is what Page Up and
// Page Down step by, ten steps or the whole range by default.
struct SpinOptions {
  double minimum = 0, maximum = 100, step = 1, page = 0;
  // Runs when a number typed into it is finished, as FieldOptions::finished does; a step runs the
  // spin box's `changed` instead.
  Action finished;
};

// A field holding a number as text, between arrows that step it, as the Up and Down keys do. A step
// lands on a whole number of steps from the minimum, kept to the range; `changed` runs after one.
// Typing edits it as a field, taking only digits, a minus sign and a point, and a typed number
// outside the range is brought to its nearer end when focus leaves. The wheel steps it only while
// it has focus, so scrolling past one leaves it alone. 72 units wide unless declared otherwise.
Export Element spinBox(std::string key, std::string name, Binding<std::string> value,
                       SpinOptions options, Action changed = {});

// A compact swatch and hex field sharing a #RRGGBB binding. The swatch opens an inline HSV
// panel confined to the window. The two are a row with `key`, holding "swatch" and "hex". Picker
// gestures write uppercase hex before invoking changed; direct hex editing uses the ordinary
// text-field contract, and runs changed when the edit is finished (FieldOptions::finished). Alpha
// is not supported.
Export Element colorPicker(std::string key, std::string name, Binding<std::string> value,
                           Action changed = {});

// Opaque RGB expressed as hue (0..1), saturation (0..1) and brightness (0..1).
struct Export ColorHSV {
  float hue = 0, saturation = 0, brightness = 0;
  static ColorHSV fromRGB(uint32_t rgb);
  uint32_t rgb() const;
};
Export std::optional<uint32_t> parseColor(std::string_view hex);
Export std::string formatColor(uint32_t rgb);

// Whether the wheel over a slider moves it. Ignored by default, so that scrolling what holds a
// slider, such as a form, never changes it on the way past; a slider with nothing around it to
// scroll, such as the one alone in the bar's volume popup, may move a step a detent instead.
enum class SliderWheel : uint8_t { Ignore, Step };

// A trackbar in whole steps of `step` from `minimum`: horizontal by default, minimum at the left
// and maximum at the right, or vertical with maximum at the top. Arrow keys move it a step and Page
// Up and Down a page. Horizontal sliders are 22 units tall, growing with the text as the fields
// beside them do, and fill the available width; vertical
// ones are 100 tall by default. Element::height overrides either height. `name` describes it but is
// not drawn. `changed` runs after each value change, whether by pointer, keyboard or, as `wheel`
// allows, the wheel.
Export Element slider(std::string key, std::string name, Binding<float> value, float minimum,
                      float maximum, float step, float page, Action changed = {},
                      Orientation orientation = Orientation::Horizontal,
                      SliderWheel wheel = SliderWheel::Ignore);

// A splitter's axis and limits: Horizontal for a bar between the parts of a row, dragged across,
// or Vertical between the parts of a column, dragged up and down; the least and most its part may
// be, in logical units; and whether its part is the one after it rather than before it.
struct Split {
  Orientation orientation = Orientation::Horizontal;
  float least = 0, most = kUnbounded;
  bool after = false;
};
inline constexpr float kSplitterWidth = 4;

// A bar kSplitterWidth units thick between two parts of a row or column, which a person drags to
// share the room between them differently: `size` is the width, or for a vertical split the height,
// of the part beside it that the owner declares at that size, and dragging the bar moves that
// part's edge with the pointer, in whole units within its limits, while the other part, filling,
// takes what is left. `changed` runs once a drag that changed the size ends, for the owner to keep
// it. `name` describes it but is not drawn. See library/ui/README.md#splitters.
Export Element splitter(std::string key, std::string name, Binding<float> size, Split split = {},
                        Action changed = {});

// A pressable picture. `name` describes it but is not drawn, since icons are used where there is no
// room for text. An Icon without an action is drawn but not pressable: a reading rather than a
// control. `value` and `supply` are a battery's level and what it shows in its middle; see Icon.
Export Element icon(std::string key, Icon glyph, std::string name, Action action = {},
                    float value = 0, Supply supply = Supply::Battery);

// An icon with a graph of `history` beside its picture, as a meter on the bar shows what the
// machine has been doing: the picture's 22-unit square, then a graph 24 units wide and 16 tall of
// the last 24 readings at most, each from 0 to 1 and the newest at the right, in the selection
// color over the field color. `value` is what it reads now, as text, which an accessibility
// provider is given. 48 units wide. Pressable, as an icon is, with an action.
Export Element graphIcon(std::string key, Icon glyph, std::string name, std::vector<float> history,
                         std::string value, Action action = {});
inline constexpr float kGraphIconWidth = 48;

// An icon that stays pressed while `on`, as a toolbar's toggle does, such as a player's Shuffle:
// sunk, or in a flat palette on the selection, and checked to an accessibility provider. Its action
// runs as it is pressed, and the owner keeps whether it is on.
Export Element latch(std::string key, Icon glyph, std::string name, bool on, Action action);

// A label and the controls it names, on one line: a row whose caption lines up with the others in
// a grid.
Export Element labelled(std::string key, Element caption, std::vector<Element> controls,
                        Arrangement arrangement = {});

// Rows whose first children line up in one column, as wide as the widest of them plus 4, with the
// rest of each row after it, as a form's captions and controls do. Anything that is not a row spans
// the grid, as a heading does. With no text measure the first column is two fifths of the grid.
// The column is also wide enough for each of `captions` in the regular face, such as the captions
// of a form's other pages, so that it stays in one place as the rows change.
Export Element grid(std::string key, std::vector<Element> rows, Arrangement arrangement = {},
                    std::vector<std::string> captions = {});

// An etched line across the width it is given, dividing a window's parts, as above its buttons: two
// units tall, a unit of shadow over one of highlight. A separator, but not a menu's.
Export Element etchedLine(std::string key);

// A window's status bar: 22 units tall and growing with the text, its cells side by side after 4
// units, as a row lays out its children, divided by 14-unit etched lines, under an etched line
// across its top. A cell is
// usually a label, which fills; give the others a width. It belongs along the window's bottom edge,
// at the end of a root column with no inset, in a window host with no padding; the column before
// it keeps the margin (Arrangement::inset).
Export Element statusBar(std::string key, std::vector<Element> cells);
inline constexpr float kStatusBarHeight = 22;

// One tab of a tab control: `key` names it, as the control's binding holds the chosen one's, and
// `title` is written on it.
struct TabPage {
  std::string key;
  std::string title;
};

// A tab control, as a property sheet's: a row of tabs along its top, the chosen one standing out
// and open to the page below it, and the page, which shows `content`, the chosen tab's declaration,
// which the application builds by the same binding. `chosen` holds the chosen tab's key; while it
// names none, the first is chosen. A press on a tab chooses it; with focus on the tabs, Left and
// Right choose the one beside the chosen one, Home and End the first and last, and Control+Tab,
// Control+Page Down and their reverses the next and previous, wrapping around. `changed` runs after
// the binding is written. One Tab stop, before the page's controls. Fills the width it is given,
// and is as tall as its tabs, its page's edges and margins, and its content. See
// library/ui/README.md#tab-controls.
Export Element tabs(std::string key, std::vector<TabPage> pages, Binding<std::string> chosen,
                    Element content, Action changed = {});

// One series of a graph: its values, oldest first, in the graph's units; the color it is drawn in,
// or the selection color without one; and what it is called, which an accessibility provider
// reads with its latest value.
struct GraphSeries {
  std::vector<float> values;
  std::optional<uint32_t> color;
  std::string name;
};

// What a graph shows: its series, the newest value of each at the right edge and the rest leftward
// at `samples` across the width, so the graph moves left as values are added; values from zero
// to `maximum`, kept to that range; and `lines` horizontal grid lines dividing its height, and a
// vertical one every `every` samples, none for zero. A `stacked` graph draws each series on top of
// those before it, as parts of a whole. `value` is what it reads now, as text, which an
// accessibility provider is given.
struct Graph {
  std::vector<GraphSeries> series;
  size_t samples = 60;
  float maximum = 1;
  bool stacked = false;
  unsigned lines = 4;
  size_t every = 10;
  std::string value;
};

// A graph of values over time, as a performance monitor draws the processors' use: a sunken field
// ruled in a grid, each series a line over a tint of its color filled down to the one below it.
// A reading: never focused or pressed. No natural width, and 100 units tall unless declared
// otherwise. See library/ui/README.md#graphs-and-meters.
Export Element graph(std::string key, std::string name, Graph graph);

// A level, as a progress bar shows one: a sunken bar 14 units tall filled from the left to
// `fraction` of its length, kept from 0 to 1, in `color`, or the selection color without one. A
// reading: never focused or pressed. No natural width, and 18 units tall unless declared otherwise,
// the bar centered in its height.
Export Element meter(std::string key, std::string name, float fraction,
                     std::optional<uint32_t> color = std::nullopt);

// `text` broken into lines no wider than `width` by `measure`: at its newlines, and where Unicode's
// line breaking (UAX #14) allows, such as after a space or a hyphen, where a line would grow wider.
// A word wider than `width` starts a line and is broken between characters (grapheme clusters)
// wherever a line is full, unless `width` is nothing. The white space a line breaks after belongs
// to neither line.
Export std::vector<std::string_view>
wrapLines(std::string_view text, float width,
          const std::function<float(std::string_view)> &measure);

// Empty space taking the remaining width.
//
// A row divides remaining width among zero-width children, so a spacer between two groups pushes
// the second to the right edge. This is why there is no alignment property.
Export Element spacer(std::string key);

// A popup hanging below its anchor, and a dialog the anchor's window owns, showing `content`.
Export Popup popup(Id id, Element content, float width, float height, Action dismissed = {});

// A HUD surface of the panel's window, placed by the compositor; see Popup::place.
Export Popup hud(Id id, Element content, float width, float height, HudPlace place,
                 Action dismissed = {});
Export Popup dialog(Id id, std::string title, Element content, float width, float height,
                    Action dismissed = {});

// A dialog that asks or says something: `parts` one above another, usually a paragraph, over the
// buttons that answer it, at the right. It is as tall as they are, so a long name in the text makes
// it taller. It takes the keyboard, and Escape dismisses it.
Export Popup question(Id id, std::string title, std::vector<Element> parts,
                      std::vector<Element> answers, Action dismissed, float width = 380);

struct Export Rect {
  float x = 0, y = 0, width = 0, height = 0;
  bool contains(float px, float py) const;
  bool operator==(const Rect &) const = default;
};
struct TextSnapshot {
  std::string value;
  size_t caret = 0, anchor = 0;
};
enum class TextEdit { None, Insert, Backspace, Delete };
struct TextHistory {
  std::string value;
  std::vector<TextSnapshot> undo, redo;
  TextEdit group = TextEdit::None;
  uint64_t identity = 0, revision = 0;
};
// The text the focused control edits, as the clipboard and plumbing see it (Control::target), and
// what tells an edit finishing later whether the control has changed since: the same control, the
// same value (`identity`) at the same `revision`, and the same selection.
struct TextTarget {
  Id id;
  uint64_t identity = 0, revision = 0;
  size_t caret = 0, anchor = 0;
  std::string selected; // What is selected, which copy and cut take: empty in a secret field.
  std::string plumbed;  // What Super+Shift+O sends: the selection, or else what the caret is in.
  bool secret = false;
};
struct Node {
  Id id; // The path of keys from the root to it.
  Element element;
  std::unique_ptr<ControlState> state; // Its control's, kept while the control's type is.
  Rect bounds, clip;
  std::vector<Node> children;
};

// A node and its descendants as an accessibility provider sees them (Tree::accessible), in
// declaration order.
struct Accessible {
  Id id; // Its path.
  Rect bounds;
  Semantics semantics;
  std::vector<Accessible> children;
};

// What a press on a scroll bar is holding: an arrow, the thumb, or the channel above or below it.
enum class ScrollPart : uint8_t { None, Up, Down, Thumb, PageUp, PageDown };

// A scroll region's bar, in the same coordinates as its bounds: 15 units wide at its right edge,
// with 15 x 16 arrow areas at each end and between them the channel the thumb moves in. `up` and
// `down` are where a press takes the arrow; the button drawn there is inset one unit, so the
// channel shows around it. The thumb is inset one unit from each side of the channel, and its
// length is the visible fraction of the content, at least 8. `shown` is false when everything fits
// and there is no bar.
struct Export ScrollBar {
  static constexpr float kWidth = 15;
  static constexpr float kArrow = 16;
  static constexpr float kMinimumThumb = 8;

  // A held arrow or channel moves once when pressed, again after kRepeatDelay and then every
  // kRepeatInterval, in microseconds: Windows' scroll bar timings.
  static constexpr uint64_t kRepeatDelay = 400000;
  static constexpr uint64_t kRepeatInterval = 50000;

  bool shown = false;
  Orientation orientation = Orientation::Vertical;
  Rect bar, up, down, channel, thumb;

  // Which part a point on the bar is: an arrow, the thumb, or the channel on one side of it.
  ScrollPart at(float x, float y) const;

  // A scroll region's or a menu's, or none for anything else.
  static ScrollBar of(const Node &region);

  // The bar at the right edge of `area` for `content` units scrolled `offset` into it, which is
  // how a scroll region's and an open combo box's lists are both laid out.
  static ScrollBar in(Rect area, float content, float offset);

  // The same along the bottom edge of `area`, for content scrolled across it. `up` and `down` are
  // its left and right arrows.
  static ScrollBar across(Rect area, float content, float offset);
};

// What a scroll region or a menu keeps: how far its content is scrolled, how tall that content is,
// and what a press on its bar holds: an arrow, the thumb or the channel on one side of it, for as
// long as the region has the pointer captured.
struct Export ScrollRegion {
  static float offset(const Node &region);
  static float content(const Node &region);
  static ScrollPart held(const Tree &tree, const Node &region);
  // Whether its held arrow is drawn sunken: the pointer is still over it.
  static bool sunk(const Tree &tree, const Node &region);
};

// A slider's parts in its bounds' coordinates. The thumb is 11 along its travel and 17 across it;
// the channel is 4 across, inset kChannelInset at each end. `start` is the thumb's leftmost or
// topmost position, and `travel` the distance it can move. Maximum is rightward horizontally and
// upward vertically.
struct Export Trackbar {
  static constexpr float kThumbWidth = 17;
  static constexpr float kThumbHeight = 11;
  static constexpr float kChannelWidth = 4;
  // How far in from either end the channel starts: where a field's white starts inside its ring,
  // so a slider lines up with the fields and check boxes of a form. The thumb's travel spans the
  // whole slider, so at either end it covers the channel's.
  static constexpr float kChannelInset = 2;

  Rect channel, thumb;
  float start = 0, travel = 0;

  static Trackbar of(const Node &slider);

  // The value at the thumb's left or top position, kept to the slider's range and steps.
  static float valueAt(const Element &slider, const Trackbar &bar, float position);
};

// An open combo list: a one-unit rule around 18-unit rows, `count` from choice `first`.
// Inline lists fit below the field; a hosted list fills the tree's overlay area.
// When that is fewer than there are choices, a scroll bar inside the rule scrolls them, a row at a
// time. Drawn over everything else in the window.
struct DropDown {
  // A row before the text grows; rows grow with it (Tree::textGrowth).
  static constexpr float kRow = 18;

  bool shown = false;
  Rect list;
  size_t first = 0;
  size_t count = 0;
  ScrollBar bar;
  // Each row's height: kRow and the text's growth.
  float rowHeight = kRow;

  // The row showing choice `first + index`, beside the bar when there is one.
  Rect row(size_t index) const {
    float width = std::max(0.0f, list.width - 2 - (bar.shown ? ScrollBar::kWidth : 0));
    float top = list.y + 1 + static_cast<float>(index) * rowHeight;
    float height = std::clamp(list.y + list.height - 1 - top, 0.0f, rowHeight);
    return {list.x + 1, top, width, height};
  }
};
struct ColorPanel {
  bool shown = false;
  Rect panel, spectrum, hue;
  ColorHSV color;
};

// What a tooltip shows, and where (Tree::tipAt): an element's own tooltip, hanging below its
// bounds after a hover, or text a control drew cut off, shown whole in place over where it was
// drawn as soon as the pointer is over it (Control::tip), as a table's cell too narrow for its
// text does. See library/ui/README.md#tooltips.
struct Tip {
  // What it is for: the element's identity, or the element's followed by a part of it, such as a
  // cell, so that moving from one part to another shows another tip.
  Id target;
  std::string text;
  // The element's bounds; or, in place, the line the text was drawn on, from where the text starts
  // and as wide as it was shown, in the tree's coordinates.
  Rect anchor;
  bool inPlace = false;
  // The face the text was drawn in, which a tip in place draws it in again.
  LabelStyle style = LabelStyle::Normal;
};

// Matching paths preserve focus while the role matches, and a control's state while its type does.
// Declarations own callbacks; bindings weakly reference application-owned state.
class Export Tree {
public:
  bool update(Element root);
  void layout(float width, float height, float padding = 8);
  // The same for a frame about to be drawn at `now`, in microseconds on the monotonic clock, which
  // moves what is moving along, or with 0 to its place at once. animating() is then whether there
  // is more of that to draw in another frame. See library/ui/README.md#animation.
  void frame(uint64_t now, float width, float height, float padding = 8);
  bool animating() const { return animating_; }

  // How wide a string is in logical units, from the face the tree is drawn with. With it, a button
  // whose declared width is zero is as wide as its label plus 8 either side, and at least 72,
  // instead of taking the remaining width. Laid out again on the next layout().
  // Widths are kept as they are measured, since layout asks for the same text many times, until the
  // measure is set again; set it again when what it measures with changes.
  void measure(std::function<float(std::string_view)> width);
  // The same for text in the face of `style`, which a label of that style is sized by: the heading,
  // tabular and display faces have their own. Without one, a style is measured as other text is.
  void measureStyle(LabelStyle style, std::function<float(std::string_view)> width);
  // A key press on the focused control. Space holds a button, checkbox, radio button or icon, which
  // the matching keyUp activates, as Windows does. On a slider, Up and Right move a step up and
  // Down and Left a step down, Page Up and Page Down a page, and Home and End go to the minimum and
  // maximum. Enter activates, at once, the push button entered() names; with none it is left to the
  // caller, which is how a field without a default button can still submit. Any other key drops a
  // Space hold. A focused control that claims a key (Control::claims) takes it before any of that,
  // as an editor takes Tab and Enter; a key with Alt held reaches only such a control.
  bool key(const KeyPress &press);
  bool key(Key key, bool shift = false, bool repeat = false, bool control = false) {
    return this->key(KeyPress{key, shift, control, repeat});
  }
  bool keyUp(Key key);
  // Typing at the focused control (Control::text): a field inserts it, and a table finds a row by
  // it.
  bool text(std::string value);
  // Selects everything in the focused control (Control::selectAll), for the window's Super+A. An
  // open overlay keeps it from the control, as it does typing.
  bool selectAll();
  // Undoes or redoes an edit in the focused control (Control::undo), for the window's Super+Z and
  // Super+Shift+Z. An open overlay keeps it from the control too.
  bool undo(bool redo = false);
  // Finds in the focused control (Control::search): asks what to find, for Super+F, goes to the
  // next or previous place it is, for Super+G and Super+Shift+G, or asks what to replace, for
  // Super+Shift+F. An open overlay keeps it from the control too.
  enum class Search : uint8_t { Find, Next, Previous, Replace };
  bool search(Search search = Search::Find);

  // An edit through the clipboard, which whatever reads the window's input carries out: Cut and
  // Copy write what is selected, and Paste replaces it with what the clipboard holds.
  enum class Edit : uint8_t { Cut, Copy, Paste };

  // The focused control's text for an edit that finishes later (Control::target), and the edit's
  // end: a Cut whose copy was written, or a Paste of the clipboard's text, or of nothing when it
  // held none. It reaches the control only while the target still matches: the same control, value
  // and selection, focused in an active tree.
  std::optional<TextTarget> textTarget();
  bool matches(const TextTarget &target);
  bool edit(const TextTarget &target, Edit edit, std::optional<std::string> text = std::nullopt);
  // A secondary press, as the right button makes: it focuses the enabled control under it, which
  // may open a context menu as its overlay, as a text field and a table with a menu do
  // (Control::context). Whether that changed anything.
  bool context(float x, float y);
  // A middle press, which opens what is under it aside from what is shown where the control there
  // has a use for it (Control::aside). It leaves focus alone. Whether anything did.
  bool aside(float x, float y);

  // An edit a control asks of whatever reads the window's input, which has the clipboard: a text
  // field's context menu asks for Cut, Copy or Paste on the field it was opened for, and an editor
  // for a paste. The reader takes it after each event and carries it out as it would the window's
  // editing request.
  void requestEdit(Edit edit) { edit_ = edit; }
  std::optional<Edit> takeEdit() { return std::exchange(edit_, std::nullopt); }
  // Text a control asks to have put on the clipboard, as an editor's yank does, and whether it
  // joins the clipboard's history, which the reader takes after each event too and writes. A later
  // request replaces one not yet taken.
  struct Copy {
    std::string text;
    window::ClipboardKeep keep = window::ClipboardKeep::kHistory;
  };
  void requestCopy(std::string text, window::ClipboardKeep keep = window::ClipboardKeep::kHistory) {
    copy_ = Copy{std::move(text), keep};
  }
  std::optional<Copy> takeCopy() { return std::exchange(copy_, std::nullopt); }

  // Drag and drop (library/ui/README.md#drag-and-drop). A control that captured the pointer asks
  // to drag what its press holds once the pointer has gone kDragThreshold units from it, and
  // whatever reads the window's input takes the request after each event and starts the drag, as
  // it carries out an edit. The capture is the drag's until dragEnded, which the reader calls when
  // the drag ends or could not start; the control hears its release then. dragging() is what a
  // drag started here carries until then.
  static constexpr float kDragThreshold = 4;
  void requestDrag(DragOut out) { drag_ = std::move(out); }
  std::optional<DragOut> takeDrag();
  bool dragEnded();
  const std::vector<window::ClipboardItem> *dragging() const {
    return dragging_ ? &*dragging_ : nullptr;
  }
  // A drag over the window at a point: the innermost enabled control there, or the nearest
  // container around it, that answers with an action is the target, and the action is what a drop
  // there would do, which the reader tells the compositor. `changed` says whether that changed how
  // anything looks. dragLeave is the drag going elsewhere, and drop its landing on the target with
  // the action and the items, which the reader fetched; whether either changed anything.
  uint8_t dragOver(float x, float y, const DragOffer &offer, bool &changed);
  bool dragLeave();
  bool drop(float x, float y, uint8_t action, std::vector<window::ClipboardItem> items);
  const Id &dropTarget() const { return dropTarget_; }
  // The wheel, `distance` units down, or up for a negative distance, given to the innermost enabled
  // control under the pointer that takes it (Control::wheel): a slider declared to, a focused spin
  // box, or the scroll region around what does not. A touchpad scrolls by fractions of a detent
  // (kWheelDetent units), which a region moves by exactly. What moves in steps adds them up first:
  // an open list a row for each row's height, and a slider a step for each detent. Distance left
  // over is kept for the next call on the same control and dropped when the pointer reaches
  // another.
  bool wheel(float x, float y, float distance);

  // The left button. A press focuses the control under it; a text field places its caret by
  // measured glyph widths, Shift extends selection, and dragging keeps selecting until release. A
  // slider's thumb is taken hold of, jumping to the pointer if the press was beside it, a scroll
  // bar's part is held without moving focus, and any other control is held. A held thumb follows
  // the pointer's motion through hover() until the release. The release activates the held control
  // only if it is over that same control, so a press dragged off a button and released elsewhere
  // does nothing. `extend` is Shift held with the press and `toggle` Control, which a table that
  // selects more than one row reads. Each returns whether anything changed, as the other input
  // methods do.
  //
  // The compositor keeps sending a window the pointer's motion and the release after a press that
  // began in it, including outside it, so a release is not lost by leaving the window mid-press.
  bool press(float x, float y, bool extend = false, unsigned clicks = 1, bool toggle = false);
  bool release(float x, float y);

  // Drops a held press, by pointer or Space, without activating it: the window stopped being typed
  // at, or queued input was lost and the release may be among it.
  bool cancel();

  // The control a press is holding, or empty. See captured() for a press that captured the pointer.
  const Id &pressed() const { return pressed_; }

  // Whether a control is drawn pressed: held by Space, or held by the pointer while the pointer is
  // still over it.
  bool held(const Id &id) const {
    return !id.empty() && pressed_ == id && (pressedByKey_ || hovered_ == id);
  }

  // Updates which enabled control is under the pointer and returns whether it changed, so callers
  // only repaint on a change. Hover follows the pointer, not the keyboard: it survives focus loss
  // and is only cleared when the pointer leaves or queued input was lost. While the pointer holds a
  // press, only the held control can be hovered, so nothing else lights up under a pointer dragged
  // off it. While a combo box's list is open, only that box can be hovered, so nothing the list
  // covers or the next press would only close it over lights up or sets the cursor; hover returns
  // with the pointer's next move after the list closes. Leaving cancels ordinary control presses;
  // text selection and slider drags continue through the compositor's pointer grab.
  bool hover(float x, float y);
  bool unhover();
  const Id &hovered() const { return hovered_; }
  // The tooltip at a point: the innermost element there whose control has a tip in place
  // (Control::tip), or else has a tooltip of its own. Hit testing includes passive labels and icons
  // and respects clipping. Open lists, color panels and held presses suppress tooltips without
  // changing ordinary control hover.
  std::optional<Tip> tipAt(float x, float y) const;

  // A window host shows the open overlay in a popup when its control asks for one
  // (Control::overlayPopup): it claims the overlay before opening the popup, so painting leaves it
  // out of the window, gives it the area the popup was granted, in the tree's coordinates, and
  // releases it once the popup closes. An empty area leaves a hosted overlay nothing to show or
  // take input in. Input from the popup arrives in the tree's coordinates, and the popup's painting
  // translates them (paintOverlay).
  void hostOverlay(bool hosted) { overlayHosted_ = hosted; }
  bool overlayHosted() const { return overlayHosted_; }
  void overlayViewport(Rect area);
  Rect overlayArea() const { return overlayArea_; }

  // What the tree does for its controls (ui/control.h).
  //
  // The node whose control has an overlay open, such as a combo box's list or a color picker's
  // panel, or empty. One at a time: opening one closes another, and a cancel, the window losing
  // focus, or the node going closes it.
  const Id &overlay() const { return overlay_; }
  void openOverlay(const Id &id);
  bool closeOverlay();
  // Moves keyboard focus, and changes which control the pointer is over.
  void focusOn(const Id &id) { focus_ = id; }
  bool hoverOn(Id id) { return exchangeHover(std::move(id)); }
  // The width of `text` in logical units, by the tree's measure or eight units a byte without one.
  float measureText(std::string_view text) const;
  const std::function<float(std::string_view)> &measurer() const { return measure_; }
  // The width of `text` in the face of `style`, by that style's measure, or as measureText without
  // one.
  float measureStyled(LabelStyle style, std::string_view text) const;
  // The cell of the fixed-width face the tree is drawn with (Faces::cell), which an editor lays its
  // text out in: eight by sixteen units until its owner gives it one. Laid out again on the next
  // layout().
  void cell(Cell cell) { cell_ = cell; }
  const Cell &cell() const { return cell_; }
  // Device pixels to a logical unit where the tree is drawn, which a picture drawn a pixel to a
  // device pixel measures with (ui/image.h): one until its owner gives it one. Laid out again on
  // the next layout().
  void scale(float scale) { scale_ = scale > 0 ? scale : 1; }
  float scale() const { return scale_; }
  // How much taller than the metrics in library/ui/style.md a line of the text the tree is drawn
  // with is, in whole units (Faces::growth): every height that holds a line of text, a label, a
  // row, a push button, a field, adds it, so a larger font grows them rather than overflowing
  // them. Zero until its owner gives it one. Laid out again on the next layout().
  void textGrowth(float units) { growth_ = units > 0 ? units : 0; }
  float textGrowth() const { return growth_; }
  // The pictures with a surface embedded beneath them (ui/image.h) that the last layout placed, as
  // their controls report them from Control::arranged, for the host to embed and place.
  void embeds(std::shared_ptr<Embedded> embedded) { embedded_.push_back(std::move(embedded)); }
  const std::vector<std::shared_ptr<Embedded>> &embedded() const { return embedded_; }
  // The window, in logical units, and where the pointer last pressed or moved in it.
  Rect area() const { return {0, 0, width_, height_}; }
  float pointerX() const { return pointerX_; }
  float pointerY() const { return pointerY_; }
  // For a control that moves something: in Control::arrange, when the frame being laid out is to be
  // drawn, as frame() was given it, or empty in any other layout, which draws nothing and so moves
  // nothing. One with more moving to do asks for another frame.
  std::optional<uint64_t> now() const { return now_; }
  void animate() { animating_ = true; }
  // Lays out again at the last size, after a control scrolls or resizes something.
  void relayout() { layout(width_, height_, padding_); }
  // Adds `distance` to what the wheel gave `target` before, and returns how many whole `step`s
  // that makes, keeping the rest for the next call on the same target.
  long wheelSteps(const Id &target, float distance, float step);
  // The node at exactly this path, as the tree's own IDs name it.
  Node *node(const Id &id) { return findMutable(id); }
  // The innermost enabled control a point is on (Control::hits), or null.
  Node *at(float x, float y);
  // The control a press captured the pointer for (Grip::Capture), such as a slider or a scroll
  // region whose bar was pressed, and letting it go without its release, as when a new declaration
  // no longer suits the drag.
  const Id &captured() const { return captured_; }
  bool dropCapture() { return !std::exchange(captured_, {}).empty(); }
  // Holds the focused control as Space does, for its release to activate.
  void hold(const Id &id) {
    pressed_ = id;
    pressedByKey_ = true;
  }
  // Every node, parents before their children.
  void each(const std::function<void(Node &)> &visit);
  // Has the containers around the focused control scroll until it shows (Control::reveal).
  void revealFocus();
  // For a container that makes its own children as it lays them out (Control::makesChildren), as a
  // list makes the rows in view: replaces its children with nodes for these declarations, each with
  // a key, keeping the state of the children at the same paths and calling their controls' updated.
  // Focus, hover, a press, a capture or the overlay on a child it no longer has lets go of it, so a
  // container keeps the children they are on. False, changing nothing, if a declaration is invalid.
  bool adopt(Node &parent, std::vector<Element> children);
  // For containers: sets a child's bounds and clip and has its control place its own children, or
  // with bound, only sets them, for a container that places its grandchildren itself.
  void place(Node &node, Rect bounds, Rect clip);
  void bound(Node &node, Rect bounds, Rect clip);
  // A node's length along each axis as a container deciding its children's sees it: its fixed
  // length, or its content's at `width`, kept within its minimum and maximum. A width of zero means
  // it has none of its own and fills.
  Size preferred(const Node &node, float width) const;

  // How tall a declaration would be as the root of a tree `width` units wide, by this tree's
  // measures, with the padding layout() gives it: what a dialog as tall as what it shows is given.
  float tall(Element root, float width, float padding = 8) const;

  // A held scroll arrow or channel keeps scrolling until it is released. The tree has no clock, so
  // its owner calls repeat() on ScrollBar's schedule for as long as repeating() says one is held,
  // which it asks the overlay's control, the capturing control and the control a drag over the
  // window is on, which scrolls while the drag is held near its edge (Control::repeating). Each
  // call moves one more row or page if the pointer is still over the arrow, or still in the channel
  // on the side of the thumb the press was, and returns whether anything moved. Off the arrow, the
  // arrow is drawn raised; either way repeating pauses until the pointer returns, and a channel
  // press stops once the thumb reaches the pointer. The pointer on a region's bar makes the region
  // hovered(), which raises the bar's arrows and darkens its thumb.
  bool repeating() const;
  bool repeat();

  // The cursor the control under the pointer, or holding a capture of it, wants, by name in the
  // Cursors icon set: the I-beam over a text field, a two-headed arrow over a table's column
  // divider, the arrow elsewhere. Where that is the arrow, or no control is there, and nothing
  // holds a capture, the innermost container around the pointer that wants another has it, as
  // layers hiding the cursor over a film do. Pass it to window::Window::setCursor when it changes,
  // or hide the cursor for kHiddenCursor.
  std::string_view cursor() const;

  // The caret of the control that has focus, as far as it is in view, in the tree's coordinates, or
  // none if that edits no text, whether or not the window has the focus. Pass it to
  // window::Window::setCaret when it changes.
  std::optional<Rect> caret() const;

  void focusWindow(bool focused);
  const Id &focus() const { return focus_; }

  // The push button Enter would activate: the focused push button or pressable icon, or else the
  // enabled default button, or empty. A push button it names is drawn with the default rule.
  Id entered() const;

  // The tree as an accessibility provider sees it, or one node of it (Control::semantics), and
  // what a provider asks of a node: Act::Focus moves focus to anything focusable, and the node's
  // control does the rest (Control::act). Whether it did anything. An activation runs the
  // node's action, which may replace the tree. set gives an enabled node a value, as its control
  // takes one (Control::set), and returns whether it took it. See
  // library/ui/README.md#accessibility.
  Accessible accessible() const;
  std::optional<Semantics> semantics(std::string_view path) const;
  bool act(std::string_view path, Act act);
  bool set(std::string_view path, std::string_view value);
  const Node &root() const { return root_; }
  // The node at a path, or else the first, in declaration order, whose path ends with it after a
  // slash, so "apply" finds "window/footer/apply" while no other node's key is "apply". Null for
  // none. See names.
  const Node *find(std::string_view path) const;
  bool active() const { return active_; }

private:
  using Kinds = std::unordered_map<std::type_index, std::vector<const Element *>>;
  // While nodes are built: the nodes they replace, by ID, and the declarations controls replaced,
  // for their updated() once the new nodes are in place.
  struct Building {
    std::unordered_map<Id, Node *> kept;
    std::vector<std::pair<Id, Element>> replaced;
  };
  bool validate(const Element &element, Kinds &kinds) const;
  Size measured(const Node &node, float width) const;
  struct Asked {
    size_t operator()(const std::pair<const Node *, float> &asked) const {
      return std::hash<const void *>()(asked.first) ^ std::hash<float>()(asked.second) * 31;
    }
  };
  static Node build(Element element, Id id, Building &building);
  Node *findMutable(const Id &id);
  bool grip(Node &node, const PointerPress &press);
  void activateNode(Node &node);
  Id hitAt(float x, float y);
  void interrupt(const Id &id);
  // Moves focus to `id`: the control focused is interrupted, and if `id` is another, told it was
  // left once focus is on `id`. Its action may replace the tree, so a caller finds nodes again.
  void moveFocus(Id id);
  void leave(const Id &id);
  bool exchangeHover(Id id);
  Node root_;
  Id focus_;
  Id hovered_;
  Id pressed_;
  bool pressedByKey_ = false;
  Id overlay_;
  Id captured_; // the control a Grip::Capture press gave the pointer to
  Rect overlayArea_;
  bool overlayHosted_ = false;
  std::optional<Edit> edit_;
  std::optional<Copy> copy_;
  std::optional<DragOut> drag_;                                // a drag a control asked for
  std::optional<std::vector<window::ClipboardItem>> dragging_; // what a drag started here carries
  Id dropTarget_; // the control a drag over the window last asked, while it answers an action
  Id wheeled_;    // the control the wheel last stepped, and the distance not yet stepped
  float wheelCarried_ = 0;
  float pointerX_ = 0, pointerY_ = 0; // where the pointer last pressed or moved
  bool within_ = false;               // the pointer has moved over the window since it left
  std::function<float(std::string_view)> measure_;
  std::array<std::function<float(std::string_view)>, 5> measureStyled_; // by LabelStyle
  Cell cell_;
  float scale_ = 1;
  float growth_ = 0;
  std::vector<std::shared_ptr<Embedded>> embedded_; // reported by the last layout
  float width_ = 0, height_ = 0, padding_ = 8;
  std::optional<uint64_t> now_; // while frame() lays out
  bool animating_ = false;
  // While a layout runs, what each node's preferred size was at each width asked.
  bool laying_ = false;
  mutable std::unordered_map<std::pair<const Node *, float>, Size, Asked> preferred_;
  bool active_ = true;
};
Export bool enabled(const Element &element);

// Whether `path` names what `name` does: it is `name`, or ends with it after a slash, as Tree::find
// matches. For comparing the tree's IDs, such as its focus, with a key or the end of a path.
Export bool names(std::string_view path, std::string_view name);

// A combo box's list. A press on the box opens it or closes it again, and while it is open the
// pointer highlights a row and a release on a row chooses it; a press elsewhere closes it. Up,
// Down, Page Up, Page Down, Home and End move the highlight, Enter or Space chooses it, and Escape
// closes the list. On a closed, focused box, Space opens the list and the arrows, Home and End
// choose the neighbouring, first or last choice at once. Losing window focus or input closes it.
// The list is the tree's overlay while it is open.
struct Export ComboBox {
  // The combo box whose list is open, or empty.
  static const Id &opened(const Tree &tree);
  static size_t highlighted(const Tree &tree);
  // How many choices the open list has.
  static size_t count(const Tree &tree);
  static DropDown list(const Tree &tree);
  // Which part of the open list's scroll bar a press holds, and whether the pointer is on the bar.
  static ScrollPart barPart(const Tree &tree);
  static bool barPointed(const Tree &tree);
};

// A single-line text field's caret and the other end of its selection, as byte offsets into its
// value, and how far its value is scrolled left to keep the caret in view.
struct Export TextField {
  static size_t caret(const Node &field);
  static size_t anchor(const Node &field);
  static float offset(const Node &field);
};

// A table's parts in its bounds' coordinates: inside a one-unit rule, its header 20 units tall, and
// below it the body its rows scroll in, with a scroll bar at the body's right edge. `columns` gives
// each column's span across the header and the rows; the bar's width is left out of them, so they
// do not move when it appears. `offset` is how far the rows are scrolled. The header and rows grow
// with the text (Tree::textGrowth): `rowHeight` is a row's.
struct Export TableGeometry {
  static constexpr float kHeader = 20;
  static constexpr float kRow = 18;
  // How narrow dragging a divider can make a column, and how far either side of a divider a press
  // takes hold of it.
  static constexpr float kNarrowest = 24;
  static constexpr float kDividerReach = 3;
  // How far an outline indents a row for each row it is beneath, and how wide the room for its
  // disclosure triangle is.
  static constexpr float kIndent = 16;
  static constexpr float kDisclosure = 12;
  // The least a tile is wide, and how tall it is around its picture, before the text grows, and the
  // least either side of the picture. As many tiles are across as fit, sharing the width evenly.
  static constexpr float kTileWidth = 96;
  static constexpr float kTileAround = 48;
  static constexpr float kTileBeside = 12;

  Rect header, body;
  std::vector<Rect> columns;
  ScrollBar bar;
  float offset = 0;
  size_t count = 0;
  float rowHeight = kRow;
  // In a table of tiles, how wide each is, or 0 in one of rows, how many are across, and how large
  // each one's picture is.
  float tileWidth = 0;
  size_t across = 1;
  float tilePicture = 0;

  // How tall all the rows are together.
  float content() const;
  // Row `index`'s rectangle, or its tile's, which may lie outside the body.
  Rect row(size_t index) const;
  // The rows in the body, in part or whole, from the first to the one after the last.
  std::pair<size_t, size_t> shown() const;
  // The row a point in the body is on, or none, as between tiles.
  std::optional<size_t> rowAt(float x, float y) const;
  // The gap between rows nearest a height, by how many rows are above it.
  size_t gapAt(float y) const;
  // The column whose header a point is on, or none.
  std::optional<size_t> headerAt(float x, float y) const;
  // The column whose divider, at its header's right edge, a point in the header is within reach
  // of, or none.
  std::optional<size_t> dividerAt(float x, float y) const;
  // Where an outline's row `index`, `depth` rows down, has its disclosure triangle.
  Rect disclosure(size_t index, unsigned depth) const;

  static TableGeometry of(const Node &table);
};

// A tab control's parts in its bounds' coordinates: the strip its tabs stand in, 22 units tall and
// growing with the text, and each tab, the chosen one 2 units wider either side and 2 taller than
// the rest; the page below, inside its raised edge; and the area inside the page's margin, where
// its content goes.
struct Export TabStrip {
  static constexpr float kStrip = 22;
  static constexpr float kMargin = 8;
  // Room either side of a tab's title, and the narrowest a tab is.
  static constexpr float kPadding = 6;
  static constexpr float kNarrowest = 40;

  Rect strip;
  std::vector<Rect> tabs;
  size_t chosen = 0;
  Rect page, content;

  // The tab a point is on, the chosen one first since it stands over its neighbors, or none.
  std::optional<size_t> at(float x, float y) const;

  static TabStrip of(const Tree &tree, const Node &tabs);
};

// An inline color panel, the tree's overlay while it is open. Space or a pointer press opens it;
// Escape, Enter and Space close it, retaining edits. Arrows move saturation/brightness by .01;
// Ctrl+Up/Down changes hue by one degree. Tab closes it and advances focus. Focus/input loss
// dismiss it.
struct Export ColorPicker {
  static const Id &opened(const Tree &tree);
  static ColorPanel panel(const Tree &tree);
};
} // namespace desktop::ui
