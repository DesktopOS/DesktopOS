/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's display coprocessor
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the display driver of Asahi Linux, drivers/gpu/drm/apple, under its MIT license.
 * Copyright 2021 Alyssa Rosenzweig
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "engine.h"

#include <algorithm>
#include <base/log.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <chrono>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::apple_dcp {
namespace {
// The coprocessor's endpoint for the calls.
constexpr uint32_t kEndpoint = 0x37;

// How long it may take over each thing, in microseconds. Lighting a display in a mode is given more
// than the eight seconds after which the coprocessor itself gives up.
constexpr uint64_t kPatience = 2 * 1000 * 1000;
constexpr uint64_t kStartPatience = 5 * 1000 * 1000;
constexpr uint64_t kModePatience = 9 * 1000 * 1000;
constexpr std::chrono::milliseconds kBeat{100};

// What the processor and its devices map memory in.
constexpr uint64_t kLargePage = 0x4000;
constexpr uint64_t wholePages(uint64_t size) { return (size + kLargePage - 1) & ~(kLargePage - 1); }

// The page the coprocessor counts in.
constexpr uint64_t kPage = 0x1000;

// Where the coprocessor finds registers: at the low 32 bits of their physical address, which is
// where the kernel has them mapped for it (kernel/iommu.md).
constexpr uint64_t registerAddress(uint64_t physical) { return physical & 0xffffffff; }

// The published number that is the panel's light.
constexpr uint32_t kLightProperty = 15;

// What a panel lit by many small lights is told its temperature is, in hundredths of a degree.
constexpr uint64_t kPanelTemperature = 3029;

constexpr uint32_t kOpaqueBlack = 0xff000000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

// The time as the coprocessor counts it, at 24 MHz.
uint64_t ticks() { return now() * 24; }

template <typename Value> std::optional<Value> read(std::span<const uint8_t> bytes) {
  if (bytes.size() < sizeof(Value)) {
    return std::nullopt;
  }
  Value value;
  std::memcpy(&value, bytes.data(), sizeof(value));
  return value;
}

// As much of it as there is room for.
template <typename Value> void write(std::span<uint8_t> bytes, const Value &value) {
  std::memcpy(bytes.data(), &value, std::min(bytes.size(), sizeof(value)));
}

bool named(const char (&name)[4], const char *wanted) {
  return (name[3] == wanted[0]) && (name[2] == wanted[1]) && (name[1] == wanted[2]) &&
         (name[0] == wanted[3]);
}

template <size_t kSize> std::string textOf(const char (&text)[kSize]) {
  return std::string(text, strnlen(text, kSize));
}

// What is called in turn while the coprocessor waits for its first display to be set up.
struct Step {
  const char *name;
  size_t outputSize;
  bool on;
};
constexpr Step kSetUp[] = {
    {"A373", 0, false}, // create the framebuffer it starts with
    {"A445", 4, false}, // and take it
    {"A029", 0, false}, // find what video it can show
    {"A466", 0, true},  // the panel can keep its picture
    {"A000", 4, true},  // finish starting
    {"A463", 4, false}, // find the display's refresh rates
};
} // namespace

Memory allocate(const base::Device &device, size_t size) {
  Memory memory;
  memory.size = wholePages(size);
  memory.pages = device.allocateContiguous(memory.size, 0, memory.address);
  memory.mapping = base::Vmar::reserve(kCurrentAddressSpace, memory.size);
  memory.bytes = reinterpret_cast<uint8_t *>(
      memory.mapping.map(memory.pages, memory.size, MemoryPermissions::kReadWrite,
                         MemoryCache::kWriteBack, 0, memory.mapping.start()));
  return memory;
}

Engine::Engine(base::Executor &executor, Description description, base::Device device,
               rtkit::Companion mailbox)
    : executor_(executor), description_(std::move(description)), device_(std::move(device)),
      shared_(allocate(device_, kSharedSize)),
      coprocessor_(executor, description_.name, std::move(mailbox), host()),
      calls_(
          shared_.bytes, [this](uint64_t message) { coprocessor_.send(kEndpoint, message); },
          [this](unsigned number, std::span<const uint8_t> input, std::span<uint8_t> output) {
            return handle(number, input, output);
          }),
      changed_(executor) {
  coprocessor_.onFailure([this] { fail(coprocessor_.failure()); });
}

rtkit::Host Engine::host() {
  rtkit::Host host;
  host.allocate = [this](size_t size) -> std::optional<uint64_t> {
    try {
      logs_.push_back(apple_dcp::allocate(device_, size));
    } catch (const std::exception &) {
      return std::nullopt;
    }
    return logs_.back().address;
  };
  host.find = [this](uint64_t address, size_t size)->const volatile uint8_t * {
    for (const auto &log : logs_) {
      if ((address >= log.address) && (address - log.address <= log.size) &&
          (size <= log.size - (address - log.address))) {
        return log.bytes + (address - log.address);
      }
    }
    // It keeps some in memory of its own, which is out of reach here.
    base::logDebug("%s keeps %zu bytes at %llx.", description_.name.c_str(), size,
                   static_cast<unsigned long long>(address));
    return nullptr;
  };
  host.log = [this](const std::string &line) {
    base::logDebug("%s: %s", description_.name.c_str(), line.c_str());
  };
  return host;
}

void Engine::fail(std::string why) {
  if (failure_.empty()) {
    failure_ = std::move(why);
    base::logError("%s: %s.", description_.name.c_str(), failure_.c_str());
  }
  calls_.abandon();
  changed_.notify();
  if (failed_) {
    failed_();
  }
}

base::Async<bool> Engine::wake() {
  if (!co_await coprocessor_.start()) {
    failure_ = coprocessor_.failure();
    co_return false;
  }
  co_return true;
}

base::Async<bool> Engine::start() {
  auto opened = coprocessor_.open(kEndpoint, [this](uint64_t message) {
    if (failure_.empty() && !calls_.take(message)) {
      fail("it sent " + calls_.failure());
    }
    changed_.notify();
  });
  if (!opened) {
    failure_ = "it does not run a display";
    co_return false;
  }
  coprocessor_.send(kEndpoint, Calls::introduce(shared_.address));
  if (!co_await until([this] { return calls_.ready(); }, kPatience, "be ready")) {
    co_return false;
  }

  // Most of its own calls are made before this returns, among them for the display's modes.
  if (!co_await call("A401", {}, 4, kStartPatience) ||
      !co_await call("A426", bytesOf(GetColorRemap{.mode = 6, .modeNull = 0, .reserved = {}}),
                     kGetColorRemapOutput, kPatience) ||
      !co_await call("A449", bytesOf(uint32_t{0}), 4, kPatience) ||
      !co_await call("A456", {}, 0, kPatience) || !co_await call("A411", {}, 4, kPatience)) {
    co_return false;
  }
  co_return true;
}

// A panel that was off says what it can show once it is on, until when no mode can be chosen. What
// is plugged in has said so before, and the link to it is set up with its mode.
base::Async<bool> Engine::turnOn(const Mode &mode) {
  constexpr uint32_t kBuiltIn = 0;
  constexpr uint32_t kPluggedIn = 2;
  turning_ = true;
  auto on =
      (co_await call("A410", bytesOf(description_.external ? kPluggedIn : kBuiltIn), 4, kPatience))
          .has_value();
  on = on &&
       co_await command(
           "A472", bytesOf(SetPower{.on = 1, .reserved0 = 0, .outputNull = 0, .reserved1 = {}}),
           sizeof(PowerSet), kModePatience, "turn its display on") &&
       (description_.external ||
        co_await until([this] { return connected_; }, kPatience, "find its display")) &&
       co_await choose(mode);
  if (on && description_.external) {
    on = co_await within([this] { return connected_; }, kPatience);
  }
  turning_ = false;
  if (!connected_ && description_.external) {
    modes_.clear();
    changed_.notify();
  }
  co_return on;
}

base::Async<bool> Engine::choose(const Mode &mode) {
  auto wanted = std::find_if(modes_.begin(), modes_.end(), [&](const Mode &each) {
    return (each.width == mode.width) && (each.height == mode.height) &&
           (each.refreshMillihertz == mode.refreshMillihertz);
  });
  if (wanted == modes_.end()) {
    if (!description_.external) {
      fail("its display no longer has its mode");
    }
    co_return false;
  }
  SetParameter slowest{
      .parameter = kVariableRefresh, .values = {}, .count = kVariableRefreshValues};
  slowest.values[0] = static_cast<uint32_t>((uint64_t{mode.minimumRefreshMillihertz} << 16) / 1000);
  if (!co_await call("A441", bytesOf(slowest), 4, kPatience)) {
    co_return false;
  }
  co_return co_await command("A412",
                             bytesOf(SetMode{.color = wanted->color, .timing = wanted->timing}), 4,
                             kModePatience, "light its display", description_.external);
}

// The light goes out first, or the coprocessor would take the next light it is given as the one it
// has.
base::Async<bool> Engine::turnOff() {
  auto swap = std::make_unique<SubmitSwap>();
  swap->swap.enabled = kBackground | 7;
  swap->swap.background = kOpaqueBlack;
  swap->swap.lightChanges = description_.external ? 0 : 1;
  if (!co_await submit(*swap)) {
    co_return false;
  }
  AbortSwaps abort{};
  abort.all = 1;
  if (!co_await call("A467", bytesOf(abort), kAbortSwapsOutput, kPatience) ||
      !co_await call("A457", bytesOf(uint32_t{0}), 4, kPatience)) {
    co_return false;
  }
  cleared_ = false;
  co_return co_await command("A472", bytesOf(SetPower{}), sizeof(PowerSet), kPatience,
                             "turn its display off");
}

base::Async<bool> Engine::show(const std::optional<Picture> &picture,
                               std::optional<uint32_t> light) {
  auto swap = std::make_unique<SubmitSwap>();
  if (picture) {
    // The boot loader's picture is a surface too, which the first picture takes the place of.
    swap->swap.enabled = cleared_ ? 1 : (kBackground | 7);
    swap->swap.background = cleared_ ? 0 : kOpaqueBlack;
    cleared_ = true;

    swap->swap.surfaceIdentifiers[0] = 1;
    swap->swap.source[0] = {0, 0, picture->width, picture->height};
    swap->swap.destination[0] = {0, picture->top, picture->width, picture->height};
    swap->addresses[0] = picture->address;

    auto &surface = swap->surfaces[0];
    auto size = picture->stride * picture->height;
    surface.premultiplied = 1; // over black, which leaves out the bits that are not a color
    surface.planeCount = 1;
    surface.planeCountAgain = 1;
    surface.format = picture->tenBits ? kFormatTenBits : kFormatBgra;
    surface.curve = kCurveOrdinary;
    surface.colors = kColorsNative;
    surface.stride = picture->stride;
    surface.pixelSize = 1;
    surface.elementWidth = 1;
    surface.elementHeight = 1;
    surface.width = picture->width;
    surface.height = picture->height;
    surface.size = size;
    surface.identifier = 1;
    surface.hasComponents = 1;
    surface.hasPlanes = 1;
    surface.hasCompression = 1;
    surface.planes[0].width = picture->width;
    surface.planes[0].height = picture->height;
    surface.planes[0].stride = picture->stride;
    surface.planes[0].size = size;
    surface.planes[0].tileSize = 1;
    surface.planes[0].tileWidth = 1;
    surface.planes[0].tileHeight = 1;
  }
  if (light) {
    swap->swap.lightChanges = 1;
    swap->swap.light = *light;
    swap->swap.lightOn = kLightOn;
    wantsLight_ = false;
  }
  auto gone = [this] { return description_.external && !connected_; };
  if (!co_await submit(*swap)) {
    co_return gone() && failure_.empty();
  }
  auto identifier = swap->swap.identifier;
  auto done = [this, identifier, gone] {
    return (static_cast<int32_t>(shown_ - identifier) >= 0) || gone();
  };
  if (!description_.external) {
    co_return co_await until(done, kPatience, "show a picture");
  }

  // The link to a display that is plugged in can be lost before anyone says so.
  if (!co_await within(done, kPatience) && failure_.empty()) {
    base::logWarning("%s did not show a picture.", description_.name.c_str());
  }
  co_return failure_.empty();
}

// The built-in panel is given times, of when the swap began and of now. With them it shows each
// picture from the next 240th of a second, 120 a second at most, and without them it shows 60.
base::Async<bool> Engine::submit(SubmitSwap &swap) {
  auto begun = ticks();
  auto started = co_await call("A407", bytesOf(StartSwap{}), sizeof(StartedSwap), kPatience);
  auto start = started ? read<StartedSwap>(*started) : std::nullopt;
  if (!start || start->failure) {
    co_return false;
  }
  swap.swap.identifier = start->identifier;
  if (!description_.external) {
    swap.swap.time1 = ticks();
    swap.swap.time2 = begun;
    swap.swap.time3 = swap.swap.time1;
  }
  swap.swap.completed = swap.swap.enabled;
  for (size_t i = 0; i < kSurfaces; ++i) {
    swap.surfaceNull[i] = !swap.addresses[i];
  }
  std::fill(std::begin(swap.moreSurfaceNull), std::end(swap.moreSurfaceNull), 1);
  swap.inputNull = 1;
  swap.output2Null = 1;
  auto submitted = co_await call("A408", bytesOf(swap), sizeof(SubmittedSwap), kPatience);
  auto submission = submitted ? read<SubmittedSwap>(*submitted) : std::nullopt;
  if (submission && submission->failure) {
    base::logWarning("%s refused a picture: %#x.", description_.name.c_str(), submission->failure);

    // Whoever asked may ask again at once.
    auto timer = base::Timer::create();
    timer.setAfter(kBeat);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return submission && !submission->failure;
}

base::Async<std::optional<std::vector<uint8_t>>>
Engine::call(const char *name, std::vector<uint8_t> input, size_t outputSize, uint64_t patience) {
  struct Outcome {
    bool finished = false;
    bool returned = false;
    std::vector<uint8_t> output;
  };
  if (!failure_.empty()) {
    co_return std::nullopt;
  }
  base::logDebug("%s: calling %s.", description_.name.c_str(), name);
  auto outcome = std::make_shared<Outcome>();
  calls_.call(name, std::move(input), outputSize,
              [this, outcome](bool returned, std::span<const uint8_t> output) {
                outcome->finished = true;
                outcome->returned = returned;
                outcome->output.assign(output.begin(), output.end());
                changed_.notify();
              });
  auto what = std::string("return from ") + name;
  if (!co_await until([outcome] { return outcome->finished; }, patience, what.c_str()) ||
      !outcome->returned) {
    co_return std::nullopt;
  }
  co_return std::move(outcome->output);
}

base::Async<bool> Engine::command(const char *name, std::vector<uint8_t> input, size_t outputSize,
                                  uint64_t patience, const char *what, bool needed) {
  auto output = co_await call(name, std::move(input), outputSize, patience);
  if (!output) {
    co_return false;
  }
  auto status = (output->size() >= sizeof(uint32_t))
                    ? read<uint32_t>(std::span(*output).last(sizeof(uint32_t)))
                    : std::nullopt;
  if (status.value_or(0)) {
    base::logWarning("%s could not %s: %#x.", description_.name.c_str(), what, *status);
  }
  co_return !needed || !status.value_or(0);
}

// A failure to answer in time is for good: what it was asked may still happen, and nothing that
// follows could be told from it.
base::Async<bool> Engine::until(std::function<bool()> reached, uint64_t patience,
                                const char *what) {
  std::string wanted = what;
  auto did = co_await within(std::move(reached), patience);
  if (!did && failure_.empty()) {
    fail("it did not " + wanted);
  }
  co_return did;
}

base::Async<bool> Engine::within(std::function<bool()> reached, uint64_t patience) {
  auto deadline = now() + patience;
  ++waiting_;
  while (!reached() && failure_.empty() && (now() < deadline)) {
    if (!beating_) {
      beating_ = true;
      executor_.spawn(beat());
    }
    co_await changed_;
  }
  --waiting_;
  co_return reached() && failure_.empty();
}

base::Async<bool> Engine::become(std::function<bool()> reached) {
  while (!reached() && failure_.empty()) {
    co_await changed_;
  }
  co_return failure_.empty();
}

// Has whoever waits look at the time now and then, for as long as anyone does.
base::Task Engine::beat() {
  auto timer = base::Timer::create();
  do {
    timer.setAfter(kBeat);
    (void)co_await base::Awaitable(executor_, timer.handle());
    changed_.notify();
  } while (waiting_);
  beating_ = false;
}

std::optional<Engine::Given> Engine::give(uint64_t size) {
  Given given;
  given.size = wholePages(size);
  try {
    given.pages = device_.allocateContiguous(given.size, 0, given.address);
  } catch (const std::exception &) {
    base::logError("%s: there is no memory for %llu KB it asks for.", description_.name.c_str(),
                   static_cast<unsigned long long>(size / 1024));
    return std::nullopt;
  }
  return given;
}

// The coprocessor is told the lowest number that is not in use, of which zero would say that there
// is none.
uint32_t Engine::keep(Given given) {
  uint32_t number = 1;
  while (given_.contains(number)) {
    ++number;
  }
  given_.emplace(number, std::move(given));
  return number;
}

void Engine::setUp(size_t step) {
  if (step == std::size(kSetUp)) {
    calls_.answered();
    return;
  }
  const auto &each = kSetUp[step];
  base::logDebug("%s: calling %s as it asked.", description_.name.c_str(), each.name);
  calls_.callWhileAnswering(each.name, each.on ? bytesOf(uint32_t{1}) : std::vector<uint8_t>(),
                            each.outputSize, [this, step](bool returned, std::span<const uint8_t>) {
                              if (returned) {
                                setUp(step + 1);
                              }
                            });
}

void Engine::answerAfter(const char *name) {
  calls_.callWhileAnswering(name, {}, 4, [this](bool returned, std::span<const uint8_t>) {
    if (returned) {
      calls_.answered();
    }
  });
}

bool Engine::takeAttributes(const char *name) {
  auto whole = parseAttributes(attributes_);
  attributes_.clear();
  if (!whole) {
    base::logWarning("%s: what it says of its %s is not whole.", description_.name.c_str(), name);
    return false;
  }
  if (!std::strcmp(name, "TimingElements")) {
    modes_ = parseModes(*whole);
  }
  return true;
}

// What the coprocessor calls. Most of it is for macOS to know, and is answered as if it did.
bool Engine::handle(unsigned number, std::span<const uint8_t> input, std::span<uint8_t> output) {
  base::logDebug("%s calls D%03u with %zu bytes for %zu.", description_.name.c_str(), number,
                 input.size(), output.size());
  auto yes = [&] {
    if (!output.empty()) {
      output[0] = 1;
    }
  };
  switch (number) {
  case 0:   // it started
  case 1:   // it turned on
  case 108: // create the services a display has in macOS
  case 109:
  case 110:
  case 111:
  case 113:
  case 413: // set properties
  case 415:
  case 552:
  case 561:
  case 563:
  case 565:
  case 567:
  case 582: // create the surface it starts with
    yes();
    return true;

  // And the one of a panel's light.
  case 112:
    if (!description_.external) {
      yes();
    }
    return true;

  case 2:   // it will turn off
  case 101: // what the stride should be: as it likes
  case 102: // set and remove properties
  case 103:
  case 104:
  case 107:
  case 115: // turn tiling on: no
  case 121: // whether the machine started dark, or from hibernation: no
  case 122:
  case 202: // unmap for DMA
  case 208:
  case 404:
  case 406:
  case 574: // power up its IOMMU: it is
  case 577:
  case 584:
  case 588:
  case 591: // a picture will be shown
  case 594:
  case 596: // whether there is a surface it starts with, or contents to keep: no
  case 597:
  case 598:
    return true;

  case 3:
    write(output, Bandwidth{.reserved0 = 0,
                            .scratch = description_.scratch,
                            .doorbell = 0,
                            .reserved1 = 0,
                            .doorbellBit = 0,
                            .reserved2 = {}});
    return true;

  // How frames follow one another, which says too how bright the panel becomes, if that changes.
  case 6:
    if (auto said = read<FrameSync>(input); said && said->light) {
      nits_ = said->light >> 16;
    }
    return true;

  case 576:
    if (auto said = read<uint32_t>(input)) {
      connected_ = *said != 0;
      if (!connected_ && description_.external && !turning_) {
        modes_.clear();
      }
      changed_.notify();
    }
    return true;

  case 100:
    answerAfter("A374");
    return false;
  case 206:
    yes();
    answerAfter("A131");
    return false;
  case 207:
    yes();
    if (description_.external) {
      return true;
    }
    answerAfter("A132");
    return false;
  case 120:
    yes();
    setUp(0);
    return false;

  case 114:
    write(output, TilingState{.value = 0, .failure = 1});
    return true;
  case 124:
    if (auto asked = read<ReadNumber>(input)) {
      write(output, NumberRead{.values = {asked->values[0]}, .found = 0});
    }
    return true;

  case 126: {
    constexpr uint32_t kMost = 4 << 20;
    auto length = read<uint32_t>(input);
    if (length && (*length <= kMost)) {
      attributes_.assign(*length, 0);
      yes();
    }
    return true;
  }
  case 127: {
    auto part = read<AttributesPart>(input);
    if (part && (part->length <= sizeof(part->data)) && (part->offset <= attributes_.size()) &&
        (part->length <= attributes_.size() - part->offset)) {
      std::memcpy(attributes_.data() + part->offset, part->data, part->length);
      yes();
    }
    return true;
  }
  case 128:
    if (auto end = read<AttributesEnd>(input); end && takeAttributes(textOf(end->key).c_str())) {
      yes();
    }
    return true;

  case 129:
    if (auto asked = read<AllocateBandwidth>(input)) {
      write(output,
            BandwidthAllocated{.first = asked->first, .second = asked->second, .granted = 1});
    }
    return true;

  // Its DMA has the same addresses as it has itself.
  case 201: {
    auto asked = read<MapForDma>(input);
    auto found = asked ? given_.find(static_cast<uint32_t>(asked->memory)) : given_.end();
    constexpr uint32_t kInvalid = 22;
    write(output, MappedForDma{.reserved = 0,
                               .address = (found != given_.end()) ? found->second.address : 0,
                               .failure = (found != given_.end()) ? 0 : kInvalid});
    return true;
  }

  case 209: {
    uint64_t nanoseconds = 0;
    (void)base::clockGet(Clock::kRealtime, &nanoseconds);
    write(output, nanoseconds / (1000 * 1000));
    return true;
  }

  case 300:
    if (auto published = read<Published>(input);
        published && (published->property == kLightProperty) && lightScale_) {
      nits_ = static_cast<uint32_t>(published->value / lightScale_);
      changed_.notify();
    }
    return true;

  case 401:
    if (auto asked = read<NamedNumber>(input);
        asked && named(asked->object, "PMUS") && (textOf(asked->key) == "Temperature")) {
      write(output, NumberFound{.value = kPanelTemperature, .found = 1, .reserved = {}});
    }
    return true;
  case 414:
    if (auto set = read<NamedNumber>(input); set && named(set->object, "IOMF") &&
                                             (textOf(set->key) == "Brightness_Scale") &&
                                             !set->valueNull) {
      lightScale_ = set->value;
    }
    yes();
    return true;
  case 408:
    write(output, description_.clock);
    return true;

  case 411: {
    auto asked = read<MapWindow>(input);
    if (asked && (asked->index < description_.windows.size())) {
      const auto &window = description_.windows[asked->index];
      write(output, WindowMapped{.address = registerAddress(window.address),
                                 .physical = window.address,
                                 .size = window.size,
                                 .failure = 0});
    } else {
      write(output, WindowMapped{.address = 0, .physical = 0, .size = 0, .failure = 1});
    }
    return true;
  }
  case 452: {
    auto asked = read<MapPhysical>(input);
    auto known = asked && std::any_of(description_.windows.begin(), description_.windows.end(),
                                      [&](const Window &window) {
                                        return (asked->physical >= window.address) &&
                                               (asked->physical - window.address < window.size) &&
                                               (asked->size <=
                                                window.size - (asked->physical - window.address));
                                      });
    if (!known) {
      base::logWarning("%s asks for registers it has no use for.", description_.name.c_str());
      return true;
    }
    Given given;
    given.address = registerAddress(asked->physical);
    given.size = (asked->size + kPage - 1) & ~(kPage - 1);
    PhysicalMapped mapped{.address = given.address, .size = given.size, .memory = 0};
    mapped.memory = keep(std::move(given));
    write(output, mapped);
    return true;
  }
  case 451:
    if (auto asked = read<AllocateMemory>(input)) {
      if (auto given = give(asked->size)) {
        MemoryAllocated allocated{.physical = 0,
                                  .address = given->address,
                                  .size = (asked->size + kPage - 1) & ~(kPage - 1),
                                  .memory = 0};
        allocated.memory = keep(std::move(*given));
        write(output, allocated);
      }
    }
    return true;
  case 454:
    if (auto asked = read<uint32_t>(input)) {
      if (auto found = given_.find(*asked); found != given_.end()) {
        if (found->second.pages.valid()) {
          device_.unmap(found->second.pages.handle());
        }
        given_.erase(found);
        yes();
      }
    }
    return true;

  // A picture is on the screen, or never will be.
  case 589:
  case 592:
    if (auto identifier = read<uint32_t>(input)) {
      shown_ = *identifier;
      changed_.notify();
    }
    return true;

  case 593:
    wantsLight_ = true;
    return true;

  default:
    base::logWarning("%s calls a function there is none of: D%03u.", description_.name.c_str(),
                     number);
    return true;
  }
}
} // namespace desktop::apple_dcp
