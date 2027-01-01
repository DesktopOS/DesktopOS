/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tests of a Mac's USB-C port
 *   Desktop Drivers
 **********************************************************/
#include "core.h"
#include "phy.h"

#include <cstdio>
#include <map>
#include <string>
#include <utility>

namespace {
using namespace desktop::apple_usb;

int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Registers that answer as the hardware does: power comes and goes as it is asked to, the pipe's
// lock is granted, the self-test passes, and the controller finishes its resets.
class Model : public Registers {
public:
  uint32_t read(Window window, uint32_t at) override {
    if ((window == Window::kController) && held()) {
      touchedInReset = true;
    }
    auto value = [&](Window of, uint32_t from) { return values_[{of, from}]; };
    if ((window == Window::kCore) && (at == 0x20004)) {
      return powers ? (value(Window::kCore, 0x20000) & 3) : 0;
    }
    if ((window == Window::kCore) && (at == 0x9c)) {
      return passes ? 1 : 0;
    }
    if ((window == Window::kPipe) && (at == 0x14)) {
      return locks ? (value(Window::kPipe, 0x10) & 1) : 0;
    }
    if ((window == Window::kController) && (at == 0xc120)) {
      return held() ? 0 : 0x33313830;
    }
    if ((window == Window::kController) && (at == 0xc704)) {
      return value(window, at) & ~(1u << 30);
    }
    return value(window, at);
  }

  void write(Window window, uint32_t at, uint32_t value) override {
    if ((window == Window::kController) && held()) {
      touchedInReset = true;
    }
    // The pipe may only move while it is locked, or while the controller is in reset.
    if ((window == Window::kPipe) && (at == 0x0c) && !held() && !(read(Window::kPipe, 0x14) & 1)) {
      movedUnlocked = true;
    }
    values_[{window, at}] = value;
  }

  void pause(uint32_t microseconds) override { waited += microseconds; }

  uint32_t at(Window window, uint32_t offset) { return values_[{window, offset}]; }
  void put(Window window, uint32_t offset, uint32_t value) { values_[{window, offset}] = value; }
  bool held() { return !(at(Window::kPipe, 0x1c) & 1); }

  bool powers = true;
  bool locks = true;
  bool passes = true;
  bool touchedInReset = false;
  bool movedUnlocked = false;
  uint64_t waited = 0;

private:
  std::map<std::pair<Window, uint32_t>, uint32_t> values_;
};

// The pipe's data and clock: 0 and 1 are USB 3's, 2 and 4 the stand-in's.
constexpr uint32_t kPipeUsb3 = 0 | (1 << 3);
constexpr uint32_t kPipeStandIn = 2 | (4 << 3);

Calibration calibration() {
  Calibration given;
  given.fabric = {{0x0, 0xff, 0x12}};
  given.common = {Tunings{{0x100, 0xf0, 0x50}}, Tunings{{0x104, 0xffffffff, 7}}};
  given.usbLane = {Tunings{{0x200, 0xff, 1}}, Tunings{{0x204, 0xff, 2}}};
  given.displayLane = {Tunings{{0x208, 0xff, 3}}, Tunings{{0x20c, 0xff, 4}}};
  return given;
}

// Brings a port up as the driver does.
bool bringUp(Phy &phy, Core &core, Lanes lanes, bool flipped) {
  phy.host();
  if (!phy.start(lanes, flipped)) {
    return false;
  }
  phy.release();
  if (!core.start()) {
    return false;
  }
  core.host();
  return phy.connect();
}

void testRest() {
  // As a boot loader that used the port leaves it.
  Model model;
  model.put(Window::kPipe, 0x1c, 1);
  model.put(Window::kPipe, 0x0c, kPipeUsb3);
  model.put(Window::kCore, 0x20000, 0x1b);
  model.put(Window::kCore, 0x20008, 5);
  model.put(Window::kUsb2, 0x00, 2);
  Phy phy(model, calibration());
  phy.rest();
  check(model.held(), "the controller is in reset");
  check(model.at(Window::kPipe, 0x1c) & 0x10, "and kept apart");
  check((model.at(Window::kPipe, 0x0c) & 0x3f) == kPipeStandIn, "the pipe has its stand-in");
  check((model.at(Window::kCore, 0x20000) & 0x1f) == 4, "the PHY is off and clamped");
  check(!(model.at(Window::kCore, 0x20008) & 5), "its reset is held");
  check(model.at(Window::kUsb2, 0x00) == 4, "USB 2 is isolated");
  check((model.at(Window::kUsb2, 0x04) & 0xf) == 0xb, "and in reset without power");
  check(!model.movedUnlocked, "the pipe moved while the controller was in reset");
}

void testUsb3(bool flipped) {
  std::string side = flipped ? "flipped: " : "straight: ";
  auto expect = [&](bool passed, const char *what) { check(passed, (side + what).c_str()); };
  Model model;
  Phy phy(model, calibration());
  Core core(model);
  phy.rest();
  expect(bringUp(phy, core, Lanes::kUsb3, flipped), "the port came up");
  expect(phy.tested(), "its self-test passed");
  expect(!model.touchedInReset, "the controller was left alone in reset");
  expect(!model.movedUnlocked, "the pipe moved only while locked");
  expect(!model.held(), "the controller is out of reset");
  expect(!(model.at(Window::kPipe, 0x1c) & 0x10), "and connected");
  expect((model.at(Window::kPipe, 0x0c) & 0x3f) == kPipeUsb3, "the pipe is USB 3's");
  expect(!(model.at(Window::kPipe, 0x10) & 1), "and unlocked");
  expect(!(model.at(Window::kPipe, 0x00) & 5), "connections are detected");
  expect((model.at(Window::kCore, 0x20000) & 0x1f) == 0x1b, "the PHY is on");
  expect((model.at(Window::kCore, 0x48) & 0xfff) == (flipped ? 0x252u : 0x489u),
         "the lanes have their modes");
  expect((model.at(Window::kCore, 0x4c) & 0x3ffff) == (0x100u | (flipped ? 0x11 : 0x10)),
         "the crossbar is USB 3's and DisplayPort's");
  expect(((model.at(Window::kCore, 0x20008) & 4) != 0) == flipped, "the lanes are swapped");
  expect(model.at(Window::kUsb2, 0x00) == 2, "USB 2 runs");
  expect((model.at(Window::kUsb2, 0x08) & 0x7000) == 0x7000, "as a host");
  expect((model.at(Window::kController, 0xc110) & 0x3000) == 0x1000, "so does the controller");
  expect(model.at(Window::kController, 0xcd40) == 0x140a10, "with Apple's timings");
  expect((model.at(Window::kController, 0xc110) >> 19) == 13, "and its standby clock's rate");

  // Each lane's own, for what it carries.
  expect(model.at(Window::kFabric, 0) == 0x12, "the fabric is calibrated");
  expect(model.at(Window::kCore, 0x100) == 0x50, "and both parts of the PHY");
  expect(model.at(Window::kCore, 0x104) == 7, "and both parts of the PHY");
  expect(model.at(Window::kCore, 0x200) == (flipped ? 0u : 1u), "lane 0 as USB 3's");
  expect(model.at(Window::kCore, 0x204) == (flipped ? 2u : 0u), "lane 1 as USB 3's");
  expect(model.at(Window::kCore, 0x208) == (flipped ? 3u : 0u), "lane 0 as DisplayPort's");
  expect(model.at(Window::kCore, 0x20c) == (flipped ? 0u : 4u), "lane 1 as DisplayPort's");

  core.stop();
  phy.stop();
  expect(model.held(), "the controller is in reset again");
  expect((model.at(Window::kPipe, 0x0c) & 0x3f) == kPipeStandIn, "the pipe has its stand-in again");
  expect((model.at(Window::kCore, 0x20000) & 0x1f) == 4, "the PHY is off again");
  expect(!model.touchedInReset, "the controller was left alone once in reset");
}

void testUsb2() {
  Model model;
  Phy phy(model, calibration());
  Core core(model);
  phy.rest();
  check(bringUp(phy, core, Lanes::kNone, false), "a port with USB 2 alone came up");
  check((model.at(Window::kPipe, 0x0c) & 0x3f) == kPipeStandIn, "its pipe has the stand-in");
  check((model.at(Window::kCore, 0x48) & 0xfff) == 0x6db, "its lanes are off");
  check(!model.at(Window::kCore, 0x200) && !model.at(Window::kCore, 0x20c),
        "no lane was calibrated");
  check(model.at(Window::kUsb2, 0x00) == 2, "USB 2 runs");
}

void testFailures() {
  {
    Model model;
    model.powers = false;
    Phy phy(model, calibration());
    check(!phy.start(Lanes::kUsb3, false), "a PHY without power does not start");
    check(model.waited < 1000000, "and is not waited for long");
  }
  {
    Model model;
    Phy phy(model, calibration());
    Core core(model);
    model.locks = false;
    check(!bringUp(phy, core, Lanes::kUsb3, false), "a pipe that does not lock is not moved");
    check((model.at(Window::kPipe, 0x0c) & 0x3f) != kPipeUsb3, "nor is USB 3 selected");
  }
  {
    Model model;
    model.passes = false;
    Phy phy(model, calibration());
    Core core(model);
    check(bringUp(phy, core, Lanes::kUsb3, false), "a failed self-test is no reason to give up");
    check(!phy.tested(), "but is told");
  }
  {
    Model model;
    Core core(model);
    check(!core.start(), "a controller in reset is not one this knows");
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
  testRest();
  testUsb3(false);
  testUsb3(true);
  testUsb2();
  testFailures();
  testTunings();
  if (!failures) {
    std::printf("All checks passed.\n");
  }
  return failures ? 1 : 0;
}
