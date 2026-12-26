/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The codec in Intel's display engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::intelaudio {

// The HD Audio codec (8086:2823) that carries sound to the monitors of Intel's display engine, set
// up as the HD Audio specification and Linux's HDMI codec driver have it. Each of its pins is one
// port of the display engine's, and any of its converters, which take a stream from the link, can
// feed any pin. See drivers/intelaudio/README.md#monitors.
class DisplayCodec {
public:
  // What the codec is reached through.
  class Link {
  public:
    virtual ~Link() = default;
    // A verb and its response. Throws where the codec does not answer.
    virtual base::Async<uint32_t> send(uint8_t node, uint16_t verb, uint16_t payload) = 0;
    virtual base::Async<bool> pause(uint64_t microseconds) = 0;
  };

  // The format of the link's stream: 48 kHz stereo, 24 valid bits in 32.
  static constexpr uint16_t kFormat = 0x31;

  explicit DisplayCodec(Link &link) : link_(link) {}

  // The codec, just reset, powered up with all its pins and converters, and what it has read.
  // Always true, here and below; each throws where the codec is not one it knows, or fails.
  base::Async<bool> start();
  // And down.
  base::Async<bool> sleep();

  // The pin of the display engine's port, counted from port A, or zero for one without.
  static constexpr uint8_t pinOf(uint8_t port) {
    constexpr uint8_t kPins[] = {0x4, 0x6, 0x8, 0xa, 0xb, 0xc, 0xd, 0xe, 0xf};
    return port < sizeof(kPins) ? kPins[port] : 0;
  }

  // Whether the codec has it.
  bool has(uint8_t port) const { return find(port) != nullptr; }
  // The link's stream of `tag`, of kFormat, to the monitor on that port, which is lit; again each
  // time it is lit anew. One plays at a time.
  base::Async<bool> play(uint8_t port, uint8_t tag);
  // Nothing plays.
  base::Async<bool> stop();

  // The pin of the port, and what it says of its monitor, for the log.
  struct Sense {
    uint8_t pin = 0;
    uint8_t converter = 0;
    uint32_t sense = 0;
  };
  base::Async<Sense> sense(uint8_t port);

private:
  struct Pin {
    uint8_t node = 0;
    bool amplified = false;
    // How many monitors one port could carry, more than one for a pin that can tell them apart.
    unsigned devices = 1;
    std::vector<uint8_t> converters;
  };
  struct Converter {
    uint8_t node = 0;
    bool stripes = false;
  };

  const Pin *find(uint8_t port) const;
  base::Async<uint32_t> parameter(uint8_t node, uint8_t which);
  base::Async<std::vector<uint8_t>> connections(uint8_t node);
  base::Async<bool> power(uint8_t node);
  base::Async<bool> select(const Pin &pin, unsigned device);
  base::Async<bool> keepOthersOff(const Pin &playing, uint8_t selection);
  base::Async<bool> describeStream(const Pin &pin);

  Link &link_;
  uint8_t group_ = 0;
  std::vector<Pin> pins_;
  std::vector<Converter> converters_;
  // The pin that plays.
  std::optional<uint8_t> playing_;
};
} // namespace desktop::intelaudio
