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

// What a monitor takes beyond its timings: basic audio, 10 bits a color, over DisplayPort or in
// HDMI's deep color, HDR10, and refresh rates from `slowest` to `fastest`.
struct Takes {
  bool sound = false;
  bool deep = false;
  bool hdr = false;
  uint8_t slowest = 0;
  uint8_t fastest = 0;
};

// An EDID whose detailed timings are `timings`, with an extension.
std::vector<uint8_t> edidOf(const std::vector<display::Timing> &timings, uint8_t serial,
                            const Takes &takes) {
  std::vector<uint8_t> edid(128);
  for (unsigned at = 1; at < 7; ++at) {
    edid[at] = 0xff;
  }
  edid[8] = 0x10;
  edid[9] = 0xac;
  edid[12] = serial;
  edid[18] = 1;
  edid[19] = 4;
  edid[20] = takes.deep ? 0xb5 : 0xa5;
  edid[24] = takes.slowest ? 0x01 : 0;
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
  if (takes.slowest) {
    auto *to = &edid[54 + 18 * timings.size()];
    to[3] = 0xfd;
    to[5] = takes.slowest;
    to[6] = takes.fastest;
  }
  edid[126] = 1;
  auto close = [](std::vector<uint8_t> &block) {
    uint8_t sum = 0;
    for (auto byte : block) {
      sum = static_cast<uint8_t>(sum + byte);
    }
    block[127] = static_cast<uint8_t>(-sum);
  };
  close(edid);
  // HDMI 1.4's block: an address, deep color at 30 bits, and a TMDS clock up to 600 MHz.
  const uint8_t hdmi[] = {0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, static_cast<uint8_t>(takes.deep << 4),
                          120};
  std::vector<uint8_t> extension(128);
  extension[0] = 0x02;
  extension[1] = 3;
  // BT.2020 RGB, and PQ up to 400 cd/m².
  const uint8_t hdr[] = {0xe3, 0x05, 0x80, 0x00, 0xe4, 0x06, 0x04, 0x01, 96};
  auto blocks = 4 + sizeof(hdmi) + (takes.hdr ? sizeof(hdr) : 0);
  extension[2] = static_cast<uint8_t>(blocks);
  extension[3] = takes.sound ? 1u << 6 : 0;
  auto after = std::copy(std::begin(hdmi), std::end(hdmi), extension.begin() + 4);
  if (takes.hdr) {
    std::copy(std::begin(hdr), std::end(hdr), after);
  }
  close(extension);
  edid.insert(edid.end(), extension.begin(), extension.end());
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

  // A monitor plugged into a port, a sink of HBR3 over four lanes.
  simulation::Sink &plug(unsigned index, const std::vector<display::Timing> &timings,
                         const Takes &takes = {}) {
    auto &sink = device->ports[1 + index].sink;
    sink = {};
    const uint8_t capabilities[] = {
        0x14, dp::kHbr3, 0xc4, 0x81, 0x01, 0, 0, static_cast<uint8_t>(takes.slowest ? 0x40 : 0)};
    for (unsigned at = 0; at < sizeof(capabilities); ++at) {
      sink.dpcd[at] = capabilities[at];
    }
    sink.dpcd[0x200] = 1;
    if (takes.hdr) { // what says so is in the extended capabilities
      sink.dpcd[0x0e] = 0x80;
      for (unsigned at = 0; at < dp::Capabilities::kSize; ++at) {
        sink.dpcd[0x2200 + at] = sink.dpcd[at];
      }
      sink.dpcd[0x2210] = dp::dpcd::kVscColorimetry;
    }
    sink.edid = edidOf(timings, static_cast<uint8_t>(index + 1), takes);
    device->plug(index, true);
    return sink;
  }

  // The monitor read, and lit at the first mode it offers.
  bool lightMonitor(unsigned index, bool variable = false, bool hdr = false) {
    run(engine.identify(index));
    auto modes = engine.monitor(index).modes(engine.fastestPixelClockKhz());
    auto made = modes.empty() ? std::nullopt : engine.monitor(index).plan(modes[0].timing, hdr);
    if (!made) {
      return false;
    }
    monitorPlans[index] = *made;
    monitorPlans[index].stride = made->timing.width * 4;
    return run(engine.lightMonitor(index, monitorPlans[index], surface(index), variable));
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
  check(machine.scene, "and is no longer offered",
        (modes.size() == 1) && (modes[0].timing == k1080));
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

// A monitor that takes 10 bits a color, over links that carry them and links that do not, and
// behind an adaptor.
void deepColor() {
  Machine machine("deep color");
  auto &device = *machine.device;
  machine.lightPanel();
  // What the transcoder, the stream's attributes and the pipe say of the depth.
  auto sends = [&](unsigned bits) {
    auto field = [&](uint32_t offset, unsigned shift) {
      return (device.peek(reg::onPipe(offset, 1)) >> shift) & 7;
    };
    auto deep = bits == 10;
    return (machine.monitorPlans[0].bitsPerPixel == 3 * bits) &&
           (field(reg::kDdiFunction, 20) == (deep ? 1u : 0u)) &&
           (field(reg::kMsaMisc, 5) == (deep ? 2u : 1u)) &&
           (field(reg::kPipeMisc, 5) == (deep ? 1u : 0u));
  };
  machine.plug(0, {k2160}, {.deep = true});
  check(machine.scene, "four lanes carry it", machine.lightMonitor(0) && sends(10));
  machine.expect("at 10 bits", kPanelSurface, surfaceOf(0), 0);
  machine.darkenMonitor(0);

  // The link that carries 10 bits does not train, and one that carries 8 does.
  machine.plug(0, {k2160}, {.deep = true}).trainsLanes = 2;
  check(machine.scene, "two that train carry 8 bits", machine.lightMonitor(0) && sends(8));
  machine.expect("at 8 bits", kPanelSurface, surfaceOf(0), 0, 2);
  machine.darkenMonitor(0);

  // An adaptor's HDMI port, by its deepest color and its fastest clock.
  auto behindAdaptor = [&](uint8_t clock, uint8_t depth, unsigned bits) {
    auto &sink = machine.plug(0, {k1080}, {.deep = true, .slowest = 40, .fastest = 75});
    sink.dpcd[0x05] = 0x15;
    sink.dpcd[0x80] = 0x0b;
    sink.dpcd[0x81] = clock;
    sink.dpcd[0x82] = depth;
    auto sent = machine.lightMonitor(0) && sends(bits);
    machine.expect("behind an adaptor", kPanelSurface, surfaceOf(0), 0);
    check(machine.scene, "one never varies its refresh", !machine.monitorPlans[0].variable);
    machine.darkenMonitor(0);
    return sent;
  };
  check(machine.scene, "an adaptor's 10 bits", behindAdaptor(120, 1, 10));
  check(machine.scene, "an adaptor of 8 bits", behindAdaptor(120, 0, 8));
  check(machine.scene, "too slow an adaptor for 10", behindAdaptor(60, 1, 8));
}

// A monitor lit in HDR, at the depth its link carries, and then without.
void hdr() {
  Machine machine("HDR");
  auto &device = *machine.device;
  machine.lightPanel();
  auto held = [&](uint32_t offset) { return device.peek(reg::onPipe(offset, 1)); };
  auto offers = [&] {
    machine.run(machine.engine.identify(0));
    return machine.engine.monitor(0).modes(machine.engine.fastestPixelClockKhz()).at(0).hdr;
  };
  constexpr uint32_t kVscColors = 1u << 14, kDither = 1u << 4;
  constexpr auto kPackets = reg::kDipVscEnable | reg::kDipVscSoftware | reg::kDipGmpEnable;

  machine.plug(0, {k2160}, {.deep = true, .hdr = true});
  check(machine.scene, "a monitor offers it", offers());
  check(machine.scene, "lights in it", machine.lightMonitor(0, false, true));
  check(machine.scene, "whose colors a packet gives", held(reg::kMsaMisc) & kVscColors);
  check(machine.scene, "at 10 bits, not dithered", !(held(reg::kPipeMisc) & kDither));
  check(machine.scene, "both packets are sent",
        (held(reg::kVideoDipControl) & kPackets) == kPackets);
  check(machine.scene, "BT.2020 at 10 bits",
        (held(reg::kDipVscData) == 0x13050700) && (held(reg::kDipVscData + 20) == 0x0206));
  // The brightest is after the version, length, curve, type and four chromaticities.
  check(machine.scene, "and the brightest it shows",
        (held(reg::kDipGmpData) == 0x4c1d8700) &&
            ((held(reg::kDipGmpData + 4 + 20) & 0xffff) == 400));
  machine.expect("lit in HDR", kPanelSurface, surfaceOf(0), 0);
  machine.darkenMonitor(0);
  check(machine.scene, "no packet once it is out", !(held(reg::kVideoDipControl) & kPackets));
  check(machine.scene, "and it lights without", machine.lightMonitor(0));
  check(machine.scene, "with none",
        !(held(reg::kVideoDipControl) & kPackets) && !(held(reg::kMsaMisc) & kVscColors));
  machine.expect("lit without", kPanelSurface, surfaceOf(0), 0);
  machine.darkenMonitor(0);

  // A cable whose two lanes carry the mode at 8 bits.
  device.plug(0, false);
  machine.run(machine.engine.identify(0));
  device.pinAssignment[0] = 4;
  machine.plug(0, {k2160}, {.deep = true, .hdr = true});
  check(machine.scene, "two lanes light in it", machine.lightMonitor(0, false, true));
  check(machine.scene, "at 8 bits, dithered",
        (held(reg::kPipeMisc) & kDither) && (held(reg::kDipVscData + 20) == 0x0106));
  machine.expect("over two lanes", kPanelSurface, surfaceOf(0), 0);
  machine.darkenMonitor(0);

  machine.plug(0, {k2160}, {.deep = true, .hdr = true}).dpcd[0x2210] = 0;
  check(machine.scene, "a sink that reads no colors from packets offers none", !offers());
  machine.plug(0, {k2160}, {.deep = true});
  check(machine.scene, "nor does one that takes no HDR", !offers());
}

// Variable refresh on a monitor beside the panel, as it lights and while it is lit.
void variableRefresh() {
  Machine machine("variable refresh");
  auto &engine = machine.engine;
  auto &device = *machine.device;
  machine.lightPanel();
  auto &pipe = engine.pipe(Engine::pipeOf(0));
  auto &plan = machine.monitorPlans[0];
  // The longest frame, in lines, and whether the power controller has a latency to keep to.
  auto varies = [&] {
    auto lines = device.peek(reg::onPipe(reg::kVrrVmax, 1)) + 1;
    auto latency = device.peek(reg::kPackageCLatency) != reg::kNoPackageCLatency;
    check(machine.scene, "a latency to keep to only at a fixed refresh",
          latency == !pipe.variable());
    return lines > k2160.verticalTotal;
  };
  machine.plug(0, {k2160}, {.slowest = 48, .fastest = 75});
  check(machine.scene, "a monitor lights at it", machine.lightMonitor(0, true) && varies());
  check(machine.scene, "down to 48 Hz",
        (plan.minimumMillihertz() >= 48'000) && (plan.minimumMillihertz() < 48'100));
  check(machine.scene, "told to ignore the stream's timing",
        device.ports[1].sink.dpcd[0x107] & dp::dpcd::kMsaTimingIgnore);
  machine.expect("lit", kPanelSurface, surfaceOf(0), 0);
  check(machine.scene, "a flip of it", machine.flip(pipe, plan, machine.surface(0, 1)));
  engine.setVariable(pipe, plan, false);
  check(machine.scene, "fixed while it is lit", !varies());
  engine.setVariable(pipe, plan, true);
  check(machine.scene, "and variable again", varies());
  machine.expect("still lit", kPanelSurface, surfaceOf(0, 1), 0);
  machine.darkenMonitor(0);

  // The mode's rate is not in the range, the range is narrow, and a sink that needs the timing.
  auto offers = [&] {
    machine.run(engine.identify(0));
    return engine.monitor(0).modes(engine.fastestPixelClockKhz()).at(0).minimumMillihertz != 0;
  };
  machine.plug(0, {k2160}, {.slowest = 30, .fastest = 50});
  check(machine.scene, "none past its range", !offers());
  machine.plug(0, {k2160}, {.slowest = 56, .fastest = 61});
  check(machine.scene, "none over a narrow one", !offers());
  machine.plug(0, {k2160}, {.slowest = 48, .fastest = 75}).dpcd[0x07] = 0;
  check(machine.scene, "none on a sink that needs the stream's timing", !offers());
}

// A flip that changes the pipe's color and the cursor: all three in one frame, wherever in one it
// begins, and right after another change of color.
void colorWithAFlip(bool variable) {
  Machine machine(variable ? "color with a flip, at variable refresh" : "color with a flip");
  machine.lightPanel();
  auto &pipe = machine.engine.panel();
  auto &state = machine.device->pipes[0];
  auto &plan = machine.plan;
  machine.engine.setVariable(pipe, plan, variable);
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

  machine.plug(0, {k1080}, {.sound = true});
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
        machine.run(engine.lightMonitor(0, machine.monitorPlans[0], machine.surface(0), false)));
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
  deepColor();
  hdr();
  variableRefresh();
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
