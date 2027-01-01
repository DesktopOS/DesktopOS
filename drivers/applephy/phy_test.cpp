/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tests of a Mac's PHY
 *   Desktop Drivers
 **********************************************************/
#include "phy.h"

#include <cstdio>
#include <map>
#include <utility>

// What only a display has its lanes do. drivers/appleusb/port_test.cpp has the rest.
namespace {
using namespace desktop::apple_phy;

int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Registers that answer as the hardware does: power comes and goes as it is asked to, and the PLL
// takes its commands and locks.
class Model : public Registers {
public:
  uint32_t read(Window window, uint32_t at) override {
    if (window == Window::kCore) {
      switch (at) {
      case 0x20004:
        return values_[{window, 0x20000}] & 3;
      case 0x0a74:
        return ready ? 1 : 0;
      case 0x0a20:
        return 5u << 20;
      case 0x2000:
        return values_[{window, at}] | ((values_[{window, at}] & 1) << 1);
      case 0x7044:
        return locks ? 8 : 0;
      }
    }
    return values_[{window, at}];
  }
  void write(Window window, uint32_t at, uint32_t value) override {
    values_[{window, at}] = value;
    ++writes;
  }
  void pause(uint32_t microseconds) override { waited += microseconds; }

  uint32_t at(Window window, uint32_t offset) { return values_[{window, offset}]; }

  bool ready = true;
  bool locks = true;
  size_t writes = 0;
  uint64_t waited = 0;

private:
  std::map<std::pair<Window, uint32_t>, uint32_t> values_;
};

Calibration calibration() {
  Calibration given;
  given.usbLane = {Tunings{{0x200, 0xff, 1}}, Tunings{{0x204, 0xff, 2}}};
  given.displayLane = {Tunings{{0x208, 0xff, 3}}, Tunings{{0x20c, 0xff, 4}}};
  return given;
}

void testDisplay() {
  Model model;
  Phy phy(model, calibration());
  phy.rest();
  check(!phy.setRate(DisplayRate::kHbr), "a PHY that is off has no rate");
  check(phy.start(Lanes::kDisplay, false), "the PHY starts for a display");
  check((model.at(Window::kCore, 0x48) & 0xfff) == 0x492, "its lanes are DisplayPort's");
  check((model.at(Window::kCore, 0x4c) & 0x3ffff) == 0x22014, "so is its crossbar");
  check(!model.at(Window::kCore, 0x200) && !model.at(Window::kCore, 0x204), "no lane is USB 3's");
  check((model.at(Window::kCore, 0x208) == 3) && (model.at(Window::kCore, 0x20c) == 4),
        "both are calibrated for DisplayPort");
  check((model.at(Window::kDisplayPort, 0x4000) & 0x17) == 3, "the side channel has power");
  check(!(model.at(Window::kDisplayPort, 0) & 0x10), "and is on");
  check((model.at(Window::kCore, 0x7000) & 0xe00c) == 0xe00c, "the lanes have their clocks");
  check(!(model.at(Window::kPipe, 0x1c) & 1), "the controller stays in reset");

  // What tells the rates apart.
  constexpr struct {
    DisplayRate rate;
    uint32_t count;
    uint32_t dividers;
    bool halved;
  } kWanted[] = {
      {DisplayRate::kRbr, 0x21c, 0x656600, true},
      {DisplayRate::kHbr, 0x1c2, 0x655200, false},
      {DisplayRate::kHbr2, 0x1c2, 0x454800, false},
      {DisplayRate::kHbr3, 0x2a3, 0x464800, false},
  };
  for (const auto &wanted : kWanted) {
    check(phy.setRate(wanted.rate), "the lanes take a rate");
    check((model.at(Window::kCore, 0x2080) & 0x3ff) == wanted.count, "its clock has it");
    check(model.at(Window::kCore, 0x2088) == wanted.dividers, "and what divides it");
    for (uint32_t sender : {0xd000u, 0x14000u}) {
      check(((model.at(Window::kCore, sender + 4) & 0x200) != 0) == wanted.halved,
            "a lane has the clock whole or halved");
      check((model.at(Window::kCore, sender + 8) & 0x7ffff) == 0x3f,
            "and sends as it is calibrated to");
    }
    check((model.at(Window::kCore, 0xb054) & 0x800000) &&
              (model.at(Window::kCore, 0x12054) & 0x800000),
          "both lanes send");
  }

  auto before = model.writes;
  check(phy.setRate(DisplayRate::kHbr3) && (model.writes == before), "a rate it has is kept");

  phy.stop();
  check((model.at(Window::kCore, 0x20000) & 0x1f) == 4, "the PHY is off again");
  check((model.at(Window::kDisplayPort, 0x4000) & 0x17) == 0x14, "and the side channel");
  check(!phy.setRate(DisplayRate::kHbr3), "after which it has no rate");
}

void testFailures() {
  for (auto locks : {false, true}) {
    Model model;
    model.ready = locks;
    model.locks = !locks;
    Phy phy(model, calibration());
    check(phy.start(Lanes::kDisplay, false), "the PHY starts");
    check(!phy.setRate(DisplayRate::kHbr2), "a clock that does not come up is told");
    check(model.waited < 100000, "and not waited for long");
    model.ready = model.locks = true;
    check(phy.setRate(DisplayRate::kHbr2), "and may come up later");
  }
}

void testTunings() {
  const uint8_t two[] = {0, 0, 1, 0, 0,    0,    0,    0xf0, 0, 0, 0, 0x50,
                         0, 2, 0, 8, 0xff, 0xff, 0xff, 0xff, 1, 2, 3, 4};
  auto found = parseTunings(two, 0x40000);
  check(found && (found->size() == 2), "two tunings are read");
  if (found && (found->size() == 2)) {
    check(((*found)[0].at == 0x100) && ((*found)[0].mask == 0xf0) && ((*found)[0].value == 0x50),
          "the first is right");
    check(((*found)[1].at == 0x20008) && ((*found)[1].value == 0x01020304), "and the second");
  }
  check(!parseTunings(two, 0x20008), "one outside the window is refused");
  check(!parseTunings(std::span(two, 20), 0x40000), "and so is part of one");
  const uint8_t odd[] = {0, 0, 1, 2, 0, 0, 0, 0xf0, 0, 0, 0, 0x50};
  check(!parseTunings(odd, 0x40000), "and one between registers");
  auto none = parseTunings({}, 0x40000);
  check(none && none->empty(), "there may be none");
}
} // namespace

int main() {
  testDisplay();
  testFailures();
  testTunings();
  if (!failures) {
    std::printf("All checks passed.\n");
  }
  return failures ? 1 : 0;
}
