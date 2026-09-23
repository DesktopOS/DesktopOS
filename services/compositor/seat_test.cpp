/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Input routing tests
 *   Desktop Core Program
 **********************************************************/
#include "seat.h"

#include <icons/cursors.h>

#include <stdio.h>
#include <vector>

// Who an event goes to and what coordinates it arrives in are rules, and a rule is testable on the
// build machine. Exactly the arrangement services/console/input.cpp has, for the same reason.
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

// The ordinals drivers/pointer.capnp declares.
constexpr uint8_t kNone = 0;
constexpr uint8_t kAbsolute = 1;
constexpr uint8_t kRelative = 2;
constexpr uint16_t kLeft = 1;
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

} // namespace

int main() {
  using desktop::compositor::Placement;
  using desktop::compositor::Rectangle;
  using desktop::compositor::Seat;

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

    // A device that reports past its own range is clamped rather than believed.
    seat.pointer(kAbsolute, 100000, 100000, 0, 0, 0, 0, out);
    checkValue("past the end of the range", seat.x(), 2559);
    checkValue("in both axes", seat.y(), 1919);
  }

  // A relative device moves the cursor by what it says, and stops at the edges.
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

  // The keyboard is asked for and then stays where it was put.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    std::vector<Delivery> out;

    seat.place({}, out);
    checkValue("nobody is typed at when there is nobody", seat.focus(), 0);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    // The first window into an empty layout takes it without being asked, because a screen with a
    // window on it and nothing being typed at swallows every key.
    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}}, out);
    checkValue("the first window is typed at", seat.focus(), 1);
    checkValue("and is told", static_cast<long>(out.size()), 1);
    checkDelivery("the first window", out, 0, 1, Input::kFocused);

    // A second window arriving does not take it. Laying the windows out again is not somebody
    // choosing a different one.
    out.clear();
    seat.place({Placement{1, {0, 0, 50, 100}, {0, 0, 50, 100}, 120},
                Placement{2, {50, 0, 50, 100}, {50, 0, 50, 100}, 120}},
               out);
    checkValue("a newer window does not take it", seat.focus(), 1);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    // Being asked for it does, which is what a window arriving costs its caller.
    seat.focusOn(2, out);
    checkValue("the window that was asked for has it", seat.focus(), 2);
    checkDelivery("the one that had it", out, 0, 1, Input::kUnfocused);
    checkDelivery("and the one that takes it", out, 1, 2, Input::kFocused);

    // A window nothing has placed cannot be typed at.
    out.clear();
    seat.focusOn(3, out);
    checkValue("a window that is not here is not focused", seat.focus(), 2);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    // Keys go to that one and nowhere else.
    seat.key(7, kPress, out);
    checkValue("one key, one delivery", static_cast<long>(out.size()), 1);
    checkDelivery("to the focused window", out, 0, 2, Input::kKey);
    checkValue("carrying the key", out[0].event.code, 7);
    checkValue("and what it did", out[0].event.action, kPress);

    // The window being typed at going away hands it to the newest of what is left.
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
    seat.key(7, kPress, out);
    checkValue("and a key with nobody to read it goes nowhere", static_cast<long>(out.size()), 0);
  }

  // A press on a window is how one is chosen, wherever on it the press landed.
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

    // And on the other one's caption, which is chrome and reaches no client.
    out.clear();
    auto caption = chrome.captionOf(right);
    seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4),
                 static_cast<int32_t>(caption.y + 2), kLeft, kPress, 0, 0, out);
    checkValue("pressing its caption does too", seat.focus(), 2);
    checkDelivery("the window the pointer left is told so first", out, 0, 1, Input::kLeave);
    checkDelivery("then the one that had the keyboard", out, 1, 1, Input::kUnfocused);
    checkDelivery("and then the one that takes it", out, 2, 2, Input::kFocused);
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    // Merely crossing a window is not choosing it.
    out.clear();
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), 0, 0, 0, 0, out);
    checkValue("but pointing at one is not", seat.focus(), 2);
  }

  // The pointer follows the pointer, and entering and leaving are its own events.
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

    // A window that goes away from under the pointer is a leave, though nothing moved. It arrives
    // among the focus changes the same call makes, so what matters is that it arrives at all.
    out.clear();
    seat.place({Placement{1, {0, 0, 40, 40}, {0, 0, 40, 40}, 120}}, out);
    checkValue("the window under the pointer went", seat.over(), 0);

    auto told = false;
    for (const auto &delivery : out) {
      told = told || (delivery.event.kind == Input::kLeave && delivery.window == 2);
    }
    check("and it was told it lost the pointer", told);
  }

  // A window at a scale is pointed at in its own logical units, not the screen's pixels.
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
  }

  // A button before the pointer has ever said where it is has nowhere to go.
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

    // A press that did not move the pointer is one event, not two.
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

  // A decorated window is two rectangles to a pointer. The frame is what it is over; the content is
  // the only part of it a client ever hears from.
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

    // Over the caption is over the window and inside nothing.
    auto caption = chrome.captionOf(frame);
    seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4),
                 static_cast<int32_t>(caption.y + 2), 0, 0, 0, 0, out);
    checkValue("the caption is that window", seat.under(), 1);
    check("and the part of it the caption", seat.part() == Part::kCaption);
    checkValue("but the client is not being pointed at", seat.over(), 0);
    checkValue("and hears nothing about it", static_cast<long>(out.size()), 0);

    // And inside the content is both.
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), 0, 0, 0, 0, out);
    checkValue("inside is that window", seat.under(), 1);
    check("and the part of it the content", seat.part() == Part::kContent);
    checkValue("and the client is pointed at", seat.over(), 1);
    checkDelivery("which is told it was entered", out, 0, 1, Input::kEnter);
    checkValue("at its own origin plus ten", out[0].event.x, 10);

    // A press on the border reaches nobody, and takes the pointer.
    out.clear();
    auto gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.right() - 1),
                                static_cast<int32_t>(frame.bottom() - 1), kLeft, kPress, 0, 0, out);
    checkValue("a press on a corner tells the client nothing about the press",
               static_cast<long>(out.size()), 1);
    checkDelivery("beyond that it lost the pointer", out, 0, 1, Input::kLeave);
    checkValue("and the gesture is that window's", gesture.window, 1);

    // Dragging that corner reports where the two edges it moves have reached, and says nothing
    // about the ones it does not. Where the window ends up is the layout's, not this class's.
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

    // The edge keeps the offset it was taken hold of at rather than jumping to the pointer: the
    // press was one pixel inside the corner, so the edge stays one pixel ahead of it.
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.x), static_cast<int32_t>(frame.y),
                           0, 0, 0, 0, out);
    checkValue("an edge dragged inwards carries its offset", gesture.x,
               static_cast<int32_t>(frame.x + 1));
    checkValue("in both directions", gesture.y, static_cast<int32_t>(frame.y + 1));

    // The grab holds until the button comes up, wherever the pointer has got to.
    gesture = seat.pointer(kAbsolute, 0, 0, 0, 0, 0, 0, out);
    check("a drag off the window is still that window's", gesture.dragged);
    checkValue("and still that window", gesture.window, 1);

    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    gesture = seat.pointer(kAbsolute, 10, 10, 0, 0, 0, 0, out);
    check("and once it comes up the drag is over", !gesture.dragged);
    check("and off every window is no part", seat.part() == Part::kNone);
  }

  // The caption moves nothing -- a tiled window has nowhere to be moved to -- and the buttons are
  // clicks.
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

    // A press on the close button says so, and a release on it is the click.
    auto close = chrome.buttonOf(frame, Part::kClose);
    auto closeX = static_cast<int32_t>(close.x + 2);
    auto closeY = static_cast<int32_t>(close.y + 2);

    // Merely reaching it raises it, which is what a frame draws before anything is held down.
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

    // A press taken back somewhere else does nothing, which is what a button is for.
    seat.pointer(kAbsolute, closeX, closeY, kLeft, kPress, 0, 0, out);
    check("pressed again", seat.pointing().pressed == Part::kClose);

    // And it is seen to be taken back on the way, so the button comes up under a pointer dragged
    // off it and goes down again when the pointer comes back.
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

    // Laying the windows out again moves the buttons, so what the pointer is on has to be worked
    // out afresh rather than waiting for the next report to move it.
    auto minimize = chrome.buttonOf(frame, Part::kMinimize);
    seat.pointer(kAbsolute, static_cast<int32_t>(minimize.x + 2),
                 static_cast<int32_t>(minimize.y + 2), 0, 0, 0, 0, out);
    check("the other button raises too", seat.pointing().hovered == Part::kMinimize);
    Rectangle wider{frame.x, frame.y, frame.width + 40, frame.height};
    seat.place({Placement{1, wider, chrome.content(wider), 120}}, out);
    check("a window that grew out from under the pointer lowers its button",
          seat.pointing().hovered == desktop::compositor::Part::kNone);
  }

  // A press inside a window keeps the pointer there until it comes up, so a drag that leaves the
  // window is still that window's drag.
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

  // Which cursor a part of a frame shows: a resize arrow along the edges it moves, the client's
  // over the content, and the arrow everywhere else.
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
              cursorFor(Part::kClose) == cursors::kArrow &&
              cursorFor(Part::kMinimize) == cursors::kArrow);
    check("and so is nothing at all", cursorFor(Part::kNone) == cursors::kArrow);
  }

  if (failures) {
    printf("%d routing decision(s) were wrong.\n", failures);
    return 1;
  }

  printf("Input routing behaved.\n");
  return 0;
}
