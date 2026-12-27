/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB audio driver
 *   Desktop Drivers
 **********************************************************/
#include "../audio/input.h"
#include "../audio/output.h"
#include "../usb/client.h"
#include "uac.h"

#include <algorithm>
#include <array>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <bit>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

// Headphone adapters, headsets, speakers and microphones of the USB Audio Class. The driver binds a
// device's control interface and opens the streaming interfaces that belong to it, each of which is
// an output or an input. See drivers/usbaudio.md.
namespace desktop::usb_audio {
namespace {
constexpr const char *kInputClass = "audio-input";
constexpr size_t kPageSize = 0x1000;

// Class requests (1.0, 5.2.1; 2.0, 5.2.1), to an interface's unit or to an endpoint.
constexpr uint8_t kSetUnit = 0x21;
constexpr uint8_t kGetUnit = 0xa1;
constexpr uint8_t kSetEndpoint = 0x22;
constexpr uint8_t kSetCurrent = 0x01;
constexpr uint8_t kGetMinimum1 = 0x82;
constexpr uint8_t kGetMaximum1 = 0x83;
constexpr uint8_t kGetStep1 = 0x84;
constexpr uint8_t kCurrent2 = 0x01;
constexpr uint8_t kRange2 = 0x02;

// Controls, in a request's value: a feature unit's, a sampling frequency, and a version 2 selector.
constexpr uint8_t kMute = 0x01;
constexpr uint8_t kVolume = 0x02;
constexpr uint8_t kFrequency = 0x01;
constexpr uint8_t kSelect2 = 0x01;

// What the driver offers of the rates a device takes, in the order it prefers them.
constexpr uint32_t kRates[] = {48000, 44100, 96000, 88200, 192000, 176400,
                               32000, 24000, 22050, 16000, 11025,  8000};
constexpr audio_input::Limits kRecordLimits{{}, 64, 1024};

// Playback is sent in blocks of 4 ms, six ahead, so the bus has 24 ms to play while this driver is
// kept from running. With fewer than two under way, a block goes out with silence for what was not
// submitted.
constexpr uint32_t kBlocksPerSecond = 250;
constexpr uint32_t kPlayBlocks = 6;
constexpr int kLeastBlocks = 2;
constexpr std::chrono::microseconds kPlayReserve{kLeastBlocks * 1'000'000 / kBlocksPerSecond};

// Recording is read in blocks of the same length, of which the driver may be late by six.
constexpr uint32_t kRecordBlocks = 8;
// How long a recording may give nothing. Some microphones take a second to begin.
constexpr uint32_t kSilentBlocks = 2 * kBlocksPerSecond;

// The device's own rate is read about 60 times a second.
constexpr uint32_t kFeedbackPerSecond = 60;
constexpr uint32_t kFeedbackBlocks = 4;

// The most an endpoint moves in a service interval (UsbEndpoint's fields; USB 2.0, 5.6.3, and a
// SuperSpeed companion's count).
uint32_t intervalBytes(::UsbEndpoint::Reader endpoint) {
  return endpoint.getBytesPerInterval()
             ? endpoint.getBytesPerInterval()
             : uint32_t{endpoint.getMaxPacketSize()} * (endpoint.getMult() + 1u);
}

// A streaming interface: an output, or an input.
struct Interface {
  explicit Interface(base::Executor &executor) : usb(executor) {}

  usb::Usb usb;
  uint8_t number = 0;
  bool plays = false;
  Path path;
  // The version 2 clock its rate is set on, and whether it can be.
  uint8_t clock = 0;
  bool setsClock = false;
  std::vector<Format> formats;
  std::vector<uint32_t> rates;
  std::string identifier, name, identity;
};

class Device : public audio_output::Player, public audio_input::Recorder {
public:
  Device(base::Executor &executor, std::string node)
      : executor_(executor), node_(std::move(node)), usb_(executor), output(executor, *this),
        input(executor, *this), requests_(executor), changes_(executor) {}

  // Reads what the device describes. False declines it.
  base::Async<bool> open(base::Channel transport);
  bool records() const {
    return std::ranges::any_of(interfaces_, [](const auto &each) { return !each->plays; });
  }

  // Streams stop while the machine sleeps, and go on after.
  base::Async<bool> suspend();
  base::Async<bool> resume();

  // The device is gone.
  void remove();
  bool gone() const { return gone_; }

  base::Async<SystemCallError> preparePlayback(const std::string &output, uint32_t rate) override;
  base::Async<SystemCallError> startPlayback() override;
  base::Async<bool> stopPlayback() override;
  void submitted() override { fill(); }

  base::Async<SystemCallError> startRecording(const std::string &input, uint32_t rate,
                                              uint32_t frames) override;
  base::Async<bool> stopRecording() override;

private:
  // What one interface streams, while it does or is ready to. `run` moves whenever the stream
  // starts or stops, so that what waited on it across that knows it is over.
  struct Stream {
    Interface *interface = nullptr;
    uint32_t rate = 0;
    Format format;
    bool running = false;
    uint64_t run = 0;
    usb::Staging blocks;
    // A block's packets, and the bytes they have room for.
    uint32_t packets = 0, blockBytes = 0;
  };

  // Requests, one at a time through one buffer. False for one the device refused.
  base::Async<bool> get(uint8_t request, uint16_t value, uint8_t unit, std::span<uint8_t> into);
  base::Async<bool> set(uint8_t kind, uint16_t value, uint16_t index, std::vector<uint8_t> from);
  base::Async<bool> setUnit(uint8_t control, uint8_t channel, uint8_t unit,
                            std::vector<uint8_t> from);

  base::Async<bool> openStreaming(uint8_t number);
  base::Async<bool> findClock(Interface &interface, uint8_t terminal);
  void publish();

  // Opens the way sound takes, once after the device appears or loses its power: selectors, mutes,
  // and for playback volumes at 0 dB.
  base::Async<bool> openPath(Interface &interface);
  base::Async<bool> raise(uint8_t unit, uint8_t channel);
  // Selects a setting of `stream`'s interface that has its rate, the best the bus has room for.
  base::Async<SystemCallError> select(Stream &stream);
  base::Async<bool> setClock(const Interface &interface, uint32_t rate);
  // Starts a stream of an endpoint, with blocks of `packets` packets.
  base::Async<SystemCallError> begin(Interface &interface, const Endpoint &endpoint,
                                     uint32_t packets, uint32_t count, usb::Staging &blocks,
                                     uint32_t &blockBytes, uint32_t &taken);
  base::Async<bool> end(Interface &interface, uint8_t endpoint);
  // The interface back in the setting with no bandwidth, and allowed to sleep.
  base::Async<bool> rest(Interface &interface);

  // The streams themselves, with changes_ held.
  base::Async<SystemCallError> beginPlaying();
  base::Async<bool> endPlaying();
  base::Async<SystemCallError> beginRecording();
  base::Async<bool> endRecording();

  // Sends what was submitted, for as many blocks as are free.
  void fill();
  base::Task send(uint64_t run, uint32_t block, uint32_t frames, std::vector<uint16_t> lengths);
  base::Task follow(uint64_t run);
  base::Task record(uint64_t run);
  base::Task abandonRecording(uint64_t run);
  void recorded(const uint8_t *bytes, uint32_t frames);

  base::Executor &executor_;
  std::string node_;
  usb::Usb usb_;
  usb::Staging control_;
  bool fullSpeed_ = false;
  uint8_t number_ = 0;
  uint16_t vendor_ = 0, product_ = 0;
  std::string label_;
  Topology topology_;
  std::vector<std::unique_ptr<Interface>> interfaces_;
  // Those whose way is open.
  std::vector<uint8_t> opened_;

public:
  audio_output::OutputDevice output;
  audio_input::InputDevice input;

private:
  base::AsyncMutex requests_;
  // Held while a stream is made ready, starts or stops, and from a suspend until waking.
  base::AsyncMutex changes_;
  std::optional<base::AsyncMutex::Guard> suspended_;
  bool resumePlaying_ = false, resumeRecording_ = false;
  bool gone_ = false;

  Stream playing_;
  Pacer pacer_;
  // The blocks being sent, a bit each, and how many submitted frames each holds.
  uint32_t sending_ = 0;
  std::array<uint32_t, kPlayBlocks> held_{};
  std::vector<int16_t> samples_;
  usb::Staging feedback_;
  uint32_t feedbackBytes_ = 0;
  uint64_t reportedRate_ = 0;

  Stream recording_;
  // The period being put together, the frames it has, those lost before it, and when it began.
  std::vector<int16_t> period_;
  uint32_t filled_ = 0;
  uint64_t lost_ = 0;
  // Blocks in a row that held nothing.
  uint32_t silent_ = 0;
};

base::Async<bool> Device::get(uint8_t request, uint16_t value, uint8_t unit,
                              std::span<uint8_t> into) {
  auto held = co_await requests_.lock();
  auto index = static_cast<uint16_t>((unit << 8) | number_);
  auto answer = co_await usb_.control(kGetUnit, request, value, index, &control_, into.size());
  if (!answer.ok() || (answer.transferred < into.size())) {
    co_return false;
  }
  memcpy(into.data(), control_.memory, into.size());
  co_return true;
}

base::Async<bool> Device::set(uint8_t kind, uint16_t value, uint16_t index,
                              std::vector<uint8_t> from) {
  auto held = co_await requests_.lock();
  memcpy(control_.memory, from.data(), from.size());
  co_return (co_await usb_.control(kind, kSetCurrent, value, index, &control_, from.size())).ok();
}

base::Async<bool> Device::setUnit(uint8_t control, uint8_t channel, uint8_t unit,
                                  std::vector<uint8_t> from) {
  co_return co_await set(kSetUnit, static_cast<uint16_t>((control << 8) | channel),
                         static_cast<uint16_t>((unit << 8) | number_), std::move(from));
}

base::Async<bool> Device::open(base::Channel transport) {
  usb_.open(std::move(transport));
  auto information = co_await usb_.client().infoRequest().send();
  if (!information.ok()) {
    co_return false;
  }
  auto interface = information.results().getInterface();
  auto descriptors = interface.getDescriptors();
  number_ = interface.getInterfaceNumber();
  vendor_ = interface.getDeviceVendor();
  product_ = interface.getDeviceProduct();
  fullSpeed_ =
      (interface.getSpeed() == ::UsbSpeed::FULL) || (interface.getSpeed() == ::UsbSpeed::LOW);
  if ((interface.getInterfaceClass() != kClassAudio) ||
      (interface.getInterfaceSubclass() != kSubclassControl) ||
      !parseTopology({descriptors.begin(), descriptors.size()}, topology_)) {
    base::logInfo("Declining %s: USB %04x:%04x describes no audio this driver takes.",
                  node_.c_str(), vendor_, product_);
    co_return false;
  }
  try {
    control_.create(kPageSize);
  } catch (const std::exception &thrown) {
    base::logError("Declining %s: no memory for its requests (%s).", node_.c_str(), thrown.what());
    co_return false;
  }
  label_ = co_await usb_.productName(control_);
  if (label_.empty()) {
    label_ = "USB Audio";
  }

  if (topology_.version == Version::kOne) {
    for (auto number : topology_.streaming) {
      (void)co_await openStreaming(number);
    }
  } else {
    for (unsigned number = number_ + 1u; number < 0x100; ++number) {
      if (!co_await openStreaming(static_cast<uint8_t>(number))) {
        break;
      }
    }
  }
  if (interfaces_.empty()) {
    base::logInfo("Declining %s: USB %04x:%04x streams nothing this driver takes.", node_.c_str(),
                  vendor_, product_);
    co_return false;
  }
  auto allow = usb_.client().allowSuspendRequest();
  allow.setAllowed(true);
  (void)co_await allow.send();
  publish();
  co_return true;
}

// Takes a streaming interface that plays or records something. False where interface `number` is
// not one of this function's.
base::Async<bool> Device::openStreaming(uint8_t number) {
  auto request = usb_.client().openInterfaceRequest();
  request.setNumber(number);
  auto reached = co_await request.send();
  if (!reached.ok()) {
    co_return false;
  }
  auto made = std::make_unique<Interface>(executor_);
  made->number = number;
  made->usb.open(reached.handles.device.take());
  auto information = co_await made->usb.client().infoRequest().send();
  if (!information.ok()) {
    co_return false;
  }
  auto described = information.results().getInterface();
  if ((described.getInterfaceClass() != kClassAudio) ||
      (described.getInterfaceSubclass() == kSubclassControl)) {
    co_return false;
  }
  if (described.getInterfaceSubclass() != kSubclassStreaming) {
    co_return true;
  }

  for (auto alternate : described.getAlternateSettings()) {
    auto bytes = alternate.getDescriptors();
    Setting setting{alternate.getNumber(), {bytes.begin(), bytes.size()}, {}};
    for (auto endpoint : alternate.getEndpoints()) {
      setting.endpoints.push_back({endpoint.getAddress(), endpoint.getAttributes(),
                                   endpoint.getInterval(), intervalBytes(endpoint)});
    }
    auto format = parseFormat(topology_.version, setting);
    // Every setting of an interface reaches the same terminal the same way round.
    if (format && (made->formats.empty() || ((format->plays == made->formats[0].plays) &&
                                             (format->terminal == made->formats[0].terminal)))) {
      base::logDebug("%s: setting %u.%u %s %u channel(s) of %u bytes, %u bytes an interval%s.",
                     node_.c_str(), number, format->setting, format->plays ? "plays" : "records",
                     format->channels, format->sampleBytes, format->data.bytes,
                     format->feedback.address ? ", with feedback" : "");
      made->formats.push_back(std::move(*format));
    }
  }
  if (made->formats.empty()) {
    co_return true;
  }
  auto terminal = made->formats[0].terminal;
  made->plays = made->formats[0].plays;
  auto path = made->plays ? topology_.playing(terminal) : topology_.recording(terminal);
  if (!path) {
    base::logInfo("%s: interface %u's sound goes nowhere this driver knows.", node_.c_str(),
                  number);
    co_return true;
  }
  made->path = std::move(*path);
  if ((topology_.version == Version::kTwo) && !co_await findClock(*made, terminal)) {
    co_return true;
  }
  if (topology_.version == Version::kOne) {
    made->rates.assign(std::begin(kRates), std::end(kRates));
  }
  std::erase_if(made->rates,
                [&](uint32_t rate) { return choose(made->formats, rate, fullSpeed_).empty(); });
  if (made->rates.empty()) {
    base::logInfo("%s: interface %u streams at no rate this driver offers.", node_.c_str(), number);
    co_return true;
  }
  auto allow = made->usb.client().allowSuspendRequest();
  allow.setAllowed(true);
  (void)co_await allow.send();
  interfaces_.push_back(std::move(made));
  co_return true;
}

// The clock a version 2 terminal runs on, through selectors as they are set, and its rates.
base::Async<bool> Device::findClock(Interface &interface, uint8_t terminal) {
  const auto *link = topology_.find(terminal);
  auto id = link ? link->clock : uint8_t{0};
  const Unit *clock = nullptr;
  for (size_t step = 0; step <= topology_.units.size(); ++step) {
    clock = topology_.find(id);
    if (!clock || (clock->kind == Unit::Kind::kClock) || clock->sources.empty()) {
      break;
    }
    size_t pin = 1;
    if (clock->kind == Unit::Kind::kClockSelector) {
      std::array<uint8_t, 1> chosen{};
      if (co_await get(kCurrent2, kSelect2 << 8, id, chosen)) {
        pin = std::clamp<size_t>(chosen[0], 1, clock->sources.size());
      }
    }
    id = clock->sources[pin - 1];
  }
  if (!clock || (clock->kind != Unit::Kind::kClock)) {
    base::logWarning("%s: interface %u has no clock.", node_.c_str(), interface.number);
    co_return false;
  }
  interface.clock = clock->id;
  interface.setsClock = clock->setsRate;

  // How many ranges there are, then all of them.
  std::array<uint8_t, 2> count{};
  if (co_await get(kRange2, kFrequency << 8, interface.clock, count)) {
    auto ranges = std::min<size_t>(count[0] | (count[1] << 8), 64);
    std::vector<uint8_t> answer(2 + 12 * ranges);
    if (co_await get(kRange2, kFrequency << 8, interface.clock, answer)) {
      for (auto rate : kRates) {
        if (rangeHolds(answer, rate)) {
          interface.rates.push_back(rate);
        }
      }
    }
  }
  if (interface.rates.empty() || !interface.setsClock) {
    std::array<uint8_t, 4> now{};
    if (co_await get(kCurrent2, kFrequency << 8, interface.clock, now)) {
      interface.rates = {uint32_t{now[0]} | (uint32_t{now[1]} << 8) | (uint32_t{now[2]} << 16) |
                         (uint32_t{now[3]} << 24)};
      interface.setsClock = false;
    }
  }
  co_return !interface.rates.empty();
}

// Lists the outputs and inputs. A device with one of a kind goes by its own name, and one with
// several says which each is. The rates are those all of a kind take, since a device answers for
// them together: an output that shares none with the first is left out.
void Device::publish() {
  auto common = [](std::vector<uint32_t> some, const std::vector<uint32_t> &others) {
    std::erase_if(some,
                  [&](uint32_t rate) { return std::ranges::find(others, rate) == others.end(); });
    return some;
  };
  auto several = [&](bool plays) {
    return std::ranges::count_if(interfaces_,
                                 [&](const auto &each) { return each->plays == plays; }) > 1;
  };
  auto headset =
      std::ranges::any_of(interfaces_, [](const auto &each) { return worn(each->path.terminal); });
  audio_output::Limits play{{}, kPlayReserve};
  auto capture = kRecordLimits;
  std::vector<audio_output::Output> outputs;
  std::vector<audio_input::Input> inputs;
  for (auto &interface : interfaces_) {
    char text[32];
    snprintf(text, sizeof(text), "interface-%u", interface->number);
    interface->identifier = text;
    snprintf(text, sizeof(text), "usb:%04x:%04x:%02x", vendor_, product_, interface->number);
    interface->identity = text;
    const auto *what = nameOf(interface->path.terminal, interface->plays);
    interface->name = several(interface->plays) ? label_ + " (" + what + ")" : label_;
    auto &rates = interface->plays ? play.rates : capture.rates;
    auto shared = rates.empty() ? interface->rates : common(rates, interface->rates);
    if (shared.empty()) {
      base::logInfo("%s: %s shares no rate with the rest, so it is not offered.", node_.c_str(),
                    interface->name.c_str());
      continue;
    }
    rates = std::move(shared);
    if (interface->plays) {
      outputs.push_back({interface->identifier, interface->name, interface->identity,
                         worn(interface->path.terminal) ? audio_output::Kind::USB_HEADPHONES
                                                        : audio_output::Kind::USB});
    } else {
      inputs.push_back({interface->identifier, interface->name, interface->identity,
                        headset ? audio_input::Kind::USB_HEADSET : audio_input::Kind::WIRED});
    }
    std::string offered;
    for (auto rate : interface->rates) {
      offered += (offered.empty() ? "" : ", ") + std::to_string(rate);
    }
    base::logInfo("Took %s: \"%s\", USB %04x:%04x, audio class %u, %s at %s Hz.", node_.c_str(),
                  interface->name.c_str(), vendor_, product_,
                  (topology_.version == Version::kTwo) ? 2 : 1, what, offered.c_str());
  }
  output.describe(std::move(play));
  output.publish(std::move(outputs));
  input.describe(std::move(capture));
  input.publish(std::move(inputs));
}

base::Async<bool> Device::openPath(Interface &interface) {
  if (std::ranges::find(opened_, interface.number) != opened_.end()) {
    co_return true;
  }
  auto two = topology_.version == Version::kTwo;
  for (auto [unit, pin] : interface.path.selections) {
    if (!co_await setUnit(two ? kSelect2 : 0, 0, unit, {pin})) {
      base::logWarning("%s: selector %u did not take input %u.", node_.c_str(), unit, pin);
    }
  }
  for (auto id : interface.path.features) {
    const auto *unit = topology_.find(id);
    for (size_t channel = 0; unit && (channel < unit->controls.size()); ++channel) {
      auto number = static_cast<uint8_t>(channel);
      if (unit->controls[channel].mute && !co_await setUnit(kMute, number, id, {0})) {
        base::logWarning("%s: unit %u did not unmute channel %zu.", node_.c_str(), id, channel);
      }
      // A microphone keeps the level the device begins with.
      if (interface.plays && unit->controls[channel].volume) {
        (void)co_await raise(id, number);
      }
    }
  }
  opened_.push_back(interface.number);
  co_return true;
}

// Sets a volume control at 0 dB, or as near below it as it goes: the Audio service turns the
// samples down.
base::Async<bool> Device::raise(uint8_t unit, uint8_t channel) {
  auto value = static_cast<uint16_t>((kVolume << 8) | channel);
  auto number = [](uint8_t low, uint8_t high) { return static_cast<int16_t>(low | (high << 8)); };
  VolumeRange range;
  auto known = false;
  if (topology_.version == Version::kTwo) {
    std::array<uint8_t, 8> answer{};
    known = co_await get(kRange2, value, unit, answer) && (answer[0] || answer[1]);
    range = {number(answer[2], answer[3]), number(answer[4], answer[5]),
             number(answer[6], answer[7])};
  } else {
    std::array<uint8_t, 2> lowest{}, highest{}, step{};
    known = co_await get(kGetMinimum1, value, unit, lowest) &&
            co_await get(kGetMaximum1, value, unit, highest);
    (void)co_await get(kGetStep1, value, unit, step);
    range = {number(lowest[0], lowest[1]), number(highest[0], highest[1]),
             number(step[0], step[1])};
  }
  if (!known || (range.maximum < range.minimum)) {
    base::logWarning("%s: unit %u gives no range for channel %u's volume.", node_.c_str(), unit,
                     channel);
    co_return false;
  }
  auto level = unity(range);
  auto okay = co_await setUnit(kVolume, channel, unit,
                               {static_cast<uint8_t>(level), static_cast<uint8_t>(level >> 8)});
  base::logDebug("%s: unit %u's channel %u is at %.1f dB of %.1f to %.1f%s.", node_.c_str(), unit,
                 channel, level / 256.0, range.minimum / 256.0, range.maximum / 256.0,
                 okay ? "" : ", which it refused");
  co_return okay;
}

base::Async<bool> Device::setClock(const Interface &interface, uint32_t rate) {
  auto read = [&]() -> base::Async<uint32_t> {
    std::array<uint8_t, 4> now{};
    auto okay = co_await get(kCurrent2, kFrequency << 8, interface.clock, now);
    co_return okay ? uint32_t{now[0]} | (uint32_t{now[1]} << 8) | (uint32_t{now[2]} << 16) |
                         (uint32_t{now[3]} << 24)
                   : 0;
  };
  if (!interface.setsClock || (co_await read() == rate)) {
    co_return true;
  }
  if (!co_await setUnit(kFrequency, 0, interface.clock,
                        {static_cast<uint8_t>(rate), static_cast<uint8_t>(rate >> 8),
                         static_cast<uint8_t>(rate >> 16), static_cast<uint8_t>(rate >> 24)})) {
    co_return false;
  }
  // A clock that cannot be read is taken at its word.
  auto now = co_await read();
  co_return !now || (now == rate);
}

base::Async<SystemCallError> Device::select(Stream &stream) {
  auto &interface = *stream.interface;
  auto rate = stream.rate;
  // Both directions of a device usually share a clock.
  const auto &other = interface.plays ? recording_ : playing_;
  if (interface.clock && other.interface && (other.interface->clock == interface.clock) &&
      (other.rate != rate)) {
    base::logWarning("%s cannot %s at %u Hz while its clock runs at %u Hz.", node_.c_str(),
                     interface.plays ? "play" : "record", rate, other.rate);
    co_return SystemCallError::kBusy;
  }
  auto wake = interface.usb.client().allowSuspendRequest();
  (void)co_await wake.send();
  (void)co_await openPath(interface);
  if (interface.clock && !co_await setClock(interface, rate)) {
    base::logWarning("%s: clock %u did not take %u Hz.", node_.c_str(), interface.clock, rate);
    co_return gone_ ? SystemCallError::kCanceled : SystemCallError::kNotReady;
  }

  auto status = SystemCallError::kNotReady;
  for (const auto &format : choose(interface.formats, rate, fullSpeed_)) {
    auto request = interface.usb.client().selectAlternateRequest();
    request.setSetting(format.setting);
    auto selected = co_await request.send();
    if (!selected.ok()) {
      status = selected.status();
      if (status == SystemCallError::kCanceled) {
        break;
      }
      continue;
    }
    // Some devices with one rate refuse to be told it.
    if (format.setsRate &&
        !co_await set(kSetEndpoint, kFrequency << 8, format.data.address,
                      {static_cast<uint8_t>(rate), static_cast<uint8_t>(rate >> 8),
                       static_cast<uint8_t>(rate >> 16)}) &&
        (format.rates.size() != 1)) {
      base::logWarning("%s: setting %u.%u did not take %u Hz.", node_.c_str(), interface.number,
                       format.setting, rate);
      status = SystemCallError::kNotReady;
      continue;
    }
    stream.format = format;
    co_return SystemCallError::kSuccess;
  }
  base::logWarning("%s: no setting of interface %u would stream at %u Hz (%ld).", node_.c_str(),
                   interface.number, rate, static_cast<long>(status));
  co_return status;
}

base::Async<bool> Device::rest(Interface &interface) {
  if (gone_) {
    co_return false;
  }
  auto request = interface.usb.client().selectAlternateRequest();
  request.setSetting(0);
  (void)co_await request.send();
  auto allow = interface.usb.client().allowSuspendRequest();
  allow.setAllowed(true);
  co_return (co_await allow.send()).ok();
}

base::Async<SystemCallError> Device::begin(Interface &interface, const Endpoint &endpoint,
                                           uint32_t packets, uint32_t count, usb::Staging &blocks,
                                           uint32_t &blockBytes, uint32_t &taken) {
  blockBytes = packets * endpoint.bytes;
  try {
    if (blocks.size < size_t{blockBytes} * count) {
      blocks = {};
      blocks.create(size_t{blockBytes} * count);
    }
  } catch (const std::exception &) {
    co_return SystemCallError::kNoMemory;
  }
  auto request = interface.usb.client().startStreamRequest();
  request.setEndpoint(endpoint.address);
  request.setBlockSize(blockBytes);
  request.setBlocks(count);
  request.handles.buffer = blocks.pages.duplicate();
  auto started = co_await request.send();
  if (!started.ok()) {
    base::logWarning("%s: endpoint %02x did not start (%ld).", node_.c_str(), endpoint.address,
                     static_cast<long>(started.status()));
    co_return started.status();
  }
  taken = started.results().getPackets();
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Device::end(Interface &interface, uint8_t endpoint) {
  auto request = interface.usb.client().stopStreamRequest();
  request.setEndpoint(endpoint);
  co_return (co_await request.send()).ok();
}

base::Async<SystemCallError> Device::preparePlayback(const std::string &output, uint32_t rate) {
  auto held = co_await changes_.lock();
  auto found = std::ranges::find_if(
      interfaces_, [&](const auto &each) { return each->plays && (each->identifier == output); });
  if (gone_ || (found == interfaces_.end())) {
    co_return gone_ ? SystemCallError::kCanceled : SystemCallError::kNotFound;
  }
  playing_.interface = found->get();
  playing_.rate = rate;
  auto status = co_await select(playing_);
  if (status != SystemCallError::kSuccess) {
    (void)co_await rest(*playing_.interface);
    playing_.interface = nullptr;
  }
  co_return status;
}

base::Async<SystemCallError> Device::startPlayback() {
  auto held = co_await changes_.lock();
  co_return co_await beginPlaying();
}

base::Async<bool> Device::stopPlayback() {
  auto held = co_await changes_.lock();
  if (auto *interface = std::exchange(playing_.interface, nullptr)) {
    playing_.interface = interface;
    (void)co_await endPlaying();
    playing_.interface = nullptr;
    (void)co_await rest(*interface);
  }
  co_return true;
}

base::Async<SystemCallError> Device::beginPlaying() {
  if (gone_ || !playing_.interface) {
    co_return SystemCallError::kCanceled;
  }
  auto &interface = *playing_.interface;
  const auto &format = playing_.format;
  auto intervals = intervalsPerSecond(fullSpeed_, format.data.interval);
  auto status = co_await begin(interface, format.data, std::max(1u, intervals / kBlocksPerSecond),
                               kPlayBlocks, playing_.blocks, playing_.blockBytes, playing_.packets);
  if (status != SystemCallError::kSuccess) {
    co_return status;
  }
  pacer_ = Pacer(playing_.rate, fullSpeed_, format.data.interval,
                 format.data.bytes / format.frameBytes());
  sending_ = 0;
  reportedRate_ = 0;
  playing_.running = true;
  auto run = ++playing_.run;

  // Without its feedback the device plays on at the nominal rate, and drops or repeats a sample now
  // and then.
  if (format.feedback.address) {
    auto each = intervalsPerSecond(fullSpeed_, format.feedback.interval);
    auto packets = std::clamp(each / kFeedbackPerSecond, 1u, 64u);
    uint32_t taken = 0;
    if (co_await begin(interface, format.feedback, packets, kFeedbackBlocks, feedback_,
                       feedbackBytes_, taken) == SystemCallError::kSuccess) {
      executor_.spawn(follow(run));
    }
  }
  base::logDebug("%s plays %u Hz in setting %u.%u: %u channel(s) of %u bytes, %u packets a block.",
                 node_.c_str(), playing_.rate, interface.number, format.setting, format.channels,
                 format.sampleBytes, playing_.packets);
  fill();
  co_return SystemCallError::kSuccess;
}

// What was under way counts as played, so that a session goes on after waking.
base::Async<bool> Device::endPlaying() {
  if (!std::exchange(playing_.running, false)) {
    co_return true;
  }
  ++playing_.run;
  if (!gone_) {
    (void)co_await end(*playing_.interface, playing_.format.data.address);
    if (playing_.format.feedback.address) {
      (void)co_await end(*playing_.interface, playing_.format.feedback.address);
    }
  }
  for (uint32_t block = 0; block < kPlayBlocks; ++block) {
    if (std::exchange(sending_, sending_ & ~(1u << block)) & (1u << block)) {
      output.played(held_[block]);
    }
  }
  co_return true;
}

void Device::fill() {
  while (playing_.running) {
    auto block = static_cast<uint32_t>(std::countr_one(sending_));
    if ((block >= kPlayBlocks) || ((output.waiting() < pacer_.most(playing_.packets)) &&
                                   (std::popcount(sending_) >= kLeastBlocks))) {
      return;
    }
    const auto &format = playing_.format;
    std::vector<uint16_t> lengths(playing_.packets);
    uint32_t frames = 0;
    for (auto &length : lengths) {
      auto count = pacer_.next();
      length = static_cast<uint16_t>(count * format.frameBytes());
      frames += count;
    }
    samples_.resize(size_t{frames} * 2);
    held_[block] = output.take(samples_.data(), frames);
    encode(format, samples_, playing_.blocks.memory + size_t{block} * playing_.blockBytes);
    sending_ |= 1u << block;
    executor_.spawn(send(playing_.run, block, held_[block], std::move(lengths)));
  }
}

base::Task Device::send(uint64_t run, uint32_t block, uint32_t frames,
                        std::vector<uint16_t> lengths) {
  auto request = playing_.interface->usb.client().sendBlockRequest();
  request.setEndpoint(playing_.format.data.address);
  request.setBlock(block);
  auto list = request.initLengths(static_cast<unsigned>(lengths.size()));
  for (unsigned index = 0; index < lengths.size(); ++index) {
    list.set(index, lengths[index]);
  }
  auto sent = co_await request.send();
  if (run != playing_.run) {
    co_return;
  }
  sending_ &= ~(1u << block);
  output.played(frames);
  if (sent.ok()) {
    fill();
    co_return;
  }
  // Nothing here ended the stream, so the device is going.
  base::logWarning("%s stopped playing (%ld).", node_.c_str(), static_cast<long>(sent.status()));
  playing_.running = false;
  playing_.interface = nullptr;
  ++playing_.run;
  output.shutdown();
}

// Reads how fast the device plays, for the packets to follow.
base::Task Device::follow(uint64_t run) {
  auto &usb = playing_.interface->usb;
  auto endpoint = playing_.format.feedback.address;
  while (run == playing_.run) {
    auto request = usb.client().nextBlockRequest();
    request.setEndpoint(endpoint);
    auto block = co_await request.send();
    if (!block.ok() || (run != playing_.run)) {
      co_return;
    }
    const auto *bytes = feedback_.memory + size_t{block.results().getBlock()} * feedbackBytes_;
    for (auto packet : block.results().getPackets()) {
      if (!packet.getLost() && packet.getLength()) {
        (void)pacer_.follow({bytes, packet.getLength()});
      }
      bytes += packet.getLength();
    }
    if (!reportedRate_ && (pacer_.millihertz() / 1000 != playing_.rate)) {
      reportedRate_ = pacer_.millihertz();
      base::logDebug("%s plays at %.1f Hz by its own clock.", node_.c_str(),
                     static_cast<double>(reportedRate_) / 1000);
    }
  }
}

base::Async<SystemCallError> Device::startRecording(const std::string &input, uint32_t rate,
                                                    uint32_t frames) {
  auto held = co_await changes_.lock();
  auto found = std::ranges::find_if(
      interfaces_, [&](const auto &each) { return !each->plays && (each->identifier == input); });
  if (gone_ || (found == interfaces_.end())) {
    co_return gone_ ? SystemCallError::kCanceled : SystemCallError::kNotFound;
  }
  recording_.interface = found->get();
  recording_.rate = rate;
  period_.assign(size_t{frames} * 2, 0);
  auto status = co_await select(recording_);
  if (status == SystemCallError::kSuccess) {
    status = co_await beginRecording();
  }
  if (status != SystemCallError::kSuccess) {
    (void)co_await rest(*recording_.interface);
    recording_.interface = nullptr;
  }
  co_return status;
}

base::Async<bool> Device::stopRecording() {
  auto held = co_await changes_.lock();
  if (recording_.interface) {
    (void)co_await endRecording();
    (void)co_await rest(*std::exchange(recording_.interface, nullptr));
  }
  co_return true;
}

base::Async<SystemCallError> Device::beginRecording() {
  if (gone_ || !recording_.interface) {
    co_return SystemCallError::kCanceled;
  }
  const auto &format = recording_.format;
  auto intervals = intervalsPerSecond(fullSpeed_, format.data.interval);
  auto status =
      co_await begin(*recording_.interface, format.data, std::max(1u, intervals / kBlocksPerSecond),
                     kRecordBlocks, recording_.blocks, recording_.blockBytes, recording_.packets);
  if (status != SystemCallError::kSuccess) {
    co_return status;
  }
  filled_ = silent_ = 0;
  lost_ = 0;
  recording_.running = true;
  executor_.spawn(record(++recording_.run));
  base::logDebug("%s records %u Hz in setting %u.%u: %u channel(s) of %u bytes.", node_.c_str(),
                 recording_.rate, recording_.interface->number, format.setting, format.channels,
                 format.sampleBytes);
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Device::endRecording() {
  if (std::exchange(recording_.running, false)) {
    ++recording_.run;
    if (!gone_) {
      (void)co_await end(*recording_.interface, recording_.format.data.address);
    }
  }
  co_return true;
}

base::Task Device::record(uint64_t run) {
  auto &usb = recording_.interface->usb;
  const auto format = recording_.format;
  auto rate = recording_.rate;
  auto periodFrames = static_cast<uint32_t>(period_.size() / 2);
  // What a packet holds on average, for those that never came.
  Pacer nominal(rate, fullSpeed_, format.data.interval, format.data.bytes / format.frameBytes());
  while (run == recording_.run) {
    auto request = usb.client().nextBlockRequest();
    request.setEndpoint(format.data.address);
    auto block = co_await request.send();
    if (run != recording_.run) {
      co_return;
    }
    if (!block.ok()) {
      base::logWarning("%s stopped recording (%ld).", node_.c_str(),
                       static_cast<long>(block.status()));
      executor_.spawn(abandonRecording(run));
      co_return;
    }

    // Blocks dropped before this one leave a gap, and with it goes the period they were part of.
    auto results = block.results();
    if (auto dropped = results.getDropped()) {
      lost_ += std::exchange(filled_, 0);
      for (uint64_t packet = 0; packet < uint64_t{dropped} * recording_.packets; ++packet) {
        lost_ += nominal.next();
      }
    }
    uint32_t left = 0;
    for (auto packet : results.getPackets()) {
      left += packet.getLost() ? 0 : packet.getLength() / format.frameBytes();
    }
    silent_ = left ? 0 : silent_ + 1;
    if (silent_ >= kSilentBlocks) {
      base::logWarning("%s sends no sound.", node_.c_str());
      executor_.spawn(abandonRecording(run));
      co_return;
    }

    const auto *bytes =
        recording_.blocks.memory + size_t{results.getBlock()} * recording_.blockBytes;
    for (auto packet : results.getPackets()) {
      auto lost = packet.getLost();
      auto frames = lost ? nominal.next() : packet.getLength() / format.frameBytes();
      const auto *from = bytes;
      while (frames) {
        auto count = std::min(frames, periodFrames - filled_);
        std::span<int16_t> into(period_.data() + size_t{filled_} * 2, size_t{count} * 2);
        if (lost) {
          std::ranges::fill(into, int16_t{0});
        } else {
          decode(format, from, into);
          from += size_t{count} * format.frameBytes();
          left -= count;
        }
        filled_ += count;
        frames -= count;
        if (filled_ == periodFrames) {
          // The block's last frame arrived at its time, and the period's first this long before.
          auto before = (uint64_t{left} + periodFrames) * 1'000'000 / rate;
          input.deliver(period_.data(), results.getTime() - std::min(results.getTime(), before),
                        std::exchange(lost_, 0));
          filled_ = 0;
        }
      }
      bytes += packet.getLength();
    }
  }
}

base::Task Device::abandonRecording(uint64_t run) {
  auto held = co_await changes_.lock();
  if (run != recording_.run) {
    co_return;
  }
  (void)co_await endRecording();
  (void)co_await rest(*std::exchange(recording_.interface, nullptr));
  input.ended(SystemCallError::kTimedOut);
}

base::Async<bool> Device::suspend() {
  auto held = co_await changes_.lock();
  auto played = playing_.running, recorded = recording_.running;
  (void)co_await endPlaying();
  (void)co_await endRecording();
  resumePlaying_ = played;
  resumeRecording_ = recorded;
  suspended_.emplace(std::move(held));
  co_return true;
}

// The device may have lost its power, and with it its setting, rate, mutes and volumes.
base::Async<bool> Device::resume() {
  opened_.clear();
  if (playing_.interface && !gone_) {
    auto status = co_await select(playing_);
    if ((status == SystemCallError::kSuccess) && resumePlaying_) {
      status = co_await beginPlaying();
    }
    if (status != SystemCallError::kSuccess) {
      base::logError("%s did not play again after waking (%ld).", node_.c_str(),
                     static_cast<long>(status));
      playing_.interface = nullptr;
      output.shutdown();
    }
  }
  if (recording_.interface && !gone_) {
    auto status = co_await select(recording_);
    if ((status == SystemCallError::kSuccess) && resumeRecording_) {
      status = co_await beginRecording();
    }
    if (status != SystemCallError::kSuccess) {
      base::logError("%s did not record again after waking (%ld).", node_.c_str(),
                     static_cast<long>(status));
      recording_.interface = nullptr;
      input.ended(SystemCallError::kTimedOut);
    }
  }
  suspended_.reset();
  co_return true;
}

void Device::remove() {
  gone_ = true;
  playing_.running = recording_.running = false;
  ++playing_.run;
  ++recording_.run;
  output.shutdown();
  input.shutdown();
}

struct Bound : rpc::DeviceProvider::Service {
  Bound(base::Executor &executor, std::string name)
      : executor(executor), device(executor, std::move(name)) {}

  base::Channel serve() {
    auto pair = base::Channel::create();
    server = std::make_unique<rpc::DeviceProvider::Server>(executor, std::move(pair.first), *this);
    server->start();
    return std::move(pair.second);
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (device.gone()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto client = context.paramHandles.client.take();
    if (context.params().getClass() == kInputClass) {
      device.input.connect(std::move(client));
    } else {
      device.output.connect(std::move(client));
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device.remove();
    context.reply();
    co_return;
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    (void)co_await device.suspend();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await device.resume();
    context.reply();
    co_return;
  }

  base::Executor &executor;
  Device device;
  std::unique_ptr<rpc::DeviceProvider::Server> server;
};

class UsbAudio : public rpc::DriverProvider::Service {
public:
  explicit UsbAudio(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    auto bound = std::make_unique<Bound>(executor_, std::move(name));
    if (!co_await bound->device.open(context.paramHandles.transport.take())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (bound->device.records()) {
      context.results().initPresents(1).set(0, kInputClass);
    }
    context.handles.provider = bound->serve();
    context.reply();
    bound_.push_back(std::move(bound));
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Bound>> bound_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, UsbAudio &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  UsbAudio &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::usb_audio

int main(int, char *[], char *[]) {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }

  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  usb_audio::UsbAudio driver(executor);
  usb_audio::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, base::Channel(provider), answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
