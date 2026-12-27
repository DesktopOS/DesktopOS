/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display engine tests on a simulated one
 *   Desktop Drivers
 **********************************************************/
#include "engine.h"

#include <base/log.h>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

// The driver's modesets run against drivers/intelgpu/simulation: the panel and monitors lit,
// flipped and darkened in the orders people plug them in, with what the simulated engine calls
// broken, what the driver logs as an error, and what ends up on each pipe checked after each.
using namespace desktop;
using namespace desktop::intel_gpu;

namespace {
int failures = 0;

void check(const char *scene, const std::string &what, bool held) {
  if (!held) {
    printf("%s: %s\n", scene, what.c_str());
    ++failures;
  }
}

display::Timing panelTiming() {
  display::Timing timing;
  timing.pixelClockKhz = 552930;
  timing.width = 2560;
  timing.height = 1600;
  timing.horizontalTotal = 2720;
  timing.verticalTotal = 1694;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 45;
  timing.verticalSyncWidth = 6;
  timing.horizontalSyncPositive = true;
  return timing;
}

// CVT reduced blanking's 3840x2160 and 1920x1080 at 60 Hz, and CTA-861's 3840x2160.
display::Timing monitorTiming(uint32_t clock, uint32_t width, uint32_t height, uint32_t total,
                              uint32_t lines) {
  display::Timing timing;
  timing.pixelClockKhz = clock;
  timing.width = width;
  timing.height = height;
  timing.horizontalTotal = total;
  timing.verticalTotal = lines;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 3;
  timing.verticalSyncWidth = 5;
  timing.horizontalSyncPositive = true;
  return timing;
}
const auto k2160 = monitorTiming(533'250, 3840, 2160, 4000, 2222);
const auto k2160Cta = monitorTiming(594'000, 3840, 2160, 4400, 2250);
const auto k1080 = monitorTiming(138'500, 1920, 1080, 2080, 1111);

// An EDID whose detailed timings are `timings`, with an extension that takes basic audio for one
// that takes `sound`.
std::vector<uint8_t> edidOf(const std::vector<display::Timing> &timings, uint8_t serial,
                            bool sound) {
  std::vector<uint8_t> edid(128);
  for (unsigned at = 1; at < 7; ++at) {
    edid[at] = 0xff;
  }
  edid[8] = 0x10;
  edid[9] = 0xac;
  edid[12] = serial;
  edid[18] = 1;
  edid[19] = 4;
  edid[20] = 0xa5;
  for (size_t index = 0; index < timings.size(); ++index) {
    const auto &timing = timings[index];
    auto *to = &edid[54 + 18 * index];
    auto split = [](uint32_t low, uint32_t high) {
      return static_cast<uint8_t>(((low >> 8) & 0xf) << 4 | ((high >> 8) & 0xf));
    };
    auto blank = timing.horizontalTotal - timing.width;
    auto lines = timing.verticalTotal - timing.height;
    to[0] = static_cast<uint8_t>(timing.pixelClockKhz / 10);
    to[1] = static_cast<uint8_t>(timing.pixelClockKhz / 10 >> 8);
    to[2] = static_cast<uint8_t>(timing.width);
    to[3] = static_cast<uint8_t>(blank);
    to[4] = split(timing.width, blank);
    to[5] = static_cast<uint8_t>(timing.height);
    to[6] = static_cast<uint8_t>(lines);
    to[7] = split(timing.height, lines);
    to[8] = static_cast<uint8_t>(timing.horizontalSyncOffset);
    to[9] = static_cast<uint8_t>(timing.horizontalSyncWidth);
    to[10] = static_cast<uint8_t>((timing.verticalSyncOffset << 4) | timing.verticalSyncWidth);
    to[17] = 0x1a;
  }
  edid[126] = sound ? 1 : 0;
  auto close = [](std::vector<uint8_t> &block) {
    uint8_t sum = 0;
    for (auto byte : block) {
      sum = static_cast<uint8_t>(sum + byte);
    }
    block[127] = static_cast<uint8_t>(-sum);
  };
  close(edid);
  if (sound) {
    std::vector<uint8_t> extension(128);
    extension[0] = 0x02;
    extension[1] = 3;
    extension[2] = 4;
    extension[3] = 1u << 6;
    close(extension);
    edid.insert(edid.end(), extension.begin(), extension.end());
  }
  return edid;
}

dmc::Firmware firmware() {
  dmc::Firmware made;
  for (unsigned identifier = 0; identifier <= 3; ++identifier) {
    auto &image = made.images[identifier];
    image.present = true;
    image.start = identifier ? 0x5f800 + 0x400 * (identifier - 1) : 0x80000;
    image.program = {identifier + 1, 2, 3};
    if (identifier) {
      image.registers = {{0x5f034 + 0x400 * (identifier - 1), 0x80030100}};
    }
  }
  return made;
}

// The surfaces' addresses, which the simulated pipes only compare.
constexpr uint32_t kPanelSurface = 16u << 20;
constexpr uint32_t surfaceOf(unsigned monitor, unsigned index = 0) {
  return (64u << 20) * (1 + monitor) + (32u << 20) * index;
}

// A machine: the simulated engine, the driver's on it, and how the two run together.
struct Machine {
  explicit Machine(const char *scene) : scene(scene), engine(executor, attach()) {
    base::TestLog::errors = 0;
    executor.nextEvent = [this] { return device->nextFrame(); };
    executor.afterEach = [this] {
      while (engine.interrupting() && device->interrupting()) {
        engine.interrupt();
      }
    };
  }

  const Mmio &attach() {
    mmio.device_ = device.get();
    return mmio;
  }

  // Runs `make`'s coroutine to its end, and answers its value.
  template <typename Value> Value run(base::Async<Value> work) {
    std::optional<Value> result;
    executor.spawn([](base::Async<Value> &work, std::optional<Value> &result) -> base::Task {
      result = co_await work;
    }(work, result));
    if (!executor.run([&] { return result.has_value(); })) {
      check(scene, "something never finished", false);
      std::exit(1);
    }
    return std::move(*result);
  }

  // Lights the panel as the driver's bind does.
  void lightPanel() {
    plan.setTiming(panelTiming());
    plan.setLink({432000, 4, 5});
    c10Pll(plan.link.rateKhz, plan.pll);
    plan.variable = mode::refresh(plan.timing, 30);
    plan.surfaces = {kPanelSurface, 2 * kPanelSurface};
    plan.stride = plan.timing.width * 4;
    plan.compressedBase = 33u << 20;
    plan.compressedCapacity = 20u << 20;
    plan.pwmPeriod = 192000;
    plan.sink.bytes = {0x14, 0x14, 0xc4, 0x81, 0x01, 0, 0, 0x41};
    device->ports[0].sink.present = true;
    auto dmc = firmware();
    run(engine.takeOver());
    if (engine.lit()) {
      run(engine.darken(plan));
    }
    plan.delays = engine.panelPower().setup(nullptr);
    check(scene, "the engine is set up", engine.initialize(&dmc));
    check(scene, "the panel lights",
          run(engine.light(plan, {.address = kPanelSurface, .stride = plan.stride}, 1000, false)));
  }

  // A monitor plugged into a port, a sink of HBR3 over four lanes, which may take `sound`.
  simulation::Sink &plug(unsigned index, const std::vector<display::Timing> &timings,
                         bool sound = false) {
    auto &sink = device->ports[1 + index].sink;
    sink = {};
    const uint8_t capabilities[] = {0x14, dp::kHbr3, 0xc4, 0x81, 0x01};
    for (unsigned at = 0; at < sizeof(capabilities); ++at) {
      sink.dpcd[at] = capabilities[at];
    }
    sink.dpcd[0x200] = 1;
    sink.edid = edidOf(timings, static_cast<uint8_t>(index + 1), sound);
    device->plug(index, true);
    return sink;
  }

  // The monitor read, and lit at its mode of that number.
  bool lightMonitor(unsigned index, unsigned mode = 0) {
    run(engine.identify(index));
    auto modes = engine.monitor(index).modes(engine.fastestPixelClockKhz());
    auto made = (mode < modes.size()) ? engine.monitor(index).plan(modes[mode]) : std::nullopt;
    if (!made) {
      return false;
    }
    monitorPlans[index] = *made;
    monitorPlans[index].stride = made->timing.width * 4;
    return run(engine.lightMonitor(index, monitorPlans[index], surface(index)));
  }
  void darkenMonitor(unsigned index) { run(engine.darkenMonitor(index, monitorPlans[index])); }
  Surface surface(unsigned index, unsigned buffer = 0) {
    return {.address = surfaceOf(index, buffer), .stride = monitorPlans[index].stride};
  }

  // Shows another surface on a pipe, and waits for it.
  bool flip(Pipe &pipe, const Plan &shown, const Surface &surface) {
    run(pipe.flip(shown, surface));
    return run(pipe.landed(surface.address, std::chrono::milliseconds(100)));
  }

  // After each step: nothing broken, `errors` logged, and the pipes showing what they should, zero
  // for one that is off.
  void expect(const char *step, uint32_t panel, uint32_t first, uint32_t second,
              unsigned errors = 0, bool codec = false) {
    executor.pass(std::chrono::milliseconds(50));
    auto at = std::string(step) + ": ";
    for (const auto &rule : std::exchange(device->broken, {})) {
      check(scene, at + rule, false);
    }
    check(scene, at + std::to_string(base::TestLog::errors) + " errors logged",
          base::TestLog::errors == errors);
    base::TestLog::errors = 0;
    const uint32_t shown[] = {panel, first, second};
    for (unsigned pipe = 0; pipe < 3; ++pipe) {
      check(scene, at + "pipe " + static_cast<char>('A' + pipe) + " shows something else",
            shown[pipe] ? device->shows(pipe, shown[pipe]) : !device->pipes[pipe].running);
    }
    // What nothing uses is off, and what is shared fits what is lit.
    auto wells = device->peek(reg::kPowerWellControl2);
    auto on = [&](unsigned index) { return (wells & (2u << (2 * index))) != 0; };
    check(scene, at + "pipe A's power well", on(5) == (panel != 0));
    check(scene, at + "pipe B's power well", on(6) == (first != 0));
    check(scene, at + "pipe C's power well", on(7) == (second != 0));
    check(scene, at + "the second power well", on(1) == (first || second));
    check(scene, at + "the Type-C ports' power well",
          ((device->peek(reg::kPicaPowerControl) >> 31) != 0) == (first || second));
    auto joined = (device->peek(reg::kMbusControl) >> 31) != 0;
    check(scene, at + "the memory bus joined",
          joined == (((panel != 0) != (first != 0)) && !second));
    check(scene, at + "DC6 allowed",
          ((device->peek(reg::kDcStateEnable) & 3) == 2) == !(panel || first || second || codec));
    // The codec's time stamps follow the core clock, and only a lit pipe takes sound.
    check(scene, at + "the codec's time stamps",
          (device->peek(reg::kAudioStampM) == (60 | reg::kAudioStampEnable)) &&
              (device->peek(reg::kAudioStampN) == engine.cdclkKhz() * 60 / 24'000));
    for (unsigned pipe = 0; pipe < 3; ++pipe) {
      auto index = pipe - 1;
      auto takes = shown[pipe] && pipe && monitorPlans[index].sound;
      check(scene, at + "pipe " + static_cast<char>('A' + pipe) + "'s sound",
            ((device->peek(reg::kAudioPins) & reg::audioOutputEnable(pipe)) != 0) == takes);
    }
  }

  const char *scene;
  std::unique_ptr<simulation::Display> device = std::make_unique<simulation::Display>();
  Mmio mmio;
  base::Executor executor;
  Engine engine;
  PanelPlan plan;
  std::array<Plan, Engine::kMonitors> monitorPlans;
};

// A monitor beside the panel, and taken away; then two, in either order.
void besideThePanel(bool interrupts) {
  Machine machine(interrupts ? "beside the panel, by interrupt" : "beside the panel");
  auto &engine = machine.engine;
  machine.lightPanel();
  if (interrupts) {
    engine.takeInterrupts();
  }
  machine.expect("the panel", kPanelSurface, 0, 0);
  auto clock = engine.cdclkKhz();

  machine.plug(0, {k2160, k1080});
  machine.executor.pass(std::chrono::milliseconds(1));
  check(machine.scene, "a long pulse, by interrupt",
        engine.takePulses().longs == (interrupts ? 1u : 0u));
  check(machine.scene, "the first monitor lights", machine.lightMonitor(0));
  machine.expect("the first monitor", kPanelSurface, surfaceOf(0), 0);
  check(machine.scene, "a pipe keeps up with the panel at least", engine.cdclkKhz() >= 276'465);

  check(
      machine.scene, "a flip of the monitor",
      machine.flip(engine.pipe(Engine::pipeOf(0)), machine.monitorPlans[0], machine.surface(0, 1)));
  check(machine.scene, "and the panel",
        machine.flip(engine.panel(), machine.plan,
                     {.address = 2 * kPanelSurface, .stride = machine.plan.stride, .tiled = true}));
  machine.expect("flips", 2 * kPanelSurface, surfaceOf(0, 1), 0);

  machine.plug(1, {k2160Cta});
  check(machine.scene, "the second lights", machine.lightMonitor(1));
  machine.expect("both monitors", 2 * kPanelSurface, surfaceOf(0, 1), surfaceOf(1));
  check(machine.scene, "594 MHz of pixels has a faster core clock", engine.cdclkKhz() >= 297'000);
  auto demand = machine.device->peek(reg::kDemand0);
  check(machine.scene, "the power controller hears of three pipes", ((demand >> 4) & 0xf) == 3);

  // Blanked: the panel alone, then lit again.
  machine.run(engine.darken(machine.plan));
  machine.expect("the panel dark", 0, surfaceOf(0, 1), surfaceOf(1));
  check(machine.scene, "the panel lights again",
        machine.run(engine.light(
            machine.plan, {.address = kPanelSurface, .stride = machine.plan.stride}, 1000, true)));
  machine.expect("the panel lit again", kPanelSurface, surfaceOf(0, 1), surfaceOf(1));

  machine.darkenMonitor(1);
  machine.expect("the second out", kPanelSurface, surfaceOf(0, 1), 0);

  // Taken away while lit.
  machine.device->plug(0, false);
  check(machine.scene, "its going is noticed", machine.run(engine.identify(0)));
  check(machine.scene, "and what it was forgotten", !engine.monitor(0).found());
  machine.darkenMonitor(0);
  machine.expect("the first taken away", kPanelSurface, 0, 0);
  check(machine.scene, "the core clock is firmware's again", engine.cdclkKhz() == clock);

  machine.run(engine.darken(machine.plan));
  machine.expect("all dark", 0, 0, 0);
}

// Monitors with the panel dark, as with the lid closed, in either port.
void withoutThePanel() {
  Machine machine("without the panel");
  machine.lightPanel();
  machine.engine.takeInterrupts();
  machine.run(machine.engine.darken(machine.plan));
  machine.plug(1, {k2160});
  check(machine.scene, "the second port lights", machine.lightMonitor(1));
  machine.expect("the second alone", 0, 0, surfaceOf(1));
  machine.plug(0, {k1080});
  check(machine.scene, "the first lights", machine.lightMonitor(0));
  machine.expect("both", 0, surfaceOf(0), surfaceOf(1));
  machine.darkenMonitor(1);
  machine.expect("the first alone", 0, surfaceOf(0), 0);
  machine.darkenMonitor(0);
  machine.expect("neither", 0, 0, 0);
}

// Links slower than the ends say: a cable with two lanes beside USB, and a rate that does not
// train.
void slowerLinks() {
  Machine machine("slower links");
  auto &engine = machine.engine;
  machine.lightPanel();
  machine.device->pinAssignment[0] = 4;
  machine.plug(0, {k2160, k1080});
  check(machine.scene, "two lanes carry 3840x2160 at HBR3", machine.lightMonitor(0));
  check(machine.scene, "over two lanes at HBR3",
        (machine.monitorPlans[0].link.lanes == 2) &&
            (machine.monitorPlans[0].link.rateKhz == 810'000));
  machine.expect("two lanes", kPanelSurface, surfaceOf(0), 0);
  machine.darkenMonitor(0);

  // At two lanes of HBR2 there is no 3840x2160.
  machine.plug(0, {k2160, k1080}).trainsRate = dp::kHbr2;
  check(machine.scene, "3840x2160 does not light", !machine.lightMonitor(0));
  machine.expect("a rate that does not train", kPanelSurface, 0, 0, 3);
  auto modes = engine.monitor(0).modes(engine.fastestPixelClockKhz());
  check(machine.scene, "and is no longer offered", (modes.size() == 1) && (modes[0] == k1080));
  check(machine.scene, "1920x1080 lights", machine.lightMonitor(0));
  machine.expect("a mode that fits", kPanelSurface, surfaceOf(0), 0);

  // Four lanes at RBR carry less than two at HBR2, so a cable that trains only two finds them.
  machine.device->pinAssignment[1] = 3;
  auto &sink = machine.plug(1, {k2160});
  sink.trainsLanes = 2;
  sink.needsSwing = 2;
  sink.needsPreemphasis = 1;
  check(machine.scene, "a faster link of fewer lanes", machine.lightMonitor(1));
  check(machine.scene, "is found", machine.monitorPlans[1].link.lanes == 2);
  machine.expect("two lanes of four", kPanelSurface, surfaceOf(0), surfaceOf(1), 2);
}

// A flip that changes the pipe's color and the cursor: all three in one frame, wherever in one it
// begins, and right after another change of color.
void colorWithAFlip(bool variable) {
  Machine machine(variable ? "color with a flip, at variable refresh" : "color with a flip");
  machine.lightPanel();
  auto &pipe = machine.engine.panel();
  auto &state = machine.device->pipes[0];
  auto &plan = machine.plan;
  machine.engine.setVariable(plan, variable);
  constexpr uint32_t kCursor = 200u << 20;

  auto colorOf = [](float gain) {
    color::Curve curve{color::Curve::Kind::kTable, {}};
    for (int point = 0; point < 3 * 1024; ++point) {
      curve.table.push_back(static_cast<uint16_t>((point % 1024) * 64 * gain));
    }
    return color::pipeColor({}, {}, curve).value();
  };
  const color::PipeColor colors[] = {colorOf(1), colorOf(0.5f)};
  // What arms them is written this long after a flip begins, at most.
  constexpr auto kWriting = std::chrono::microseconds(900);
  auto split = 0;
  auto step = 0;
  for (auto before = kWriting; before.count() >= 0; before -= std::chrono::microseconds(1)) {
    ++step;
    machine.executor.pass(std::chrono::duration_cast<std::chrono::nanoseconds>(
        machine.device->nextFrame() + simulation::Display::kFrame - before -
        base::MonotonicClock::peek()));
    if (!(step % 100)) {
      pipe.setColor(colorOf(0.25f), true);
    }
    Surface surface{.address = kPanelSurface * (1 + step % 2), .stride = plan.stride};
    machine.run(pipe.flip(
        plan, surface,
        Pipe::Change{colors[step % 2], Pipe::Cursor{kCursor + 0x10000 * (step % 2), 5, 5, true}}));
    check(machine.scene, "the flip lands",
          machine.run(pipe.landed(surface.address, std::chrono::milliseconds(100))));
    split += (state.gammaFrame != state.surfaceFrame) ||
             (state.matrixFrame != state.surfaceFrame) || (state.cursorFrame != state.surfaceFrame);
  }
  check(machine.scene, std::to_string(split) + " flips were split between frames", !split);
  pipe.placeCursor(plan, {});
  machine.expect("after them", kPanelSurface * (1 + step % 2), 0, 0);
}

// Monitors that take sound, and the codec's power with and without anything lit.
void sound() {
  Machine machine("sound");
  auto &engine = machine.engine;
  machine.lightPanel();
  machine.run(engine.darken(machine.plan));
  machine.expect("dark", 0, 0, 0);
  machine.run(engine.powerAudio(true, true));
  machine.expect("the codec powered alone", 0, 0, 0, 0, true);
  auto &device = *machine.device;
  check(machine.scene, "and woken",
        (device.peek(reg::kAudioChicken) & reg::kAudioCodecWake) &&
            (device.peek(reg::kAudioFrequency) == 0x8010) &&
            (device.peek(reg::kAudioPinBuffer) >> 31));
  machine.run(engine.powerAudio(true, false));
  check(machine.scene, "the wake signal goes",
        !(device.peek(reg::kAudioChicken) & reg::kAudioCodecWake));

  machine.plug(0, {k1080}, true);
  check(machine.scene, "a monitor lights", machine.lightMonitor(0));
  machine.expect("a monitor with sound", 0, surfaceOf(0), 0);
  check(machine.scene, "at twice the codec's clock at least", engine.cdclkKhz() >= 192'000);
  check(machine.scene, "its time stamps are the hardware's",
        (device.peek(reg::audioConfiguration(1)) &
         (reg::kAudioDisplayPort | reg::kAudioProgramN)) == reg::kAudioDisplayPort);
  machine.plug(1, {k2160Cta});
  check(machine.scene, "one without lights", machine.lightMonitor(1));
  machine.expect("a monitor without", 0, surfaceOf(0), surfaceOf(1));
  machine.darkenMonitor(1);
  machine.darkenMonitor(0);
  machine.expect("dark again, the codec powered", 0, 0, 0, 0, true);
  machine.run(engine.powerAudio(false, false));
  machine.expect("and not", 0, 0, 0);
}

// A sink's short pulse as its link fails, and one with nothing behind it.
void attention() {
  Machine machine("attention");
  auto &engine = machine.engine;
  machine.lightPanel();
  engine.takeInterrupts();
  machine.plug(0, {k2160});
  check(machine.scene, "a monitor lights", machine.lightMonitor(0));
  (void)engine.takePulses();
  machine.device->pulse(0, false);
  machine.executor.pass(std::chrono::milliseconds(1));
  check(machine.scene, "a short pulse", engine.takePulses().shorts == 1);
  auto asked = machine.run(engine.attention(0));
  check(machine.scene, "which asks for nothing", !asked.retrain && !asked.identify);
  machine.device->ports[1].sink.equalized = false;
  asked = machine.run(engine.attention(0));
  check(machine.scene, "a lost link asks for training", asked.retrain && !asked.identify);
  machine.darkenMonitor(0);
  check(machine.scene, "which brings it back",
        machine.run(engine.lightMonitor(0, machine.monitorPlans[0], machine.surface(0))));
  machine.expect("trained again", kPanelSurface, surfaceOf(0), 0);
}

// Firmware lit a monitor beside the panel, or instead of it, as an engine that never went dark
// leaves the registers.
void afterFirmware(bool panel) {
  const char *scene = panel ? "after firmware's monitor" : "after firmware's monitor alone";
  auto device = std::make_unique<simulation::Display>();
  {
    Machine before(scene);
    before.lightPanel();
    before.plug(0, {k2160});
    check(scene, "firmware's monitor lights", before.lightMonitor(0));
    if (!panel) {
      before.run(before.engine.darken(before.plan));
    }
    before.expect("firmware's", panel ? kPanelSurface : 0, surfaceOf(0), 0);
    device.swap(before.device);
  }
  Machine machine(scene);
  device.swap(machine.device);
  machine.mmio.device_ = machine.device.get();
  machine.lightPanel();
  machine.expect("taken over", kPanelSurface, 0, 0);
  check(scene, "its PHY is given back", !(machine.device->peek(0x16f200) & (1u << 6)));
  check(scene, "the monitor lights again", machine.lightMonitor(0));
  machine.expect("lit again", kPanelSurface, surfaceOf(0), 0);
}
} // namespace

int main() {
  base::TestLog::shown = std::getenv("INTELGPU_TEST_LOG");
  besideThePanel(false);
  besideThePanel(true);
  withoutThePanel();
  slowerLinks();
  sound();
  colorWithAFlip(false);
  colorWithAFlip(true);
  attention();
  afterFirmware(true);
  afterFirmware(false);
  if (failures) {
    printf("%d Intel display engine check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
