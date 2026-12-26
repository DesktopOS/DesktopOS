/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The codec in Intel's display engine
 *   Desktop Drivers
 **********************************************************/
#include "displaycodec.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <stdexcept>

namespace desktop::intelaudio {
namespace {
constexpr uint32_t kCodec = 0x80862823;
// The widget with Intel's own verb, which shows every pin and converter and turns on DisplayPort
// 1.2's.
constexpr uint8_t kVendorNode = 0x02;
constexpr uint16_t kGetVendor = 0xf81, kSetVendor = 0x781;
constexpr uint32_t kAllWidgets = 0x01, kDisplayPort12 = 0x02;

constexpr uint16_t kGetParameter = 0xf00;
constexpr uint8_t kIdentity = 0x00, kNodes = 0x04, kFunction = 0x05, kWidget = 0x09;
constexpr uint8_t kPinCapabilities = 0x0c, kConnections = 0x0e, kDevices = 0x15;
constexpr uint32_t kAudioFunction = 1;
// A widget's capabilities, with its type above them.
constexpr uint32_t kOutputAmplifier = 1u << 2, kStripes = 1u << 5, kDigital = 1u << 9;
constexpr uint32_t kPowered = 1u << 10;
constexpr uint32_t kOutput = 0, kPin = 4;
constexpr uint32_t kHdmi = 1u << 7, kDisplayPort = 1u << 24;

constexpr uint16_t kSetFormat = 0x200, kSetAmplifier = 0x300, kGetSelection = 0xf01;
constexpr uint16_t kSetSelection = 0x701, kGetConnections = 0xf02, kSetPower = 0x705;
constexpr uint16_t kGetPower = 0xf05, kSetStream = 0x706, kSetPinControl = 0x707;
constexpr uint16_t kGetSense = 0xf09, kGetDigital = 0xf0d, kSetDigital = 0x70d;
constexpr uint16_t kSetCodingType = 0x73e, kSetStripe = 0x724, kSetChannelCount = 0x72d;
constexpr uint16_t kSetInfoIndex = 0x730, kSetInfoByte = 0x731, kSetInfoSending = 0x732;
constexpr uint16_t kSetSlot = 0x734, kSetDevice = 0x735;
constexpr uint16_t kD0 = 0, kD3 = 3, kUnmuted = 0xb000, kPinOutput = 0x40;
constexpr uint32_t kDigitalEnable = 0x01, kNotAudio = 0x20, kCodingType = 0x0f;
constexpr uint16_t kSendAlways = 0xc0;

void require(bool condition, const char *reason) {
  if (!condition)
    throw std::runtime_error(reason);
}
} // namespace

const DisplayCodec::Pin *DisplayCodec::find(uint8_t port) const {
  auto node = pinOf(port);
  auto found = std::ranges::find(pins_, node, &Pin::node);
  return node && found != pins_.end() ? &*found : nullptr;
}

base::Async<uint32_t> DisplayCodec::parameter(uint8_t node, uint8_t which) {
  co_return co_await link_.send(node, kGetParameter, which);
}

// The converters a pin can take, in the order its selection numbers them, a range written out.
base::Async<std::vector<uint8_t>> DisplayCodec::connections(uint8_t node) {
  std::vector<uint8_t> found;
  auto length = co_await parameter(node, kConnections);
  bool wide = length & 0x80;
  unsigned each = wide ? 2 : 4, bits = wide ? 16 : 8;
  uint32_t list = 0;
  for (unsigned index = 0; index < (length & 0x7f); ++index) {
    if (index % each == 0)
      list = co_await link_.send(node, kGetConnections, static_cast<uint16_t>(index));
    auto entry = (list >> (bits * (index % each))) & ((1u << bits) - 1);
    auto range = entry & (1u << (bits - 1));
    auto to = entry & ~(1u << (bits - 1));
    require(to <= 0x7f, "the display codec's connections are out of range");
    for (auto from = range && !found.empty() ? found.back() + 1u : to; from <= to; ++from)
      found.push_back(static_cast<uint8_t>(from));
  }
  co_return found;
}

base::Async<bool> DisplayCodec::power(uint8_t node) {
  co_await link_.send(node, kSetPower, kD0);
  for (unsigned waited = 0; (co_await link_.send(node, kGetPower, 0)) & 0xf0; ++waited) {
    require(waited < 100, "the display codec did not power up");
    co_await link_.pause(1000);
  }
  co_return true;
}

base::Async<bool> DisplayCodec::start() {
  pins_.clear();
  converters_.clear();
  playing_.reset();
  require(co_await parameter(0, kIdentity) == kCodec, "the display's codec is not one it knows");
  auto groups = co_await parameter(0, kNodes);
  group_ = 0;
  for (auto node = (groups >> 16) & 0xff, end = node + (groups & 0xff); node < end && !group_;
       ++node)
    if ((co_await parameter(static_cast<uint8_t>(node), kFunction) & 0xff) == kAudioFunction)
      group_ = static_cast<uint8_t>(node);
  require(group_, "the display codec has no audio function group");

  // Its pins and converters are all there only once asked for, which a reset undoes, and before
  // the function group powers up.
  for (auto wanted : {kAllWidgets, kDisplayPort12}) {
    auto vendor = co_await link_.send(kVendorNode, kGetVendor, 0);
    if (!(vendor & wanted))
      co_await link_.send(kVendorNode, kSetVendor, static_cast<uint16_t>((vendor | wanted) & 0xff));
  }
  co_await power(group_);

  auto nodes = co_await parameter(group_, kNodes);
  for (auto at = (nodes >> 16) & 0xff, end = at + (nodes & 0xff); at < end; ++at) {
    auto node = static_cast<uint8_t>(at);
    auto widget = co_await parameter(node, kWidget);
    auto type = (widget >> 20) & 0xf;
    if (!(widget & kDigital) || (type != kOutput && type != kPin))
      continue;
    if (widget & kPowered)
      co_await power(node);
    if (type == kOutput) {
      converters_.push_back({node, (widget & kStripes) != 0});
      continue;
    }
    if (!(co_await parameter(node, kPinCapabilities) & (kHdmi | kDisplayPort)))
      continue;
    pins_.push_back({.node = node,
                     .amplified = (widget & kOutputAmplifier) != 0,
                     .devices = (co_await parameter(node, kDevices) & 0x3f) + 1,
                     .converters = co_await connections(node)});
  }
  require(!converters_.empty() && !pins_.empty(), "the display codec has no outputs");
  co_return true;
}

base::Async<bool> DisplayCodec::sleep() {
  playing_.reset();
  if (!group_)
    co_return true;
  co_await link_.send(group_, kSetPower, kD3);
  co_await link_.send(group_, kGetPower, 0);
  co_return true;
}

// The verbs that follow are for one of the pin's monitors. A pin that has only one takes no
// selection.
base::Async<bool> DisplayCodec::select(const Pin &pin, unsigned device) {
  if (pin.devices > 1)
    co_await link_.send(pin.node, kSetDevice, static_cast<uint16_t>(device));
  co_return true;
}

// A converter feeds every pin that selects it, lit or not, and the pins share its mute, so the
// others are given another.
base::Async<bool> DisplayCodec::keepOthersOff(const Pin &playing, uint8_t selection) {
  for (const auto &pin : pins_) {
    for (unsigned device = 0; device < pin.devices; ++device) {
      if (&pin == &playing && !device)
        continue;
      co_await select(pin, device);
      if (co_await link_.send(pin.node, kGetSelection, 0) == selection && pin.converters.size() > 1)
        co_await link_.send(pin.node, kSetSelection, selection ? 0 : 1);
    }
    co_await select(pin, 0);
  }
  co_return true;
}

// Channels 0 and 1 in the first two slots and none in the rest, and the InfoFrame that says so to a
// DisplayPort monitor: its type, length, and DisplayPort's version, two channels, and front left
// and right.
base::Async<bool> DisplayCodec::describeStream(const Pin &pin) {
  constexpr unsigned kSlots = 8;
  for (unsigned slot = 0; slot < kSlots; ++slot) {
    auto channel = slot < 2 ? slot : 0xfu;
    co_await link_.send(pin.node, kSetSlot, static_cast<uint16_t>(channel << 4 | slot));
  }
  constexpr uint8_t kInfo[] = {0x84, 0x1b, 0x11 << 2, 1, 0, 0, 0, 0, 0};
  co_await link_.send(pin.node, kSetInfoIndex, 0);
  co_await link_.send(pin.node, kSetInfoSending, 0);
  co_await link_.send(pin.node, kSetInfoIndex, 0);
  for (auto byte : kInfo)
    co_await link_.send(pin.node, kSetInfoByte, byte);
  co_await link_.send(pin.node, kSetInfoIndex, 0);
  co_await link_.send(pin.node, kSetInfoSending, kSendAlways);
  co_return true;
}

base::Async<bool> DisplayCodec::play(uint8_t port, uint8_t tag) {
  auto *pin = find(port);
  require(pin, "the display codec has no pin for the monitor's port");
  const auto &converter = converters_.front();
  auto at = std::ranges::find(pin->converters, converter.node);
  require(at != pin->converters.end(), "the display codec's pin does not take its converter");
  auto selection = static_cast<uint8_t>(at - pin->converters.begin());

  co_await select(*pin, 0);
  co_await link_.send(pin->node, kSetSelection, selection);
  co_await keepOthersOff(*pin, selection);
  if (converter.stripes)
    co_await link_.send(converter.node, kSetStripe, 0);
  if (pin->amplified)
    co_await link_.send(pin->node, kSetAmplifier, kUnmuted);
  auto digital = co_await link_.send(converter.node, kGetDigital, 0);
  co_await link_.send(converter.node, kSetDigital,
                      static_cast<uint16_t>(((digital & 0xff) & ~kNotAudio) | kDigitalEnable));
  co_await link_.send(converter.node, kSetChannelCount, 1);
  co_await describeStream(*pin);
  co_await link_.send(pin->node, kSetPinControl, kPinOutput);
  co_await link_.send(converter.node, kSetCodingType,
                      static_cast<uint16_t>((digital >> 16) & 0xff & ~kCodingType));
  co_await link_.send(converter.node, kSetStream, static_cast<uint16_t>(tag << 4));
  co_await link_.pause(1000);
  co_await link_.send(converter.node, kSetFormat, kFormat);
  playing_ = pin->node;
  co_return true;
}

base::Async<bool> DisplayCodec::stop() {
  if (auto pin = std::exchange(playing_, {})) {
    co_await link_.send(converters_.front().node, kSetStream, 0);
    co_await link_.send(*pin, kSetPinControl, 0);
  }
  co_return true;
}

base::Async<DisplayCodec::Sense> DisplayCodec::sense(uint8_t port) {
  auto *pin = find(port);
  require(pin, "the display codec has no pin for the monitor's port");
  co_return Sense{pin->node, converters_.front().node,
                  co_await link_.send(pin->node, kGetSense, 0)};
}
} // namespace desktop::intelaudio
