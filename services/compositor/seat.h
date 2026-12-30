/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the pointer is and who is being typed at
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "gestures.h"
#include "scene.h"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::compositor {

// Window input kinds, mirroring services/compositor/window.capnp. Repeated here so this class does
// not depend on the schema, which lets its routing rules be tested on the build machine, as Input
// and Escape are tested without a screen.
enum class Input {
  kKey,
  kMotion,
  kButton,
  kScroll,
  kEnter,
  kLeave,
  kFocused,
  kUnfocused,

  // A close request, sent when the user presses the frame's close button. Delivered on this queue
  // so it stays ordered after keys typed before it.
  kClose,

  // Queued input was lost; clear held keys, buttons and transient interaction.
  kReset,
  kRelativeMotion,
  kCaptureChanged,

  // Standard editing requests from Super+C/X/V, ordered with other input.
  kCopy,
  kCut,
  kPaste,

  // Super+Shift+O: open what is selected, ordered with other input.
  kPlumb,

  // Keyboard capture began or ended; see Seat::setKeyboardCapture.
  kKeyboardCaptureChanged,

  // Sent to the panel only: Super+Space.
  kLauncher,

  // The window's menu was asked for, by its caption icon or Super+M; and Super+, asking for its
  // application's settings. See services/windows.md, Window menus.
  kMenu,
  kSettings,

  // The window came on screen or went off it, which the Screen decides as it arranges.
  kShown,
  kHidden,

  // Super+A: select everything in what has focus, ordered with other input.
  kSelectAll,

  // Drag and drop; see Seat::startDrag. A drag entered this window's content, moved in it, or left
  // it; it was dropped here; and, to the window it came from, it ended.
  kDragEnter,
  kDragMotion,
  kDragLeave,
  kDrop,
  kDragEnded,

  // Run the command `command` names, which the launcher chose (Compositor.runCommand).
  kCommand,

  // Sent to the panel only: Super held alone long enough for the guide to the keys, and then let go
  // or used with another key.
  kGuide,
  kGuideEnd,

  // Sent to the panel only: Super+J asked for keyboard hints over the focused window.
  kHints,

  // What the clipboard holds changed; sent by the screen to the focused window, never by the
  // seat. See services/windows.md, Clipboard.
  kClipboardChanged,

  // Sent to the panel only: Super+Shift+V asked for the launcher's Clipboard menu.
  kClipboard,

  // Sent to the panel only: take a screenshot of the screen, the focused window or a selection.
  kScreenshotScreen,
  kScreenshotWindow,
  kScreenshotSelection,

  // A key pressed or repeated with Super that the compositor has no use for, in `code`, `action`,
  // `text` and `shift`, ordered with other input.
  kChord,

  // What a person did with the window's status: looked at the window, which ended it, chose it, or
  // pressed the button of it that `command` names, or none by dismissing it. See
  // services/status.md.
  kStatusSeen,
  kStatusChosen,
  kStatusAction,

  // Sent to the panel only: Super+; asked for the most urgent status.
  kStatus,

  // Insert `text`, which no key typed; sent by the screen, never by the seat. See
  // services/windows.md, Inserted text.
  kText,

  // Sent to the panel only: Super+Ctrl+Space asked for the emoji picker.
  kEmoji,
};

// Pointer positions are local logical units; relative motion is in device counts. `pastX` and
// `pastY` are how many pixels past the position's the pointer is; see window.capnp's InputEvent.
//
// `code` is the ordinal of the device class's Key or Button, carried as a number so this file needs
// neither enum. The compositor converts it back when sending.
struct Event {
  Input kind = Input::kMotion;
  int32_t x = 0;
  int32_t y = 0;
  int16_t pastX = 0;
  int16_t pastY = 0;
  uint16_t code = 0;

  // The ordinal of the KeyAction or ButtonAction. Not a flag, since keys have three actions
  // including autorepeat, which a line editor treats differently from a press.
  uint8_t action = 0;

  // In 120ths of a wheel detent, as window.capnp delivers them, and where the scroll is in the
  // gesture that made it.
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
  ScrollPhase scrollPhase = ScrollPhase::kWheel;
  // Used by kRelativeMotion, and kCaptureChanged and kKeyboardCaptureChanged; see
  // services/windows.md.
  int32_t dx = 0;
  int32_t dy = 0;
  bool captured = false;
  bool dismissedPopup = false;

  // For kClose, whether the computer is stopping; see window.capnp's InputEvent.
  bool stopping = false;

  // For kKey and kChord, the text it types, for kText what to insert, and for kChord whether Shift
  // is held; see window.capnp's InputEvent.
  std::string text;
  bool shift = false;

  // For kDragEnter and kDragMotion, the actions the drop may take now, as window/drag.h's bits; for
  // kDrop and kDragEnded, the one it took, or none. kDragEnter carries what the drag holds, by
  // format.
  uint8_t dragActions = 0;
  uint8_t dragAction = 0;
  std::vector<std::string> formats;
  // For kDragEnded, where a drag that carried a window was released over nothing that took it, for
  // a window of the source's program to go; zero for none. See window.capnp's InputEvent.
  uint32_t placement = 0;

  // When the input behind it reached the machine, or zero; see window.capnp's InputEvent.
  uint64_t time = 0;

  // For kCommand, the id of the command to run, and for kStatusAction, the button's.
  std::string command;
};

struct Delivery {
  uint32_t window = 0;
  Event event;
};

// What a pointer report came from: a mouse, which is every pointing device that moves the cursor,
// touchpads, pointing sticks and tablets included, or a finger on a touchscreen.
enum class PointerSource : uint8_t {
  kMouse,
  kTouch,
};

// What one pointer report did to a window's frame.
//
// Frames belong to the compositor, so clients never hear about presses on them. The result comes
// back here as the actionable outcomes: an edge dragged somewhere, a tab pressed, a caption or tab
// dragged and dropped, and completed clicks on caption buttons. The frame's appearance persists
// across reports and is in Pointing below.
struct Gesture {
  uint32_t window = 0;

  // A press on a blocked parent requests visual emphasis for this dialog, including when it
  // already has focus. The press and release are still consumed by the parent's grab.
  uint32_t attention = 0;

  // A drag on a frame edge or corner. `grip` says which edges are being pulled, and so which of `x`
  // and `y` apply; both are in output pixels and give where the edge has reached (the pointer minus
  // the offset at which it grabbed the edge, so the edge stays under the pointer).
  //
  // Where the window ends up is not decided here. Windows are tiled, so an edge is either a divider
  // between two windows or the screen edge, and only the Layout knows which.
  bool dragged = false;
  Part grip = Part::kNone;
  int32_t x = 0;
  int32_t y = 0;

  // A press and release on the same close button. `window` is the window of the tab it is in.
  bool closed = false;

  // A press and release on the same fullscreen button, targeting its tab's window.
  bool fullScreen = false;

  // A press and release on the same float button, targeting its tab's window.
  bool floated = false;

  // A press on a tab other than the one shown: the window to show. It already has keyboard focus.
  uint32_t selected = 0;

  // A press on a window that takes no keyboard focus (Placement::keyless), which raises it as
  // focusing it would raise another.
  uint32_t pressed = 0;

  // A press on a caption icon: ask `window` for its menu. `dismissedPopup` says the press took
  // focus from that window's popup, which closed it.
  bool menu = false;
  bool dismissedPopup = false;

  // A caption or tab held and moved past Seat::kDragThreshold, and where the pointer is, in `x` and
  // `y`: `moving` on every report while it lasts, and `dropped` on the release that ends it.
  // `window` is the window of the tab being dragged. Where it goes is the Layout's to decide.
  bool moving = false;
  bool dropped = false;

  // Where the dragged frame's top-left corner has reached, in output pixels: where it was when the
  // caption was pressed, moved as far as the pointer has. A floating window follows it.
  int32_t left = 0;
  int32_t top = 0;

  // A drag of content (Seat::startDrag) ended on this report's release: dropped on `dropTarget`
  // with `dropAction`, or, with neither, on nothing that took it. The deliveries tell both ends.
  bool dragEnded = false;
  uint32_t dropTarget = 0;
  uint8_t dropAction = 0;
};

// The pointer's effect on a frame, which determines how the frame is drawn.
//
// Persistent state rather than one report's result, so it is not in Gesture: a button stays raised
// while the pointer is over it. `window` is the frame the pointer is in, `hovered` the caption
// button under it, and `pressed` the button held down; never both. `pressed` applies only while the
// pointer is over that same button, so dragging off a held button releases it visually and
// returning presses it again. `tab` is the index of the tab the button is in.
struct Pointing {
  uint32_t window = 0;
  Part hovered = Part::kNone;
  Part pressed = Part::kNone;
  uint32_t tab = 0;

  bool operator==(const Pointing &) const = default;
};

// The cursor for a part of a frame, by name in the Cursors set: a resize arrow along edges a drag
// on that part moves, and the arrow on the caption and buttons. Empty for kContent, whose cursor
// the client chooses. Callers first ask the Layout which edges actually move, since a screen edge
// is not a divider and should not show a resize arrow.
std::string_view cursorFor(Part part);

// A window's position in output pixels, and its scale.
//
// Two rectangles: `frame` includes the chrome and decides which window is under the pointer, since
// the caption belongs to the window even though the client draws nothing there. `content` is what
// client coordinates are relative to, and the only part of a window that delivers events to its
// client.
//
// `tabs` is the stack the window is shown for, in tab order, when it has more than one window. The
// others are not placed: only a shown window receives input.
//
// `modal` is the dialog open over this window, if one is: a press anywhere on the window focuses
// the dialog instead and reaches neither the window's client nor its frame, and no button reaches
// it. Motion and scrolling still do.
//
// `dialog` says the window is itself a dialog, whose frame has only a close button.
//
// `keyless` says it never takes keyboard focus, as a modeless dialog does not: a press on it
// reaches it, or grabs its frame, without focusing it, and focus passing on from a window that went
// never lands on it.
//
// `quiet` says it takes keyboard focus only when it is given it (Seat::focusOn), as what interrupts
// a person does: a press on it and focus passing on treat it as they do a `keyless` one.
//
// `within` is the output the window is drawn on, when it is not empty. A floating window can be
// partly past its output's edges, and a part past them is drawn nowhere, so the pointer finds it
// only within the output, not on another output beside it.
struct Placement {
  uint32_t window = 0;
  Bounds frame;
  Rectangle content;
  uint32_t scale = kUnitScale;
  std::vector<uint32_t> tabs;
  uint32_t modal = 0;
  // A popup's owner, a window or a popup of its own. The caption of the window at the head of the
  // chain stays active while this window receives the keyboard.
  uint32_t popupOwner = 0;
  bool dialog = false;
  bool keyless = false;
  Rectangle within;
  bool quiet = false;

  // The panel, which focus passes on to only where no other window can take it.
  bool panel = false;

  // The window it types into, or zero: taking the keyboard from that window, it borrows it. The
  // window hears the keys it holds let go of and not that it lost the focus, so what a person was
  // typing in stays as it was, and gets the keyboard back without hearing that either.
  uint32_t lender = 0;

  // Whether a press on it leaves focus where it is.
  bool aside() const { return keyless || quiet; }

  // The part of the frame that is shown.
  Rectangle shown() const { return within.empty() ? Rectangle(frame) : frame.meet(within); }
};

// One pointer, one keyboard, one focus.
//
// One per program, since there is one of each device and one screen, like the terminal's Input. It
// owns the pointer and cursor positions: drivers report raw device data, and converting motion into
// a position needs the screen size, which only this class knows.
//
// The pointer is where input acts, and the cursor where a mouse put it. They are the same point
// until a finger moves the pointer, leaving the cursor where it was. The next report from a mouse
// that moves, presses or starts a scroll takes the pointer back to the cursor. While one kind of
// device holds a button, the pointer stays its own: the other's motion moves only the cursor, and
// its presses reach no one until they are released.
//
// There are two focuses. Keyboard focus follows clicks: pressing anywhere on a window focuses it
// until another window is pressed or it goes away. Pointer focus follows the pointer. A pointer
// crossing a window is not a user choosing it, so the two are kept separate.
class Seat {
public:
  // How far a held caption must move, in logical units, before it is a drag rather than a press.
  static constexpr uint32_t kDragThreshold = 4;

  // The screen size in output pixels, and its density. The cursor is kept within the screen; the
  // scale determines border widths for hit-testing.
  void attach(uint32_t width, uint32_t height, uint32_t scale);

  // Every output's area in pixels of one space, the first the screen attach() sized, at the origin,
  // and the others beside it. The cursor is kept within them: moved past where two meet, it
  // crosses, and elsewhere it stops at the edge, going to the nearest point of any. An absolute
  // device maps onto the first unless axes() names another area. With none, the first alone.
  void extend(std::vector<Rectangle> areas);

  // The pointer device's coordinate system. An absolute device's range is scaled to `onto`, an
  // area in the pixels extend() uses, or when that is empty, to the first output; a relative device
  // moves the cursor by its reported deltas and has no range.
  void axes(bool absolute, uint32_t width, uint32_t height, Rectangle onto = {});
  bool absolute() const { return absolute_; }

  // The windows, bottom to top. Called after every layout; it can change which window is focused or
  // under the pointer, so it produces deliveries.
  //
  // A focused window that is no longer placed passes focus to `successor` if that is placed, and
  // otherwise to the newest remaining window whose frame meets `within`, or anywhere when that is
  // empty, or to none. The caller names the window that took its place, such as the tab shown after
  // the focused one closed, and the output a person is working on, so focus does not jump to
  // another.
  void place(std::vector<Placement> windows, std::vector<Delivery> &into, uint32_t successor = 0,
             const Rectangle &within = {});

  // One pointer report, as drivers/pointer.capnp describes it. `motion` is none, absolute or
  // relative, matching the wire enum.
  //
  // The return value is the report's effect on a frame, and `into` its effect on clients. A report
  // affects one or the other, never both, since a window's chrome is not part of the client.
  //
  // Scrolling is in a phase of a touchpad's gesture, or a wheel's, which has none. A phase that
  // ends a scroll carries no distance and is delivered all the same. A gesture's scrolling goes to
  // the window it began over until its momentum ends, wherever the pointer goes meanwhile, and
  // whichever kind of device has it.
  Gesture pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                  int32_t scrollVertical, int32_t scrollHorizontal, std::vector<Delivery> &into,
                  ScrollPhase scrollPhase = ScrollPhase::kWheel,
                  PointerSource source = PointerSource::kMouse);

  // One key and the text it types, delivered to the focused window, or dropped if none is focused.
  void key(uint16_t code, uint8_t action, std::string_view text, std::vector<Delivery> &into);

  // Focuses a window, as when one is created. A press does the same thing implicitly; this is for
  // windows no one has clicked yet.
  void focusOn(uint32_t window, std::vector<Delivery> &into);

  // Exclusive relative input for a placed, focused window without a modal dialog. Transitions
  // are delivered on the input queue; cursor position stays frozen during ownership.
  bool setRelativePointer(uint32_t window, bool enabled, std::vector<Delivery> &into);
  // Emergency release blocks recapture until a content click or a focus change.
  void releasePointer(std::vector<Delivery> &into);
  uint32_t relativeOwner() const { return relativeOwner_; }

  // Every key, Super and the compositor's shortcuts included, for a placed, focused window without
  // a modal dialog; see Shortcuts. Ends, and is blocked, as relative pointer capture is.
  bool setKeyboardCapture(uint32_t window, bool enabled, std::vector<Delivery> &into);
  void releaseKeyboard(std::vector<Delivery> &into);
  uint32_t keyboardOwner() const { return keyboardOwner_; }

  // Keeps the pointer from every window, as while a person draws a screenshot's selection: the
  // content under it hears it leave, and until it is let go the cursor moves with nothing under it,
  // so a press reaches no window and moves no focus. A button held as it is let go is not released
  // to anyone. False, changing nothing, while a button is held, a drag is under way or a window has
  // captured the pointer.
  bool withholdPointer(std::vector<Delivery> &into);
  void returnPointer(std::vector<Delivery> &into);

  // The pointer position in output pixels, and the kind of device that put it there.
  int32_t x() const { return x_; }
  int32_t y() const { return y_; }
  PointerSource source() const { return source_; }

  // The cursor position in output pixels: the pointer's while a mouse has it.
  int32_t cursorX() const { return cursorX_; }
  int32_t cursorY() const { return cursorY_; }

  // Whether a mouse has reported a position yet. No cursor is drawn before then, since the position
  // would be a guess.
  bool placed() const { return cursorPlaced_; }

  // The focused window, and the window whose content is under the pointer. Zero means none.
  uint32_t focus() const { return focus_; }
  uint32_t over() const { return over_; }

  // The window the focused one borrowed the keyboard from (Placement::lender), or zero.
  uint32_t lender() const { return lender_; }

  // The window whose caption is active: the window the focused popup's chain belongs to, as far up
  // as its owners are placed, or the focus itself; and while the focus borrows the keyboard, the
  // same of the window it borrowed it from. Dialogs activate their own caption; popup ownership
  // does not propagate through modality.
  uint32_t active() const;

  // The window whose frame is under the pointer, which includes its caption even though the client
  // draws nothing there.
  uint32_t under() const { return pointing_.window; }

  // The current frame state. Callers redraw when it changes rather than on every report, so a
  // pointer crossing a caption does not repaint it.
  const Pointing &pointing() const { return pointing_; }

  // The part of under()'s frame the pointer is on, which determines the cursor. While a button is
  // held it is the part the press grabbed, wherever the pointer has moved: a dragged edge keeps its
  // resize arrow, and a drag starting in content keeps the client's cursor.
  Part part() const;

  // The window whose frame is under the cursor, and the part of it there: under() and part() while
  // a mouse has the pointer.
  uint32_t underCursor() const;
  Part partUnderCursor() const;

  // The tab whose caption a mouse's pointer is on, other than its buttons, with nothing held: its
  // window, which need not be the one its stack shows, and the tab's area in output pixels. No
  // window for none.
  struct Captioned {
    uint32_t window = 0;
    Rectangle tab;
  };
  Captioned captioned() const;

  // The window whose caption or tab is being dragged, once it has moved far enough to be a drag
  // and until it is dropped or leaves the screen, or zero.
  uint32_t dragged() const;

  // Drag and drop between windows' content. `window`, holding the left button it pressed in its
  // content, starts carrying what it offers: `actions`, window/drag.h's bits, and the `formats`
  // its items are in. Its grab ends and it hears the pointer leave, and from then until the release
  // the content under the pointer, the source's own included, hears kDragEnter, kDragMotion and
  // kDragLeave rather than the pointer's motion and buttons, offered the actions Shift and Control
  // leave (window::narrowDrag). A window with a dialog over it is not a target. The target answers
  // with acceptDrag. The release drops on the target if it took one of the actions, which hears
  // kDrop, and the source hears kDragEnded with the action, or none. Scrolling still reaches the
  // content under the pointer. False, changing nothing, for a window not holding such a press, or
  // while a drag or relative capture is under way. See services/windows.md, Drag and drop.
  bool startDrag(uint32_t window, uint8_t actions, std::vector<std::string> formats,
                 std::vector<Delivery> &into);
  // Whether startDrag would accept `window`, given some action to offer.
  bool canDrag(uint32_t window) const {
    return window && !drag_.source && !relativeOwner_ && grabbed_ == window &&
           grab_ == Part::kContent;
  }

  // The target's answer for where the drag is: one of the actions it was last offered, or none.
  // False for a window that is not the target, or an action it was not offered.
  bool acceptDrag(uint32_t window, uint8_t action);

  // Shift and Control as they now are, which narrow what a drag offers; a target offered something
  // else hears kDragMotion where the drag is, and must answer again.
  void dragModifiers(bool shift, bool control, std::vector<Delivery> &into);

  // Ends a drag without dropping, as Escape or its source going does: the target hears it leave
  // and the source that it ended with none. Nothing without a drag.
  void cancelDrag(std::vector<Delivery> &into);

  // The window a drag came from, or zero while there is none; the content it is over, if that is a
  // target; and the action that target last chose there, which the release would take.
  uint32_t dragSource() const { return drag_.source; }
  uint32_t dragTarget() const { return drag_.target; }
  uint8_t dragAction() const { return drag_.accepted; }

private:
  // The window whose frame contains a point, or zero, as it is everywhere while the pointer is
  // withheld. Searches topmost first.
  uint32_t windowAt(int32_t x, int32_t y) const;

  // The window whose content contains a point, the only window that can deliver events to its
  // client. A point on a caption is over a window but inside no content.
  uint32_t insideOf(int32_t x, int32_t y) const;

  const Placement *placementOf(uint32_t window) const;

  // Whether `window` is a popup of `owner`'s, or a popup of one of its popups, by the placements.
  bool ownsPopup(uint32_t owner, uint32_t window) const;

  // The frame part containing a point, and the index of the tab it is in. An undecorated window is
  // all content.
  Part partAt(uint32_t window, int32_t x, int32_t y, uint32_t *tab = nullptr) const;

  // Updates the chrome part under the pointer. Not called while a button is held: a grab keeps both
  // the window and hover state fixed, since a drag belongs to where it started.
  void repoint();

  // Gives an event the pointer's position in a window's logical units, which the window measures
  // itself in, and how many pixels past it the pointer is. Damage is in pixels because it describes
  // memory; this describes a position in the layout.
  void localTo(const Placement &placement, Event &event) const;

  void enter(uint32_t window, std::vector<Delivery> &into);
  void leave(std::vector<Delivery> &into);
  void refocus(uint32_t window, std::vector<Delivery> &into);

  // Follows a drag to the content under the pointer, telling the target it left and the next that
  // it came, or the target where it moved when `moved`.
  void retarget(bool moved, std::vector<Delivery> &into);
  // The end of a drag, dropped with `action` or ended with none.
  void endDrag(uint8_t action, std::vector<Delivery> &into);

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  bool absolute_ = false;
  uint32_t axisWidth_ = 0;
  uint32_t axisHeight_ = 0;
  Rectangle onto_;

  int32_t x_ = 0;
  int32_t y_ = 0;
  std::vector<Rectangle> areas_;
  bool placed_ = false;
  PointerSource source_ = PointerSource::kMouse;

  // Where a mouse last put the pointer.
  int32_t cursorX_ = 0;
  int32_t cursorY_ = 0;
  bool cursorPlaced_ = false;

  // The point of the outputs nearest `x`, `y`, into `intoX` and `intoY`.
  void confine(int64_t x, int64_t y, int32_t &intoX, int32_t &intoY) const;

  // Moves a position, `atX` and `atY`, as a report's motion says. False for motion that cannot be
  // placed, such as an absolute report with no axes.
  bool move(uint8_t motion, int32_t x, int32_t y, int32_t &atX, int32_t &atY) const;

  std::vector<Placement> windows_;
  uint32_t focus_ = 0;
  uint32_t lender_ = 0;
  // The keys the focused window heard pressed and not yet let go of.
  std::vector<uint16_t> held_;
  uint32_t relativeOwner_ = 0;
  uint32_t blockedCapture_ = 0;
  uint32_t keyboardOwner_ = 0;
  uint32_t blockedKeyboard_ = 0;

  // The buttons each kind of device holds, by PointerSource, and those of them whose release
  // reaches no one.
  struct Buttons {
    uint32_t held = 0;
    uint32_t suppressed = 0;
  };
  std::array<Buttons, 2> buttons_;
  Buttons &buttonsOf(PointerSource source) { return buttons_[static_cast<size_t>(source)]; }
  // Whether any device holds a button.
  bool holding() const;
  // Every held button's release reaches no one.
  void suppressHeld();
  bool withheld_ = false;
  uint32_t over_ = 0;
  Pointing pointing_;

  // The window a touchpad's scroll began over, which hears the rest of its gesture.
  uint32_t scrolling_ = 0;

  // Border widths and button positions, which follow the output scale.
  Frame chrome_{kUnitScale};

  // A held button locks the pointer to the window and part it went down on, so a drag leaving the
  // window remains that window's drag. This is all an edge resize needs, since the pointer is
  // outside the window for most of one.
  uint32_t grabbed_ = 0;
  Part grab_ = Part::kNone;

  // Whether a held caption has moved far enough to be a drag. Its threshold follows the scale.
  bool dragging_ = false;
  uint32_t threshold_ = kDragThreshold;
  uint32_t grabTab_ = 0;
  uint32_t grabTabs_ = 1;
  bool grabDialog_ = false;
  std::vector<uint32_t> grabWindows_;
  int32_t grabX_ = 0;
  int32_t grabY_ = 0;
  Bounds grabFrame_;

  // A drag of content: the window it came from (zero for none), what it offers and holds, what the
  // keys leave of that, the content under the pointer that hears it, and that window's answer.
  struct Drag {
    uint32_t source = 0;
    uint8_t offered = 0;
    uint8_t actions = 0;
    std::vector<std::string> formats;
    uint32_t target = 0;
    uint8_t accepted = 0;
  };
  Drag drag_;
  bool shift_ = false;
  bool control_ = false;
};
} // namespace desktop::compositor
