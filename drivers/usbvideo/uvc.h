/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a USB camera describes and negotiates
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The USB Video Class's descriptors and stream negotiation (UVC 1.1 and 1.5): which pictures a
// camera's streaming interface offers, the probe and commit control that chooses among them, and
// which alternate setting has the bandwidth for the choice. Pure layout, tested on the build
// machine.
namespace desktop::usb_video {
inline constexpr uint8_t kClassVideo = 0x0e;
inline constexpr uint8_t kSubclassControl = 0x01;
inline constexpr uint8_t kSubclassStreaming = 0x02;

enum class Encoding : uint8_t { kMjpeg, kYuyv, kNv12, kGray };

// One frame descriptor of one format: a size the camera offers in an encoding.
struct Format {
  Encoding encoding = Encoding::kMjpeg;
  bool infrared = false;
  uint16_t width = 0;
  uint16_t height = 0;

  // How the camera numbers them, for the probe control.
  uint8_t formatIndex = 0;
  uint8_t frameIndex = 0;

  // The largest picture the descriptor says it sends, which some cameras overstate.
  uint32_t largest = 0;

  // In 100 ns units, as the camera counts them, shortest first.
  std::vector<uint32_t> intervals;

  // From the color matching descriptor after the format's frames: BT.709's matrix rather than
  // BT.601's, UVC's default.
  bool bt709 = false;

  // A picture's bytes, for an encoding that is not compressed, and otherwise zero.
  size_t exactSize() const;

  // The room a picture is given.
  size_t capacity() const;

  // The interval nearest to `microseconds`.
  uint32_t nearest(uint32_t microseconds) const;
};

struct StreamingInterface {
  uint8_t endpoint = 0;
  std::vector<Format> formats;
};

// Parses the class-specific descriptors of a streaming interface's setting 0. Formats of encodings
// the driver does not know are left out. False without an input header, which a camera's has.
bool parseStreaming(std::span<const uint8_t> descriptors, StreamingInterface &out);

struct ControlInterface {
  // Binary-coded, 0x0110 being UVC 1.1.
  uint16_t version = 0;

  // The streaming interfaces it controls, by number.
  std::vector<uint8_t> streaming;
};

// Parses a control interface's class-specific descriptors. False without their header.
bool parseControl(std::span<const uint8_t> descriptors, ControlInterface &out);

// The probe and commit controls' fields the driver uses (UVC 1.5, 4.3.1.1).
struct Probe {
  uint8_t formatIndex = 0;
  uint8_t frameIndex = 0;
  uint32_t interval = 0;
  uint32_t largestFrame = 0;
  uint32_t largestPayload = 0;
};

// The control's length, which grew with the class's version.
size_t probeLength(uint16_t version);

// Changes the fields of `bytes`, a control the camera answered or zeros, to ask for these. The rest
// stay the camera's.
void writeProbe(std::span<uint8_t> bytes, const Probe &probe);

// False if fewer bytes came than every version has.
bool readProbe(std::span<const uint8_t> bytes, Probe &out);

// An alternate setting and the most its video endpoint moves in a service interval.
struct Setting {
  uint8_t number = 0;
  uint32_t bytes = 0;
};

// The settings to try for a stream of `payload` bytes an interval, in order: those that hold it,
// the least bandwidth first, so that a busy bus has room, and then the largest of the rest, for a
// camera that asks for more than it has.
std::vector<Setting> chooseSettings(std::vector<Setting> settings, uint32_t payload);

// How many bytes each transfer of a bulk stream takes: a whole number of the endpoint's packets, at
// most `limit`. A payload that is a whole number of packets, which no short packet ends, is a whole
// number of transfers too, so that it never shares one with the next.
uint32_t bulkTransferSize(uint32_t payload, uint32_t packet, uint32_t limit);
} // namespace desktop::usb_video
