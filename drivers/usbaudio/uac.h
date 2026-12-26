/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a USB audio device describes and streams
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The USB Audio Class, versions 1 and 2, as far as the driver speaks it: the units a control
// interface describes and the way sound takes through them, the formats a streaming interface
// offers, how samples lie in its packets, and how many go in each. Bytes and arithmetic only, so it
// is tested on the build machine (uac_test.cpp). See drivers/usbaudio.md.
namespace desktop::usb_audio {
inline constexpr uint8_t kClassAudio = 0x01;
inline constexpr uint8_t kSubclassControl = 0x01;
inline constexpr uint8_t kSubclassStreaming = 0x02;

// An interface's protocol, which is the version it speaks.
enum class Version : uint8_t { kOne = 0x00, kTwo = 0x20 };

// A terminal's type (Terminal Types 2.0): USB itself, or what the sound comes from or goes to.
inline constexpr uint16_t kTerminalUsb = 0x0101;

// Whether sound through it reaches one person's ears: headphones, or a headset or handset.
bool worn(uint16_t terminal);
// What a person calls it: "headphones", "line out". `plays` is for sound going to it.
const char *nameOf(uint16_t terminal, bool plays);

// A unit or terminal of the control interface.
struct Unit {
  enum class Kind { kInput, kOutput, kFeature, kSelector, kClock, kClockSelector, kOther };
  uint8_t id = 0;
  Kind kind = Kind::kOther;
  // A terminal's type.
  uint16_t terminal = 0;
  // What feeds it, in the order of its input pins, from 1.
  std::vector<uint8_t> sources;
  // The clock of a version 2 terminal, or zero.
  uint8_t clock = 0;
  // Whether a version 2 clock's rate can be set.
  bool setsRate = false;
  // A feature unit's controls, for the whole and then for each channel.
  struct Controls {
    bool mute = false, volume = false;
  };
  std::vector<Controls> controls;
};

// A selector and the pin it must choose.
using Selection = std::pair<uint8_t, uint8_t>;

// The way sound takes between USB and the device's other end.
struct Path {
  // What it ends at, or comes from.
  uint16_t terminal = 0;
  std::vector<uint8_t> features;
  std::vector<Selection> selections;
};

struct Topology {
  Version version = Version::kOne;
  std::vector<Unit> units;
  // The streaming interfaces a version 1 device lists. Version 2's are those after it.
  std::vector<uint8_t> streaming;

  const Unit *find(uint8_t id) const;
  // From the USB terminal `id` to the first output it reaches, and to it from the first input that
  // reaches it, a microphone before any other. Nothing where there is none.
  std::optional<Path> playing(uint8_t id) const;
  std::optional<Path> recording(uint8_t id) const;
};

// Reads the descriptors of a control interface. False for one of neither version.
bool parseTopology(std::span<const uint8_t> descriptors, Topology &out);

struct Endpoint {
  uint8_t address = 0;
  uint8_t attributes = 0;
  uint8_t interval = 0;
  // The most it moves in a service interval.
  uint32_t bytes = 0;
};

// One alternate setting that streams linear PCM the driver can make of S16, or S16 of.
struct Format {
  uint8_t setting = 0;
  uint8_t terminal = 0;
  uint8_t channels = 0;
  // A sample's bytes, of which the high ones count.
  uint8_t sampleBytes = 0;
  bool plays = false;
  Endpoint data;
  // The endpoint that says how fast the device plays, or address zero.
  Endpoint feedback;
  // A version 1 endpoint's rates, or its range with `rates` empty; and whether it is told which.
  std::vector<uint32_t> rates;
  uint32_t lowest = 0, highest = 0;
  bool setsRate = false;

  uint32_t frameBytes() const { return uint32_t{channels} * sampleBytes; }
  bool takes(uint32_t rate) const;
};

// An alternate setting's descriptors and endpoints.
struct Setting {
  uint8_t number = 0;
  std::span<const uint8_t> descriptors;
  std::vector<Endpoint> endpoints;
};

// The format a setting streams, or nothing for one with no endpoint or a format the driver does not
// take: other than linear PCM of two to four bytes a sample. A version 2 format takes every rate,
// for its clock to say which.
std::optional<Format> parseFormat(Version version, const Setting &setting);

// Service intervals in a second.
uint32_t intervalsPerSecond(bool fullSpeed, uint8_t interval);

// The formats that stream at `rate`, the best first: stereo, then more channels, then one; then the
// fewest bytes. Those whose endpoint cannot move a frame rate that high are left out.
std::vector<Format> choose(std::span<const Format> formats, uint32_t rate, bool fullSpeed);

// Rates in a version 2 clock's answer to a request for its range (4.2.2, 5.2.3.3): whether `rate`
// is one.
bool rangeHolds(std::span<const uint8_t> range, uint32_t rate);

// A volume control's range, in 1/256 dB.
struct VolumeRange {
  int16_t minimum = 0, maximum = 0, step = 0;
};
// The control's setting nearest 0 dB and not above it, or its quietest where all are above.
int16_t unity(const VolumeRange &range);

// Stereo S16 as the format has it, its first two channels, or one that has both. Every other
// channel is silent.
void encode(const Format &format, std::span<const int16_t> frames, uint8_t *into);
// And back: a single channel on both sides.
void decode(const Format &format, const uint8_t *from, std::span<int16_t> frames);

// How many frames go in each packet, so that they average the rate: the nominal one, or what the
// device's feedback asks for.
class Pacer {
public:
  Pacer() = default;
  Pacer(uint32_t rate, bool fullSpeed, uint8_t interval, uint32_t mostFrames);

  // The next packet's.
  uint32_t next();
  // The most `packets` packets take.
  uint32_t most(uint32_t packets) const;
  // What the feedback endpoint sent (USB 2.0, 5.12.4.2): frames a frame of the bus in 10.14 fixed
  // point, or a microframe in 16.16. Some devices send one where the other belongs, or per service
  // interval, so a value a power of two away counts as well. False for one that is no rate near the
  // nominal, which changes nothing.
  bool follow(std::span<const uint8_t> feedback);
  // The rate now, in thousandths of a hertz.
  uint64_t millihertz() const;

private:
  // Frames an interval, in 32.32 fixed point.
  uint64_t nominal_ = 0, now_ = 0, phase_ = 0;
  // Frames of the bus an interval lasts, as a power of two of (micro)frames.
  unsigned shift_ = 0;
  uint32_t intervals_ = 0;
  uint32_t most_ = 0;
};
} // namespace desktop::usb_audio
