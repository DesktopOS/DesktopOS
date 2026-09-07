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
constexpr uint8_t kPress = 1;
} // namespace

int main() {
  using desktop::compositor::Placement;
  using desktop::compositor::Rectangle;
  using desktop::compositor::Seat;

  // An absolute device's range is scaled onto the screen, and the cursor is kept inside it.
  {
    Seat seat;
    seat.attach(2560, 1920);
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
    seat.attach(100, 100);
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
    seat.attach(100, 100);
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
    seat.attach(100, 100);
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
    seat.attach(200, 200);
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
    seat.attach(100, 100);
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

  if (failures) {
    printf("%d routing decision(s) were wrong.\n", failures);
    return 1;
  }

  printf("Input routing behaved.\n");
  return 0;
}
