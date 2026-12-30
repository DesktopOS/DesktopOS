/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Input routing tests
 *   Desktop Core Program
 **********************************************************/
#include "popup.h"
#include "seat.h"

#include <icons/cursors.h>
#include <window/drag.h>

#include <algorithm>
#include <stdio.h>
#include <vector>

// Event routing and coordinates are rules, so they are tested on the build machine, as
// services/terminal/input.cpp is.
namespace {

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void checkValue(const char *what, long got, long wanted) {
  if (got != wanted) {
    printf("%s: expected %ld, got %ld\n", what, wanted, got);
    ++failures;
  }
}

using desktop::compositor::Delivery;
using desktop::compositor::Input;

const char *nameOf(Input kind) {
  switch (kind) {
  case Input::kKey:
    return "key";
  case Input::kMotion:
    return "motion";
  case Input::kButton:
    return "button";
  case Input::kScroll:
    return "scroll";
  case Input::kEnter:
    return "enter";
  case Input::kLeave:
    return "leave";
  case Input::kFocused:
    return "focused";
  case Input::kUnfocused:
    return "unfocused";
  case Input::kReset:
    return "reset";
  case Input::kClose:
    return "close";
  case Input::kRelativeMotion:
    return "relativeMotion";
  case Input::kCaptureChanged:
    return "captureChanged";
  case Input::kKeyboardCaptureChanged:
    return "keyboardCaptureChanged";
  case Input::kCopy:
    return "copy";
  case Input::kCut:
    return "cut";
  case Input::kPaste:
    return "paste";
  case Input::kSelectAll:
    return "selectAll";
  case Input::kPlumb:
    return "plumb";
  case Input::kLauncher:
    return "launcher";
  case Input::kMenu:
    return "menu";
  case Input::kSettings:
    return "settings";
  case Input::kShown:
    return "shown";
  case Input::kHidden:
    return "hidden";
  case Input::kDragEnter:
    return "dragEnter";
  case Input::kDragMotion:
    return "dragMotion";
  case Input::kDragLeave:
    return "dragLeave";
  case Input::kDrop:
    return "drop";
  case Input::kDragEnded:
    return "dragEnded";
  case Input::kCommand:
    return "command";
  case Input::kGuide:
    return "guide";
  case Input::kGuideEnd:
    return "guideEnd";
  case Input::kHints:
    return "hints";
  case Input::kClipboardChanged:
    return "clipboardChanged";
  case Input::kClipboard:
    return "clipboard";
  case Input::kScreenshotScreen:
    return "screenshotScreen";
  case Input::kScreenshotWindow:
    return "screenshotWindow";
  case Input::kScreenshotSelection:
    return "screenshotSelection";
  case Input::kChord:
    return "chord";
  case Input::kStatusSeen:
    return "statusSeen";
  case Input::kStatusChosen:
    return "statusChosen";
  case Input::kStatusAction:
    return "statusAction";
  case Input::kStatus:
    return "status";
  case Input::kText:
    return "text";
  case Input::kEmoji:
    return "emoji";
  }

  return "?";
}

void checkDelivery(const char *what, const std::vector<Delivery> &got, size_t index,
                   uint32_t window, Input kind) {
  if (index >= got.size()) {
    printf("%s: expected a %s for window %u, and there were only %zu\n", what, nameOf(kind), window,
           got.size());
    ++failures;
    return;
  }

  if (got[index].window != window || got[index].event.kind != kind) {
    printf("%s: expected %s to window %u, got %s to window %u\n", what, nameOf(kind), window,
           nameOf(got[index].event.kind), got[index].window);
    ++failures;
  }
}

// In drivers/pointer.capnp's declaration order.
constexpr uint8_t kNone = 0;
constexpr uint8_t kAbsolute = 1;
constexpr uint8_t kRelative = 2;
constexpr uint16_t kLeft = 1;
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

} // namespace

int main() {
  {
    using desktop::compositor::popupArea;
    desktop::compositor::Rectangle screen{0, 0, 400, 300};
    auto below = popupArea(screen, 20, 30, 22, 100, 80);
    check("popup prefers below the anchor",
          below == desktop::compositor::Rectangle{20, 52, 100, 80});
    auto above = popupArea(screen, 390, 270, 22, 100, 80);
    check("popup flips above and holds horizontally",
          above == desktop::compositor::Rectangle{300, 190, 100, 80});
    auto constrained = popupArea(screen, 20, 140, 22, 500, 250);
    check("popup uses the larger side and shrinks",
          constrained == desktop::compositor::Rectangle{0, 0, 400, 140});
    auto filling = popupArea(screen, -20, 0, 300, 500, 400);
    check("screen-sized anchors still grant a bounded popup", filling == screen);
  }
  {
    using desktop::compositor::besideArea;
    using desktop::compositor::Rectangle;
    Rectangle screen{0, 0, 400, 300};
    check("a submenu opens right of its item, level with its top",
          besideArea(screen, 100, 40, 120, 100, 80) == Rectangle{220, 40, 100, 80});
    check("one with no room on the right opens on the left",
          besideArea(screen, 250, 40, 120, 100, 80) == Rectangle{150, 40, 100, 80});
    check("one preferring the left opens there when it fits",
          besideArea(screen, 150, 40, 120, 100, 80, true) == Rectangle{50, 40, 100, 80});
    check("and on the right when it does not",
          besideArea(screen, 50, 40, 120, 100, 80, true) == Rectangle{170, 40, 100, 80});
    check("a submenu near the bottom moves up to stay on screen",
          besideArea(screen, 100, 260, 120, 100, 80) == Rectangle{220, 220, 100, 80});
    check("with room on neither side it takes the larger and shrinks",
          besideArea(screen, 100, 0, 220, 150, 400) == Rectangle{0, 0, 100, 300});
  }
  {
    using desktop::compositor::hudArea;
    using desktop::compositor::HudPlace;
    using desktop::compositor::Rectangle;
    Rectangle screen{0, 0, 1000, 600};
    check("the launcher is centered a fifth of the way down",
          hudArea(screen, 29, HudPlace::kLauncher, 500, 300) == Rectangle{250, 120, 500, 300});
    check("the launcher keeps its top as it grows",
          hudArea(screen, 29, HudPlace::kLauncher, 500, 400) == Rectangle{250, 120, 500, 400});
    check("the launcher stays below a tall panel",
          hudArea(screen, 200, HudPlace::kLauncher, 500, 100) == Rectangle{250, 208, 500, 100});
    check("a launcher too tall keeps its top and is shortened",
          hudArea(screen, 29, HudPlace::kLauncher, 500, 550) == Rectangle{250, 120, 500, 472});
    check("a launcher with too little room below moves up, then shrinks",
          hudArea(screen, 400, HudPlace::kLauncher, 500, 550) == Rectangle{250, 50, 500, 550} &&
              hudArea(screen, 400, HudPlace::kLauncher, 1200, 900) == screen);
    check("a notification is under the panel at the right",
          hudArea(screen, 29, HudPlace::kNotification, 200, 60) == Rectangle{792, 37, 200, 60});
    check("a notification rises to the top without the panel",
          hudArea(screen, 0, HudPlace::kNotification, 200, 60) == Rectangle{792, 8, 200, 60});
    check("a toast is where a notification is",
          hudArea(screen, 29, HudPlace::kToast, 200, 60) == Rectangle{792, 37, 200, 60});

    using desktop::compositor::caretArea;
    check("a surface beside a caret is a gap below it",
          caretArea(screen, 29, {300, 100, 1, 16}, 400, 300) == Rectangle{300, 120, 400, 300});
    check("and above it where below has no room, and held inside the output",
          caretArea(screen, 29, {900, 500, 1, 16}, 400, 300) == Rectangle{600, 196, 400, 300});
    check("with room on neither side it takes the larger, below the panel",
          caretArea(screen, 29, {300, 400, 1, 16}, 400, 550) == Rectangle{300, 29, 400, 367});
    check("without a caret in view it goes where the launcher does",
          caretArea(screen, 29, {}, 500, 300) == Rectangle{250, 120, 500, 300} &&
              caretArea(screen, 29, {1200, 100, 1, 16}, 500, 300) == Rectangle{250, 120, 500, 300});
  }

  using desktop::compositor::Placement;
  using desktop::compositor::Rectangle;
  using desktop::compositor::Seat;

  // A surface that types into a window borrows its keyboard: the window lets go of its keys and
  // hears nothing of the focus, going or coming back, unless another window takes it.
  {
    Seat seat;
    seat.attach(400, 300, 120);
    std::vector<Delivery> out;
    Placement typed{1, {0, 0, 200, 300}, {0, 0, 200, 300}, 120};
    Placement other{2, {200, 0, 200, 300}, {200, 0, 200, 300}, 120};
    Placement borrower{3, {50, 50, 100, 100}, {50, 50, 100, 100}, 120};
    borrower.lender = 1;
    seat.place({typed, other}, out, 1);
    seat.key(29, kPress, "", out);
    seat.key(30, kPress, "a", out);
    seat.key(30, kRelease, "", out);
    out.clear();
    seat.place({typed, other, borrower}, out);
    seat.focusOn(3, out);
    check("the lender lets go of the key it holds, and the borrower is focused", out.size() == 2);
    checkDelivery("a key is let go", out, 0, 1, Input::kKey);
    checkDelivery("the borrower is focused", out, 1, 3, Input::kFocused);
    check("it is the key held",
          !out.empty() && out[0].event.code == 29 && out[0].event.action == kRelease);
    check("the lender's caption stays active",
          seat.focus() == 3 && seat.lender() == 1 && seat.active() == 1);
    out.clear();
    seat.key(31, kPress, "s", out);
    check("keys go to the borrower alone", out.size() == 1 && out[0].window == 3);
    out.clear();
    seat.place({typed, other}, out, 1);
    check("the lender gets the keyboard back without hearing it",
          out.size() == 1 && seat.focus() == 1 && seat.lender() == 0);
    checkDelivery("the borrower loses it", out, 0, 3, Input::kUnfocused);
    out.clear();
    seat.place({typed, other, borrower}, out);
    seat.focusOn(3, out);
    out.clear();
    seat.focusOn(2, out);
    check("another window taking it tells both", out.size() == 3 && seat.lender() == 0);
    checkDelivery("the borrower hears it", out, 0, 3, Input::kUnfocused);
    checkDelivery("and the lender", out, 1, 1, Input::kUnfocused);
    checkDelivery("before the other window", out, 2, 2, Input::kFocused);
    out.clear();
    seat.focusOn(3, out);
    check("one that is not its lender hears it lost the focus",
          seat.lender() == 0 && out.size() == 2);
    checkDelivery("as any window does", out, 0, 2, Input::kUnfocused);
  }

  // Popup keyboard focus keeps its owner's caption active, including a dialog owner.
  {
    Seat seat;
    seat.attach(400, 300, 120);
    std::vector<Delivery> out;
    Placement owner{1, {0, 0, 200, 300}, {0, 0, 200, 300}, 120};
    Placement other{2, {200, 0, 200, 300}, {200, 0, 200, 300}, 120};
    Placement popup{3, {20, 40, 100, 80}, {20, 40, 100, 80}, 120, {}, 0, 1};
    checkValue("an empty seat has no active caption", seat.active(), 0);
    seat.place({owner, other, popup}, out);
    seat.focusOn(3, out);
    checkValue("the popup receives keyboard focus", seat.focus(), 3);
    checkValue("the popup owner's caption stays active", seat.active(), 1);
    out.clear();
    seat.key(7, kPress, "g", out);
    checkValue("popup focus sends one key delivery", static_cast<long>(out.size()), 1);
    checkDelivery("keys still reach the popup", out, 0, 3, Input::kKey);
    checkValue("with the text they type", static_cast<long>(out[0].event.text == "g"), 1);
    seat.focusOn(2, out);
    checkValue("another focused window activates its own caption", seat.active(), 2);
    seat.focusOn(3, out);
    seat.place({owner, other}, out, 1);
    checkValue("closing the popup restores owner keyboard focus", seat.focus(), 1);
    checkValue("closing the popup keeps the owner caption active", seat.active(), 1);

    owner.modal = 2;
    popup.popupOwner = 2;
    seat.place({owner, other, popup}, out);
    seat.focusOn(3, out);
    checkValue("a dialog's popup activates the dialog, not its modal parent", seat.active(), 2);
    popup.popupOwner = 0;
    seat.place({owner, other, popup}, out);
    checkValue("an independent overlay activates only itself", seat.active(), 3);

    // A popup's own popup, as a submenu, keeps the caption of the window the chain belongs to.
    owner.modal = 0;
    popup.popupOwner = 1;
    Placement nested{4, {120, 40, 100, 80}, {120, 40, 100, 80}, 120, {}, 0, 3};
    seat.place({owner, other, popup, nested}, out);
    seat.focusOn(4, out);
    checkValue("a nested popup keeps the first owner's caption active", seat.active(), 1);
    seat.place({owner, other, nested}, out);
    checkValue("an unplaced popup between ends the chain there", seat.active(), 4);
  }

  // Focus taken from a window that went goes to the newest window within the area given, or to
  // none, rather than to a window elsewhere.
  {
    Seat seat;
    seat.attach(400, 300, 120);
    std::vector<Delivery> out;
    Placement here{1, {0, 0, 400, 300}, {0, 0, 400, 300}, 120};
    Placement there{2, {400, 0, 400, 300}, {400, 0, 400, 300}, 120};
    Placement going{3, {400, 0, 200, 300}, {400, 0, 200, 300}, 120};
    seat.place({here, there, going}, out);
    seat.focusOn(3, out);
    seat.place({here, there}, out, 0, {0, 0, 400, 300});
    checkValue("focus stays within the area", seat.focus(), 1);
    seat.place({here, there}, out);
    seat.focusOn(1, out);
    seat.place({there}, out, 0, {0, 0, 400, 300});
    checkValue("with none there, none has it", seat.focus(), 0);
    seat.place({there}, out);
    checkValue("with no area, the newest anywhere does", seat.focus(), 2);
    Placement bar{4, {0, 0, 400, 30}, {0, 0, 400, 30}, 120};
    bar.panel = true;
    seat.place({here, going, bar}, out);
    seat.focusOn(3, out);
    seat.place({here, bar}, out);
    checkValue("the panel does not, though it is newer", seat.focus(), 1);
    seat.place({bar}, out);
    checkValue("unless there is nothing else", seat.focus(), 4);
  }

  // Keyboard capture: only the focused window, ended by focus moving, and after an emergency
  // release only regained by a left press in its content.
  {
    Seat seat;
    seat.attach(400, 300, 120);
    seat.axes(true, 400, 300);
    std::vector<Delivery> out;
    Placement left{1, {0, 0, 200, 300}, {0, 0, 200, 300}, 120};
    Placement right{2, {200, 0, 200, 300}, {200, 0, 200, 300}, 120};
    seat.place({left, right}, out);
    seat.focusOn(1, out);
    out.clear();
    check("an unfocused window cannot capture the keyboard",
          !seat.setKeyboardCapture(2, true, out));
    check("the focused window can", seat.setKeyboardCapture(1, true, out));
    checkValue("and owns it", seat.keyboardOwner(), 1);
    checkDelivery("capture is reported", out, 0, 1, Input::kKeyboardCaptureChanged);
    check("as captured", !out.empty() && out[0].event.captured);
    out.clear();
    seat.focusOn(2, out);
    checkValue("focus moving ends capture", seat.keyboardOwner(), 0);
    checkDelivery("the end is reported first", out, 0, 1, Input::kKeyboardCaptureChanged);
    checkDelivery("then the focus loss", out, 1, 1, Input::kUnfocused);

    seat.focusOn(1, out);
    seat.setKeyboardCapture(1, true, out);
    seat.releaseKeyboard(out);
    checkValue("an emergency release ends capture", seat.keyboardOwner(), 0);
    check("and blocks it", !seat.setKeyboardCapture(1, true, out));
    seat.pointer(kAbsolute, 30, 10, kLeft, kPress, 0, 0, out);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("until a press in its content", seat.setKeyboardCapture(1, true, out));
    seat.releaseKeyboard(out);
    seat.focusOn(2, out);
    seat.focusOn(1, out);
    check("or focus moving away and back", seat.setKeyboardCapture(1, true, out));

    left.modal = 3;
    out.clear();
    seat.place({left, right}, out);
    checkValue("a modal dialog ends capture", seat.keyboardOwner(), 0);
  }

  // Dismissing owner presses are identified before the popup loses focus.
  {
    Seat seat;
    seat.attach(400, 300, 120);
    seat.axes(true, 400, 300);
    std::vector<Delivery> out;
    Placement owner{1, {0, 0, 200, 300}, {0, 0, 200, 300}, 120};
    Placement other{2, {200, 0, 200, 300}, {200, 0, 200, 300}, 120};
    Placement popup{3, {20, 40, 100, 80}, {20, 40, 100, 80}, 120, {}, 0, 1};
    seat.place({owner, other, popup}, out);
    for (auto target : {1u, 2u, 3u}) {
      seat.focusOn(3, out);
      out.clear();
      int32_t x = target == 2 ? 250 : 30;
      int32_t y = target == 3 ? 60 : 10;
      seat.pointer(kAbsolute, x, y, kLeft, kPress, 0, 0, out);
      check("only an owner content press marks popup dismissal",
            !out.empty() && out.back().window == target &&
                out.back().event.kind == Input::kButton &&
                out.back().event.dismissedPopup == (target == 1));
      out.clear();
      seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
      check("the release does not repeat popup dismissal",
            !out.empty() && out.back().event.kind == Input::kButton &&
                !out.back().event.dismissedPopup);
    }
    out.clear();
    seat.focusOn(1, out);
    seat.pointer(kAbsolute, 30, 10, kLeft, kPress, 0, 0, out);
    check("an ordinary owner press does not dismiss a popup", !out.back().event.dismissedPopup);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    // With a submenu focused, a press on the window the menu belongs to dismisses them, and one on
    // the menu, which leaves the submenu open, does not.
    Placement nested{4, {120, 40, 100, 80}, {120, 40, 100, 80}, 120, {}, 0, 3};
    seat.place({owner, other, popup, nested}, out);
    for (auto target : {1u, 3u}) {
      seat.focusOn(4, out);
      out.clear();
      seat.pointer(kAbsolute, 30, target == 3 ? 60 : 10, kLeft, kPress, 0, 0, out);
      check("only a press on the window a submenu's chain belongs to marks its dismissal",
            !out.empty() && out.back().window == target &&
                out.back().event.dismissedPopup == (target == 1));
      seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    }
  }

  // A press on a caption icon asks its window for its menu on the press, says whether it closed
  // that window's popup, and in a stack shows the tab whose icon it was.
  {
    Seat seat;
    seat.attach(400, 300, 120);
    seat.axes(true, 400, 300);
    std::vector<Delivery> out;
    Placement owner{1, {0, 0, 200, 300}, {3, 23, 194, 274}, 120, {1, 2}};
    Placement popup{3, {20, 60, 100, 80}, {20, 60, 100, 80}, 120, {}, 0, 1};
    seat.place({owner, popup}, out);
    seat.focusOn(1, out);
    auto gesture = seat.pointer(kAbsolute, 8, 12, kLeft, kPress, 0, 0, out);
    check("a press on the icon asks for the menu",
          gesture.menu && gesture.window == 1 && !gesture.dismissedPopup && !gesture.selected);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("and its release asks nothing", !gesture.menu);

    seat.focusOn(3, out);
    gesture = seat.pointer(kAbsolute, 8, 12, kLeft, kPress, 0, 0, out);
    check("one that takes focus from the window's popup says so",
          gesture.menu && gesture.window == 1 && gesture.dismissedPopup);
    checkValue("and focuses the window", seat.focus(), 1);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    gesture = seat.pointer(kAbsolute, 3 + 97 + 5, 12, kLeft, kPress, 0, 0, out);
    check("another tab's icon asks that tab's window",
          gesture.menu && gesture.window == 2 && gesture.selected == 2);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
  }

  // An absolute device's range is scaled onto the screen, and the cursor is kept inside it.
  {
    Seat seat;
    seat.attach(2560, 1920, 120);
    seat.axes(true, 32768, 32768);
    std::vector<Delivery> out;

    check("nothing has said where the pointer is", !seat.placed());

    seat.pointer(kAbsolute, 16384, 16384, 0, 0, 0, 0, out);
    check("and then something has", seat.placed());
    checkValue("the middle of the range is the middle of the screen", seat.x(), 1280);
    checkValue("in both axes", seat.y(), 960);

    seat.pointer(kAbsolute, 0, 0, 0, 0, 0, 0, out);
    checkValue("the start of the range", seat.x(), 0);
    checkValue("in both axes", seat.y(), 0);

    seat.pointer(kAbsolute, 32767, 32767, 0, 0, 0, 0, out);
    checkValue("the end of it is the last pixel", seat.x(), 2559);
    checkValue("in both axes", seat.y(), 1919);

    // A device reporting past its range is clamped.
    seat.pointer(kAbsolute, 100000, 100000, 0, 0, 0, 0, out);
    checkValue("past the end of the range", seat.x(), 2559);
    checkValue("in both axes", seat.y(), 1919);
  }

  // A relative device moves the cursor by its deltas and stops at the edges.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    seat.axes(false, 0, 0);
    std::vector<Delivery> out;

    seat.pointer(kRelative, 10, 20, 0, 0, 0, 0, out);
    checkValue("a first movement", seat.x(), 10);
    checkValue("in both axes", seat.y(), 20);

    seat.pointer(kRelative, 5, -5, 0, 0, 0, 0, out);
    checkValue("and it accumulates", seat.x(), 15);
    checkValue("in both axes", seat.y(), 15);

    seat.pointer(kRelative, -1000, -1000, 0, 0, 0, 0, out);
    checkValue("off the top left", seat.x(), 0);
    checkValue("in both axes", seat.y(), 0);

    seat.pointer(kRelative, 1000, 1000, 0, 0, 0, 0, out);
    checkValue("off the bottom right", seat.x(), 99);
    checkValue("in both axes", seat.y(), 99);
  }

  // With a second output, shorter, beside the first: the cursor crosses where they meet and stops
  // at the edges they do not share.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    seat.axes(false, 0, 0);
    seat.extend({{0, 0, 100, 100}, {100, 0, 50, 40}});
    std::vector<Delivery> out;

    seat.pointer(kRelative, 90, 20, 0, 0, 0, 0, out);
    seat.pointer(kRelative, 30, 0, 0, 0, 0, 0, out);
    checkValue("the cursor crosses to the second output", seat.x(), 120);
    checkValue("at the same height", seat.y(), 20);

    seat.pointer(kRelative, 1000, 0, 0, 0, 0, 0, out);
    checkValue("and stops at its far edge", seat.x(), 149);

    seat.pointer(kRelative, -60, 50, 0, 0, 0, 0, out);
    checkValue("below the second output, it goes back to the first", seat.x(), 89);
    checkValue("at the height it moved to", seat.y(), 70);

    seat.pointer(kRelative, 30, 0, 0, 0, 0, 0, out);
    checkValue("and stops at the first's edge where the second does not reach", seat.x(), 99);
    checkValue("keeping its height", seat.y(), 70);

    seat.extend({{0, 0, 100, 100}});
    seat.pointer(kRelative, 0, -60, 0, 0, 0, 0, out);
    seat.pointer(kRelative, 30, 0, 0, 0, 0, 0, out);
    checkValue("with the second output gone, the cursor stops at the first's edge", seat.x(), 99);
  }

  // An absolute device maps onto the first output, or onto the area it is given, as a touchscreen
  // onto the display it covers.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    seat.extend({{0, 0, 100, 100}, {100, 0, 50, 40}});
    std::vector<Delivery> out;

    seat.axes(true, 1000, 1000);
    seat.pointer(kAbsolute, 500, 500, 0, 0, 0, 0, out);
    checkValue("an absolute device maps onto the first output", seat.x(), 50);
    checkValue("in both axes", seat.y(), 50);

    seat.axes(true, 1000, 1000, {100, 0, 50, 40});
    seat.pointer(kAbsolute, 500, 500, 0, 0, 0, 0, out);
    checkValue("or onto the area it is given", seat.x(), 125);
    checkValue("in both axes", seat.y(), 20);
    seat.pointer(kAbsolute, 1000, 1000, 0, 0, 0, 0, out);
    checkValue("its far edge is the area's", seat.x(), 149);
    checkValue("in both axes", seat.y(), 39);
  }

  // A window partly past its output's edges is found only on that output, where it is drawn: not on
  // the output beside it, even above that output's windows.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    seat.axes(false, 0, 0);
    seat.extend({{0, 0, 100, 100}, {100, 0, 50, 40}});
    std::vector<Delivery> out;

    Rectangle first{0, 0, 100, 100};
    Rectangle second{100, 0, 50, 40};
    Rectangle over{60, 10, 80, 60};
    Rectangle past{-50, 50, 100, 40};
    auto beside = Placement{2, second, second, 120};
    beside.within = second;
    auto across = Placement{1, over, over, 120};
    across.within = first;
    auto left = Placement{3, past, past, 120};
    left.within = first;
    seat.place({beside, across, left}, out);

    seat.pointer(kRelative, 80, 20, 0, 0, 0, 0, out);
    checkValue("on its own output the window is found", seat.under(), 1);
    seat.pointer(kRelative, 40, 0, 0, 0, 0, 0, out);
    checkValue("on the other, the window drawn there", seat.under(), 2);
    seat.pointer(kRelative, -110, 40, 0, 0, 0, 0, out);
    checkValue("a window partly past the left edge is found on the part left", seat.under(), 3);
  }

  // Keyboard focus is requested and then stays put.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    std::vector<Delivery> out;

    seat.place({}, out);
    checkValue("nobody is typed at when there is nobody", seat.focus(), 0);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    // The first window in an empty layout takes focus automatically, since windows on screen with
    // none focused would swallow every key.
    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}}, out);
    checkValue("the first window is typed at", seat.focus(), 1);
    checkValue("and is told", static_cast<long>(out.size()), 1);
    checkDelivery("the first window", out, 0, 1, Input::kFocused);

    // A second window arriving does not take it; re-laying out windows is not a user choosing one.
    out.clear();
    seat.place({Placement{1, {0, 0, 50, 100}, {0, 0, 50, 100}, 120},
                Placement{2, {50, 0, 50, 100}, {50, 0, 50, 100}, 120}},
               out);
    checkValue("a newer window does not take it", seat.focus(), 1);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    // Requesting it does, as when a window is created.
    seat.focusOn(2, out);
    checkValue("the window that was asked for has it", seat.focus(), 2);
    checkDelivery("the one that had it", out, 0, 1, Input::kUnfocused);
    checkDelivery("and the one that takes it", out, 1, 2, Input::kFocused);

    // A press with another button focuses a window too, as a secondary press opening a context
    // menu needs.
    seat.axes(true, 100, 100);
    out.clear();
    seat.pointer(kAbsolute, 10, 10, 2, kPress, 0, 0, out);
    seat.pointer(kAbsolute, 10, 10, 2, kRelease, 0, 0, out);
    checkValue("a secondary press focuses the window under it", seat.focus(), 1);
    seat.pointer(kAbsolute, 60, 10, 3, kPress, 0, 0, out);
    seat.pointer(kAbsolute, 60, 10, 3, kRelease, 0, 0, out);
    checkValue("and so does a middle press", seat.focus(), 2);

    // An unplaced window cannot receive keys.
    out.clear();
    seat.focusOn(3, out);
    checkValue("a window that is not here is not focused", seat.focus(), 2);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    // Keys go only to the focused window.
    seat.key(7, kPress, "g", out);
    checkValue("one key, one delivery", static_cast<long>(out.size()), 1);
    checkDelivery("to the focused window", out, 0, 2, Input::kKey);
    checkValue("carrying the key", out[0].event.code, 7);
    checkValue("and what it did", out[0].event.action, kPress);

    // When the focused window goes away, focus moves to the newest remaining one.
    out.clear();
    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}}, out);
    checkValue("losing the focused window passes it on", seat.focus(), 1);
    checkDelivery("and tells the one that takes it", out, 0, 2, Input::kUnfocused);
    checkDelivery("as well as the one that had it", out, 1, 1, Input::kFocused);

    out.clear();
    seat.place({}, out);
    checkValue("losing every window", seat.focus(), 0);
    checkDelivery("tells the one that had it", out, 0, 1, Input::kUnfocused);

    out.clear();
    seat.key(7, kPress, "g", out);
    checkValue("and a key with nobody to read it goes nowhere", static_cast<long>(out.size()), 0);
  }

  // Pressing anywhere on a window focuses it.
  {
    using desktop::compositor::Frame;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle left{0, 0, 500, 400};
    Rectangle right{500, 0, 500, 400};
    seat.place({Placement{1, left, chrome.content(left), 120},
                Placement{2, right, chrome.content(right), 120}},
               out);
    out.clear();

    checkValue("the newest window starts out typed at", seat.focus(), 2);

    // Inside the other window's content.
    auto content = chrome.content(left);
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), kLeft, kPress, 0, 0, out);
    checkValue("pressing a window makes it the one typed at", seat.focus(), 1);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    // Including its caption, which is chrome and reaches no client.
    out.clear();
    auto caption = chrome.captionOf(right);
    seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4),
                 static_cast<int32_t>(caption.y + 2), kLeft, kPress, 0, 0, out);
    checkValue("pressing its caption does too", seat.focus(), 2);
    checkDelivery("the window the pointer left is told so first", out, 0, 1, Input::kLeave);
    checkDelivery("then the one that had the keyboard", out, 1, 1, Input::kUnfocused);
    checkDelivery("and then the one that takes it", out, 2, 2, Input::kFocused);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    // Crossing a window does not focus it.
    out.clear();
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), 0, 0, 0, 0, out);
    checkValue("but pointing at one is not", seat.focus(), 2);
  }

  // Pointer focus follows the pointer, with separate enter and leave events.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    seat.axes(true, 100, 100);
    std::vector<Delivery> out;

    seat.place({Placement{1, {0, 0, 40, 40}, {0, 0, 40, 40}, 120},
                Placement{2, {60, 60, 40, 40}, {60, 60, 40, 40}, 120}},
               out);
    out.clear();

    seat.pointer(kAbsolute, 10, 10, 0, 0, 0, 0, out);
    checkValue("entering the first window", seat.over(), 1);
    checkDelivery("says so", out, 0, 1, Input::kEnter);
    checkDelivery("before it says where", out, 1, 1, Input::kMotion);
    checkValue("in the window's own units", out[1].event.x, 10);

    out.clear();
    seat.pointer(kAbsolute, 50, 50, 0, 0, 0, 0, out);
    checkValue("moving between them is over nothing", seat.over(), 0);
    checkDelivery("and the one it left is told", out, 0, 1, Input::kLeave);
    checkValue("with nothing else to say", static_cast<long>(out.size()), 1);

    out.clear();
    seat.pointer(kAbsolute, 70, 70, 0, 0, 0, 0, out);
    checkValue("and then it is over the other", seat.over(), 2);
    checkDelivery("which is told", out, 0, 2, Input::kEnter);
    checkValue("in its own coordinates", out[0].event.x, 10);
    checkValue("in both axes", out[0].event.y, 10);

    // A window disappearing from under the pointer produces a leave though nothing moved. It
    // arrives among the focus changes from the same call; what matters is that it arrives.
    out.clear();
    seat.place({Placement{1, {0, 0, 40, 40}, {0, 0, 40, 40}, 120}}, out);
    checkValue("the window under the pointer went", seat.over(), 0);

    auto told = false;
    for (const auto &delivery : out) {
      told = told || (delivery.event.kind == Input::kLeave && delivery.window == 2);
    }
    check("and it was told it lost the pointer", told);
  }

  // A scaled window receives positions in its own logical units, not screen pixels.
  {
    Seat seat;
    seat.attach(200, 200, 120);
    seat.axes(true, 200, 200);
    std::vector<Delivery> out;

    seat.place({Placement{1, {20, 40, 100, 100}, {20, 40, 100, 100}, 240}}, out);
    out.clear();

    seat.pointer(kAbsolute, 60, 80, 0, 0, 0, 0, out);
    checkDelivery("entering", out, 0, 1, Input::kEnter);
    checkValue("forty pixels in at 2.0 is twenty logical", out[0].event.x, 20);
    checkValue("and so is forty down", out[0].event.y, 20);
    checkValue("on the unit's first pixel", out[0].event.pastX, 0);

    // With the unit, which of its pixels, so a client can find the window's last one.
    out.clear();
    seat.pointer(kAbsolute, 119, 138, 0, 0, 0, 0, out);
    checkDelivery("moving to the right edge", out, 0, 1, Input::kMotion);
    checkValue("the last pixel is in the last unit", out[0].event.x, 49);
    checkValue("as its second pixel", out[0].event.pastX, 1);
    checkValue("the last but one down is in the last unit too", out[0].event.y, 49);
    checkValue("as its first", out[0].event.pastY, 0);

    // Every pixel comes back from its unit at a scale that does not divide one.
    seat.place({Placement{1, {20, 40, 100, 100}, {20, 40, 100, 100}, 200}}, out);
    auto exact = true;
    for (int32_t pixel = 0; pixel < 100; ++pixel) {
      out.clear();
      seat.pointer(kAbsolute, 20 + pixel, 40 + pixel, 0, 0, 0, 0, out);
      const auto &event = out.back().event;
      exact = exact && desktop::window::pixelsAt(event.x, 200) + event.pastX == pixel &&
              desktop::window::pixelsAt(event.y, 200) + event.pastY == pixel;
    }
    check("every pixel comes back at 1.67", exact);
  }

  // A button event before the pointer has reported a position has nowhere to go.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    seat.axes(true, 100, 100);
    std::vector<Delivery> out;

    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}}, out);
    out.clear();

    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    checkValue("a press with no position", static_cast<long>(out.size()), 0);

    seat.pointer(kAbsolute, 30, 30, kLeft, kPress, 0, 0, out);
    checkDelivery("once it has one, entering", out, 0, 1, Input::kEnter);
    checkDelivery("then where it moved", out, 1, 1, Input::kMotion);
    checkDelivery("then the press", out, 2, 1, Input::kButton);
    checkValue("which says which button", out[2].event.code, kLeft);
    checkValue("and carries the place it happened", out[2].event.x, 30);

    // A press without movement is one event, not two.
    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, 0, 0, 0, out);
    checkValue("a release where the pointer already was", static_cast<long>(out.size()), 1);
    checkDelivery("is the release alone", out, 0, 1, Input::kButton);

    out.clear();
    seat.pointer(kNone, 0, 0, 0, 0, -2, 0, out);
    checkValue("and a wheel is one too", static_cast<long>(out.size()), 1);
    checkDelivery("of its own kind", out, 0, 1, Input::kScroll);
    checkValue("carrying how far it turned", out[0].event.scrollVertical, -2);
  }

  // A touchpad's scroll stays with the window it began over, its ends included, though the pointer
  // moves to another meanwhile; the next one goes where the pointer is.
  {
    using desktop::compositor::ScrollPhase;
    Seat seat;
    seat.attach(100, 100, 120);
    seat.axes(true, 100, 100);
    std::vector<Delivery> out;
    seat.place({Placement{1, {0, 0, 50, 100}, {0, 0, 50, 100}, 120},
                Placement{2, {50, 0, 50, 100}, {50, 0, 50, 100}, 120}},
               out);
    seat.pointer(kAbsolute, 20, 20, 0, 0, 0, 0, out);
    out.clear();

    seat.pointer(kNone, 0, 0, 0, 0, 30, 0, out, ScrollPhase::kBegan);
    checkDelivery("a scroll begins where the pointer is", out, 0, 1, Input::kScroll);
    check("in its phase", out[0].event.scrollPhase == ScrollPhase::kBegan);
    seat.pointer(kNone, 0, 0, 0, 0, 0, 0, out, ScrollPhase::kEnded);
    checkDelivery("its end has no distance but is delivered", out, 1, 1, Input::kScroll);

    out.clear();
    seat.pointer(kAbsolute, 80, 20, 0, 0, 0, 0, out);
    out.clear();
    seat.pointer(kNone, 0, 0, 0, 0, 12, 0, out, ScrollPhase::kMomentum);
    checkDelivery("coasting stays with the window it began in", out, 0, 1, Input::kScroll);
    checkValue("at the pointer in that window's units", out[0].event.x, 80);
    seat.pointer(kNone, 0, 0, 0, 0, 0, 0, out, ScrollPhase::kMomentumEnded);
    checkDelivery("and so does the gesture's end", out, 1, 1, Input::kScroll);

    out.clear();
    seat.pointer(kNone, 0, 0, 0, 0, 0, 0, out, ScrollPhase::kMomentumEnded);
    checkDelivery("after which scrolling is the pointer's again", out, 0, 2, Input::kScroll);
  }

  // A decorated window presents two rectangles to the pointer: the frame decides which window is
  // under it, and only the content delivers events to the client.
  {
    using desktop::compositor::Frame;
    using desktop::compositor::Gesture;
    using desktop::compositor::Part;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle frame{100, 100, 400, 300};
    auto content = chrome.content(frame);
    seat.place({Placement{1, frame, content, 120}}, out);
    out.clear();

    // Over the caption, past its icon, is over the window but inside no content.
    auto caption = chrome.captionOf(frame);
    seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + caption.width / 2),
                 static_cast<int32_t>(caption.y + 2), 0, 0, 0, 0, out);
    checkValue("the caption is that window", seat.under(), 1);
    check("and the part of it the caption", seat.part() == Part::kCaption);
    checkValue("but the client is not being pointed at", seat.over(), 0);
    checkValue("and hears nothing about it", static_cast<long>(out.size()), 0);

    // Inside the content is both.
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), 0, 0, 0, 0, out);
    checkValue("inside is that window", seat.under(), 1);
    check("and the part of it the content", seat.part() == Part::kContent);
    checkValue("and the client is pointed at", seat.over(), 1);
    checkDelivery("which is told it was entered", out, 0, 1, Input::kEnter);
    checkValue("at its own origin plus ten", out[0].event.x, 10);

    // Partly past the left of the screen, the caption is still the caption rather than an edge.
    Rectangle past{-200, 100, 400, 300};
    seat.place({Placement{1, past, chrome.content(past), 120}}, out);
    auto strip = chrome.captionOf(past);
    seat.pointer(kAbsolute, 20, strip.y + 2, 0, 0, 0, 0, out);
    checkValue("a window partly past the left is under the pointer", seat.under(), 1);
    check("by its caption", seat.part() == Part::kCaption);
    seat.place({Placement{1, frame, content, 120}}, out);
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), 0, 0, 0, 0, out);

    // A press on the border reaches no client and grabs the pointer.
    out.clear();
    auto gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.right() - 1),
                                static_cast<int32_t>(frame.bottom() - 1), kLeft, kPress, 0, 0, out);
    checkValue("a press on a corner tells the client nothing about the press",
               static_cast<long>(out.size()), 1);
    checkDelivery("beyond that it lost the pointer", out, 0, 1, Input::kLeave);
    checkValue("and the gesture is that window's", gesture.window, 1);

    // Dragging that corner reports where its two edges have reached, and nothing about the others.
    // Where the window ends up is the layout's decision, not this class's.
    out.clear();
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.right() + 49),
                           static_cast<int32_t>(frame.bottom() + 29), 0, 0, 0, 0, out);
    check("a drag on a corner is a drag", gesture.dragged);
    check("on the corner it took hold of", gesture.grip == Part::kBottomRight);
    check("and the part is still that corner, wherever the pointer is",
          seat.part() == Part::kBottomRight);
    checkValue("the right edge has moved by fifty", gesture.x,
               static_cast<int32_t>(frame.right() + 50));
    checkValue("and the bottom by thirty", gesture.y, static_cast<int32_t>(frame.bottom() + 30));
    checkValue("and the client hears none of it", static_cast<long>(out.size()), 0);

    // The edge keeps the offset at which it was grabbed rather than jumping to the pointer: the
    // press was one pixel inside the corner, so the edge stays one pixel ahead.
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.x), static_cast<int32_t>(frame.y),
                           0, 0, 0, 0, out);
    checkValue("an edge dragged inwards carries its offset", gesture.x,
               static_cast<int32_t>(frame.x + 1));
    checkValue("in both directions", gesture.y, static_cast<int32_t>(frame.y + 1));

    // The grab holds until release, wherever the pointer goes.
    gesture = seat.pointer(kAbsolute, 0, 0, 0, 0, 0, 0, out);
    check("a drag off the window is still that window's", gesture.dragged);
    checkValue("and still that window", gesture.window, 1);

    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    gesture = seat.pointer(kAbsolute, 10, 10, 0, 0, 0, 0, out);
    check("and once it comes up the drag is over", !gesture.dragged);
    check("and off every window is no part", seat.part() == Part::kNone);
  }

  // The caption moves nothing (tiled windows cannot be moved), and its buttons are clicked.
  {
    using desktop::compositor::Frame;
    using desktop::compositor::Part;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle frame{100, 100, 400, 300};
    seat.place({Placement{1, frame, chrome.content(frame), 120}}, out);
    out.clear();

    auto caption = chrome.captionOf(frame);
    auto grabX = static_cast<int32_t>(caption.x + 4);
    auto grabY = static_cast<int32_t>(caption.y + 2);

    seat.pointer(kAbsolute, grabX, grabY, kLeft, kPress, 0, 0, out);
    auto gesture = seat.pointer(kAbsolute, grabX + 30, grabY + 20, 0, 0, 0, 0, out);
    check("dragging the caption drags nothing", !gesture.dragged);
    checkValue("but it is still that window's drag", gesture.window, 1);
    checkValue("and the client hears none of it", static_cast<long>(out.size()), 0);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    out.clear();

    // Pressing the close button reports it, and releasing on it is the click.
    auto close = chrome.buttonOf(frame, Part::kClose);
    auto closeX = static_cast<int32_t>(close.x + 2);
    auto closeY = static_cast<int32_t>(close.y + 2);

    // Hovering raises it, before anything is pressed.
    seat.pointer(kAbsolute, closeX, closeY, 0, 0, 0, 0, out);
    check("the pointer raises the button it reaches", seat.pointing().hovered == Part::kClose);
    check("and nothing is held down", seat.pointing().pressed == desktop::compositor::Part::kNone);
    checkValue("on that window", seat.pointing().window, 1);

    seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4), closeY, 0, 0, 0, 0, out);
    check("and leaving it lets it back down",
          seat.pointing().hovered == desktop::compositor::Part::kNone);

    gesture = seat.pointer(kAbsolute, closeX, closeY, kLeft, kPress, 0, 0, out);
    check("a press on close is shown as pressed", seat.pointing().pressed == Part::kClose);
    check("and no longer merely pointed at",
          seat.pointing().hovered == desktop::compositor::Part::kNone);
    check("and closes nothing yet", !gesture.closed);

    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("a release on it closes the window", gesture.closed);
    check("and it stops looking pressed",
          seat.pointing().pressed == desktop::compositor::Part::kNone);
    check("and is raised again, because the pointer is still on it",
          seat.pointing().hovered == Part::kClose);

    // Releasing elsewhere cancels the press.
    seat.pointer(kAbsolute, closeX, closeY, kLeft, kPress, 0, 0, out);
    check("pressed again", seat.pointing().pressed == Part::kClose);

    // The cancellation is visible: the button releases when the pointer is dragged off and presses
    // again when it returns.
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4), closeY, 0, 0, 0, 0, out);
    check("dragging off a held button lets it up",
          seat.pointing().pressed == desktop::compositor::Part::kNone);
    check("and does not raise it in its place",
          seat.pointing().hovered == desktop::compositor::Part::kNone);
    checkValue("without letting go of the window", gesture.window, 1);

    seat.pointer(kAbsolute, closeX, closeY, 0, 0, 0, 0, out);
    check("and coming back presses it again", seat.pointing().pressed == Part::kClose);

    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4), closeY, kLeft, kRelease,
                           0, 0, out);
    check("a release away from it closes nothing", !gesture.closed);

    // Re-laying out moves the buttons, so what is under the pointer is recomputed immediately
    // rather than at the next report.
    seat.pointer(kAbsolute, closeX, closeY, 0, 0, 0, 0, out);
    check("the button raises again", seat.pointing().hovered == Part::kClose);
    Rectangle wider{frame.x, frame.y, frame.width + 40, frame.height};
    seat.place({Placement{1, wider, chrome.content(wider), 120}}, out);
    check("a window that grew out from under the pointer lowers its button",
          seat.pointing().hovered == desktop::compositor::Part::kNone);
  }

  // A stack's tabs: pressing one shows its window and focuses it, and each tab's close button
  // closes its own window.
  {
    using desktop::compositor::Frame;
    using desktop::compositor::Part;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle frame{100, 100, 600, 300};
    auto content = chrome.content(frame);
    std::vector<uint32_t> stack{1, 2, 3};
    seat.place({Placement{2, frame, content, 120, stack}}, out);
    checkValue("the shown tab is focused", seat.focus(), 2);
    out.clear();

    auto first = chrome.tabOf(frame, 3, 0);
    auto middle = [](const Rectangle &area) {
      return std::pair{static_cast<int32_t>(area.x + area.width / 2),
                       static_cast<int32_t>(area.y + area.height / 2)};
    };

    auto [titleX, titleY] = middle(chrome.tabOf(frame, 3, 1));
    auto gesture = seat.pointer(kAbsolute, titleX, titleY, kLeft, kPress, 0, 0, out);
    checkValue("pressing the shown tab selects nothing", gesture.selected, 0);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    out.clear();

    std::tie(titleX, titleY) = middle(first);
    titleX = static_cast<int32_t>(first.x + 2);
    gesture = seat.pointer(kAbsolute, titleX, titleY, kLeft, kPress, 0, 0, out);
    checkValue("pressing another tab selects its window", gesture.selected, 1);
    checkValue("and focuses it", seat.focus(), 1);
    checkDelivery("taking focus from the shown one", out, 0, 2, Input::kUnfocused);
    checkDelivery("and giving it to the tab", out, 1, 1, Input::kFocused);
    check("without a click reaching anyone", out.size() == 2);

    // The compositor then shows the selected tab. The press keeps its grab across that.
    out.clear();
    seat.place({Placement{1, frame, content, 120, stack}}, out);
    check("showing the tab changes no focus",
          out.empty() || out[0].event.kind == Input::kEnter || out[0].event.kind == Input::kLeave);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("its release closes nothing", !gesture.closed);

    // Each tab's close button belongs to its own window, shown or not.
    auto close = chrome.buttonOf(frame, Part::kClose, 3, 2);
    auto closeX = static_cast<int32_t>(close.x + 2);
    auto closeY = static_cast<int32_t>(close.y + 2);
    seat.pointer(kAbsolute, closeX, closeY, 0, 0, 0, 0, out);
    check("a tab's button raises", seat.pointing().hovered == Part::kClose);
    checkValue("in its own tab", seat.pointing().tab, 2);
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    checkValue("a press on it is in that tab", seat.pointing().tab, 2);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("a click on it closes", gesture.closed);
    checkValue("its tab's window", gesture.window, 3);
    checkValue("and focus stays", seat.focus(), 1);

    // Fullscreen has the same cancellable click behavior and targets its own tab.
    auto fullScreen = chrome.buttonOf(frame, Part::kFullScreen, 3, 2);
    auto [fullX, fullY] = middle(fullScreen);
    out.clear();
    seat.pointer(kAbsolute, fullX, fullY, 0, 0, 0, 0, out);
    check("fullscreen raises under the pointer", seat.pointing().hovered == Part::kFullScreen);
    out.clear();
    gesture = seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    check("fullscreen presses without acting yet",
          seat.pointing().pressed == Part::kFullScreen && !gesture.fullScreen);
    gesture = seat.pointer(kAbsolute, closeX, closeY, kLeft, kRelease, 0, 0, out);
    check("releasing over Close cancels fullscreen", !gesture.fullScreen && !gesture.closed);
    seat.pointer(kAbsolute, fullX, fullY, kLeft, kPress, 0, 0, out);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("fullscreen acts on release without closing", gesture.fullScreen && !gesture.closed);
    checkValue("fullscreen targets its tab's window", gesture.window, 3);
    check("fullscreen clicks reach no client", out.empty());

    // So does Float.
    auto floats = chrome.buttonOf(frame, Part::kFloat, 3, 2);
    check("each tab has room for Float", !floats.empty());
    auto [floatX, floatY] = middle(floats);
    out.clear();
    seat.pointer(kAbsolute, floatX, floatY, kLeft, kPress, 0, 0, out);
    check("float presses without acting yet",
          seat.pointing().pressed == Part::kFloat && !gesture.floated);
    gesture = seat.pointer(kAbsolute, fullX, fullY, kLeft, kRelease, 0, 0, out);
    check("releasing over Fullscreen cancels float", !gesture.floated && !gesture.fullScreen);
    seat.pointer(kAbsolute, floatX, floatY, kLeft, kPress, 0, 0, out);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("float acts on release alone", gesture.floated && !gesture.fullScreen && !gesture.closed);
    checkValue("float targets its tab's window", gesture.window, 3);
    check("float clicks reach no client", out.empty());

    // A hidden tab focused is gone from the placements; focus goes to the successor named.
    out.clear();
    Rectangle beside{700, 100, 200, 300};
    seat.place({Placement{9, beside, chrome.content(beside), 120},
                Placement{2, frame, content, 120, {1, 2}}},
               out, 2);
    checkValue("focus goes to the successor", seat.focus(), 2);
    seat.place({Placement{9, beside, chrome.content(beside), 120}}, out, 2);
    checkValue("or, if it is not placed, the newest", seat.focus(), 9);
  }

  // A caption held and moved is a drag once it passes the threshold, carrying the tab it was held
  // by, and its release is a drop.
  {
    using desktop::compositor::Frame;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle frame{100, 100, 600, 300};
    auto content = chrome.content(frame);
    seat.place({Placement{1, frame, content, 120, {1, 2}}}, out);
    auto tab = chrome.tabOf(frame, 2, 1);
    auto x = static_cast<int32_t>(tab.x + tab.width / 2);
    auto y = static_cast<int32_t>(tab.y + 2);

    seat.pointer(kAbsolute, x, y, kLeft, kPress, 0, 0, out);
    seat.place({Placement{2, frame, content, 120, {1, 2}}}, out);
    auto gesture = seat.pointer(kAbsolute, x + 2, y + 1, 0, 0, 0, 0, out);
    check("a wobble is not a drag", !gesture.moving);
    checkValue("so nothing is dragged", seat.dragged(), 0);

    out.clear();
    gesture = seat.pointer(kAbsolute, x - 300, y + 200, 0, 0, 0, 0, out);
    check("moving past the threshold is", gesture.moving);
    checkValue("carrying the tab held", gesture.window, 2);
    checkValue("which is the window dragged", seat.dragged(), 2);
    Rectangle elsewhere{0, 0, 600, 300};
    seat.place({Placement{2, elsewhere, chrome.content(elsewhere), 120, {2}}}, out);
    checkValue("and still is once placed elsewhere, as another workspace places it", seat.dragged(),
               2);
    seat.place({Placement{2, frame, content, 120, {1, 2}}}, out);
    checkValue("with where the pointer is", gesture.x, x - 300);
    checkValue("and where the frame's corner has gone", gesture.left, 100 - 300);
    checkValue("in both directions", gesture.top, 100 + 200);
    check("and nothing reaches the windows below", out.empty());

    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("the release drops it", gesture.dropped && !gesture.moving);
    checkValue("there", gesture.y, y + 200);
    checkValue("the same window", gesture.window, 2);
    checkValue("which is no longer dragged", seat.dragged(), 0);

    gesture = seat.pointer(kAbsolute, x, y, 0, 0, 0, 0, out);
    check("and the drag is over", !gesture.moving && !gesture.dropped);

    // A click is still a click, and an edge held is a resize, not a drag.
    seat.pointer(kAbsolute, x, y, kLeft, kPress, 0, 0, out);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("a click drops nothing", !gesture.dropped);
    seat.pointer(kAbsolute, 101, 250, kLeft, kPress, 0, 0, out);
    gesture = seat.pointer(kAbsolute, 50, 250, 0, 0, 0, 0, out);
    check("an edge dragged resizes", gesture.dragged && !gesture.moving);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
  }

  // A window with a dialog open passes its presses to the dialog, and its client hears none of
  // them.
  {
    using desktop::compositor::Frame;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle parent{0, 0, 600, 600};
    Rectangle dialog{200, 200, 300, 200};
    Placement blocked{1, parent, chrome.content(parent), 120};
    blocked.modal = 2;
    Placement opened{2, dialog, chrome.content(dialog), 120};
    opened.dialog = true;
    seat.place({blocked, opened}, out);
    seat.focusOn(2, out);
    out.clear();

    auto blockedPress = seat.pointer(kAbsolute, 50, 500, kLeft, kPress, 0, 0, out);
    checkValue("a blocked press emphasizes even an already focused dialog", blockedPress.attention,
               2);
    checkValue("a press on the window keeps the dialog focused", seat.focus(), 2);
    auto heard = false;
    for (const auto &delivery : out) {
      heard |= delivery.window == 1 && delivery.event.kind == Input::kButton;
    }
    check("and its client hears no button", !heard);
    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    heard = false;
    for (const auto &delivery : out) {
      heard |= delivery.event.kind == Input::kButton;
    }
    check("nor the release", !heard);

    seat.focusOn(1, out);
    blockedPress = seat.pointer(kAbsolute, 60, 500, 3, kPress, 0, 0, out);
    checkValue("any blocked button requests the same emphasis", blockedPress.attention, 2);
    checkValue("any button on it focuses the dialog", seat.focus(), 2);
    seat.pointer(kNone, 0, 0, 3, kRelease, 0, 0, out);
    out.clear();
    seat.pointer(kAbsolute, 70, 500, 0, 0, 0, 0, out);
    check("and its release ends the hold", !out.empty() && out[0].event.kind == Input::kMotion);

    out.clear();
    seat.pointer(kAbsolute, 300, 300, kLeft, kPress, 0, 0, out);
    heard = false;
    for (const auto &delivery : out) {
      heard |= delivery.window == 2 && delivery.event.kind == Input::kButton;
    }
    check("the dialog itself is pressed as usual", heard);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    // A dialog's caption has only Close, so where Fullscreen and Float would be is caption.
    using desktop::compositor::Part;
    for (auto part : {Part::kFullScreen, Part::kFloat}) {
      auto button = chrome.buttonOf(dialog, part);
      seat.pointer(kAbsolute, static_cast<int32_t>(button.x + 2),
                   static_cast<int32_t>(button.y + 2), 0, 0, 0, 0, out);
      check("a dialog has only Close", seat.pointing().hovered == Part::kNone);
      seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
      auto gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
      check("and a click there is no button's", !gesture.fullScreen && !gesture.floated);
    }
    auto close = chrome.buttonOf(dialog, Part::kClose, 1, 0, true);
    seat.pointer(kAbsolute, static_cast<int32_t>(close.x + 2), static_cast<int32_t>(close.y + 2), 0,
                 0, 0, 0, out);
    check("its Close remains", seat.pointing().hovered == Part::kClose);
  }

  // A modeless dialog never takes the keyboard: presses reach it, and grab its frame, without
  // focusing it, its parent is pressed as usual, and focus passing on never lands on it.
  {
    using desktop::compositor::Frame;
    using desktop::compositor::Part;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle parent{0, 0, 600, 600};
    Rectangle dialog{650, 200, 300, 200};
    Placement owner{1, parent, chrome.content(parent), 120};
    Placement preview{2, dialog, chrome.content(dialog), 120};
    preview.dialog = true;
    preview.keyless = true;
    seat.place({owner, preview}, out);
    seat.focusOn(1, out);
    seat.focusOn(2, out);
    checkValue("it cannot be focused", seat.focus(), 1);

    out.clear();
    auto inside = chrome.content(dialog);
    auto pressed = seat.pointer(kAbsolute, static_cast<int32_t>(inside.x + 20),
                                static_cast<int32_t>(inside.y + 20), kLeft, kPress, 0, 0, out);
    auto heard = false;
    for (const auto &delivery : out) {
      heard |= delivery.window == 2 && delivery.event.kind == Input::kButton;
    }
    check("a press on it reaches its client", heard);
    checkValue("without focusing it", seat.focus(), 1);
    checkValue("and raises it", pressed.pressed, 2);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    seat.pointer(kAbsolute, static_cast<int32_t>(inside.x + 20),
                 static_cast<int32_t>(inside.y + 20), 3, kPress, 0, 0, out);
    checkValue("nor does a secondary press", seat.focus(), 1);
    seat.pointer(kNone, 0, 0, 3, kRelease, 0, 0, out);

    auto caption = chrome.captionOf(dialog);
    seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + caption.width / 2),
                 static_cast<int32_t>(caption.y + 4), kLeft, kPress, 0, 0, out);
    checkValue("a press on its caption grabs it", static_cast<long>(seat.part()),
               static_cast<long>(Part::kCaption));
    checkValue("still without focusing it", seat.focus(), 1);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    out.clear();
    seat.pointer(kAbsolute, 100, 300, kLeft, kPress, 0, 0, out);
    heard = false;
    for (const auto &delivery : out) {
      heard |= delivery.window == 1 && delivery.event.kind == Input::kButton;
    }
    check("its parent is pressed as usual", heard);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    seat.place({preview}, out, 2);
    checkValue("focus leaving its parent does not land on it", seat.focus(), 0);
  }

  // A toast takes presses without taking the keyboard, which it can be given and which passes on
  // from it as from any other.
  {
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle window{0, 0, 600, 600};
    Rectangle toast{700, 20, 280, 80};
    Placement below{1, window, window, 120};
    Placement above{2, toast, toast, 120};
    above.quiet = true;
    seat.place({below, above}, out);
    seat.focusOn(1, out);

    out.clear();
    auto pressed = seat.pointer(kAbsolute, 720, 40, kLeft, kPress, 0, 0, out);
    auto heard = false;
    for (const auto &delivery : out) {
      heard |= delivery.window == 2 && delivery.event.kind == Input::kButton;
    }
    check("a press on a toast reaches it", heard && pressed.pressed == 2);
    checkValue("and leaves the keyboard where it was", seat.focus(), 1);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    seat.focusOn(2, out);
    checkValue("a toast can be given the keyboard", seat.focus(), 2);
    seat.place({below}, out, 1);
    checkValue("which goes back once it closes", seat.focus(), 1);
    seat.place({above}, out, 2);
    checkValue("the keyboard does not pass on to a toast", seat.focus(), 0);
  }

  // A press inside a window keeps the pointer there until release, so a drag leaving the window
  // remains that window's drag.
  {
    using desktop::compositor::Frame;

    Frame chrome(120);
    Seat seat;
    seat.attach(1000, 1000, 120);
    seat.axes(true, 1000, 1000);
    std::vector<Delivery> out;

    Rectangle frame{100, 100, 400, 300};
    auto content = chrome.content(frame);
    seat.place({Placement{1, frame, content, 120}}, out);

    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), kLeft, kPress, 0, 0, out);
    out.clear();

    seat.pointer(kAbsolute, 900, 900, 0, 0, 0, 0, out);
    checkValue("the window keeps the pointer while a button is down", seat.over(), 1);
    checkDelivery("and is told where it went", out, 0, 1, Input::kMotion);

    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    seat.pointer(kAbsolute, 900, 900, 0, 0, 0, 0, out);
    checkValue("and lets go once it comes up", seat.over(), 0);
  }

  {
    Seat seat;
    seat.attach(1000, 800, 120);
    seat.axes(true, 1000, 800);
    std::vector<Delivery> out;
    Rectangle panel{0, 0, 1000, 36};
    seat.place({Placement{1, panel, panel, 120}}, out);
    out.clear();
    seat.pointer(kAbsolute, 15, 12, kLeft, kPress, 0, 0, out);
    check("panel caption coordinates are client input",
          seat.pointing().pressed == desktop::compositor::Part::kNone);
    bool button = false;
    for (const auto &event : out) {
      button |= event.window == 1 && event.event.kind == Input::kButton;
    }
    check("panel receives its launcher press", button);
  }

  // Drag and drop: only a window holding a press in its content starts one; the content under the
  // pointer hears it come, move and go and answers; the release drops where the answer was yes.
  {
    using namespace desktop::window;
    Seat seat;
    seat.attach(400, 300, 240);
    seat.axes(true, 400, 300);
    std::vector<Delivery> out;
    Placement left{1, {0, 0, 200, 300}, {0, 0, 200, 300}, 240};
    Placement right{2, {200, 0, 200, 300}, {200, 0, 200, 300}, 240};
    seat.place({left, right}, out);
    seat.pointer(kAbsolute, 20, 40, 0, 0, 0, 0, out);
    out.clear();
    check("no drag starts without a press", !seat.startDrag(1, kDragMove, {"text/plain"}, out));
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    check("nor from a window not holding it", !seat.startDrag(2, kDragMove, {"text/plain"}, out));
    check("nor offering nothing", !seat.startDrag(1, kDragNone, {"text/plain"}, out));
    out.clear();
    check("the window holding a press in its content can",
          seat.startDrag(1, kDragCopy | kDragMove, {"text/plain", "text/uri-list"}, out));
    checkValue("and is the source", seat.dragSource(), 1);
    check("a second drag waits for the first", !seat.startDrag(1, kDragMove, {}, out));
    checkDelivery("the source hears the pointer leave", out, 0, 1, Input::kLeave);
    checkDelivery("and the drag come, since it is over it", out, 1, 1, Input::kDragEnter);
    check("at its own units, with what is offered and held",
          out.size() > 1 && out[1].event.x == 10 && out[1].event.y == 20 &&
              out[1].event.dragActions == (kDragCopy | kDragMove) &&
              out[1].event.formats.size() == 2 && out[1].event.formats[1] == "text/uri-list");
    checkValue("the source's content is the target", seat.dragTarget(), 1);

    out.clear();
    seat.pointer(kAbsolute, 30, 40, 0, 0, 0, 0, out);
    checkDelivery("moving tells the target", out, 0, 1, Input::kDragMotion);
    checkValue("and nothing else", static_cast<long>(out.size()), 1);
    check("a window that is not the target cannot answer", !seat.acceptDrag(2, kDragMove));
    check("nor can the target choose what is not offered", !seat.acceptDrag(1, kDragLink));
    check("or two actions at once", !seat.acceptDrag(1, kDragCopy | kDragMove));
    check("it chooses one offered", seat.acceptDrag(1, kDragMove));
    checkValue("which a release would take", seat.dragAction(), kDragMove);

    out.clear();
    seat.pointer(kAbsolute, 300, 40, 0, 0, 0, 0, out);
    checkDelivery("leaving one window tells it", out, 0, 1, Input::kDragLeave);
    checkDelivery("and the next hears it come", out, 1, 2, Input::kDragEnter);
    checkValue("whose answer starts as none", seat.dragAction(), kDragNone);
    check("the new target answers", seat.acceptDrag(2, kDragMove));

    out.clear();
    seat.dragModifiers(false, true, out);
    checkDelivery("Control asks for a copy, which the target hears where it is", out, 0, 2,
                  Input::kDragMotion);
    check("offered the copy alone",
          !out.empty() && out[0].event.dragActions == kDragCopy && out[0].event.x == 50);
    checkValue("so the move it chose is gone", seat.dragAction(), kDragNone);
    check("and it chooses the copy", seat.acceptDrag(2, kDragCopy));
    out.clear();
    seat.dragModifiers(false, false, out);
    check("letting go offers both again", !out.empty() && out[0].event.dragActions == 3);
    checkValue("keeping the copy chosen", seat.dragAction(), kDragCopy);

    out.clear();
    seat.pointer(kNone, 0, 0, 0, 0, 120, 0, out);
    checkDelivery("the wheel reaches the target", out, 0, 2, Input::kScroll);

    out.clear();
    auto gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("the release ends the drag", gesture.dragEnded && seat.dragSource() == 0);
    check("dropped on the target with its choice",
          gesture.dropTarget == 2 && gesture.dropAction == kDragCopy);
    checkDelivery("which hears the drop", out, 0, 2, Input::kDrop);
    check("where it was, with the action", !out.empty() && out[0].event.x == 50 &&
                                               out[0].event.y == 20 &&
                                               out[0].event.dragAction == kDragCopy);
    checkDelivery("then the source hears it ended", out, 1, 1, Input::kDragEnded);
    check("in a copy", out.size() > 1 && out[1].event.dragAction == kDragCopy);
    checkDelivery("and the pointer is over the target again", out, 2, 2, Input::kEnter);
    checkValue("with no button event", static_cast<long>(out.size()), 3);

    // A target that never answers yes gets no drop, and the source hears none.
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    out.clear();
    check("a window can drag again", seat.startDrag(2, kDragMove, {"text/plain"}, out));
    out.clear();
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("released unanswered, nothing is dropped", gesture.dragEnded && !gesture.dropTarget);
    checkDelivery("the target hears the drag leave", out, 0, 2, Input::kDragLeave);
    checkDelivery("and the source that it ended", out, 1, 2, Input::kDragEnded);
    check("with none", out.size() > 1 && out[1].event.dragAction == kDragNone);

    // Escape cancels while the button is down; its release then reaches no one.
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    seat.startDrag(2, kDragMove, {}, out);
    out.clear();
    seat.cancelDrag(out);
    checkDelivery("a cancel tells the target it left", out, 0, 2, Input::kDragLeave);
    checkDelivery("and the source it ended", out, 1, 2, Input::kDragEnded);
    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    checkValue("the release afterward is no one's", static_cast<long>(out.size()), 0);

    // A window with a dialog over it is not a target, and a layout moving the target away follows
    // the drag to what is under the pointer now.
    seat.pointer(kAbsolute, 20, 40, kLeft, kPress, 0, 0, out);
    seat.startDrag(1, kDragMove, {}, out);
    right.modal = 3;
    out.clear();
    seat.pointer(kAbsolute, 300, 40, 0, 0, 0, 0, out);
    seat.place({left, right}, out);
    checkValue("a window with a dialog is no target", seat.dragTarget(), 0);
    right.modal = 0;
    out.clear();
    seat.place({left, right}, out);
    checkDelivery("without one it is", out, 0, 2, Input::kDragEnter);
    out.clear();
    seat.place({left}, out);
    checkDelivery("a target that goes hears it leave", out, 0, 2, Input::kDragLeave);
    checkValue("leaving none", seat.dragTarget(), 0);
    check("relative capture waits for the drag", !seat.setRelativePointer(1, true, out));
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    checkValue("and the drag ends with the release", seat.dragSource(), 0);
  }

  // The pointer withheld, as while a screenshot's selection is drawn: it moves, over nothing.
  {
    desktop::compositor::Seat seat;
    std::vector<Delivery> out;
    seat.attach(400, 300, 120);
    seat.axes(true, 400, 300);
    desktop::compositor::Placement left{1, {0, 0, 200, 300}, {0, 0, 200, 300}};
    desktop::compositor::Placement right{2, {200, 0, 200, 300}, {200, 0, 200, 300}};
    seat.place({left, right}, out);
    seat.focusOn(1, out);
    seat.pointer(kAbsolute, 20, 40, 0, 0, 0, 0, out);
    out.clear();

    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    check("a held button keeps the pointer where it is", !seat.withholdPointer(out));
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    out.clear();

    check("the pointer is withheld", seat.withholdPointer(out));
    checkDelivery("the content under it hears it leave", out, 0, 1, Input::kLeave);
    out.clear();
    seat.pointer(kAbsolute, 300, 50, 0, 0, 0, 0, out);
    auto gesture = seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    seat.pointer(kAbsolute, 320, 60, 0, 0, 120, 0, out);
    seat.place({left, right}, out);
    check("nothing else reaches a window", out.empty() && !gesture.window && !gesture.pressed);
    checkValue("the cursor moves", seat.x(), 320);
    checkValue("the focus stays", seat.focus(), 1);
    check("and no window captures the pointer", !seat.setRelativePointer(1, true, out));

    seat.returnPointer(out);
    checkDelivery("let go, it enters what is under it", out, 0, 2, Input::kEnter);
    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("which does not see the held button come up", out.empty());
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    checkValue("the next press is its own", seat.focus(), 2);
  }

  // A finger moves the pointer and leaves the cursor where a mouse put it, until the mouse moves,
  // presses or scrolls. Whichever kind of device holds a button keeps the pointer until it lets go.
  {
    using desktop::compositor::PointerSource;
    using desktop::compositor::ScrollPhase;
    constexpr auto kTouch = PointerSource::kTouch;
    auto heard = [](const std::vector<Delivery> &got, uint32_t window, Input kind) {
      for (const auto &delivery : got) {
        if (delivery.window == window && delivery.event.kind == kind) {
          return true;
        }
      }
      return false;
    };

    Seat seat;
    seat.attach(200, 100, 120);
    std::vector<Delivery> out;
    Rectangle left{0, 0, 100, 100};
    Rectangle right{100, 0, 100, 100};
    seat.place({Placement{1, left, left, 120}, Placement{2, right, right, 120}}, out);
    seat.axes(false, 0, 0);
    seat.pointer(kRelative, 150, 50, 0, 0, 0, 0, out);
    out.clear();

    seat.axes(true, 200, 100);
    seat.pointer(kAbsolute, 20, 20, kLeft, kPress, 0, 0, out, ScrollPhase::kWheel, kTouch);
    checkValue("a finger moves the pointer", seat.x(), 20);
    checkValue("and not the cursor", seat.cursorX(), 150);
    check("which stays placed", seat.placed());
    check("the window under the cursor hears the pointer leave", heard(out, 2, Input::kLeave));
    check("the window touched hears it come", heard(out, 1, Input::kEnter));
    checkDelivery("and the press", out, out.size() - 1, 1, Input::kButton);
    checkValue("the window touched is under the pointer", seat.under(), 1);
    checkValue("and the other under the cursor", seat.underCursor(), 2);

    out.clear();
    seat.axes(false, 0, 0);
    seat.pointer(kRelative, 10, 0, 0, 0, 0, 0, out);
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    checkValue("while a finger holds a button, a mouse moves the cursor", seat.cursorX(), 160);
    checkValue("and not the pointer", seat.x(), 20);
    check("and its press reaches no one", out.empty());

    seat.axes(true, 200, 100);
    seat.pointer(kAbsolute, 30, 20, 0, 0, 0, 0, out, ScrollPhase::kWheel, kTouch);
    checkDelivery("the finger drags", out, 0, 1, Input::kMotion);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out, ScrollPhase::kWheel, kTouch);
    checkDelivery("and lets go", out, 1, 1, Input::kButton);
    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("the mouse's press that reached no one is released to no one", out.empty());
    checkValue("leaving the pointer where the finger lifted", seat.x(), 30);

    seat.pointer(kNone, 0, 0, 0, 0, 120, 0, out);
    checkValue("a wheel takes the pointer back to the cursor", seat.x(), 160);
    check("which the window touched hears leave", heard(out, 1, Input::kLeave));
    check("and the one under the cursor come", heard(out, 2, Input::kEnter));
    checkDelivery("and the scroll goes there", out, out.size() - 1, 2, Input::kScroll);

    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    out.clear();
    seat.axes(true, 200, 100);
    seat.pointer(kAbsolute, 20, 20, kLeft, kPress, 0, 0, out, ScrollPhase::kWheel, kTouch);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out, ScrollPhase::kWheel, kTouch);
    check("while a mouse holds a button, a finger reaches no one", out.empty());
    checkValue("and moves nothing", seat.x(), 160);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    checkDelivery("the mouse's release is its own", out, 0, 2, Input::kButton);

    out.clear();
    seat.pointer(kAbsolute, 20, 20, 0, 0, 120, 0, out, ScrollPhase::kBegan, kTouch);
    checkDelivery("two fingers scroll where they are", out, out.size() - 1, 1, Input::kScroll);
    seat.axes(false, 0, 0);
    seat.pointer(kRelative, 5, 0, 0, 0, 0, 0, out);
    checkValue("a mouse moving takes the pointer from where the cursor is", seat.x(), 165);
    out.clear();
    seat.pointer(kNone, 0, 0, 0, 0, 120, 0, out, ScrollPhase::kChanged, kTouch);
    checkDelivery("and the fingers' scroll goes on where it began", out, 0, 1, Input::kScroll);
    checkValue("leaving the pointer with the mouse", seat.x(), 165);
  }

  // A finger before any mouse moves no cursor, and a mouse with no position yet takes the pointer
  // only by moving.
  {
    using desktop::compositor::PointerSource;
    using desktop::compositor::ScrollPhase;
    Seat seat;
    seat.attach(100, 100, 120);
    std::vector<Delivery> out;
    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}}, out);
    out.clear();
    seat.axes(true, 100, 100);
    seat.pointer(kAbsolute, 40, 40, 0, 0, 0, 0, out, ScrollPhase::kWheel, PointerSource::kTouch);
    check("a finger places no cursor", !seat.placed());
    checkValue("but the pointer goes where it touched", seat.under(), 1);
    out.clear();
    seat.pointer(kNone, 0, 0, kLeft, kPress, 0, 0, out);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    checkValue("a mouse that has not moved clicks nowhere",
               static_cast<long>(std::count_if(
                   out.begin(), out.end(),
                   [](const Delivery &delivery) { return delivery.event.kind == Input::kButton; })),
               0);
  }

  // What Shift and Control leave of a drag's actions.
  {
    using namespace desktop::window;
    checkValue("neither leaves all", narrowDrag(kDragActions, false, false), kDragActions);
    checkValue("Control asks for a copy", narrowDrag(kDragActions, false, true), kDragCopy);
    checkValue("Shift for a move", narrowDrag(kDragActions, true, false), kDragMove);
    checkValue("both for a link", narrowDrag(kDragActions, true, true), kDragLink);
    checkValue("none where the source does not offer it", narrowDrag(kDragMove, false, true),
               kDragNone);
  }

  // The cursor for each frame part: a resize arrow along edges it moves, the client's cursor over
  // the content, and the arrow elsewhere.
  {
    using desktop::compositor::cursorFor;
    using desktop::compositor::Part;
    namespace cursors = desktop::icons::cursors;

    check("left and right are east-west", cursorFor(Part::kLeft) == cursors::kResizeEw &&
                                              cursorFor(Part::kRight) == cursors::kResizeEw);
    check("top and bottom are north-south", cursorFor(Part::kTop) == cursors::kResizeNs &&
                                                cursorFor(Part::kBottom) == cursors::kResizeNs);
    check("top left and bottom right share a diagonal",
          cursorFor(Part::kTopLeft) == cursors::kResizeNwse &&
              cursorFor(Part::kBottomRight) == cursors::kResizeNwse);
    check("and the other two the other one",
          cursorFor(Part::kTopRight) == cursors::kResizeNesw &&
              cursorFor(Part::kBottomLeft) == cursors::kResizeNesw);
    check("the content's cursor is its client's", cursorFor(Part::kContent).empty());
    check("the caption and its buttons are the arrow",
          cursorFor(Part::kCaption) == cursors::kArrow &&
              cursorFor(Part::kClose) == cursors::kArrow);
    check("and so is nothing at all", cursorFor(Part::kNone) == cursors::kArrow);
  }

  if (failures) {
    printf("%d routing decision(s) were wrong.\n", failures);
    return 1;
  }

  printf("Input routing behaved.\n");
  return 0;
}
