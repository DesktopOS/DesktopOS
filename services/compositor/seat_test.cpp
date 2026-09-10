/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Input routing tests
 *   Desktop Core Program
 **********************************************************/
#include "seat.h"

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

void checkRectangle(const char *what, const desktop::compositor::Rectangle &got,
                    const desktop::compositor::Rectangle &wanted) {
  if (got != wanted) {
    printf("%s: expected %ux%u at %u,%u, got %ux%u at %u,%u\n", what, wanted.width, wanted.height,
           wanted.x, wanted.y, got.width, got.height, got.x, got.y);
    ++failures;
  }
}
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

  // The keyboard follows the top of the layout.
  {
    Seat seat;
    seat.attach(100, 100, 120);
    std::vector<Delivery> out;

    seat.place({}, out);
    checkValue("nobody is typed at when there is nobody", seat.focus(), 0);
    checkValue("and nothing is said about it", static_cast<long>(out.size()), 0);

    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}}, out);
    checkValue("the first window is typed at", seat.focus(), 1);
    checkValue("and is told", static_cast<long>(out.size()), 1);
    checkDelivery("the first window", out, 0, 1, Input::kFocused);

    out.clear();
    seat.place({Placement{1, {0, 0, 100, 100}, {0, 0, 100, 100}, 120},
                Placement{2, {0, 0, 100, 100}, {0, 0, 100, 100}, 120}},
               out);
    checkValue("a newer window takes it", seat.focus(), 2);
    checkDelivery("the one that had it", out, 0, 1, Input::kUnfocused);
    checkDelivery("and the one that takes it", out, 1, 2, Input::kFocused);

    // Keys go to that one and nowhere else.
    out.clear();
    seat.key(7, kPress, out);
    checkValue("one key, one delivery", static_cast<long>(out.size()), 1);
    checkDelivery("to the focused window", out, 0, 2, Input::kKey);
    checkValue("carrying the key", out[0].event.code, 7);
    checkValue("and what it did", out[0].event.action, kPress);

    out.clear();
    seat.place({}, out);
    checkValue("losing every window", seat.focus(), 0);
    checkDelivery("tells the one that had it", out, 0, 2, Input::kUnfocused);

    out.clear();
    seat.key(7, kPress, out);
    checkValue("and a key with nobody to read it goes nowhere", static_cast<long>(out.size()), 0);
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
    checkValue("but the client is not being pointed at", seat.over(), 0);
    checkValue("and hears nothing about it", static_cast<long>(out.size()), 0);

    // And inside the content is both.
    seat.pointer(kAbsolute, static_cast<int32_t>(content.x + 10),
                 static_cast<int32_t>(content.y + 10), 0, 0, 0, 0, out);
    checkValue("inside is that window", seat.under(), 1);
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

    // Dragging that corner moves the far edges and leaves the near ones where they were.
    out.clear();
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.right() + 49),
                           static_cast<int32_t>(frame.bottom() + 29), 0, 0, 0, 0, out);
    check("a drag moves the window", gesture.moved);
    checkRectangle("by the corner it took hold of", gesture.frame,
                   Rectangle{frame.x, frame.y, frame.width + 50, frame.height + 30});
    checkValue("and the client hears none of it", static_cast<long>(out.size()), 0);

    // A drag that would turn the window inside out stops at the minimum instead.
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(frame.x), static_cast<int32_t>(frame.y),
                           0, 0, 0, 0, out);
    checkValue("shrinking stops at the minimum width", gesture.frame.width, chrome.minimumWidth());
    checkValue("and at the minimum height", gesture.frame.height, chrome.minimumHeight());
    checkValue("with the edge that was not dragged where it was", gesture.frame.x, frame.x);

    // The grab holds until the button comes up, wherever the pointer has got to.
    gesture = seat.pointer(kAbsolute, 0, 0, 0, 0, 0, 0, out);
    check("a drag off the window is still that window's", gesture.moved);
    checkValue("and still that window", gesture.window, 1);

    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    gesture = seat.pointer(kAbsolute, 10, 10, 0, 0, 0, 0, out);
    check("and once it comes up the drag is over", !gesture.moved);
  }

  // The caption moves a window rather than resizing it, and the buttons are clicks.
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
    check("dragging the caption moves the window", gesture.moved);
    checkRectangle("without resizing it", gesture.frame,
                   Rectangle{frame.x + 30, frame.y + 20, frame.width, frame.height});

    // A window dragged past the top left is held there and keeps its size.
    gesture = seat.pointer(kAbsolute, 0, 0, 0, 0, 0, 0, out);
    checkRectangle("a window dragged off the corner keeps its size", gesture.frame,
                   Rectangle{0, 0, frame.width, frame.height});
    seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);

    // A press on the close button says so, and a release on it is the click.
    auto close = chrome.buttonOf(frame, Part::kClose);
    auto closeX = static_cast<int32_t>(close.x + 2);
    auto closeY = static_cast<int32_t>(close.y + 2);

    gesture = seat.pointer(kAbsolute, closeX, closeY, kLeft, kPress, 0, 0, out);
    check("a press on close is shown as pressed", gesture.pressed == Part::kClose);
    check("and closes nothing yet", !gesture.closed);

    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("a release on it closes the window", gesture.closed);
    check("and it stops looking pressed", gesture.pressed == Part::kNone);

    // A press taken back somewhere else does nothing, which is what a button is for.
    gesture = seat.pointer(kAbsolute, closeX, closeY, kLeft, kPress, 0, 0, out);
    check("pressed again", gesture.pressed == Part::kClose);
    gesture = seat.pointer(kAbsolute, static_cast<int32_t>(caption.x + 4), closeY, kLeft, kRelease,
                           0, 0, out);
    check("a release away from it closes nothing", !gesture.closed);

    // And the maximize button asks for the other thing.
    auto maximize = chrome.buttonOf(frame, Part::kMaximize);
    seat.pointer(kAbsolute, static_cast<int32_t>(maximize.x + 2),
                 static_cast<int32_t>(maximize.y + 2), kLeft, kPress, 0, 0, out);
    gesture = seat.pointer(kNone, 0, 0, kLeft, kRelease, 0, 0, out);
    check("a click on maximize asks to be maximized", gesture.maximized);
    check("and closes nothing", !gesture.closed);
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

  if (failures) {
    printf("%d routing decision(s) were wrong.\n", failures);
    return 1;
  }

  printf("Input routing behaved.\n");
  return 0;
}
